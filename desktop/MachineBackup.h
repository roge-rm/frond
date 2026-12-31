#pragma once

#include "BackupZip.h"
#include "SettingsFile.h"
#include <QTemporaryFile>

namespace frondBackup {
using frondSessions::CopyProgress;
constexpr int maxCount = 4096;
constexpr qint64 maxPack = 256LL << 30;
inline const QString invalid = QStringLiteral("That isn't a valid Frond machine backup.");
inline const QString failed = QStringLiteral("Couldn't write the backup.");

inline bool validName(const QString& name) {
    return !name.trimmed().isEmpty() && name.toUtf8().size() <= 1024 &&
        std::none_of(name.cbegin(), name.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

// A stopped machine can have its linked card in the drawer. Copy the
// settled image under the library lock without taking it out of the drawer.
inline QString drawerCards(const QString& dir, const QString& dest, bool wrapped, const CopyProgress& progress) {
    using namespace frondCards;
    const auto library = libraryFor(sessionsOf(dir));
    const auto device = frondFirmware::deviceFromId(frondSessions::readHeader(frondSessions::sessionFrondIn(dir)).device);
    QSet<QString> seen;
    for (int n=0; n<slotCount; ++n) {
        if (internalSlot(dir,n)) continue;
        const auto slot = readSlot(dir,n);
        const auto missing = QStringLiteral("Return the linked card to Cards and save the machine before backing it up.");
        if (!slot.present && QFileInfo::exists(dir+'/'+slotFile(n))) return missing;
        if (slot.link.isEmpty()) continue;
        if (seen.contains(slot.link)) return missing;
        seen.insert(slot.link);
        if (!cardFileIn(dir,n).isEmpty()) {
            if (slot.card != slot.link) return missing;
            continue;
        }
        LibraryLock lock(library);
        if (!lock.ok) return busyMessage();
        if (!frondMachine::leaf(slot.link.toStdString()) || slot.link.contains('\\')) return missing;
        const auto drawer = entryDir(library,slot.link);
        Card card;
        if (QFileInfo(drawer).isSymLink() || !readCard(drawer,&card) || (n && card.kind!="sd")) return missing;
        const auto file = fileOfKind(card.kind);
        const auto path = drawer+'/'+file;
        if (QFileInfo(path).isSymLink() || !settled(drawer,file,true) || hasGenerations(drawer,file) || !ready(path))
            return missing;
        qint64 bytes = 0;
        if (!slot.card.isEmpty() || !card.machine.isEmpty() || !cardHeader(path,nullptr,&bytes) || bytes!=card.bytes ||
            !deviceTakes(device,takeKind(card),sizeOf(card.kind,bytes),nullptr,n)) return missing;
        frondSdFile::Info checked;
        const auto result = frondStorage::verify(std::filesystem::u8path(path.toUtf8().constData()),checked,progress);
        if (!result.ok) return result.code=="cancelled" ? frondSessions::cancelledText() : missing;
        if (checked.nand || checked.classic!=(card.kind=="ms")) return missing;
        if (wrapped) {
            LinkedRow row;
            if (!linkedRowFor(frondSessions::sessionFrondIn(dir),n,&row) || row.key!=card.key ||
                row.stick!=(card.kind=="ms")) return missing;
        }
        qint64 done = 0;
        if (!frondSessions::copyChunked(path,dest+'/'+machineFileOf(card.kind,n),&done,QFileInfo(path).size(),progress,true))
            return progress && !progress(0,1) ? frondSessions::cancelledText() : failed;
        if (!writeSlot(dest,{true,{}, {},card.name,true},n)) return failed;
    }
    return {};
}

// Flatten each linked card through the core's history reader. Only local siblings
// are eligible. Paths in the saved wrapper must never select files to export.
inline QString stageLinked(const frondSessions::Info& info, const frondDanaSession::Header& header,
                           const QString& dest, const CopyProgress& progress) {
    const auto mismatch = QStringLiteral("Open and save the machine with its cards before backing it up.");
    if (!header.valid || header.portable) return mismatch;
    const auto dir = frondSessions::machineDirOf(info.path);
    QFile source(info.path);
    if (!source.open(QIODevice::ReadOnly)) return mismatch;
    const auto prefix = source.read(header.offset);
    if (prefix.size() != header.offset) return mismatch;
    const auto lines = QString::fromUtf8(prefix.mid(25)).split('\n', Qt::SkipEmptyParts);
    const auto rows = frondCards::linkedRows(info.path);
    if (rows.isEmpty() || lines.size() != rows.size()+1) return mismatch;
    QByteArray manifest("frond-linked-sd 3\n");
    QSet<QString> expected;
    for (int i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const QString name = row.stick ? "ms.frondms" : row.n ? "sd2.frondsd" : "sd.frondsd";
        const auto slot = frondCards::readSlot(dir, row.n);
        const auto sibling = dir + '/' + name;
        const auto line = lines[i+1];
        const auto fields = line.mid(line.lastIndexOf('"')+1).split(' ', Qt::SkipEmptyParts);
        if (fields.size() != 10 || expected.contains(name)) return mismatch;
        expected.insert(name);
        if (QFileInfo::exists(sibling)) {
            if (QFileInfo(sibling).isSymLink()) return mismatch;
            if (row.detached) {
                if (!frondCards::settled(dir,name,true) || frondCards::hasGenerations(dir,name) ||
                    !frondCards::ready(sibling)) return mismatch;
                qint64 done = 0;
                if (!frondSessions::copyChunked(sibling,dest+'/'+name,&done,QFileInfo(sibling).size(),progress,true))
                    return progress && !progress(0,1) ? frondSessions::cancelledText() : failed;
            } else {
                if (slot.swap) return mismatch;
                const auto result = frondCards::runCardTool(frondCards::cardTool(),
                    {"copy-linked", sibling, dest + '/' + name, row.key, fields.mid(5,3).join(' '),
                     fields[9], fields[2], row.stick ? "ms" : "sd"}, progress);
                if (!result.ok) return result.code == "cancelled" ? frondSessions::cancelledText() : result.message;
            }
        } else if (!slot.swap) return mismatch;
        manifest += (line.left(line.indexOf('"')) + "\"/frond-archive/" + name + "\" " +
                     fields.mid(0,5).join(' ') + " 0 0 0 " + row.protocol + " 0\n").toUtf8();
        if (!frondCards::writeSlot(dest, {true, {}, {}, slot.name, true}, row.n)) return failed;
    }
    for (int n=0; n<frondCards::slotCount; ++n) {
        const auto file = frondCards::cardFileIn(dir,n);
        if (!file.isEmpty() && !expected.contains(file)) return mismatch;
    }
    QFile out(dest + "/session.frond");
    if (!out.open(QIODevice::WriteOnly)) return failed;
    QDataStream stream(&out);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.writeRawData("FRONDLINKSD1\n",13);
    stream << quint32(manifest.size()) << frondDanaSession::u32(prefix,17) << frondDanaSession::hash(manifest);
    if (stream.status() != QDataStream::Ok || out.write(manifest) != manifest.size()) return failed;
    while (!source.atEnd()) {
        const auto bytes = source.read(1 << 20);
        if (bytes.isEmpty() || out.write(bytes) != bytes.size()) return failed;
        if (progress && !progress(source.pos(),source.size())) return frondSessions::cancelledText();
    }
    if (!out.flush()) return failed;
    out.close();
    if (const auto error=drawerCards(dir,dest,true,progress); !error.isEmpty()) return error;
    const auto staged = frondDanaSession::inspect(out.fileName());
    return frondSessions::checkAndroidCards(dest,out.fileName(),staged,progress);
}

inline QString pack(Writer& archive, int number, const frondSessions::Info& info, const CopyProgress& progress) {
    using namespace frondSessions;
    const auto dir = machineDirOf(info.path);
    QLockFile lock(info.path + ".lock");
    lock.setStaleLockTime(0);
    if (!tryLockSession(lock,info.path)) return QStringLiteral("Stop the machine first.");
    if (!validName(info.name) || info.device.isEmpty() || readHeader(info.path).device != info.device) return invalid;
    const auto device = frondFirmware::deviceFromId(info.device);
    Preferences prefs;
    prefs.fastEngine = frondFirmware::fastByDefault(device);
    if (QFileInfo::exists(preferencesPath(info.path)) && !readPreferences(info.path,&prefs,prefs.fastEngine))
        return QStringLiteral("Couldn't read the machine settings.");
    const auto settings = frondSettingsFile::fileBytes({},QJsonArray{frondSettingsFile::machineEntry(info.name,info.device,prefs)});
    const QByteArray prefix = QByteArray::number(number) + '/';
    if (settings.size() > (1<<20) || !archive.text(prefix+"name.txt",info.name.toUtf8()) ||
        !archive.text(prefix+"settings.json",settings)) return failed;

    QTemporaryDir stage(QFileInfo(dir).absolutePath()+"/.backup-XXXXXX");
    if (!stage.isValid()) return failed;
    const auto files = stage.filePath("files");
    if (!QDir().mkpath(files)) return failed;
    const auto header = frondDanaSession::inspect(info.path);
    if (header.wrapped) {
        const auto error = stageLinked(info,header,files,progress);
        if (!error.isEmpty()) return error;
    } else {
        const auto error = copyPackable(dir,files,"session",progress);
        if (!error.isEmpty()) return error;
        if (const auto why=drawerCards(dir,files,false,progress); !why.isEmpty()) return why;
        const auto check = checkImportedSiblings(files,files+"/session.frond",
            frondCards::readSlot(files).swap || frondCards::readSlot(files,1).swap,
            frondFirmware::hasCompactFlash(info.device) && zaurusCfSwapOf(files).has_value());
        if (!check.isEmpty()) return check;
    }
    QFile bundle(stage.filePath("machine.zip"));
    if (!bundle.open(QIODevice::ReadWrite)) return failed;
    Writer zip(bundle);
    auto add = [&](const QString& name) {
        QFile input(files+'/'+name);
        return input.open(QIODevice::ReadOnly) && zip.add(name.toUtf8(),input,true,progress);
    };
    if (!add("session.frond")) return failed;
    QDirIterator entries(files,QDir::Files,QDirIterator::Subdirectories);
    while (entries.hasNext()) {
        const auto name = QDir(files).relativeFilePath(entries.next());
        if (name == "session.frond" || name == "session.frond.settings.json") continue;
        if (!(frondMachine::packable(name.toStdString(),true) ||
              (name.startsWith("cards/") && siboSsdName(name.mid(6))))) return invalid;
        if (!add(name)) return failed;
    }
    if (!zip.finish() || !bundle.flush() || bundle.size() > maxPack || !bundle.seek(0) ||
        !archive.add(prefix+"machine.zip",bundle,false,progress)) return failed;
    return {};
}

inline QString save(const QList<frondSessions::Info>& machines, const QString& path, const CopyProgress& progress = {}) {
    if (machines.isEmpty() || machines.size()>maxCount) return QStringLiteral("Choose between 1 and 4096 saved machines.");
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) return failed;
    Writer archive(out);
    int count = 0;
    for (const auto& machine : machines) {
        bool cancelled = false;
        auto report = [&](qint64, qint64) {
            cancelled = progress && !progress(count,machines.size());
            return !cancelled;
        };
        if (!report(0,0)) return frondSessions::cancelledText();
        const auto why = pack(archive,count+1,machine,report);
        if (cancelled || why == frondSessions::cancelledText()) return frondSessions::cancelledText();
        if (!why.isEmpty()) return machine.name + ": " + why;
        ++count;
    }
    if (progress && !progress(count,count)) return frondSessions::cancelledText();
    return archive.finish() && out.commit() ? QString() : failed;
}

struct Entry {
    mz_uint index;
    qint64 size;
};

inline QString extract(mz_zip_archive& zip, Entry entry, QIODevice& dest, const CopyProgress& progress) {
    struct State {
        QIODevice& dest;
        const CopyProgress& progress;
        qint64 size;
        bool cancelled = false;
    } state{dest,progress,entry.size};
    const auto write = [](void* opaque, mz_uint64 offset, const void* data, size_t size) -> size_t {
        auto& s = *static_cast<State*>(opaque);
        if (offset != mz_uint64(s.dest.pos()) || offset > mz_uint64(s.size) || size > mz_uint64(s.size)-offset) return 0;
        if (s.progress && !s.progress(offset+size,s.size)) {
            s.cancelled=true;
            return 0;
        }
        return s.dest.write(static_cast<const char*>(data),size)==qint64(size) ? size : 0;
    };
    if (!mz_zip_reader_extract_to_callback(&zip,entry.index,write,&state,0) || dest.pos()!=entry.size)
        return state.cancelled ? frondSessions::cancelledText() : invalid;
    return {};
}

inline QString restore(const QString& folder, const QString& path, int& restored, const CopyProgress& progress = {}) {
    restored = 0;
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip,QFile::encodeName(path).constData(),0)) return invalid;
    struct Reader { mz_zip_archive& zip; ~Reader() { mz_zip_reader_end(&zip); } } close{zip};
    const auto entries = mz_zip_reader_get_num_files(&zip);
    if (!entries || entries%3 || entries > maxCount*3) return invalid;
    const int count = int(entries/3);
    QMap<QByteArray,Entry> index;
    for (mz_uint i=0;i<entries;++i) {
        mz_zip_archive_file_stat info{};
        if (!mz_zip_reader_file_stat(&zip,i,&info) || !info.m_uncomp_size || info.m_uncomp_size>maxPack) return invalid;
        const QByteArray key(info.m_filename);
        if (mz_zip_reader_get_filename(&zip,i,nullptr,0) != mz_uint(key.size()+1) || index.contains(key)) return invalid;
        index.insert(key,{i,qint64(info.m_uncomp_size)});
    }
    for (int i=1;i<=count;++i) {
        const QByteArray prefix = QByteArray::number(i)+'/';
        if (!index.contains(prefix+"name.txt") || !index.contains(prefix+"settings.json") ||
            !index.contains(prefix+"machine.zip") || index[prefix+"name.txt"].size>1024 ||
            index[prefix+"settings.json"].size>(1<<20)) return invalid;
    }
    if (!QDir().mkpath(folder)) return failed;
    QStringList errors;
    for (int i=1;i<=count;++i) {
        const QByteArray prefix = QByteArray::number(i)+'/';
        QString name = QStringLiteral("Machine %1").arg(i);
        bool cancelled = false;
        auto report = [&](qint64, qint64) {
            cancelled = progress && !progress(i-1,count);
            return !cancelled;
        };
        const auto one = [&]() -> QString {
            QBuffer label, settings;
            label.open(QIODevice::WriteOnly);
            settings.open(QIODevice::WriteOnly);
            if (!extract(zip,index[prefix+"name.txt"],label,report).isEmpty() ||
                !extract(zip,index[prefix+"settings.json"],settings,report).isEmpty()) return invalid;
            const auto text = QString::fromUtf8(label.data());
            if (!validName(text) || text.toUtf8()!=label.data()) return invalid;
            name = text;
            const auto parsed = frondSettingsFile::parse(settings.data());
            if (!parsed.error.isEmpty() || parsed.machines.size()!=1) return invalid;
            const auto data = parsed.machines.first().toObject();
            const auto id = data.value("device").toString();
            const auto device = frondFirmware::deviceFromId(id);
            if (data.value("name").toString()!=name || device==frondFirmware::Device::automatic) return invalid;
            frondSessions::Preferences defaults;
            defaults.fastEngine=frondFirmware::fastByDefault(device);
            const auto prefs = frondSettingsFile::applyMachine(defaults,data,device);
            QTemporaryDir temp(folder+"/.restore-XXXXXX");
            if (!temp.isValid()) return failed;
            QFile bundle(temp.filePath("machine.zip"));
            if (!bundle.open(QIODevice::WriteOnly)) return failed;
            const auto entry = index[prefix+"machine.zip"];
            const QStorageInfo disk(temp.path());
            if (disk.isValid() && disk.bytesAvailable()<entry.size) return QStringLiteral("Not enough disk space.");
            if (const auto error=extract(zip,entry,bundle,report); !error.isEmpty()) return error;
            if (!bundle.flush()) return failed;
            bundle.close();
            return frondSessions::importArchive(folder,bundle.fileName(),nullptr,report,name,id,&prefs);
        };
        const auto why = one();
        if (cancelled || why==frondSessions::cancelledText())
            return QStringLiteral("Restore cancelled. Restored %1 of %2.").arg(restored).arg(count);
        if (why.isEmpty()) ++restored;
        else if (errors.size()<10) errors << name + ": " + why;
    }
    if (errors.isEmpty()) return {};
    return QStringLiteral("Restored %1 of %2.\n").arg(restored).arg(count) + errors.join('\n');
}
} // namespace frondBackup
