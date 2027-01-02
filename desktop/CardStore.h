// The card library: cards/<id>/card.json for every card, the card file there while it is in the
// drawer, and <machine>/slot.json (slot2.json for a second slot) for the card a machine's slot
// holds or is linked to.
// Include SessionStore.h, which pulls this in once its own helpers are declared.
#include "SessionStore.h"
#include "FolderCard.h"
#include "CardStorage.h"
#include "SdhcImage.h"
#ifndef FROND_CARD_STORE_H
#define FROND_CARD_STORE_H

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCryptographicHash>
#include <QLockFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStorageInfo>
#include <QTimer>
#include <QUuid>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

namespace frondCards {

// Renames a card file or folder in place. QFile::rename copies and deletes across file systems
// and a move here must never copy, so this fails instead (EXDEV), as it does when `to` exists.
inline bool moveFile(const QString& from, const QString& to) {
    if (QFileInfo::exists(to) || QFileInfo(to).isSymLink()) return false;
    return std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
}

inline const QStringList cardFiles{QStringLiteral("sd.frondsd"), QStringLiteral("ms.frondms"), QStringLiteral("ms.frondmsp")};
inline QString kindOfFile(const QString& file) {
    return file == "sd.frondsd" || file == "sd2.frondsd" ? QStringLiteral("sd") : file == "ms.frondms" ? QStringLiteral("ms") : QStringLiteral("ms-pro");
}
inline QString fileOfKind(const QString& kind) {
    return kind == "sd" ? QStringLiteral("sd.frondsd") : kind == "ms" ? QStringLiteral("ms.frondms") : QStringLiteral("ms.frondmsp");
}
// Descriptor kinds in a .frond: 1 SD, 2 classic stick, 3 Pro, 5 the second SD slot's card.
inline quint32 descriptorKindOf(const QString& file) {
    return file == "sd.frondsd" ? 1 : file == "ms.frondms" ? 2 : file == "sd2.frondsd" ? 5 : 3;
}

// Slot 0 is a machine's first card slot (SD, Memory Stick or Pro), slot 1 the second SD slot of a
// two-slot machine (the Zodiac's). Each has its own slot file; slot 1's card is sd2.frondsd in the
// machine and sd.frondsd in the drawer.
constexpr int slotCount = 2;
inline QString slotFile(int n) { return n ? QStringLiteral("slot2.json") : QStringLiteral("slot.json"); }
inline QString machineFileOf(const QString& kind, int n) { return n ? QStringLiteral("sd2.frondsd") : fileOfKind(kind); }

// <data>/cards beside <data>/sessions.
inline QString libraryFor(const QString& sessions) { return QFileInfo(sessions).absolutePath() + "/cards"; }
inline QString sessionsOf(const QString& machineDir) { return QFileInfo(machineDir).absolutePath(); }
inline QString entryDir(const QString& library, const QString& id) { return library + '/' + id; }

// Free space on the file system holding `path`. Tests replace it.
inline std::function<qint64(const QString&)>& freeSpace() {
    static std::function<qint64(const QString&)> f = [](const QString& path) { return QStorageInfo(path).bytesAvailable(); };
    return f;
}
constexpr qint64 spareBytes = 16 << 20;  // frondSdCandidate::spareBytes

struct Card {
    QString id, name, kind, created, machine;  // machine: the holder's folder name, a hint
    qint64 bytes{0};                            // logical size
    QByteArray identity;                        // 32 bytes
    bool writeProtected{false};
    // The medium in an SD-format container. Missing means SD.
    QString type{QStringLiteral("sd")};
    // frond-68k's key for the card (32 lowercase hex), made the first time a 68k machine takes it.
    // Its saved changes beside the card file are bound to it.
    QString key;
};
inline bool validKey(const QString& key) {
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{32}$"));
    return hex.match(key).hasMatch();
}
// A JSON number as a whole qint64; 0 for one outside its range, where the cast is undefined.
inline qint64 jsonInt64(const QJsonValue& value) {
    const double d = value.toDouble();
    return d > -9.2e18 && d < 9.2e18 ? qint64(d) : 0;
}
inline bool readCard(const QString& dir, Card* card) {
    QFile file(dir + "/card.json");
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto o = QJsonDocument::fromJson(file.readAll()).object();
    if (o.value("version").toInt() != 1 || o.value("id").toString() != QFileInfo(dir).fileName()) return false;
    const auto kind = o.value("kind").toString();
    if (kind != "sd" && kind != "ms" && kind != "ms-pro") return false;
    *card = {o.value("id").toString(), o.value("name").toString(), kind, o.value("created").toString(),
             o.value("machine").toString(), jsonInt64(o.value("bytes")),
             QByteArray::fromHex(o.value("identity").toString().toLatin1()), o.value("writeProtected").toBool()};
    card->identity = card->identity.leftJustified(32, '\0', true);
    const auto type = o.value("type").toString();
    card->type = kind == "sd" && (type == "mmc" || type == "pc-card") ? type : QStringLiteral("sd");
    card->key = validKey(o.value("key").toString()) ? o.value("key").toString() : QString();
    return true;
}
inline bool writeCard(const QString& dir, const Card& card) {
    QJsonObject o{{"version", 1}, {"id", card.id}, {"name", card.name}, {"kind", card.kind}, {"bytes", double(card.bytes)},
                  {"created", card.created}, {"identity", QString::fromLatin1(card.identity.leftJustified(32, '\0', true).toHex())},
                  {"writeProtected", card.writeProtected},
                  {"machine", card.machine.isEmpty() ? QJsonValue() : QJsonValue(card.machine)}};
    if (card.kind == "sd") o.insert("type", card.type);
    if (validKey(card.key)) o.insert("key", card.key);
    QSaveFile file(dir + "/card.json");
    const auto bytes = QJsonDocument(o).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

struct Slot {
    bool present{false};
    QString card, link, name;  // ids, empty for null
    bool swap{false};          // the slot changed since the last save
};
// The 9110 archive keeps the MMC controller state for the saved card identity.
inline bool internalSlot(const QString& machineDir, int n) {
    const auto device = frondFirmware::deviceFromId(frondSessions::readHeader(frondSessions::sessionFrondIn(machineDir)).device);
    return n == 1 ? frondFirmware::isMaemoSlider(device) : frondFirmware::isNokiaGeosMmc(device);
}

inline Slot readSlot(const QString& machineDir, int n = 0) {
    if (internalSlot(machineDir, n)) return {};
    Slot slot;
    QFile file(machineDir + '/' + slotFile(n));
    if (!file.open(QIODevice::ReadOnly)) return slot;
    const auto o = QJsonDocument::fromJson(file.readAll()).object();
    if (o.value("version").toInt() != 1) return slot;
    slot = {true, o.value("card").toString(), o.value("link").toString(), o.value("name").toString(), o.value("swap").toBool()};
    return slot;
}
inline bool writeSlot(const QString& machineDir, const Slot& slot, int n = 0) {
    if (internalSlot(machineDir, n)) return false;
    auto value = [](const QString& s) { return s.isEmpty() ? QJsonValue() : QJsonValue(s); };
    QJsonObject o{{"version", 1}, {"card", value(slot.card)}, {"link", value(slot.link)}, {"name", value(slot.name)}, {"swap", slot.swap}};
    QSaveFile file(machineDir + '/' + slotFile(n));
    const auto bytes = QJsonDocument(o).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

inline QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
inline QString now() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODate); }
// A fresh card serial, 32 hex characters as the core makes them.
inline QByteArray newIdentity() {
    QByteArray raw(16, Qt::Uninitialized);
    for (auto& c : raw) c = char(QRandomGenerator::global()->bounded(256));
    return raw.toHex();
}

// The card file in a machine folder's slot n, or empty.
inline QString cardFileIn(const QString& dir, int n = 0) {
    if (n) return !internalSlot(dir, n) && QFileInfo(dir + "/sd2.frondsd").isFile()
        ? QStringLiteral("sd2.frondsd") : QString();
    for (const auto& name : cardFiles)
        if (QFileInfo(dir + '/' + name).isFile()) return internalSlot(dir, n) ? QString() : name;
    return {};
}

struct Descriptor {
    quint32 kind{0};
    bool inserted{false}, writeProtected{false};
    QByteArray identity;
    quint64 logical{0}, physical{0}, generation{0};
};
// The .frond's version (0 if unreadable) and its media descriptors (v7, v8 and v9).
inline QList<Descriptor> descriptorsOf(const QString& frond, quint32* version = nullptr) {
    using frondSessions::le32;
    using frondSessions::le64;
    QList<Descriptor> result;
    if (version) *version = 0;
    QFile file(frond);
    if (!file.open(QIODevice::ReadOnly)) return result;
    const auto head = file.read(8 + 32 + 52);
    if (head.size() < 8 || le32(head, 0) != frondSessions::magic) return result;
    const auto v = le32(head, 4);
    if (version) *version = v;
    if ((v != 7 && v != 8 && v != 9) || head.size() != 92) return result;
    const int size = v == 7 ? 92 : 100;
    const auto count = le32(head, 88);
    for (quint32 i = 0; i < count && i < 6; ++i) {
        const auto d = file.read(size);
        if (d.size() != size) return {};
        result.append({le32(d, 0), le32(d, 36) != 0, le32(d, 40) != 0, d.mid(44, 32), le64(d, 76), le64(d, 84),
                       size == 100 ? le64(d, 92) : 0});
    }
    return result;
}
inline const Descriptor* describedCard(const QList<Descriptor>& cards, const QString& file) {
    for (const auto& d : cards)
        if (d.kind == descriptorKindOf(file)) return &d;
    return nullptr;
}

// An SD tab can change while the card is in a machine. The saved descriptor wins for that card.
inline bool savedSdProtection(const QList<Descriptor>& cards, const QString& file, const Card& card) {
    const auto* saved = card.kind == "sd" ? describedCard(cards, file) : nullptr;
    return saved && saved->identity == card.identity ? saved->writeProtected : card.writeProtected;
}

// ---- frond-68k sessions ----
// A frond-68k save (Dana, VZ Palms, T415) starts with a manifest of the card files it links, one
// row per slot: id (0 card 1, 2 card 2, 1 the stick), kind, "path", key, serial, size, protected,
// inserted, dev, ino, mtime, protocol (sd or mmc) and the history root.
inline bool linkedSession(const QString& frond) {
    QFile file(frond);
    return file.open(QIODevice::ReadOnly) && file.read(13) == QByteArray("FRONDLINKSD1\n");
}
struct LinkedRow {
    int n{0};  // the library slot: 0 for card 1 or the stick, 1 for card 2
    bool stick{false}, writeProtected{false}, inserted{true};
    QString path, key, protocol;
    quint64 bytes{0};
    bool detached{false};
};
inline QList<LinkedRow> linkedRows(const QString& frond) {
    QList<LinkedRow> rows;
    QFile file(frond);
    if (!file.open(QIODevice::ReadOnly) || file.read(13) != QByteArray("FRONDLINKSD1\n")) return rows;
    const auto descriptor = file.read(12);
    if (descriptor.size() != 12) return rows;
    const auto size = frondSessions::le32(descriptor, 0);
    if (!size || size > 8192) return rows;
    const auto lines = QString::fromUtf8(file.read(size)).split('\n', Qt::SkipEmptyParts);
    static const QRegularExpression word(QStringLiteral("\"(?:[^\"\\\\]|\\\\.)*\"|[^\\s]+"));
    for (int i = 1; i < lines.size(); ++i) {
        QStringList f;
        for (auto m = word.globalMatch(lines[i]); m.hasNext();) f << m.next().captured();
        if (f.size() != 13 || !f[2].startsWith('"') || f[2].size() < 2) continue;
        LinkedRow row;
        row.stick = f[0] == "1" && f[1] == "ms";
        if (f[0] != "0" && f[0] != "2" && !row.stick) continue;
        row.n = f[0] == "2" ? 1 : 0;
        QString path;
        const auto quoted = f[2].mid(1, f[2].size() - 2);
        for (int c = 0; c < quoted.size(); ++c) {
            if (quoted[c] == '\\' && c + 1 < quoted.size()) ++c;
            path += quoted[c];
        }
        row.path = path;
        row.key = f[3];
        row.bytes = f[5].toULongLong();
        row.detached = f[8] == "0" && f[9] == "0" && f[10] == "0" && f[12] == "0";
        row.writeProtected = f[6] == "1";
        row.inserted = f[7] != "0";
        row.protocol = f[11] == "mmc" || f[11] == "pc-card" ? f[11] : QStringLiteral("sd");
        rows << row;
    }
    return rows;
}
inline bool linkedRowFor(const QString& frond, int n, LinkedRow* out = nullptr) {
    for (const auto& row : linkedRows(frond))
        if (row.n == n) {
            if (out) *out = row;
            return true;
        }
    return false;
}
// Whether frond-68k left saved changes (.gen-<file>-*) beside a card file, held ones included.
inline bool hasGenerations(const QString& dir, const QString& file) {
    for (const auto& name : QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::System))
        if (name.startsWith(".gen-" + file + '-') || name.startsWith(".held-.gen-" + file + '-')) return true;
    return false;
}
// Quoted for frond-68k's commands.
inline QString quotePath(QString path) {
    path.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
    path.replace(QStringLiteral("\""), QStringLiteral("\\\""));
    return '"' + path + '"';
}

// The SD, Pro or classic v2 generation, or a v1 classic stick's change counter, in a card file's header.
inline bool cardHeader(const QString& path, quint64* counter, qint64* logical) {
    using frondSessions::le32;
    using frondSessions::le64;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto h = file.read(64);
    if (h.size() != 64) return false;
    if (h.left(8) == QByteArray("FRONDSD\0", 8)) {
        if (counter) *counter = le32(h, 8) == 2 ? le64(h, 28) : 0;
        if (logical) *logical = qint64(le64(h, 16));
        return true;
    }
    if (frondSessions::classicV2(h)) {
        if (counter) *counter = le64(h, 28);
        if (logical) *logical = qint64(frondSessions::classicV2Physical(h) / 521 * 512);
        return true;
    }
    if (h.left(8) == QByteArray("FRONDMS\0", 8)) {
        if (counter) *counter = le64(h, 32);
        // Each MB is 2048 pages of 512 bytes plus 9. A size past 63 bits isn't a card file.
        const auto pages = quint64(le32(h, 12)) * le32(h, 16);
        if (pages > quint64(std::numeric_limits<qint64>::max()) / 512) return false;
        if (logical) *logical = qint64(pages * 512);
        return true;
    }
    return false;
}

inline bool hasJournals(const QString& dir, const QString& file) {
    for (const auto& name : QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::System))
        if (name.startsWith(file + ".journal-")) return true;
    return false;
}
// The card file is complete on its own: no journals beside it, and the counter the .frond's last
// save recorded (a card put in since then, swap set, has nothing to match).
inline bool settled(const QString& dir, const QString& file, bool swap) {
    if (file.isEmpty() || !QFileInfo(dir + '/' + file).isFile() || hasJournals(dir, file)) return false;
    if (swap) return true;
    const auto cards = descriptorsOf(frondSessions::sessionFrondIn(dir));
    const auto* d = describedCard(cards, file);
    if (!d) return true;
    quint64 counter = 0;
    return cardHeader(dir + '/' + file, &counter, nullptr) && counter == d->generation;
}

// A card file nobody has open in Files…, with any change a crash cut off there finished.
inline bool ready(const QString& path) { return frondCardFile::ready(path); }
inline QString inFilesMessage() { return frondCardFile::inFilesMessage(); }
// Empty when ready(), else why not: open in Files, or a leftover change that can't be finished.
inline QString notReady(const QString& path) { return frondCardFile::notReady(path); }

class LibraryLock {
 public:
    explicit LibraryLock(const QString& library, int timeout = 10000) : lock(library + "/.lock") {
        lock.setStaleLockTime(0);
        ok = QDir().mkpath(library) && lock.tryLock(timeout);
    }
    bool ok{false};
 private:
    QLockFile lock;
};
inline QString busyMessage() { return QStringLiteral("The card library is busy. Try again."); }

struct Entry {
    Card card;
    QString dir;
    bool inDrawer{false};
};
inline QList<Entry> entries(const QString& library) {
    QList<Entry> result;
    for (const auto& info : QDir(library).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        Entry e;
        e.dir = info.absoluteFilePath();
        if (!readCard(e.dir, &e.card)) continue;
        e.inDrawer = QFileInfo(e.dir + '/' + fileOfKind(e.card.kind)).isFile();
        result.append(e);
    }
    return result;
}
// "Games", then "Games 2" and so on, among the library's names.
inline QString freeCardName(const QString& library, const QString& base, const QString& except = {}) {
    QStringList names;
    for (const auto& e : entries(library))
        if (e.card.id != except) names << e.card.name;
    if (!names.contains(base)) return base;
    int n = 2;
    while (names.contains(base + ' ' + QString::number(n))) n++;
    return base + ' ' + QString::number(n);
}

// Whether a library card already has this serial.
inline bool identityUsed(const QString& library, const QByteArray& identity, const QString& except = {}) {
    const auto wanted = identity.leftJustified(32, '\0', true);
    for (const auto& e : entries(library))
        if (e.card.id != except && e.card.identity == wanted) return true;
    return false;
}

// A machine folder whose lock is held for the length of an operation; `held` when the caller
// already holds it.
struct Machine {
    QString dir, name, frond;
    std::unique_ptr<QLockFile> lock;
    bool locked{false};
};

inline QString fixedCardType(const DeviceProfile5& profile, int n) {
    DeviceCardSlotInfo5 slot{};
    if (n < 0 || !deviceProfileCardSlot5(profile, unsigned(n), slot)) return {};
    if (slot.kind == DeviceStorageSlot5::pcCard) return QStringLiteral("pc-card");
    if (slot.kind == DeviceStorageSlot5::mmc) return QStringLiteral("mmc");
    return {};
}

// A new entry for the card file in `dir`. Kind and size from the file, identity and write
// protection from the descriptor when it describes this card. With `freshIdentity` (a copy of a
// card another entry has) the card gets a new serial and the slot swap, so the core loads it as
// a different card: two cards with one serial would look unchanged to each other's machines.
inline bool moveIn(const QString& library, const QString& dir, const QString& file, Slot slot, const QString& name, Card* made = nullptr,
                   bool freshIdentity = false, int n = 0, bool preserveLinkedKey = false) {
    Card card;
    card.id = newId();
    card.kind = kindOfFile(file);
    card.created = now();
    card.machine = QFileInfo(dir).fileName();
    const auto session = frondSessions::sessionFrondIn(dir);
    const auto cards = descriptorsOf(session);
    const auto* d = describedCard(cards, file);
    const auto device = frondFirmware::deviceFromId(frondSessions::readHeader(session).device);
    const auto fixedType = card.kind == "sd" ? fixedCardType(frondFirmware::profile(device), n) : QString{};
    if (!fixedType.isEmpty()) card.type = fixedType;
    qint64 logical = 0;
    cardHeader(dir + '/' + file, nullptr, &logical);
    card.bytes = d ? qint64(d->logical) : logical;
    // A serial another card has (two machines duplicated from each other) is replaced too.
    if (!freshIdentity && d && !slot.swap && identityUsed(library, d->identity)) freshIdentity = true;
    if (freshIdentity) slot.swap = true;
    card.identity = d && !slot.swap ? d->identity : newIdentity();
    card.writeProtected = d && d->writeProtected;
    // A frond-68k save's row for this slot gives the key its saved changes are bound to.
    LinkedRow row;
    if (linkedRowFor(session, n, &row) && row.stick == (card.kind != "sd")) {
        card.writeProtected = row.writeProtected;
        if (card.kind == "sd" && fixedType.isEmpty()) card.type = row.protocol;
        if (!freshIdentity || preserveLinkedKey) card.key = row.key;
    }
    card.name = freeCardName(library, name.isEmpty() ? QFileInfo(dir).fileName() + (n ? " card 2" : " card") : name);
    const auto to = entryDir(library, card.id);
    if (!QDir().mkpath(to) || !writeCard(to, card)) {
        QDir(to).removeRecursively();
        return false;
    }
    slot.card = card.id;
    slot.name = card.name;
    if (!writeSlot(dir, slot, n)) {
        QDir(to).removeRecursively();
        return false;
    }
    if (made) *made = card;
    return true;
}

// The ARM core, which is also the card tool (`frond-core --card ...`); the window sets it.
// FROND_CARD_TOOL replaces it (the tests use it).
inline QString& defaultCore() {
    static QString core;
    return core;
}
inline QString cardTool(const QString& core = {}) {
    const auto env = qEnvironmentVariable("FROND_CARD_TOOL");
    return !env.isEmpty() ? env : !core.isEmpty() ? core : defaultCore();
}
struct ToolResult {
    bool ok{false};
    QString code, message;
};
// Runs one card tool operation, passing its progress on; `progress` returning false cancels it
// (SIGTERM, the tool removes its output). Blocks, so run it off the UI thread.
inline ToolResult runCardTool(const QString& tool, const QStringList& args, const frondSessions::CopyProgress& progress = {}) {
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.start(tool, QStringList{QStringLiteral("--card")} + args);
    if (!p.waitForStarted(10000)) return {false, QStringLiteral("start"), QStringLiteral("Couldn't run the card tool.")};
    QByteArray pending;
    QString last;
    bool cancelled = false;
    qint64 done = 0, total = 0;
    auto take = [&] {
        pending += p.readAllStandardOutput();
        for (int at = pending.indexOf('\n'); at >= 0; at = pending.indexOf('\n')) {
            const auto line = QString::fromUtf8(pending.left(at));
            pending.remove(0, at + 1);
            if (line.startsWith("progress ")) {
                const auto parts = line.mid(9).split('/');
                if (parts.size() == 2) { done = parts[0].toLongLong(); total = parts[1].toLongLong(); }
            } else if (!line.isEmpty()) last = line;
        }
    };
    while (p.state() != QProcess::NotRunning) {
        p.waitForReadyRead(100);
        take();
        if (!cancelled && progress && !progress(done, total)) {
            cancelled = true;
            p.terminate();
        }
    }
    p.waitForFinished(-1);
    take();
    if (last.startsWith("ok ")) return {true, QStringLiteral("ok"), last.mid(3)};
    if (cancelled) return {false, QStringLiteral("cancelled"), QStringLiteral("Cancelled.")};
    if (last.startsWith("error ")) {
        const auto rest = last.mid(6);
        const auto space = rest.indexOf(' ');
        return {false, rest.left(space), space < 0 ? QStringLiteral("The card tool failed.") : rest.mid(space + 1)};
    }
    return {false, QStringLiteral("failed"), QStringLiteral("The card tool failed.")};
}

// Card file from a machine folder into the drawer. The slot gets swap first, so a crash at any
// point loads with --card-swap; a cut-off move is fixed by reconcile rule 4. Library lock and
// machine lock held.
inline QString settleGenerations(const QString& library, const QString& dir, int n);
inline QString toDrawer(const QString& library, const QString& dir, const QString& id, int n = 0, bool finalSave = false) {
    const auto file = cardFileIn(dir, n);
    Card card;
    if (file.isEmpty() || !readCard(entryDir(library, id), &card)) return QStringLiteral("Couldn't move the card.");
    if (const auto why = notReady(dir + '/' + file); !why.isEmpty()) return why;
    if (finalSave) {
        const bool protect = savedSdProtection(descriptorsOf(frondSessions::sessionFrondIn(dir)), file, card);
        if (protect != card.writeProtected) {
            card.writeProtected = protect;
            if (!writeCard(entryDir(library, id), card)) return QStringLiteral("Couldn't save the card's protection.");
        }
    }
    auto slot = readSlot(dir, n);
    slot.present = true; slot.swap = true; slot.card = id;
    if (!writeSlot(dir, slot, n)) return QStringLiteral("Couldn't move the card.");
    // A card frond-68k left saved changes beside goes in with them written into its file.
    if (const auto why = settleGenerations(library, dir, n); !why.isEmpty()) return why;
    if (!moveFile(dir + '/' + file, entryDir(library, id) + '/' + fileOfKind(card.kind)))
        return QStringLiteral("Couldn't move the card into Cards. Cards and sessions have to be on the same disk.");
    slot.card.clear();
    writeSlot(dir, slot, n);
    card.machine.clear();
    writeCard(entryDir(library, id), card);
    return {};
}
// A drawer card into an empty slot. Library lock and machine lock held.
inline QString toMachine(const QString& library, const QString& id, const QString& dir, int n = 0) {
    Card card;
    if (!readCard(entryDir(library, id), &card)) return QStringLiteral("Couldn't find that card.");
    const auto machine = frondSessions::describe(dir);
    const auto& machineProfile = frondFirmware::profile(frondFirmware::deviceFromId(machine.device));
    if (n == 1 && frondFirmware::isMaemoSlider(static_cast<frondFirmware::Device>(machineProfile.deviceType)))
        return QStringLiteral("The N810’s internal storage stays in the machine.");
    const bool pcSlot = fixedCardType(machineProfile, n) == "pc-card";
    if (pcSlot && card.kind == "sd" && card.type == "sd" && machine.saved) {
        const auto descriptors = descriptorsOf(machine.path);
        const auto* previous = describedCard(descriptors, machineFileOf(card.kind, n));
        if (previous && previous->identity == card.identity) card.type = QStringLiteral("pc-card");
    }
    if (pcSlot != (card.type == "pc-card"))
        return pcSlot ? QStringLiteral("This slot takes PC Cards.") : QStringLiteral("This slot doesn't take PC Cards.");
    const auto file = fileOfKind(card.kind);
    if (n && card.kind != "sd") return QStringLiteral("That slot takes SD cards.");
    if (!cardFileIn(dir, n).isEmpty()) return QStringLiteral("Take the machine's card out first.");
    if (!QFileInfo(entryDir(library, id) + '/' + file).isFile()) return QStringLiteral("That card is in another machine.");
    if (const auto why = notReady(entryDir(library, id) + '/' + file); !why.isEmpty()) return why;
    auto slot = readSlot(dir, n);
    slot.present = true; slot.swap = true; slot.card = id; slot.name = card.name;
    if (!writeSlot(dir, slot, n)) return QStringLiteral("Couldn't move the card.");
    if (!moveFile(entryDir(library, id) + '/' + file, dir + '/' + machineFileOf(card.kind, n))) {
        slot.card.clear();
        writeSlot(dir, slot, n);
        return QStringLiteral("Couldn't move the card into the machine. Cards and sessions have to be on the same disk.");
    }
    card.machine = QFileInfo(dir).fileName();
    writeCard(entryDir(library, id), card);
    return {};
}

// Writes the saved changes frond-68k left beside slot n's card file (.gen-<file>-*) into the file,
// with the key from the slot's library card or the save's row, so a copy or a move takes them.
// The slot gets swap first: the next start loads the changed card empty and attaches it again.
// Only frond-68k machines: a frond-68k save, or no save yet and a card with a frond-68k key (the
// ARM core keeps its own generations, which its save settles). Machine lock held. Empty on
// success or when there are none.
inline QString settleGenerations(const QString& library, const QString& dir, int n) {
    const auto file = cardFileIn(dir, n);
    if (file.isEmpty()) return {};
    const bool cutOff = QFileInfo::exists(dir + QStringLiteral("/.settling-") + file);
    if (!cutOff && !hasGenerations(dir, file)) return {};
    const auto frond = frondSessions::sessionFrondIn(dir);
    const bool linked = linkedSession(frond);
    if (!cutOff && !linked && QFileInfo(frond).isFile()) return {};
    auto slot = readSlot(dir, n);
    Card card;
    QString key;
    if (!slot.card.isEmpty() && readCard(entryDir(library, slot.card), &card)) key = card.key;
    LinkedRow row;
    if (!validKey(key) && linked && linkedRowFor(frond, n, &row)) key = row.key;
    const auto unreadable = QStringLiteral("The card's saved changes can't be read.");
    if (!cutOff && !validKey(key)) return linked ? unreadable : QString();
    if (!slot.swap) {
        slot.present = true;
        slot.swap = true;
        if (!writeSlot(dir, slot, n)) return QStringLiteral("Couldn't write the card's saved changes.");
    }
    // After the rename the old generations can be removed without a key.
    if (cutOff) {
        const auto recovered = runCardTool(cardTool(), {QStringLiteral("recover-linked"), dir + '/' + file});
        if (!recovered.ok) return recovered.message;
        if (!hasGenerations(dir, file)) return {};
        if (!validKey(key)) return unreadable;
    }
    const auto r = runCardTool(cardTool(), {QStringLiteral("settle-linked"), dir + '/' + file, key});
    return r.ok ? QString() : r.message;
}

// Hidden copy folders in the library: cards/.new-<id>, locked by cards/.new-<id>.lock while a copy
// fills them.
inline void removeStaleNew(const QString& library) {
    for (const auto& entry : QDir(library).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
        if (!entry.fileName().startsWith(".new-")) continue;
        QLockFile lock(entry.absoluteFilePath() + ".lock");
        lock.setStaleLockTime(0);
        if (!lock.tryLock()) continue;
        QDateTime newest = entry.lastModified();
        for (const auto& child : QDir(entry.absoluteFilePath()).entryInfoList(QDir::Files | QDir::Hidden))
            newest = std::max(newest, child.lastModified());
        if (newest.secsTo(QDateTime::currentDateTime()) > 600) QDir(entry.absoluteFilePath()).removeRecursively();
        lock.unlock();
        if (!QFileInfo::exists(entry.absoluteFilePath())) QFile::remove(entry.absoluteFilePath() + ".lock");
    }
}

// A copy being filled in cards/.new-<id>. Removed with its lock unless taken().
class NewCopy {
 public:
    explicit NewCopy(const QString& library) : id(newId()), dir(library + "/.new-" + id), lock(dir + ".lock") {
        lock.setStaleLockTime(0);
        ok = QDir().mkpath(library) && lock.tryLock() && QDir().mkpath(dir);
    }
    ~NewCopy() {
        if (!kept) QDir(dir).removeRecursively();
        lock.unlock();
        QFile::remove(dir + ".lock");
    }
    void taken() { kept = true; }
    const QString id, dir;
    bool ok{false};
 private:
    QLockFile lock;
    bool kept{false};
};

// A settled copy of the card file `file` in machine folder `dir` (or a drawer folder) at `to`.
// An unfinished save is settled as the copy is made. Checks free space first. Empty on success.
inline QString settledCopy(const QString& dir, const QString& file, const QString& to, const frondSessions::CopyProgress& progress) {
    const QString failed = QStringLiteral("Couldn't copy the card.");
    auto source = dir + '/' + file;
    QString journal;
    // frond-68k's saved changes beside the file: settleGenerations first.
    if (linkedSession(frondSessions::sessionFrondIn(dir)) && hasGenerations(dir, file)) return QStringLiteral("unsettled");
    if (hasJournals(dir, file) || !settled(dir, file, false)) {
        const auto settle = frondSessions::sdSettleOf(dir, frondSessions::sessionFrondIn(dir), false, file == "sd2.frondsd");
        if (settle.sibling == file && !settle.full.isEmpty()) source = settle.full;
        else if (settle.sibling == file && !settle.journal.isEmpty()) journal = settle.journal;
        else if (hasJournals(dir, file)) return QStringLiteral("unsettled");
    }
    const qint64 total = QFileInfo(source).size();
    const auto free = freeSpace()(QFileInfo(to).absolutePath());
    if (free >= 0 && free < total + spareBytes)
        return QStringLiteral("Not enough free space for the card. It needs %1 MB.").arg((total + spareBytes) / 1000000 + 1);
    qint64 done = 0;
    bool cancelled = false;
    const frondSessions::CopyProgress watch = [&](qint64 n, qint64 all) {
        if (progress && !progress(n, all)) cancelled = true;
        return !cancelled;
    };
    if (!frondSessions::copyChunked(source, to, &done, total, watch)) {
        QFile::remove(to);
        return cancelled ? QStringLiteral("cancelled") : failed;
    }
    if (!journal.isEmpty() && !frondSessions::applySdJournalCopy(journal, to)) {
        QFile::remove(to);
        return QStringLiteral("unsettled");
    }
    return {};
}

// Reconcile: makes card.json, the slot files and the machine hints match where the card files are,
// slot by slot. `held` is a machine folder the caller already holds locked. Machines locked
// elsewhere are skipped. Library lock held.
inline void reconcileLocked(const QString& sessions, const QString& held = {}) {
    const auto library = libraryFor(sessions);
    const auto heldCanon = held.isEmpty() ? QString() : QFileInfo(held).canonicalFilePath();
    std::vector<Machine> machines;
    QStringList skippedClaims;  // ids named by machines we can't touch
    for (const auto& info : QDir(sessions).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (frondSessions::ignoredName(info.fileName())) continue;
        Machine m;
        m.dir = info.absoluteFilePath();
        m.name = info.fileName();
        m.frond = frondSessions::sessionFrondIn(m.dir);
        if (!QFileInfo(m.frond).isFile()) continue;  // not saved yet
        const bool isHeld = !heldCanon.isEmpty() && info.canonicalFilePath() == heldCanon;
        if (!isHeld) {
            m.lock = std::make_unique<QLockFile>(m.frond + ".lock");
            m.lock->setStaleLockTime(0);
            if (!frondSessions::tryLockSession(*m.lock, m.frond)) {
                for (int n = 0; n < slotCount; ++n) {
                    const auto slot = readSlot(m.dir, n);
                    skippedClaims << slot.card << slot.link;
                }
                continue;
            }
        }
        m.locked = true;
        machines.push_back(std::move(m));
    }
    // Files… changes a crash cut off, in the machines held and the drawer. Cards open in Files now
    // are left alone.
    for (const auto& m : machines)
        for (int n = 0; n < slotCount; ++n)
            if (const auto file = cardFileIn(m.dir, n); !file.isEmpty()) frondCardFile::settle(m.dir + '/' + file);
    for (const auto& e : entries(library))
        if (e.inDrawer) frondCardFile::settle(e.dir + '/' + fileOfKind(e.card.kind));
    auto known = entries(library);
    auto find = [&](const QString& id) -> Entry* {
        for (auto& e : known)
            if (e.card.id == id) return &e;
        return nullptr;
    };
    // Rules 1 to 4 per slot. Machines the hint names go first, so they keep their card (rule 3).
    std::stable_sort(machines.begin(), machines.end(), [&](const Machine& a, const Machine& b) {
        auto hinted = [&](const Machine& m) {
            for (int n = 0; n < slotCount; ++n) {
                const auto* e = find(readSlot(m.dir, n).card);
                if (e && e->card.machine == m.name) return true;
            }
            return false;
        };
        return hinted(a) && !hinted(b);
    });
    QStringList claimed, knownIn;  // knownIn: slots ("dir#n") naming the library card they hold
    for (auto& m : machines) {
        quint32 version = 0;
        const auto savedCards = descriptorsOf(m.frond, &version);
        const auto device = frondFirmware::deviceFromId(frondSessions::readHeader(m.frond).device);
        const auto& profile = frondFirmware::profile(device);
        // A v6 card is inside the .frond until its first run. frond-68k saves link card files.
        if (version < 7 && !linkedSession(m.frond)) continue;
        for (int n = 0; n < slotCount; ++n) {
            if (n == 1 && frondFirmware::isMaemoSlider(device)) {
                if (QFileInfo(m.dir + "/sd2.frondsd").isFile()) QFile::remove(m.dir + "/slot2.json");
                continue;
            }
            auto slot = readSlot(m.dir, n);
            const auto file = cardFileIn(m.dir, n);
            auto* e = find(slot.card);
            if (!file.isEmpty()) {
                if (e && e->card.kind == kindOfFile(file) && !e->inDrawer && !claimed.contains(e->card.id)) {
                    claimed << e->card.id;  // rule 1
                    if (slot.card == e->card.id) knownIn << m.dir + '#' + QString::number(n);
                    const bool protect = slot.swap ? e->card.writeProtected : savedSdProtection(savedCards, file, e->card);
                    const auto fixedType = e->card.kind == "sd" ? fixedCardType(profile, n) : QString{};
                    const auto type = fixedType.isEmpty() ? e->card.type : fixedType;
                    if (e->card.machine != m.name || e->card.writeProtected != protect || e->card.type != type) {
                        e->card.machine = m.name;
                        e->card.writeProtected = protect;
                        e->card.type = type;
                        writeCard(e->dir, e->card);
                    }
                    continue;
                }
                // Rule 2, or rule 3 for a second holder: a new entry, named after the first one's,
                // with its own serial. The card it holds isn't its link any more.
                Slot fresh = slot;
                fresh.present = true;
                fresh.link.clear();
                Card made;
                if (moveIn(library, m.dir, file, fresh, e ? e->card.name : slot.name, &made, e != nullptr, n)) {
                    claimed << made.id;
                    known = entries(library);
                }
                continue;
            }
            // No card file. Rule 4 (a cut-off move: the drawer wins) or a card that is elsewhere now.
            if (!slot.card.isEmpty()) {
                slot.card.clear();
                slot.swap = true;
                writeSlot(m.dir, slot, n);
            }
        }
    }
    // Rule 5: an entry with no file anywhere goes, with links to it. Not while a machine we
    // skipped may hold it.
    for (const auto& e : known) {
        if (e.inDrawer || claimed.contains(e.card.id) || skippedClaims.contains(e.card.id)) continue;
        // Saved changes of a card whose move in was cut off: the next start-up finishes it.
        if (hasGenerations(e.dir, fileOfKind(e.card.kind))) continue;
        // The hint names a saved machine we couldn't lock: it may hold the card.
        const auto hinted = sessions + '/' + e.card.machine;
        if (!e.card.machine.isEmpty() && QFileInfo(frondSessions::sessionFrondIn(hinted)).isFile() &&
            std::none_of(machines.cbegin(), machines.cend(), [&](const Machine& m) { return m.name == e.card.machine; }))
            continue;
        // A machine that isn't saved yet, holding the card it was given while running.
        bool unsavedHolder = false;
        for (int n = 0; n < slotCount; ++n)
            unsavedHolder |= !e.card.machine.isEmpty() && !QFileInfo(frondSessions::sessionFrondIn(hinted)).isFile() &&
                             QFileInfo(hinted + '/' + machineFileOf(e.card.kind, n)).isFile() && readSlot(hinted, n).card == e.card.id;
        if (unsavedHolder) continue;
        QDir(e.dir).removeRecursively();
        for (auto& m : machines)
            for (int n = 0; n < slotCount; ++n) {
                auto slot = readSlot(m.dir, n);
                if (slot.link == e.card.id) {
                    slot.link.clear();
                    writeSlot(m.dir, slot, n);
                }
            }
    }
    known = entries(library);
    for (auto& m : machines)
        for (int n = 0; n < slotCount; ++n) {
            const auto slot = readSlot(m.dir, n);
            const auto file = cardFileIn(m.dir, n);
            if (file.isEmpty()) continue;
            // Rule 6: a linked card left in a stopped machine by a crash goes back to the drawer once settled.
            if (!slot.link.isEmpty() && slot.card == slot.link) {
                if (settled(m.dir, file, slot.swap)) toDrawer(library, m.dir, slot.card, n, !slot.swap);
                continue;
            }
            // Rule 7: a take-out the launcher didn't finish, as when Frond died and the core saved
            // after it. The slot names the library card, the save has no card there and the slot
            // hasn't changed since, so the card goes to the drawer.
            if (!knownIn.contains(m.dir + '#' + QString::number(n)) || slot.card.isEmpty() || slot.swap) continue;
            quint32 version = 0;
            const auto cards = descriptorsOf(m.frond, &version);
            const bool linked = linkedSession(m.frond);
            if ((version < 7 && !linked) || describedCard(cards, file) || (linked && linkedRowFor(m.frond, n)) ||
                !settled(m.dir, file, false))
                continue;
            toDrawer(library, m.dir, slot.card, n);
        }
    // Hints of drawer cards.
    for (auto& e : entries(library))
        if (e.inDrawer && !e.card.machine.isEmpty()) {
            e.card.machine.clear();
            writeCard(e.dir, e.card);
        }
}
inline QString reconcile(const QString& sessions, const QString& held = {}) {
    LibraryLock lock(libraryFor(sessions));
    if (!lock.ok) return busyMessage();
    reconcileLocked(sessions, held);
    return {};
}
// At start-up: stale copies go, then reconcile.
inline int moveUnlinkedIn(const QString& sessions, const QString& oldRoot, const QString& tool = {});
// At start-up: stale copies go, then reconcile, and the cards in `oldRoot` (dana-cards/) that no
// save links go to the drawer.
inline void startUp(const QString& sessions, const QString& oldRoot = {}) {
    if (!QFileInfo(sessions).isDir()) return;
    const auto library = libraryFor(sessions);
    removeStaleNew(library);
    reconcile(sessions);
    if (!oldRoot.isEmpty()) moveUnlinkedIn(sessions, oldRoot);
}

// A frond-68k save outside the sessions folder: --card-swap when a card it links is gone into
// Cards (it was in `oldRoot`, dana-cards/, or Cards has its key), so it loads with that slot empty
// instead of refusing. A card gone elsewhere keeps the refusal. Under swap its other cards load
// empty too, as they aren't in its folder.
inline QStringList outsideArguments(const QString& frond, const QString& sessions, const QString& oldRoot) {
    const auto root = QDir::cleanPath(QFileInfo(oldRoot).absoluteFilePath());
    const auto known = entries(libraryFor(sessions));
    for (const auto& row : linkedRows(frond)) {
        if (QFileInfo::exists(row.path)) continue;
        if (QDir::cleanPath(QFileInfo(row.path).absolutePath()) == root ||
            std::any_of(known.cbegin(), known.cend(), [&](const Entry& e) { return e.card.key == row.key; }))
            return {QStringLiteral("--card-swap")};
    }
    return {};
}

// Card flags for the core, from the slot files and card.json. A swap in slot 2 needs --card-swap
// only: the core loads that slot empty when its card changed, and secondPutIn() says what goes in
// once it runs. frond-68k (`m68k`) only takes --card-swap: it loads a slot whose saved card isn't
// in the machine folder empty, and attachArgument() says what goes in.
inline QStringList launchArguments(const QString& sessions, const QString& dir, bool m68k = false) {
    const auto slot = readSlot(dir);
    if (!slot.swap && !readSlot(dir, 1).swap) return {};
    QStringList args{QStringLiteral("--card-swap")};
    if (m68k) return args;
    const auto file = cardFileIn(dir);
    Card card;
    if (slot.swap && !file.isEmpty() && !slot.card.isEmpty() && readCard(entryDir(libraryFor(sessions), slot.card), &card)) {
        args << QStringLiteral("--card-identity") << QString::fromLatin1(card.identity.toHex());
        if (card.writeProtected) args << QStringLiteral("--card-protected");
    }
    return args;
}
// The sd2-put-in argument for slot 2's card ("IDENTITY protected|writable"), when the slot holds a
// library card the core may have left out at start; empty when nothing goes in.
inline QString secondPutIn(const QString& sessions, const QString& dir) {
    const auto slot = readSlot(dir, 1);
    Card card;
    if (cardFileIn(dir, 1).isEmpty() || slot.card.isEmpty() || !readCard(entryDir(libraryFor(sessions), slot.card), &card)) return {};
    return QString::fromLatin1(card.identity.leftJustified(32, '\0', true).toHex()) +
           (card.writeProtected ? QStringLiteral(" protected") : QStringLiteral(" writable"));
}

// The sd-attach, sd2-attach or ms-attach argument for slot n's library card in a frond-68k
// machine ("PATH KEY protected|writable [sd|mmc]"), empty when the slot holds none. A card that
// has no key yet gets one, its serial (the first 8 digits) apart from the other slot's card.
inline QString attachArgument(const QString& sessions, const QString& dir, int n) {
    const auto library = libraryFor(sessions);
    const auto slot = readSlot(dir, n);
    const auto file = cardFileIn(dir, n);
    Card card;
    if (file.isEmpty() || slot.card.isEmpty() || !readCard(entryDir(library, slot.card), &card) || card.kind == "ms-pro") return {};
    Card other;
    const auto otherSlot = readSlot(dir, 1 - n);
    const bool hasOther = !otherSlot.card.isEmpty() && readCard(entryDir(library, otherSlot.card), &other) && validKey(other.key);
    if (!validKey(card.key) || (hasOther && other.key.left(8) == card.key.left(8))) {
        // A key in use elsewhere would only clash if both cards were in one machine; this one isn't.
        if (hasGenerations(dir, file)) return {};
        do card.key = QString::fromLatin1(newIdentity());
        while (hasOther && other.key.left(8) == card.key.left(8));
        if (!writeCard(entryDir(library, card.id), card)) return {};
    }
    auto argument = quotePath(QFileInfo(dir + '/' + file).absoluteFilePath()) + ' ' + card.key +
                    (card.writeProtected ? QStringLiteral(" protected") : QStringLiteral(" writable"));
    if (card.kind == "sd") argument += ' ' + card.type;
    return argument;
}

// attachArgument for the card frond-68k left out of slot n at start, with "ejected" when the
// save had that same card ejected, so it comes back as it was saved.
inline QString startAttachArgument(const QString& sessions, const QString& dir, int n) {
    const auto argument = attachArgument(sessions, dir, n);
    if (argument.isEmpty()) return argument;
    Card card;
    LinkedRow row;
    const auto slot = readSlot(dir, n);
    if (readCard(entryDir(libraryFor(sessions), slot.card), &card) && linkedRowFor(frondSessions::sessionFrondIn(dir), n, &row) &&
        !row.inserted && row.key == card.key)
        return argument + QStringLiteral(" ejected");
    return argument;
}

// Machine start, machine lock held: reconcile, then each linked slot that is empty takes its card
// if it is in the drawer. Returns the flags for the core; `heldBy` gets, per slot, the holder's
// name when another machine has the linked card.
inline QStringList takeAtStart(const QString& sessions, const QString& dir, QString* heldBy = nullptr, QString* heldBy2 = nullptr,
                               bool m68k = false, QString* error = nullptr) {
    const auto library = libraryFor(sessions);
    if (error) error->clear();
    if (m68k) {
        for (int n = 0; n < slotCount; ++n) {
            const auto file = cardFileIn(dir, n);
            if (file.isEmpty() || !QFileInfo::exists(dir + QStringLiteral("/.settling-") + file)) continue;
            const auto recovery = settleGenerations(library, dir, n);
            if (!recovery.isEmpty()) {
                if (error) *error = recovery;
                return {};
            }
        }
    }
    // The machine lock is held, so its cards can be settled even if the library is busy.
    for (int n = 0; n < slotCount; ++n)
        if (const auto file = cardFileIn(dir, n); !file.isEmpty()) frondCardFile::settle(dir + '/' + file);
    LibraryLock lock(library);
    if (lock.ok) {
        reconcileLocked(sessions, dir);
        for (int n = 0; n < slotCount; ++n) {
            const auto slot = readSlot(dir, n);
            if (slot.link.isEmpty() || !cardFileIn(dir, n).isEmpty()) continue;
            Card card;
            const bool known = readCard(entryDir(library, slot.link), &card);
            auto* holder = n ? heldBy2 : heldBy;
            if (known && QFileInfo(entryDir(library, slot.link) + '/' + fileOfKind(card.kind)).isFile())
                toMachine(library, slot.link, dir, n);
            else if (known && holder)
                *holder = card.machine;
        }
    }
    return launchArguments(sessions, dir, m68k);
}

// After the final save of a linked holder, machine lock held: each linked card goes to the drawer.
inline QString releaseAtClose(const QString& sessions, const QString& dir) {
    const auto library = libraryFor(sessions);
    QString error;
    for (int n = 0; n < slotCount; ++n) {
        const auto slot = readSlot(dir, n);
        const auto file = cardFileIn(dir, n);
        if (slot.link.isEmpty() || slot.card != slot.link || file.isEmpty()) continue;
        if (!settled(dir, file, false)) {
            error = QStringLiteral("The card stays in the machine: its last save isn't finished.");
            continue;
        }
        LibraryLock lock(library);
        if (!lock.ok) return busyMessage();
        if (const auto e = toDrawer(library, dir, slot.card, n, true); !e.isEmpty()) error = e;
    }
    return error;
}

// After a save that succeeded, machine lock held. Slot 2 keeps its swap while its card file is one
// the save doesn't list (left out at start and not put in yet), so the next start still loads.
inline void clearSwap(const QString& dir) {
    const auto frond = frondSessions::sessionFrondIn(dir);
    const bool linked = linkedSession(frond);
    for (int n = 0; n < slotCount; ++n) {
        auto slot = readSlot(dir, n);
        if (!slot.present || !slot.swap) continue;
        // frond-68k leaves out any slot whose card didn't go in, either slot.
        if (linked && !cardFileIn(dir, n).isEmpty() && !linkedRowFor(frond, n)) continue;
        if (!linked && n && !cardFileIn(dir, n).isEmpty() &&
            !describedCard(descriptorsOf(frond), QStringLiteral("sd2.frondsd")))
            continue;
        slot.swap = false;
        writeSlot(dir, slot, n);
    }
}

// The SD card inside a v6 .frond (the stream after the header and its 32-byte table), written raw
// to `to`, and its serial as the core gives it at extraction (MD5 of the payload, hex). `none` is
// set for a file with no card or no readable table, which has nothing to keep.
inline QString extractV6Card(const QString& frond, const QString& to, bool* none, QByteArray* identity,
                             const frondSessions::CopyProgress& progress = {}) {
    using frondSessions::le32;
    *none = false;
    QFile in(frond);
    if (!in.open(QIODevice::ReadOnly)) return QStringLiteral("Couldn't read the session.");
    const auto head = in.read(40 + 32);
    if (head.size() != 72 || le32(head, 0) != frondSessions::magic || le32(head, 4) != 6) { *none = true; return {}; }
    quint64 skip = 0;
    for (int i = 2; i < 7; ++i) skip += le32(head, 40 + 4 * i);
    const quint64 sd = le32(head, 40 + 28);
    if (!sd) { *none = true; return {}; }
    const QString unreadable = QStringLiteral("Couldn't read the card inside this session.");
    if (sd % 512 || sd > (128u << 20)) return unreadable;
    QFile out(to);
    if (!out.open(QIODevice::WriteOnly)) return QStringLiteral("Couldn't copy the card.");
    z_stream z{};
    if (inflateInit(&z) != Z_OK) return unreadable;
    QCryptographicHash md5(QCryptographicHash::Md5);
    QByteArray input, output(1 << 20, Qt::Uninitialized);
    quint64 skipped = 0, written = 0;
    bool ended = false;
    QString error;
    while (written < sd && error.isEmpty()) {
        if (z.avail_in == 0) {
            input = in.read(1 << 20);
            if (input.isEmpty()) { error = unreadable; break; }
            z.next_in = reinterpret_cast<Bytef*>(input.data());
            z.avail_in = uInt(input.size());
        }
        // Only as much as is left of the sections to skip, then of the card.
        const quint64 want = skipped < skip ? std::min<quint64>(skip - skipped, output.size()) : std::min<quint64>(sd - written, output.size());
        z.next_out = reinterpret_cast<Bytef*>(output.data());
        z.avail_out = uInt(want);
        const int r = inflate(&z, Z_NO_FLUSH);
        const quint64 got = want - z.avail_out;
        if (r == Z_STREAM_END) ended = true;
        else if (r != Z_OK && r != Z_BUF_ERROR) { error = unreadable; break; }
        if (skipped < skip) skipped += got;
        else if (got) {
            md5.addData(QByteArrayView(output.constData(), qsizetype(got)));
            if (out.write(output.constData(), qint64(got)) != qint64(got)) { error = QStringLiteral("Couldn't copy the card."); break; }
            written += got;
            if (progress && !progress(qint64(written), qint64(sd))) error = QStringLiteral("cancelled");
        }
        if (ended && written < sd) error = unreadable;
        if (!got && r == Z_BUF_ERROR && z.avail_in) error = unreadable;
    }
    inflateEnd(&z);
    if (error.isEmpty() && !out.flush()) error = QStringLiteral("Couldn't copy the card.");
    out.close();
    if (!error.isEmpty()) { QFile::remove(to); return error; }
    *identity = md5.result().toHex();
    return {};
}

inline QString keepV6CardOf(const QString& sessions, const QString& dir, const QString& tool, const frondSessions::CopyProgress& progress);
// One slot's card for keepCardOf.
inline QString keepSlotCardOf(const QString& sessions, const QString& dir, int n, const frondSessions::CopyProgress& progress,
                              const QString& cancelled) {
    const auto library = libraryFor(sessions);
    {
        LibraryLock lock(library);
        if (!lock.ok) return busyMessage();
        // A save that got as far as its full card copy: settle it the way a load does, so the card
        // is moved in rather than lost.
        if (cardFileIn(dir, n).isEmpty()) {
            const auto settle = frondSessions::sdSettleOf(dir, frondSessions::sessionFrondIn(dir), false, n == 1);
            if (!settle.full.isEmpty() && !moveFile(settle.full, dir + '/' + settle.sibling))
                return QStringLiteral("Couldn't move the card into Cards.");
        }
        reconcileLocked(sessions, dir);
        const auto slot = readSlot(dir, n);
        const auto file = cardFileIn(dir, n);
        if (file.isEmpty()) return {};
        if (slot.card.isEmpty()) return QStringLiteral("Couldn't move the card into Cards.");
        if (const auto why = notReady(dir + '/' + file); !why.isEmpty()) return why;
        if (const auto why = settleGenerations(library, dir, n); !why.isEmpty()) return why;
        if (settled(dir, file, slot.swap)) return toDrawer(library, dir, slot.card, n);
    }
    // Copied outside the lock, then renamed in under it.
    const auto slot = readSlot(dir, n);
    const auto file = cardFileIn(dir, n);
    NewCopy copy(library);
    if (!copy.ok) return QStringLiteral("Couldn't move the card into Cards.");
    const auto error = settledCopy(dir, file, copy.dir + '/' + file, progress);
    if (error == "unsettled") return QStringLiteral("Open %1 once to finish its last save.").arg(QFileInfo(dir).fileName());
    if (error == "cancelled") return cancelled;
    if (!error.isEmpty()) return error;
    LibraryLock lock(library);
    if (!lock.ok) return busyMessage();
    Card card;
    if (!readCard(entryDir(library, slot.card), &card)) return QStringLiteral("Couldn't move the card into Cards.");
    if (!moveFile(copy.dir + '/' + file, entryDir(library, slot.card) + '/' + fileOfKind(card.kind)))
        return QStringLiteral("Couldn't move the card into Cards.");
    QFile::remove(dir + '/' + file);
    for (const auto& name : QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::System))
        if (name.startsWith(file + ".journal-")) QFile::remove(dir + '/' + name);
    card.machine.clear();
    writeCard(entryDir(library, slot.card), card);
    return {};
}
// Delete: each card the machine holds goes back to the drawer. Settled, a rename; unsettled, a
// settled copy into the drawer; a v6 machine's card is taken out of its .frond with the card tool.
// Machine lock held. Empty on success, then the folder can go.
inline QString keepCardOf(const QString& sessions, const QString& dir, const frondSessions::CopyProgress& progress = {},
                          const QString& cancelled = QStringLiteral("Delete cancelled."), const QString& tool = {}) {
    quint32 version = 0;
    descriptorsOf(frondSessions::sessionFrondIn(dir), &version);
    if (version == 6) return keepV6CardOf(sessions, dir, tool, progress);
    for (int n = 0; n < slotCount; ++n)
        if (const auto error = keepSlotCardOf(sessions, dir, n, progress, cancelled); !error.isEmpty()) return error;
    return {};
}

// A v6 machine's card is inside its .frond: it goes into the drawer as a new card, extracted raw
// and made into a settled card file by the card tool, before the machine can be deleted.
inline QString keepV6CardOf(const QString& sessions, const QString& dir, const QString& tool, const frondSessions::CopyProgress& progress) {
    const auto library = libraryFor(sessions);
    NewCopy copy(library);
    if (!copy.ok) return QStringLiteral("Couldn't move the card into Cards.");
    const auto raw = copy.dir + "/card.img";
    bool none = false;
    QByteArray identity;
    // Raw copy first, then the card file: twice the card's size at most, 128 MB each.
    const auto free = freeSpace()(library);
    if (free >= 0 && free < 2 * (qint64(128) << 20) + spareBytes) {
        QFile frond(frondSessions::sessionFrondIn(dir));
        if (frond.open(QIODevice::ReadOnly)) {
            const auto head = frond.read(72);
            if (head.size() == 72 && frondSessions::le32(head, 68) &&
                free < 2 * qint64(frondSessions::le32(head, 68)) + spareBytes)
                return QStringLiteral("Not enough free space for the card. It needs %1 MB.")
                    .arg((2 * qint64(frondSessions::le32(head, 68)) + spareBytes) / 1000000 + 1);
        }
    }
    auto half = [&](qint64 base) {
        return frondSessions::CopyProgress([&, base](qint64 done, qint64 total) {
            return !progress || progress(base + done / 2, total);
        });
    };
    auto error = extractV6Card(frondSessions::sessionFrondIn(dir), raw, &none, &identity, half(0));
    if (error == "cancelled") return QStringLiteral("Delete cancelled.");
    if (!error.isEmpty()) return error + QStringLiteral(" It wasn't deleted.");
    if (none) return {};
    const qint64 rawBytes = QFileInfo(raw).size();
    const auto result = runCardTool(cardTool(tool), {QStringLiteral("import"), raw, QStringLiteral("sd"), copy.dir + "/sd.frondsd"},
                                    half(rawBytes / 2));
    QFile::remove(raw);
    if (!result.ok && result.code == "cancelled") return QStringLiteral("Delete cancelled.");
    qint64 logical = 0;
    if (!result.ok || !cardHeader(copy.dir + "/sd.frondsd", nullptr, &logical) || logical != rawBytes)
        return QStringLiteral("Couldn't move the card into Cards: %1 It wasn't deleted.").arg(result.ok ? QStringLiteral("the copy didn't check out.") : result.message);
    LibraryLock lock(library);
    if (!lock.ok) return busyMessage();
    // Two v6 machines duplicated from each other hold the same card bytes, so the same serial.
    if (identityUsed(library, identity)) identity = newIdentity();
    Card card{copy.id, freeCardName(library, QFileInfo(dir).fileName() + " card"), QStringLiteral("sd"), now(), {}, logical, identity, false};
    if (!writeCard(copy.dir, card) || !QDir().rename(copy.dir, entryDir(library, copy.id)))
        return QStringLiteral("Couldn't move the card into Cards.");
    copy.taken();
    return {};
}

// Whether a v6 .frond has a card inside.
inline bool v6HasCard(const QString& frond) {
    QFile f(frond);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const auto head = f.read(72);
    return head.size() == 72 && frondSessions::le32(head, 4) == 6 && frondSessions::le32(head, 68) != 0;
}

// ---- Card types and sizes, from the device profiles ----

// MMC and ATA PC Card share the SD-format store. Only the medium advertised to a machine differs.
inline QString kindName(const QString& kind) {
    if (kind == "sd") return QStringLiteral("SD card");
    if (kind == "mmc") return QStringLiteral("MMC card");
    if (kind == "pc-card") return QStringLiteral("PC Card");
    if (kind == "ms") return QStringLiteral("Memory Stick");
    return QStringLiteral("Memory Stick Pro");
}
inline QString takeKind(const Card& card) { return card.kind == "sd" ? card.type : card.kind; }
inline QString toolKind(const QString& kind) { return kind == "ms-pro" ? QStringLiteral("mspro") : kind; }
inline QString sizeLabel(int size) {
    if (size == 30436) return QStringLiteral("32 GB");
    return size >= 1024 ? QStringLiteral("%1 GB").arg((size + 512) / 1024) : QStringLiteral("%1 MB").arg(size);
}
// A card's size in the units above, from its logical bytes. A classic stick's bytes are a little
// off its nominal MB, so it snaps to the nearest size there is.
inline int sizeOf(const QString& kind, qint64 bytes) {
    const int mib = int((bytes + (1 << 19)) >> 20);
    if (kind != "ms") return mib;
    int best = 4;
    for (int mb : {4, 8, 16, 32, 64, 128})
        if (std::abs(mb - mib) < std::abs(best - mib)) best = mb;
    return best;
}
// "32 MB", or "Pro · 1 GB" for a Memory Stick Pro.
inline QString cardSizeText(const Card& card) {
    const auto size = sizeLabel(sizeOf(card.kind, card.bytes));
    if (card.kind == "ms-pro") return QStringLiteral("Pro · ") + size;
    if (takeKind(card) == "mmc") return QStringLiteral("MMC · ") + size;
    if (takeKind(card) == "pc-card") return QStringLiteral("PC Card · ") + size;
    return size;
}
// Whether a machine has a second SD slot (the Zodiac and the Dana).
inline bool secondSlot(frondFirmware::Device device) {
    return device != frondFirmware::Device::automatic && deviceProfileCardSlotCount5(frondFirmware::profile(device)) > 1;
}
inline int slotsOf(frondFirmware::Device device) {
    return !frondFirmware::isMaemoSlider(device) && secondSlot(device) ? 2 : 1;
}
inline bool deviceTakesKind(frondFirmware::Device device, const QString& kind, int n = 0) {
    if (device == frondFirmware::Device::automatic || n >= slotsOf(device)) return false;
    if (frondFirmware::runs68k(device)) {
        const auto& p = frondFirmware::profile(device);
        if (deviceProfileLinkedStick5(p)) return kind == "ms" && !n;
        DeviceCardSlotInfo5 slot{};
        if (!deviceProfileLinkedCards5(p) || !deviceProfileCardSlot5(p, unsigned(n), slot)) return false;
        if (slot.kind == DeviceStorageSlot5::pcCard) return kind == "pc-card";
        return slot.kind == DeviceStorageSlot5::sd && (kind == "sd" || kind == "mmc");
    }
    const auto& p = frondFirmware::profile(device);
    const auto slot = deviceProfileStorageSlot5(p);
    if (slot == DeviceStorageSlot5::mmc) return kind == "mmc" && n == 0;
    if (deviceTypeIsPsionThera5(int(device))) return kind == "pc-card" && n == 0;
    if (kind == "mmc" || kind == "pc-card") return false;
    if (n && (!secondSlot(device) || kind != "sd")) return false;
    if (kind == "sd") return slot == DeviceStorageSlot5::sd && p.frontend.sdSlot;
    if (slot != DeviceStorageSlot5::memoryStick || !p.frontend.memoryStick) return false;
    return kind == "ms" ? p.msSizes != 0 : p.msProMaxMib >= 256;
}
// Whether the device takes a card of this kind and size; `tooBig` when only the size is wrong.
inline bool deviceTakes(frondFirmware::Device device, const QString& kind, int size, bool* tooBig = nullptr, int n = 0) {
    if (tooBig) *tooBig = false;
    if (!deviceTakesKind(device, kind, n)) return false;
    const auto& p = frondFirmware::profile(device);
    bool fits, big;
    if (deviceProfileStorageSlot5(p) == DeviceStorageSlot5::mmc) {
        const auto bytes = quint64(size) << 20;
        fits = deviceProfileCardSizeValid5(p.deviceType, DeviceCardSlot5::sd0, DeviceCardFamily5::legacyMmc, bytes);
        big = bytes > p.sdMax;
    } else if (frondFirmware::runs68k(device) && kind != "ms") {
        const auto bytes = quint64(size) << 20;
        const auto slot = n ? DeviceCardSlot5::sd2 : DeviceCardSlot5::sd0;
        const auto family = kind == "pc-card" ? DeviceCardFamily5::ata :
                            kind == "mmc" ? DeviceCardFamily5::legacyMmc : DeviceCardFamily5::sdsc;
        DeviceCardRule5 rule{};
        fits = deviceProfileCardSizeValid5(p.deviceType, slot, family, bytes);
        big = deviceProfileCardRule5(p, slot, family, rule) && bytes > rule.maxBytes;
    } else if (kind == "sd" || kind == "pc-card") {
        const auto bytes = quint64(size) << 20;
        fits = kind == "pc-card" ? !size || (bytes >= p.sdMin && bytes <= p.sdMax) : deviceProfileSdSizeValid5(p.deviceType, bytes);
        big = bytes > p.sdMax;
    } else if (kind == "ms") {
        fits = p.msSizes & uint32_t(size);
        big = !fits && uint32_t(size) > p.msSizes;
    } else {
        fits = size >= 256 && uint32_t(size) <= p.msProMaxMib;
        big = uint32_t(size) > p.msProMaxMib;
    }
    if (tooBig) *tooBig = !fits && big;
    return fits;
}
// Sizes some device takes, smallest first.
inline QList<int> sizesFor(const QString& kind, bool includeSdhc = true) {
    QList<int> all = kind == "sd" || kind == "mmc" || kind == "pc-card" ? QList<int>{32, 64, 128, 256, 512, 1024, 1886}
                     : kind == "ms"                ? QList<int>{4, 8, 16, 32, 64, 128}
                                                   : QList<int>{256, 512, 1024, 1886};
    if (kind == "sd" && includeSdhc)
        for (unsigned size : frondSd::sdhcCardMibs) all << int(size);
    QList<int> result;
    for (int size : all)
        if (std::any_of(frondFirmware::devices.cbegin(), frondFirmware::devices.cend(),
                        [&](frondFirmware::Device d) {
                            for (int n = 0; n < slotsOf(d); ++n)
                                if (deviceTakes(d, kind, size, nullptr, n)) return true;
                            return false;
                        }))
            result << size;
    return result;
}
// The kinds some device takes: SD, then classic sticks, then Pro.
inline QStringList kindsTaken() {
    QStringList result;
    for (const auto* kind : {"sd", "pc-card", "ms", "ms-pro"})
        if (!sizesFor(QLatin1String(kind)).isEmpty()) result << QLatin1String(kind);
    return result;
}
// What New card offers: the kinds, with MMC after SD when some device takes it.
inline QStringList typesTaken() {
    auto result = kindsTaken();
    if (!sizesFor(QStringLiteral("mmc")).isEmpty()) result.insert(result.indexOf(QStringLiteral("sd")) + 1, QStringLiteral("mmc"));
    return result;
}

// ---- What the Cards window shows ----

struct MachineSlot {
    QString dir, name;
    frondFirmware::Device device{frondFirmware::Device::automatic};
    Slot slot;
    QString cardFile;
    bool busy{false};  // open in another Frond (or another window)
    int n{0}, slotTotal{1};  // which slot, of how many the machine has
    // "Zodiac · Card 2" for a two-slot machine, else the machine's name.
    QString label() const { return slotTotal > 1 ? QStringLiteral("%1 · Card %2").arg(name).arg(n + 1) : name; }
};
// "dir" for slot 0, "dir#2" for slot 1, with the folder's canonical path: what setLinks takes.
inline QString slotKey(const QString& dir, int n) {
    const auto canon = QFileInfo(dir).canonicalFilePath();
    return n ? canon + QStringLiteral("#2") : canon;
}
// Each card slot of the saved ARM machines, slot 0 then slot 1. `held` is the caller's own
// machine, which isn't busy.
inline QList<MachineSlot> machineSlots(const QString& sessions, const QString& held = {}) {
    QList<MachineSlot> result;
    const auto heldCanon = held.isEmpty() ? QString() : QFileInfo(held).canonicalFilePath();
    for (const auto& info : QDir(sessions).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
        if (frondSessions::ignoredName(info.fileName())) continue;
        MachineSlot m;
        m.dir = info.absoluteFilePath();
        m.name = info.fileName();
        const auto frond = frondSessions::sessionFrondIn(m.dir);
        if (!QFileInfo(frond).isFile()) continue;
        const auto header = frondSessions::readHeader(frond);
        if (!frondSessions::openable(header)) continue;
        m.device = frondFirmware::deviceFromId(header.device);
        if (!deviceTakesKind(m.device, "sd") && !deviceTakesKind(m.device, "mmc") && !deviceTakesKind(m.device, "pc-card") &&
            !deviceTakesKind(m.device, "ms") && !deviceTakesKind(m.device, "ms-pro")) continue;
        m.slotTotal = slotsOf(m.device);
        if (heldCanon.isEmpty() || info.canonicalFilePath() != heldCanon) {
            QLockFile lock(frond + ".lock");
            lock.setStaleLockTime(0);
            m.busy = !frondSessions::tryLockSession(lock, frond);
        }
        for (int n = 0; n < m.slotTotal; ++n) {
            m.n = n;
            m.slot = readSlot(m.dir, n);
            m.cardFile = cardFileIn(m.dir, n);
            result.append(m);
        }
    }
    return result;
}

struct Row {
    Card card;
    bool inDrawer{false};
    QString holder, holderDir;  // the machine the card is in
    bool holderBusy{false};
    QStringList links;          // machines linked to it, "Zodiac · Card 2" for a second slot
    int holderSlot{0}, holderSlots{1};
    // "Zodiac · Card 2" when the holder has two slots.
    QString holderLabel() const { return holderSlots > 1 ? QStringLiteral("%1 · Card %2").arg(holder).arg(holderSlot + 1) : holder; }
};
inline QList<Row> rows(const QString& sessions, const QString& held = {}) {
    const auto library = libraryFor(sessions);
    const auto machines = machineSlots(sessions, held);
    QList<Row> result;
    for (const auto& e : entries(library)) {
        Row row{e.card, e.inDrawer, {}, {}, false, {}};
        for (const auto& m : machines) {
            if (m.slot.link == e.card.id) row.links << m.label();
            if (!e.inDrawer && m.slot.card == e.card.id && m.cardFile == machineFileOf(e.card.kind, m.n)) {
                row.holder = m.name; row.holderDir = m.dir; row.holderBusy = m.busy;
                row.holderSlot = m.n; row.holderSlots = m.slotTotal;
            }
        }
        // A machine that isn't saved yet (and so isn't listed) still holds it.
        if (!e.inDrawer && row.holder.isEmpty() && !e.card.machine.isEmpty()) {
            row.holder = e.card.machine;
            row.holderDir = sessions + '/' + e.card.machine;
            if (e.card.kind == "sd" && readSlot(row.holderDir, 1).card == e.card.id && !cardFileIn(row.holderDir, 1).isEmpty()) {
                row.holderSlot = 1;
                row.holderSlots = 2;
            }
            QLockFile lock(frondSessions::sessionFrondIn(row.holderDir) + ".lock");
            lock.setStaleLockTime(0);
            const bool heldHere = !held.isEmpty() && QFileInfo(held).canonicalFilePath() == QFileInfo(row.holderDir).canonicalFilePath();
            row.holderBusy = !heldHere && QFileInfo(frondSessions::sessionFrondIn(row.holderDir)).isFile() &&
                             !frondSessions::tryLockSession(lock, frondSessions::sessionFrondIn(row.holderDir));
        }
        result.append(row);
    }
    std::sort(result.begin(), result.end(), [](const Row& a, const Row& b) {
        return QString::localeAwareCompare(a.card.name, b.card.name) < 0;
    });
    return result;
}
// "In Palm TX", "Free" or "Not in a machine", then the machines a linked card goes with.
inline QString statusText(const Row& row) {
    QString text = !row.holder.isEmpty() ? QStringLiteral("In %1").arg(row.holderLabel())
                   : !row.links.isEmpty() ? QStringLiteral("Free") : QStringLiteral("Not in a machine");
    if (!row.links.isEmpty()) text += QStringLiteral(" · Linked to ") + row.links.join(QStringLiteral(", "));
    return text;
}

// ---- Card operations. Each takes the library lock for its changes; copies run outside it. ----

// A copy filled in `copy` becomes the card `card` (its id is the copy's).
inline QString adoptNew(const QString& library, NewCopy& copy, Card card) {
    LibraryLock lock(library);
    if (!lock.ok) return busyMessage();
    card.id = copy.id;
    if (!writeCard(copy.dir, card) || !QDir().rename(copy.dir, entryDir(library, copy.id)))
        return QStringLiteral("Couldn't add the card.");
    copy.taken();
    return {};
}
inline QString toolError(const ToolResult& r) { return r.code == "cancelled" ? QStringLiteral("Cancelled.") : r.message; }

// A new formatted card in the drawer. `size` as in sizesFor().
inline QString makeCard(const QString& sessions, const QString& name, const QString& kind, int size,
                        const frondSessions::CopyProgress& progress = {}, QString* id = nullptr, bool formatUiqStick = false) {
    const auto library = libraryFor(sessions);
    if (name.trimmed().isEmpty()) return QStringLiteral("Give the card a name.");
    if (freeCardName(library, name.trimmed()) != name.trimmed()) return QStringLiteral("There's already a card called %1.").arg(name.trimmed());
    NewCopy copy(library);
    if (!copy.ok) return QStringLiteral("Couldn't add the card.");
    const bool sdContainer = kind == "mmc" || kind == "pc-card";
    const auto fileKind = sdContainer ? QStringLiteral("sd") : kind;
    const auto file = copy.dir + '/' + fileOfKind(fileKind);
    const auto toolType = formatUiqStick && fileKind == "ms" ? QStringLiteral("ms-uiq") : toolKind(fileKind);
    const auto r = runCardTool(cardTool(), {QStringLiteral("make"), toolType, QString::number(size), file}, progress);
    if (!r.ok) return toolError(r);
    qint64 logical = 0;
    if (!cardHeader(file, nullptr, &logical)) return QStringLiteral("Couldn't add the card.");
    Card card{{}, name.trimmed(), fileKind, now(), {}, logical, newIdentity(), false};
    if (sdContainer) card.type = kind;
    if (const auto error = adoptNew(library, copy, card); !error.isEmpty()) return error;
    if (id) *id = copy.id;
    return {};
}
inline bool mmcImageFits(uint64_t bytes) {
    const auto fits = [&](DeviceType5 type) {
        return deviceProfileCardSizeValid5(type, DeviceCardSlot5::sd0, DeviceCardFamily5::legacyMmc, bytes);
    };
    return fits(deviceTypePsionNetPad) ||
           std::any_of(frondFirmware::devices.cbegin(), frondFirmware::devices.cend(),
                       [&](frondFirmware::Device device) { return fits(DeviceType5(device)); });
}

// A .frondms header is a classic stick. Raw card images are offered by size.
inline QStringList imageKinds(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const auto head = f.read(8);
    if (head == QByteArray("FRONDMS\0", 8)) return {QStringLiteral("ms")};
    if (head == QByteArray("FRONDSD\0", 8)) return {};
    const qint64 bytes = f.size();
    if (!bytes || bytes % 512) return {};
    QStringList kinds;
    for (const auto* kind : {"sd", "mmc", "pc-card", "ms-pro"}) {
        const QString k = QLatin1String(kind);
        if (k == "ms-pro" && (bytes % (1 << 20) || !QList<int>{256, 512, 1024, 1886}.contains(int(bytes >> 20)))) continue;
        if (k == "sd" && bytes < (qint64(32) << 20)) continue;
        if (k == "mmc") {
            if (mmcImageFits(quint64(bytes))) kinds << k;
            continue;
        }
        if (std::any_of(frondFirmware::devices.cbegin(), frondFirmware::devices.cend(), [&](frondFirmware::Device d) {
                if (k == "pc-card" && frondFirmware::runs68k(d)) {
                    const auto& profile = frondFirmware::profile(d);
                    for (int n = 0; n < slotsOf(d); ++n) {
                        DeviceCardSlotInfo5 slot{};
                        if (deviceProfileCardSlot5(profile, unsigned(n), slot) &&
                            deviceProfileCardSizeValid5(profile.deviceType, slot.id, DeviceCardFamily5::ata, quint64(bytes))) return true;
                    }
                    return false;
                }
                if (!deviceTakesKind(d, k)) return false;
                if (k == "pc-card" && (bytes < (qint64(32) << 20) || bytes > (qint64(1886) << 20))) return false;
                if (k == "sd" || k == "pc-card") {
                    const auto& p = frondFirmware::profile(d);
                    return (bytes <= (qint64(1886) << 20) || deviceProfileTakesSdhc5(p)) &&
                           deviceProfileSdSizeValid5(p.deviceType, quint64(bytes));
                }
                return deviceTakes(d, k, int(bytes >> 20));
            }))
            kinds << k;
    }
    return kinds;
}
// An image into the drawer as a new card named after the file.
inline QString importCard(const QString& sessions, const QString& image, const QString& kind,
                          const frondSessions::CopyProgress& progress = {}, QString* id = nullptr) {
    const auto library = libraryFor(sessions);
    NewCopy copy(library);
    if (!copy.ok) return QStringLiteral("Couldn't add the card.");
    const bool mmc = kind == "mmc";
    const auto fileKind = mmc || kind == "pc-card" ? QStringLiteral("sd") : kind;
    const auto file = copy.dir + '/' + fileOfKind(fileKind);
    if (mmc && !mmcImageFits(QFileInfo(image).size())) return QStringLiteral("Use a raw image with a supported MMC capacity.");
    if (kind == "pc-card" && !imageKinds(image).contains(kind)) return QStringLiteral("Choose a raw PC Card image.");
    const auto r = runCardTool(cardTool(), {QStringLiteral("import"), image, toolKind(fileKind), file}, progress);
    if (!r.ok) return toolError(r);
    qint64 logical = 0;
    if (!cardHeader(file, nullptr, &logical)) return QStringLiteral("Couldn't add the card.");
    auto base = QFileInfo(image).completeBaseName().trimmed();
    if (base.isEmpty()) base = kindName(kind);
    Card card{{}, {}, fileKind, now(), {}, logical, newIdentity(), false};
    if (kind == "pc-card") card.type = kind;
    if (mmc) {
        if (!mmcImageFits(logical)) return QStringLiteral("Use a raw image with a supported MMC capacity.");
        card.type = QStringLiteral("mmc");
    }
    {
        LibraryLock lock(library);
        if (!lock.ok) return busyMessage();
        card.name = freeCardName(library, base);
    }
    if (const auto error = adoptNew(library, copy, card); !error.isEmpty()) return error;
    if (id) *id = copy.id;
    return {};
}

// The types and sizes a folder can become: SD and Memory Stick Pro (a classic stick has its own
// file system, which only the Palm writes). Sizes as in sizesFor().
inline QStringList folderKinds() {
    QStringList result;
    for (const auto& kind : kindsTaken())
        if (kind != "ms" && kind != "pc-card") result << kind;
    return result;
}

// A host folder copied once onto a new card: the card tool makes a new card file, then the folder
// goes onto it through the storage library in one commit, all inside cards/.new-<id> so a refusal,
// an error or Cancel leaves nothing. Named `name`. Refused when the folder doesn't fit a card of `size`.
inline QString importFolderCard(const QString& sessions, const QString& folder, const QString& name, const QString& kind, int size,
                                const frondSessions::CopyProgress& progress = {}, QString* id = nullptr) {
    const auto library = libraryFor(sessions);
    const auto wanted = name.trimmed();
    if (wanted.isEmpty()) return QStringLiteral("Give the card a name.");
    if (freeCardName(library, wanted) != wanted) return QStringLiteral("There's already a card called %1.").arg(wanted);
    if (!folderKinds().contains(kind) || !sizesFor(kind, false).contains(size)) return QStringLiteral("Choose an SD card or Memory Stick Pro size.");
    if (!QFileInfo(folder).isDir()) return QStringLiteral("Couldn't read the folder.");
    // Phases of the progress bar: the new card file 0 to 20%, the files 20 to 100%.
    constexpr qint64 whole = 1000;
    auto report = [&](qint64 done) { return !progress || progress(done, whole); };
    const auto plan = frondFolderCard::measure(folder, [&] { return !report(0); });
    if (plan.cancelled) return QStringLiteral("Cancelled.");
    if (!plan.problem.isEmpty()) return plan.problem;
    if (!frondFolderCard::fits(plan, unsigned(size)))
        return QStringLiteral("The folder doesn't fit on a %1 card.").arg(sizeLabel(size));
    const qint64 cardBytes = qint64(size) << 20;
    const auto free = freeSpace()(library);
    if (free >= 0 && free < cardBytes + spareBytes)
        return QStringLiteral("Not enough free space for the card. It needs %1 MB.").arg((cardBytes + spareBytes) / 1000000 + 1);
    NewCopy copy(library);
    if (!copy.ok) return QStringLiteral("Couldn't add the card.");
    const auto file = copy.dir + '/' + fileOfKind(kind);
    const auto r = runCardTool(cardTool(), {QStringLiteral("make"), toolKind(kind), QString::number(size), file},
                               [&](qint64 d, qint64 t) { return report(t ? d * 200 / t : 0); });
    if (!r.ok) return toolError(r);
    if (!report(200)) return QStringLiteral("Cancelled.");
    try {
        frondCardFile::CardFile card(file, true);
        frondCardFile::FatImage fat(card);
        if (const auto error = frondFolderCard::fill(fat, folder, plan, [&](qint64 d, qint64 t) { return report(200 + d * 800 / t); });
            !error.isEmpty())
            return error;
    } catch (const frondCardFile::Error& e) {
        return QStringLiteral("Couldn't copy the folder: %1").arg(e.message);
    }
    qint64 logical = 0;
    if (!cardHeader(file, nullptr, &logical)) return QStringLiteral("Couldn't add the card.");
    if (const auto error = adoptNew(library, copy, {{}, wanted, kind, now(), {}, logical, newIdentity(), false}); !error.isEmpty())
        return error;
    if (id) *id = copy.id;
    return {};
}

// Where a card's file is now, for a copy or an export: the drawer, or a stopped machine (whose
// lock `hold` then holds). An unfinished save is used as a load would settle it.
inline QString cardSource(const QString& sessions, const QString& id, QString* path, std::unique_ptr<QLockFile>* hold,
                          Card* card = nullptr, QString* holderDir = nullptr, int* holderSlot = nullptr) {
    const auto library = libraryFor(sessions);
    Card c;
    if (!readCard(entryDir(library, id), &c)) return QStringLiteral("Couldn't find that card.");
    if (card) *card = c;
    const auto file = fileOfKind(c.kind);
    if (QFileInfo(entryDir(library, id) + '/' + file).isFile()) {
        if (const auto why = notReady(entryDir(library, id) + '/' + file); !why.isEmpty()) return why;
        *path = entryDir(library, id) + '/' + file;
        return {};
    }
    for (const auto& r : rows(sessions))
        if (r.card.id == id && !r.holderDir.isEmpty()) {
            if (r.holderBusy) return QStringLiteral("%1 is running. Stop it first.").arg(r.holder);
            *hold = std::make_unique<QLockFile>(frondSessions::sessionFrondIn(r.holderDir) + ".lock");
            (*hold)->setStaleLockTime(0);
            if (QFileInfo(frondSessions::sessionFrondIn(r.holderDir)).isFile() &&
                !frondSessions::tryLockSession(**hold, frondSessions::sessionFrondIn(r.holderDir)))
                return QStringLiteral("%1 is running. Stop it first.").arg(r.holder);
            if (holderDir) *holderDir = r.holderDir;
            if (holderSlot) *holderSlot = r.holderSlot;
            const auto held = machineFileOf(c.kind, r.holderSlot);
            if (const auto why = QFileInfo(r.holderDir + '/' + held).isFile() ? notReady(r.holderDir + '/' + held) : QString();
                !why.isEmpty()) {
                hold->reset();
                return why;
            }
            if (const auto why = settleGenerations(library, r.holderDir, r.holderSlot); !why.isEmpty()) {
                hold->reset();
                return why;
            }
            const auto slot = readSlot(r.holderDir, r.holderSlot);
            if (settled(r.holderDir, held, slot.swap)) {
                *path = r.holderDir + '/' + held;
                return {};
            }
            const auto settle = frondSessions::sdSettleOf(r.holderDir, frondSessions::sessionFrondIn(r.holderDir), false, r.holderSlot == 1);
            if (settle.sibling == held && !settle.full.isEmpty()) {
                *path = settle.full;
                return {};
            }
            return QStringLiteral("Open %1 once to finish its last save.").arg(r.holder);
        }
    return QStringLiteral("Couldn't find that card.");
}
// The card as an image: .img for SD and Pro, .frondms for a classic stick.
inline QString exportCardImage(const QString& sessions, const QString& id, const QString& image, const frondSessions::CopyProgress& progress = {}) {
    QString path;
    std::unique_ptr<QLockFile> hold;
    if (const auto error = cardSource(sessions, id, &path, &hold); !error.isEmpty()) return error;
    const auto r = runCardTool(cardTool(), {QStringLiteral("export"), path, image}, progress);
    return r.ok ? QString() : toolError(r);
}
// A settled copy in the drawer as "Name 2", with its own serial and no links.
inline QString duplicateCard(const QString& sessions, const QString& id, const frondSessions::CopyProgress& progress = {}, QString* newId = nullptr) {
    const auto library = libraryFor(sessions);
    QString path, holderDir;
    int holderSlot = 0;
    std::unique_ptr<QLockFile> hold;
    Card card;
    if (const auto error = cardSource(sessions, id, &path, &hold, &card, &holderDir, &holderSlot); !error.isEmpty()) return error;
    NewCopy copy(library);
    if (!copy.ok) return QStringLiteral("Couldn't copy the card.");
    const auto file = fileOfKind(card.kind);
    QString error;
    if (holderDir.isEmpty() || path.endsWith(".full")) {
        // A settled file: copied as it is.
        const qint64 total = QFileInfo(path).size();
        const auto free = freeSpace()(library);
        if (free >= 0 && free < total + spareBytes)
            return QStringLiteral("Not enough free space for the card. It needs %1 MB.").arg((total + spareBytes) / 1000000 + 1);
        qint64 done = 0;
        bool cancelled = false;
        const frondSessions::CopyProgress watch = [&](qint64 n, qint64 all) {
            if (progress && !progress(n, all)) cancelled = true;
            return !cancelled;
        };
        if (!frondSessions::copyChunked(path, copy.dir + '/' + file, &done, total, watch))
            return cancelled ? QStringLiteral("Cancelled.") : QStringLiteral("Couldn't copy the card.");
    } else {
        error = settledCopy(holderDir, machineFileOf(card.kind, holderSlot), copy.dir + '/' + file, progress);
        if (error == "cancelled") return QStringLiteral("Cancelled.");
        if (error == "unsettled") return QStringLiteral("Open %1 once to finish its last save.").arg(QFileInfo(holderDir).fileName());
        if (!error.isEmpty()) return error;
    }
    hold.reset();
    Card made = card;
    made.created = now();
    made.machine.clear();
    made.identity = newIdentity();
    {
        LibraryLock lock(library);
        if (!lock.ok) return busyMessage();
        made.name = freeCardName(library, card.name);
    }
    if (const auto e = adoptNew(library, copy, made); !e.isEmpty()) return e;
    if (newId) *newId = copy.id;
    return {};
}
// card.json only, and the holder's slot.json name. Names are unique.
inline QString renameCard(const QString& sessions, const QString& id, const QString& wanted) {
    const auto library = libraryFor(sessions);
    const auto name = wanted.trimmed();
    if (name.isEmpty()) return QStringLiteral("Give the card a name.");
    LibraryLock lock(library);
    if (!lock.ok) return busyMessage();
    Card card;
    if (!readCard(entryDir(library, id), &card)) return QStringLiteral("Couldn't find that card.");
    if (freeCardName(library, name, id) != name) return QStringLiteral("There's already a card called %1.").arg(name);
    card.name = name;
    if (!writeCard(entryDir(library, id), card)) return QStringLiteral("Couldn't rename the card.");
    return {};
}
// Only a card in the drawer. Links to it go.
inline QString deleteCard(const QString& sessions, const QString& id, const QString& held = {}) {
    const auto library = libraryFor(sessions);
    LibraryLock lock(library);
    if (!lock.ok) return busyMessage();
    Card card;
    if (!readCard(entryDir(library, id), &card)) return QStringLiteral("Couldn't find that card.");
    if (!QFileInfo(entryDir(library, id) + '/' + fileOfKind(card.kind)).isFile()) return QStringLiteral("Take the card out of its machine first.");
    if (const auto why = notReady(entryDir(library, id) + '/' + fileOfKind(card.kind)); !why.isEmpty()) return why;
    if (!QDir(entryDir(library, id)).removeRecursively()) return QStringLiteral("Couldn't delete the card.");
    for (const auto& m : machineSlots(sessions, held)) {
        if (m.busy || m.slot.link != id) continue;
        QLockFile mlock(frondSessions::sessionFrondIn(m.dir) + ".lock");
        mlock.setStaleLockTime(0);
        const bool own = !held.isEmpty() && QFileInfo(held).canonicalFilePath() == QFileInfo(m.dir).canonicalFilePath();
        if (!own && !frondSessions::tryLockSession(mlock, frondSessions::sessionFrondIn(m.dir))) continue;
        auto slot = m.slot;
        slot.link.clear();
        writeSlot(m.dir, slot, m.n);
    }
    return {};
}
// Take out of a stopped machine: settled, a rename; unsettled, a settled copy, or refused when the
// journal can't be applied. The slot gets `card: null, swap: true`.
inline QString takeOutStopped(const QString& sessions, const QString& id, const frondSessions::CopyProgress& progress = {}) {
    QString dir;
    int n = 0;
    for (const auto& r : rows(sessions))
        if (r.card.id == id) {
            if (r.inDrawer) return {};
            if (r.holderBusy) return QStringLiteral("%1 is running. Stop it first.").arg(r.holder);
            dir = r.holderDir;
            n = r.holderSlot;
        }
    if (dir.isEmpty()) return QStringLiteral("Couldn't find that card.");
    QLockFile lock(frondSessions::sessionFrondIn(dir) + ".lock");
    lock.setStaleLockTime(0);
    if (QFileInfo(frondSessions::sessionFrondIn(dir)).isFile() && !frondSessions::tryLockSession(lock, frondSessions::sessionFrondIn(dir)))
        return QStringLiteral("%1 is running. Stop it first.").arg(QFileInfo(dir).fileName());
    quint32 version = 0;
    descriptorsOf(frondSessions::sessionFrondIn(dir), &version);
    const auto error = version == 6 ? keepCardOf(sessions, dir, progress, QStringLiteral("Cancelled."))
                                    : keepSlotCardOf(sessions, dir, n, progress, QStringLiteral("Cancelled."));
    if (!error.isEmpty()) return error;
    auto slot = readSlot(dir, n);
    if (!slot.card.isEmpty() && cardFileIn(dir, n).isEmpty()) {
        slot.card.clear();
        slot.swap = true;
        writeSlot(dir, slot, n);
    }
    return {};
}
// Links `id` to the machine slots in `linked` (folders, or slotKey() for a second slot) and unlinks
// it from the others. A slot linked to another card moves its link (its label goes in `moved`).
// One holding a different card, or one that doesn't take the card, is left alone. `held` is the
// caller's running machine.
inline QString setLinks(const QString& sessions, const QString& id, const QStringList& linked, const QString& held = {},
                        QStringList* moved = nullptr) {
    const auto library = libraryFor(sessions);
    LibraryLock lock(library);
    if (!lock.ok) return busyMessage();
    Card card;
    if (!readCard(entryDir(library, id), &card)) return QStringLiteral("Couldn't find that card.");
    QStringList wanted;
    for (const auto& key : linked)
        wanted << (key.endsWith(QStringLiteral("#2")) ? slotKey(key.chopped(2), 1) : slotKey(key, 0));
    QString error;
    for (const auto& m : machineSlots(sessions, held)) {
        const bool want = wanted.contains(slotKey(m.dir, m.n));
        if (want == (m.slot.link == id)) continue;
        if (m.busy) { error = QStringLiteral("%1 is running. Stop it first.").arg(m.name); continue; }
        QLockFile mlock(frondSessions::sessionFrondIn(m.dir) + ".lock");
        mlock.setStaleLockTime(0);
        const bool own = !held.isEmpty() && QFileInfo(held).canonicalFilePath() == QFileInfo(m.dir).canonicalFilePath();
        if (!own && !frondSessions::tryLockSession(mlock, frondSessions::sessionFrondIn(m.dir))) { error = QStringLiteral("%1 is running. Stop it first.").arg(m.name); continue; }
        auto slot = m.slot;
        slot.present = true;
        if (want) {
            if (!deviceTakes(m.device, takeKind(card), sizeOf(card.kind, card.bytes), nullptr, m.n)) continue;
            if (!m.cardFile.isEmpty() && slot.card != id) continue;
            if (!slot.link.isEmpty() && moved) *moved << m.label();
            slot.link = id;
        } else {
            slot.link.clear();
        }
        if (!writeSlot(m.dir, slot, m.n)) error = QStringLiteral("Couldn't link %1.").arg(m.label());
    }
    return error;
}

// Save a Copy: the copy carries the running machine's slot.json, as an export does. Its .frond was
// just saved with the card it has, so it needs no swap.
inline QString stageSlot(const QString& machineDir, const QString& copyDir) {
    for (int n = 0; n < slotCount; ++n) {
        auto slot = readSlot(machineDir, n);
        if (!slot.present) continue;
        slot.swap = false;
        if (cardFileIn(copyDir, n).isEmpty()) slot.card.clear();
        if (!writeSlot(copyDir, slot, n)) return QStringLiteral("Couldn't save the session.");
    }
    return {};
}

// The name of the card a machine's slot holds or is linked to, for dialogs.
inline QString cardNameOf(const QString& sessions, const QString& dir, int n = 0) {
    const auto slot = readSlot(dir, n);
    Card card;
    const auto id = slot.card.isEmpty() ? slot.link : slot.card;
    return !id.isEmpty() && readCard(entryDir(libraryFor(sessions), id), &card) ? card.name : QString();
}

// Watches whether a linked card is in the drawer: the library folder, the card's folder and a
// 5 second timer. `changed` gets each change.
class FreeWatcher {
 public:
    FreeWatcher(const QString& library, const QString& id, std::function<void(bool)> changed)
        : library(library), id(id), changed(std::move(changed)) {
        QDir().mkpath(library);
        watcher.addPath(library);
        if (QFileInfo(entryDir(library, id)).isDir()) watcher.addPath(entryDir(library, id));
        QObject::connect(&watcher, &QFileSystemWatcher::directoryChanged, &watcher, [this] { check(); });
        QObject::connect(&timer, &QTimer::timeout, &timer, [this] { check(); });
        timer.start(5000);
        state = isFree();
    }
    bool isFree() const {
        Card card;
        return readCard(entryDir(library, id), &card) && QFileInfo(entryDir(library, id) + '/' + fileOfKind(card.kind)).isFile();
    }
    bool lastState() const { return state; }
    void check() {
        if (QFileInfo(entryDir(library, id)).isDir() && !watcher.directories().contains(entryDir(library, id)))
            watcher.addPath(entryDir(library, id));
        const bool now = isFree();
        if (now == state) return;
        state = now;
        if (changed) changed(now);
    }
 private:
    QString library, id;
    std::function<void(bool)> changed;
    QFileSystemWatcher watcher;
    QTimer timer;
    bool state{false};
};


// ---- frond-68k cards from dana-cards/ ----
// Before the library, frond-68k cards lived in <app data>/dana-cards/<key>.frondsd (a stick
// <key>.frondms) with <key>.json ({"protocol", "name"}), linked from a save by path. When a machine
// opens, each card its save links there moves into its folder with its saved changes (the card
// tool's move-linked, which never replaces a file and refuses unsettled writes) and gets a library
// entry. Whatever fails leaves the card where it was, still linked by its old path. Each card
// gets one line in the machine folder's card-moves.log. A linked card that is gone and not in the
// machine folder (another save that linked it moved it first) leaves its slot swapped, so the
// machine loads with the slot empty. Machine lock held. Returns the cards moved.
inline QString movesLog(const QString& dir) { return dir + QStringLiteral("/card-moves.log"); }
inline int moveLinkedIn(const QString& sessions, const QString& dir, const QString& oldRoot, const QString& tool = {}) {
    const auto frond = frondSessions::sessionFrondIn(dir);
    const auto rows = linkedRows(frond);
    if (rows.isEmpty()) return 0;
    const auto root = QDir::cleanPath(QFileInfo(oldRoot).absoluteFilePath());
    const auto library = libraryFor(sessions);
    QDir().mkpath(library);
    LibraryLock lock(library);
    if (!lock.ok) return 0;
    auto log = [&](const QString& line) {
        QFile f(movesLog(dir));
        if (f.open(QIODevice::Append | QIODevice::Text)) f.write((now() + ' ' + line + '\n').toUtf8());
    };
    int moved = 0;
    for (const auto& row : rows) {
        const QString file = row.stick ? QStringLiteral("ms.frondms") : row.n ? QStringLiteral("sd2.frondsd") : QStringLiteral("sd.frondsd");
        const auto target = dir + '/' + file;
        const auto meta = QFileInfo(row.path).absolutePath() + '/' + QFileInfo(row.path).completeBaseName() + QStringLiteral(".json");
        const bool there = QFileInfo::exists(row.path);
        const bool old = QDir::cleanPath(QFileInfo(row.path).absolutePath()) == root;
        // A move cut off after the card tool: the card is in the folder, its entry not made yet.
        const bool resumed = old && !there && QFileInfo::exists(target) && readSlot(dir, row.n).card.isEmpty() && QFileInfo::exists(meta);
        if (!there && !resumed && cardFileIn(dir, row.n).isEmpty()) {
            // Only a card that went into Cards: one elsewhere (a drive not plugged in) keeps the
            // save refusing, so it isn't dropped from it.
            QString where;
            for (const auto& e : entries(library))
                if (e.card.key == row.key) where = e.card.name;
            auto slot = readSlot(dir, row.n);
            if (!slot.swap && (old || !where.isEmpty())) {
                slot.present = true;
                slot.swap = true;
                writeSlot(dir, slot, row.n);
                log(where.isEmpty() ? QStringLiteral("%1 isn't at %2, its slot loads empty").arg(row.key, row.path)
                                    : QStringLiteral("%1 isn't at %2, it is in Cards as %3, its slot loads empty").arg(row.key, row.path, where));
            }
            continue;
        }
        if (!old || (!there && !resumed)) continue;
        if (there && !cardFileIn(dir, row.n).isEmpty()) {
            log(QStringLiteral("left %1 in %2: the slot already has a card file").arg(row.key, root));
            continue;
        }
        // A Files change on a stick that a crash cut off is finished first, as attaching it did.
        if (there && row.stick) frondCardFile::settle(row.path);
        const auto before = there ? QFileInfo(row.path).lastModified() : QDateTime();
        const auto r = runCardTool(cardTool(tool), {QStringLiteral("move-linked"), row.path, target});
        if (!r.ok) {
            log(QStringLiteral("left %1 in %2: %3").arg(row.key, root, r.message));
            continue;
        }
        QJsonObject about;
        if (QFile f(meta); f.open(QIODevice::ReadOnly)) about = QJsonDocument::fromJson(f.readAll()).object();
        Card card;
        card.id = newId();
        card.kind = row.stick ? QStringLiteral("ms") : QStringLiteral("sd");
        if (!row.stick) card.type = row.protocol;
        card.created = now();
        card.machine = QFileInfo(dir).fileName();
        qint64 logical = 0;
        cardHeader(target, nullptr, &logical);
        card.bytes = logical;
        do card.identity = newIdentity();
        while (identityUsed(library, card.identity));
        card.key = row.key;
        card.writeProtected = row.writeProtected;
        const auto name = about.value("name").toString().trimmed();
        card.name = freeCardName(library, name.isEmpty() ? QFileInfo(dir).fileName() + (row.n ? " card 2" : " card") : name);
        auto slot = readSlot(dir, row.n);
        slot.present = true;
        slot.card = card.id;
        slot.name = card.name;
        // Copied from another disk: a new file the save doesn't know, so it loads as a swap.
        if (there && QFileInfo(target).lastModified() != before) slot.swap = true;
        if (!QDir().mkpath(entryDir(library, card.id)) || !writeCard(entryDir(library, card.id), card) || !writeSlot(dir, slot, row.n)) {
            // The card stays in the folder, where the save finds it; reconcile gives it an entry.
            QDir(entryDir(library, card.id)).removeRecursively();
            log(QStringLiteral("moved %1 to %2, its Cards entry comes later").arg(row.key, file));
            ++moved;
            continue;
        }
        QFile::remove(meta);
        log(QStringLiteral("moved %1 to %2 as %3").arg(row.key, file, card.name));
        ++moved;
    }
    return moved;
}

// Cards in `oldRoot` that no save in the sessions folder links go into the drawer, unlinked, so
// they don't go unseen now that the Dana cards dialog is gone. Every save is read first, so a
// machine still to move its cards in keeps them. Saved changes beside a card are written into it
// first (settle-linked), then the entry is made and the card tool's move-linked moves the card in.
// A move that fails or is cut off before anything moved leaves the card where it was (the entry
// goes, or reconcile drops it); an entry that already holds the card or some of its saved changes
// is kept, and the next start-up finishes the move into it. Each card gets one line in the
// library's card-moves.log. Returns the cards moved.
inline int moveUnlinkedIn(const QString& sessions, const QString& oldRoot, const QString& tool) {
    QStringList files;
    for (const auto& name : QDir(oldRoot).entryList({QStringLiteral("*.frondsd"), QStringLiteral("*.frondms")}, QDir::Files, QDir::Name))
        if (validKey(QFileInfo(name).completeBaseName())) files << name;
    if (files.isEmpty()) return 0;
    QSet<QString> linked;
    for (const auto& machine : QDir(sessions).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        for (const auto& frond : QDir(sessions + '/' + machine).entryList({QStringLiteral("*.frond")}, QDir::Files))
            for (const auto& row : linkedRows(sessions + '/' + machine + '/' + frond)) linked.insert(QDir::cleanPath(QFileInfo(row.path).absoluteFilePath()));
    const auto library = libraryFor(sessions);
    QDir().mkpath(library);
    LibraryLock lock(library);
    if (!lock.ok) return 0;
    const auto root = QDir::cleanPath(QFileInfo(oldRoot).absoluteFilePath());
    auto log = [&](const QString& line) {
        QFile f(movesLog(library));
        if (f.open(QIODevice::Append | QIODevice::Text)) f.write((now() + ' ' + line + '\n').toUtf8());
    };
    int moved = 0;
    for (const auto& name : files) {
        const auto from = root + '/' + name;
        if (linked.contains(from)) continue;
        const auto key = QFileInfo(name).completeBaseName();
        const bool stick = name.endsWith(QStringLiteral(".frondms"));
        const auto meta = root + '/' + key + QStringLiteral(".json");
        QJsonObject about;
        if (QFile f(meta); f.open(QIODevice::ReadOnly)) about = QJsonDocument::fromJson(f.readAll()).object();
        // A Files change on a stick that a crash cut off is finished first, as attaching it did.
        if (stick) frondCardFile::settle(from);
        // A move cut off part way: its entry, with no card file yet, takes the rest.
        QString resume;
        for (const auto& e : entries(library))
            if (!e.inDrawer && e.card.key == key && e.card.machine.isEmpty() && e.card.kind == (stick ? "ms" : "sd")) resume = e.dir;
        if (!resume.isEmpty()) {
            const auto r = runCardTool(cardTool(tool), {QStringLiteral("move-linked"), from, resume + '/' + (stick ? fileOfKind("ms") : fileOfKind("sd"))});
            if (!r.ok) {
                log(QStringLiteral("left %1 in %2: %3").arg(key, root, r.message));
                continue;
            }
            QFile::remove(meta);
            log(QStringLiteral("moved %1 to the drawer, finishing an earlier move").arg(key));
            ++moved;
            continue;
        }
        // Its saved changes are written into it first, so only the card file moves.
        if (hasGenerations(root, name)) {
            if (const auto r = runCardTool(cardTool(tool), {QStringLiteral("settle-linked"), from, key}); !r.ok) {
                log(QStringLiteral("left %1 in %2: %3").arg(key, root, r.message));
                continue;
            }
        }
        Card card;
        card.id = newId();
        card.kind = stick ? QStringLiteral("ms") : QStringLiteral("sd");
        if (!stick && (about.value("protocol").toString() == "mmc" || about.value("family").toString() == "legacy-mmc-spi"))
            card.type = QStringLiteral("mmc");
        card.created = now();
        qint64 logical = 0;
        cardHeader(from, nullptr, &logical);
        card.bytes = logical;
        do card.identity = newIdentity();
        while (identityUsed(library, card.identity));
        card.key = key;
        const auto title = about.value("name").toString().trimmed();
        card.name = freeCardName(library, title.isEmpty() ? (stick ? QStringLiteral("Memory Stick ") : QStringLiteral("Card ")) + key.left(8) : title);
        const auto entry = entryDir(library, card.id);
        if (!QDir().mkpath(entry) || !writeCard(entry, card)) {
            QDir(entry).removeRecursively();
            log(QStringLiteral("left %1 in %2: couldn't make its Cards entry").arg(key, root));
            continue;
        }
        const auto r = runCardTool(cardTool(tool), {QStringLiteral("move-linked"), from, entry + '/' + fileOfKind(card.kind)});
        if (!r.ok && !QFileInfo(entry + '/' + fileOfKind(card.kind)).isFile()) {
            // Never removed while it holds some of the card's saved changes.
            if (hasGenerations(entry, fileOfKind(card.kind))) {
                log(QStringLiteral("left %1 part way to the drawer: %2").arg(key, r.message));
                continue;
            }
            QDir(entry).removeRecursively();
            log(QStringLiteral("left %1 in %2: %3").arg(key, root, r.message));
            continue;
        }
        QFile::remove(meta);
        log(QStringLiteral("moved %1 to the drawer as %2").arg(key, card.name));
        ++moved;
    }
    return moved;
}

}  // namespace frondCards
#endif
