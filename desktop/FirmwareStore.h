#ifndef FROND_FIRMWARE_STORE_H
#define FROND_FIRMWARE_STORE_H

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLockFile>
#include <QSaveFile>
#include "RitaSet.h"
#ifdef Q_OS_WIN
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#include <QString>
#include <QTemporaryDir>
#include "FirmwareInput.h"
#include "treo650_import.h"
#include "../shared/zodiac-rom/ZodiacRom.h"
#include "treo600_import.h"
#include "tungsten_import.h"

// Firmware copies the desktop keeps under <root>/<device name>/.
namespace frondFirmware {
inline QString folder(const QString& root, Device device) { return root + '/' + deviceId(device); }
inline QString treoSelected(const QString& root) {
    QFile selection(folder(root, treoDevice) + "/variant");
    const auto value = selection.open(QIODevice::ReadOnly) ? selection.read(16).trimmed() : QByteArray{};
    return value == "gsm" || value == "sprint" || value == "other" ? QString::fromLatin1(value) : QString();
}

inline QString treoVariantFolder(const QString& root, const QString& variant) {
    return folder(root, treoDevice) + '/' + variant;
}

inline QString treoVariantKey(const QString& ipl) {
    switch (treoVariant(ipl)) {
        case treo650Firmware::Variant::Gsm120: return QStringLiteral("gsm");
        case treo650Firmware::Variant::Sprint112: return QStringLiteral("sprint");
        default: return {};
    }
}

// "other" holds an updater imported with "Allow unsupported ROMs" that isn't a stock one (its IPL may still be); it runs
// with --any-firmware. Only the stock GSM 1.20 and Sprint 1.12 updaters fill "gsm" and "sprint".
inline bool treoVariantInstalled(const QString& root, const QString& variant) {
    if (variant != "gsm" && variant != "sprint" && variant != "other") return false;
    const auto path = treoVariantFolder(root, variant);
    const bool other = variant == "other";
    return (other || treoVariantKey(path + "/nor.bin") == variant) && treoPair(path + "/nor.bin", path + "/nand.bin", other);
}

inline QStringList treoInstalled(const QString& root) {
    QStringList variants;
    for (const QString& variant : {QStringLiteral("gsm"), QStringLiteral("sprint"), QStringLiteral("other")}) {
        if (treoVariantInstalled(root, variant)) variants << variant;
    }
    return variants;
}

inline QString selectTreoLocked(const QString& root, const QString& variant) {
    if (!treoVariantInstalled(root, variant))
        return QStringLiteral("Import this firmware first.");
    const auto path = folder(root, treoDevice) + "/variant";
    const auto value = variant.toLatin1();
    QSaveFile selection(path);
    if (!selection.open(QIODevice::WriteOnly) || selection.write(value) != value.size() || !selection.commit())
        return QStringLiteral("Couldn't save the firmware choice.");
    return {};
}

inline QString selectTreo(const QString& root, const QString& variant) {
    if (!QFileInfo(folder(root, treoDevice)).isDir()) return QStringLiteral("Import this firmware first.");
    QLockFile lock(folder(root, treoDevice) + "/.firmware.lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(5000)) return QStringLiteral("Couldn't lock the firmware folder.");
    return selectTreoLocked(root, variant);
}

inline bool treoUpdater(const QString& path) {
    QFile input(path);
    if (!treo650Firmware::updaterSize(input.size()) || !input.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash sha(QCryptographicHash::Sha256);
    return sha.addData(&input) &&
        treo650Firmware::identifyUpdater(input.size(), sha.result().toHex().toStdString()) != treo650Firmware::Variant::Unknown;
}

// anyFirmware is the "Allow unsupported ROMs" setting; unsupportedUsed says the updater got in only because of it.
inline QString importTreo(const QString& root, const QString& input, bool anyFirmware = false, bool* unsupportedUsed = nullptr) {
    const auto directory = folder(root, treoDevice);
    if (!QDir().mkpath(directory)) return QStringLiteral("Couldn't save the firmware.");
    QTemporaryDir scratch(directory + "/.import-XXXXXX");
    const auto staged = scratch.filePath("pair");
    if (!scratch.isValid() || !QDir().mkdir(staged)) return QStringLiteral("Couldn't stage the firmware.");
    const auto nor = staged + "/nor.bin";
    const auto nand = staged + "/nand.bin";
    bool known = false;
    const auto error = treo650Firmware::ImportUpdater(input.toStdString(), nor.toStdString(), nand.toStdString(), anyFirmware, &known);
    if (!error.empty()) return QString::fromStdString(error);
    const auto variant = known ? treoVariantKey(nor) : anyFirmware ? QStringLiteral("other") : QString();
    if (!treoPair(nor, nand, variant == "other") || variant.isEmpty()) return QStringLiteral("Couldn't read the Treo 650 firmware.");
    if (unsupportedUsed) *unsupportedUsed = !known;

    QLockFile lock(directory + "/.firmware.lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(5000)) return QStringLiteral("Couldn't lock the firmware folder.");
    // A new "other" import always replaces the old one.
    if (variant == "other" || !treoVariantInstalled(root, variant)) {
        const auto target = treoVariantFolder(root, variant);
        const auto backup = scratch.filePath("previous");
        const QFileInfo info(target);
        const bool hasPrevious = info.exists() || info.isSymLink();
        if (hasPrevious && !QDir().rename(target, backup)) return QStringLiteral("Couldn't save the firmware.");
        if (!QDir().rename(staged, target)) {
            if (hasPrevious && !QDir().rename(backup, target)) {
                scratch.setAutoRemove(false);
                return QStringLiteral("Couldn't restore the previous firmware. It is in %1.").arg(backup);
            }
            return QStringLiteral("Couldn't save the firmware.");
        }
    }
    return selectTreoLocked(root, variant);
}

inline QPair<QString, QString> storedTreoPair(const QString& root) {
    const auto base = treoVariantFolder(root, treoSelected(root));
    return {base + "/nor.bin", base + "/nand.bin"};
}

// id: a profile id, or other-<hash> for an image with no profile (mdeOtherImage).
inline QString mdeImagePath(const QString& root, const QString& id) {
    if (!deviceEmulator::FindImage(id.toStdString()) && !deviceEmulator::IsOtherImageId(id.toStdString())) return {};
    return folder(root, mdeDevice) + '/' + id + ".bin";
}

inline QStringList mdeImages(const QString& root) {
    QStringList ids;
    const QDir directory(folder(root, mdeDevice));
    for (const auto& file : directory.entryList({"*.bin"}, QDir::Files | QDir::NoSymLinks)) {
        const auto id = file.chopped(4);
        if (deviceEmulator::FindImage(id.toStdString()) || deviceEmulator::IsOtherImageId(id.toStdString())) ids << id;
    }
    return ids;
}

// What the settings show for an image with no profile, read once per file.
struct MdeOtherImage {
    QString label;
    bool storage = false;
};
// By id: the id is the image's hash, so one id is one image. file is the image, picked or installed.
inline MdeOtherImage mdeOtherImageInfo(QFile& file, const QString& id) {
    static QHash<QString, MdeOtherImage> known;
    if (const auto found = known.constFind(id); found != known.cend()) return *found;
    if (!file.isOpen() || !file.seek(0)) return {};
    const auto data = file.read(deviceEmulator::maxImageSize);
    const auto* bytes = reinterpret_cast<const uint8_t*>(data.constData());
    const MdeOtherImage info{QStringLiteral("%1 (other image %2)")
                                 .arg(QString::fromStdString(deviceEmulator::CustomImageName(bytes, data.size())), id.mid(6, 8)),
                             deviceEmulator::HasStorageVariable(bytes, data.size())};
    known.insert(id, info);
    return info;
}
inline MdeOtherImage mdeOtherImageInfo(const QString& root, const QString& id) {
    QFile file(mdeImagePath(root, id));
    if (!deviceEmulator::IsOtherImageId(id.toStdString())) return {};
    file.open(QIODevice::ReadOnly);
    return mdeOtherImageInfo(file, id);
}

inline QString mdeImageLabel(const QString& root, const QString& id) {
    if (const auto* image = deviceEmulator::FindInstalledImage(id.toStdString())) return QString::fromStdString(deviceEmulator::ImageLabel(*image));
    return deviceEmulator::IsOtherImageId(id.toStdString()) ? mdeOtherImageInfo(root, id).label : QString();
}

using frondImages::RitaSet;

inline RitaSet::Family ritaFamily(Device device) {
    return int(device) == deviceTypeNokiaE90 ? RitaSet::Family::E90
         : deviceTypeIsNokiaS80v25(int(device)) ? RitaSet::Family::S80 : RitaSet::Family::PSeries;
}

inline bool syncRitaFile(QFileDevice& file) {
    if (!file.flush()) return false;
#ifdef Q_OS_WIN
    return ::_commit(file.handle()) == 0;
#else
    return ::fsync(file.handle()) == 0;
#endif
}

inline QString ritaSetFolder(const QString& root, Device device, RitaSet::Family family = RitaSet::Family::PSeries) {
    const auto target = folder(root, device);
    const auto name = RitaSet::active(std::filesystem::u8path(target.toStdString()), family);
    return name.empty() ? QString() : target + '/' + QString::fromStdString(name);
}

inline QStringList ritaSet(const QString& root, Device device, RitaSet::Family family = RitaSet::Family::PSeries) {
    const auto path = ritaSetFolder(root, device, family);
    if (path.isEmpty()) return {};
    QStringList files;
    for (const auto* name : RitaSet::names) files << path + '/' + QLatin1String(name);
    return files;
}

struct RitaFirmwareSet {
    QList<QByteArray> images;
    bool unsupported = false;
};

inline QString readRitaSet(Device device, const QStringList& files, bool any, RitaFirmwareSet& result) {
    if (files.size() != 3) return QStringLiteral("Choose the core, language pack and C: drive image.");
    const auto limit = RitaSet::limit(ritaFamily(device));
    QList<QByteArray> images;
    for (const auto& path : files) {
        QFile file(path);
        if (path.isEmpty()) {
            images.append(QByteArray{});
            continue;
        }
        if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > qint64(limit))
            return QStringLiteral("Couldn't read %1.").arg(path);
        images.append(file.readAll());
        if (images.last().size() != file.size()) return QStringLiteral("Couldn't read %1.").arg(path);
    }
    const auto bytes = [&](int i) { return std::string_view(images[i].constData(), images[i].size()); };
    if (int(device) == deviceTypeNokiaE90) {
        auto status = nokiaE90Image::Status::unrelated;
        try {
            nokiaE90Image::Firmware firmware;
            status = nokiaE90Image::Import(bytes(0), bytes(1), bytes(2), firmware);
        } catch (const std::bad_alloc&) {
            return QStringLiteral("There isn't enough memory to check the Nokia E90 firmware.");
        }
        if (status != nokiaE90Image::Status::accepted) return QString::fromUtf8(nokiaE90Image::Error(status));
        const auto order = nokiaE90Image::Order(bytes(0), bytes(1), bytes(2));
        result = {{images[order[0]], images[order[1]], images[order[2]]}, false};
        return {};
    }
    if (deviceTypeIsNokiaS80v25(int(device))) {
        nokiaS80Image::Firmware firmware;
        using Model = nokiaS80Image::Model;
        const auto model = int(device) == deviceTypeNokia9500 ? Model::nokia9500
                         : int(device) == deviceTypeNokia9300i ? Model::nokia9300i
                                                              : Model::nokia9300;
        const auto status = nokiaS80Image::Import(bytes(0), bytes(1), bytes(2), model, firmware);
        if (status != nokiaS80Image::Status::accepted) return QString::fromUtf8(nokiaS80Image::Error(status));
        result = {std::move(images), false};
        return {};
    }
    p900Image::Firmware firmware;
    const bool p800 = int(device) == deviceTypeSonyEricssonP800;
    const bool p910 = int(device) == deviceTypeSonyEricssonP910;
    const auto status = p800 ? p900Image::ImportP800(bytes(0), bytes(1), bytes(2), firmware)
                      : p910 ? p900Image::ImportP910(bytes(0), bytes(1), bytes(2), firmware)
                             : p900Image::Import(bytes(0), bytes(1), bytes(2), any, firmware);
    if (status != p900Image::Status::accepted) {
        if (status == p900Image::Status::unrelated || status == p900Image::Status::wrongModel ||
            status == p900Image::Status::invalidCore || status == p900Image::Status::accessoryFirmware)
            if (const auto* message = p900Image::StagedImportError(files[0].toStdU16String(), false))
                return QString::fromUtf8(message);
        return QString::fromUtf8(p800 ? p900Image::ErrorP800(status)
                                : p910 ? p900Image::ErrorP910(status) : p900Image::Error(status));
    }
    const bool unsupported = !p800 && !p910 && p900Image::InspectCore(bytes(0)) == p900Image::Status::otherFirmware;
    result = {std::move(images), unsupported};
    return {};
}

inline QString storeRitaSet(const QString& root, Device device, const RitaFirmwareSet& firmware,
                            RitaSet::Family family = RitaSet::Family::PSeries) {
    const auto target = folder(root, device);
    const auto error = QStringLiteral("Couldn't save the firmware set.");
    const auto directory = std::filesystem::u8path(target.toStdString());
    if (firmware.images.size() != 3 || !QDir().mkpath(target) || !RitaSet::directory(directory)) return error;
    QLockFile lock(target + "/active-set.lock");
    if (!lock.tryLock()) return QStringLiteral("The firmware set is in use. Try again.");
    QTemporaryDir set(target + "/set-XXXXXX");
    if (!set.isValid()) return error;
    for (size_t i = 0; i < RitaSet::names.size(); ++i) {
        QFile output(set.filePath(QLatin1String(RitaSet::names[i])));
        const auto& image = firmware.images[i];
        if (!output.open(QIODevice::WriteOnly) || output.write(image) != image.size() || !syncRitaFile(output))
            return error;
    }
    if (firmware.unsupported) {
        QFile marker(set.filePath("any-firmware"));
        if (!marker.open(QIODevice::WriteOnly) || !syncRitaFile(marker)) return error;
    }
    if (!RitaSet::activate(directory, QFileInfo(set.path()).fileName().toStdString(), family)) return error;
    set.setAutoRemove(false);
    return {};
}

inline QString removeRitaSet(const QString& root, Device device) {
    const auto target = folder(root, device);
    QLockFile lock(target + "/active-set.lock");
    if (!lock.tryLock()) return QStringLiteral("The firmware set is in use. Try again.");
    if (!RitaSet::remove(std::filesystem::u8path(target.toStdString())))
        return QStringLiteral("Couldn't remove the firmware set.");
    return {};
}

inline QString storedPrimaryFirmware(const QString& root, Device device) {
    if (splitFirmware(device)) return ritaSet(root, device, ritaFamily(device)).value(0);
    if (isTreo(device)) return storedTreoPair(root).first;
    if (isMde(device)) return mdeImagePath(root, mdeImages(root).value(0));
    return folder(root, device) + '/' + QLatin1String(frondImages::layout(int(device)).primary);
}
// Present when the machine was added with "Allow unsupported ROMs" on and the ROM needed it (an rx1950 gets it whenever the setting is on);
// launches then pass --any-firmware, and it keeps opening with the setting off.
inline QString anyFirmwareMarker(const QString& root, Device device) { return folder(root, device) + "/any-firmware"; }
inline bool storedAnyFirmware(const QString& root, Device device) {
    if (isRita(device)) {
        const auto set = ritaSetFolder(root, device, ritaFamily(device));
        return !set.isEmpty() && QFileInfo(set + "/any-firmware").isFile();
    }
    if (isTreo(device)) return treoSelected(root) == "other";
    return QFileInfo(anyFirmwareMarker(root, device)).isFile();
}
inline QString storedNand(const QString& root, Device device) {
    if (frondImages::layout(int(device)).singleImage) return {};
    const auto path = isTreo(device) ? storedTreoPair(root).second : folder(root, device) + "/nand.bin";
    return QFileInfo(path).isFile() ? path : QString();
}

// The Zodiac's NOR can also be picked as Tapwave's Zodiac 1.1 update (the zip or the PRC), which holds the ROM.
inline bool takesZodiacUpdate(Device device) {
    return device == Device::automatic || isZodiac(device);
}

// The Zodiac update probe treats any ZIP as a possible update.
inline bool aximX51vArchive(QFile& file) {
    if (!file.seek(0) || file.peek(4) != "PK\x03\x04") return false;
    const auto status = aximX51vImage(file);
    return status == x51vImage::Status::accepted || status == x51vImage::Status::otherFirmware ||
           status == x51vImage::Status::updater;
}

// Rebuild firmware archives in scratch before the normal NOR checks.
inline QString norFile(const QString& path, Device device, QTemporaryDir& scratch, QString* error = nullptr) {
    if (!QFileInfo(path).isFile() || treoArchive(path) != Device::automatic) return path;
    if (QFile updater(path); updater.open(QIODevice::ReadOnly) && palmUpdater(updater).device != Device::automatic) return path;
    if (auto split = communicatorPieces(path)) {
        if (const auto* message = communicatorImage::error(split->detection.status)) {
            if (error) *error = QString::fromUtf8(message);
            return {};
        }
        const auto rom = scratch.filePath("communicator.bin");
        QFile out(rom);
        const auto size = qint64(split->osFlash.size());
        if (scratch.isValid() && out.open(QIODevice::WriteOnly) &&
            out.write(reinterpret_cast<const char*>(split->osFlash.data()), size) == size)
            return rom;
        if (error) *error = QStringLiteral("Couldn't save the firmware.");
        return {};
    }
    const auto archive = frondImages::identify(path.toStdString());
    const auto detected = Device(frondImages::model(archive));
    if (detected != Device::automatic) {
        const auto label = deviceName(detected);
        if (device != Device::automatic && device != detected) {
            if (error) *error = QStringLiteral("This is %1 firmware. Choose %1.").arg(label);
            return {};
        }
        const auto rom = scratch.filePath(deviceId(detected) + ".rom");
        const auto why = scratch.isValid() ? frondImages::extract(archive, path.toStdString(), rom.toStdString())
                                           : std::string("Couldn't save the firmware.");
        if (why.empty()) return rom;
        if (error) *error = QString::fromStdString(why);
        return {};
    }
    if (archive == frondImages::Archive::EarlyT) {
        if (error) *error = QStringLiteral("The early Tungsten T ROM is unsupported. Choose a later Tungsten T ROM.");
        return {};
    }
    if (!takesZodiacUpdate(device) || isTungstenSlider(device)) return path;
    if (device == Device::automatic) {
        QFile archive(path);
        if (archive.open(QIODevice::ReadOnly) &&
            (isClieSplit(clieArchive(archive).device) || aximX51vArchive(archive))) return path;
    }
    QFile possibleBootFlash(path);
    if (device == Device::automatic && possibleBootFlash.open(QIODevice::ReadOnly) &&
        (netBookBootFlash(possibleBootFlash) || communicatorRom(possibleBootFlash).status != communicatorImage::Status::unrelated))
        return path;
    const auto result = frondZodiacRom::extractFile(path.toStdString());
    if (result.status == frondZodiacRom::Result::Status::notUpdate) return path;
    if (result.status == frondZodiacRom::Result::Status::error) {
        if (error) *error = QString::fromStdString(result.error);
        return {};
    }
    const auto rom = scratch.filePath("zodiac.rom");
    QFile out(rom);
    if (!scratch.isValid() || !out.open(QIODevice::WriteOnly) ||
        out.write(reinterpret_cast<const char*>(result.rom.data()), qint64(result.rom.size())) != qint64(result.rom.size())) {
        if (error) *error = QStringLiteral("Couldn't save the firmware.");
        return {};
    }
    return rom;
}

// The device a picked NOR is for, also from a Zodiac update.
inline Device detectPicked(const QString& path) {
    if (auto model = treoArchive(path); model != Device::automatic) return model;
    if (treoUpdater(path)) return treoDevice;
    if (QFile updater(path); QFileInfo(path).isFile() && updater.open(QIODevice::ReadOnly))
        if (const auto found = palmUpdater(updater).device; found != Device::automatic)
            return pickerOffers(int(found)) ? found : Device::automatic;
    QFile archive(path);
    if (QFileInfo(path).isFile() && archive.open(QIODevice::ReadOnly)) {
        const auto communicator = communicatorRom(archive);
        if (communicator.status != communicatorImage::Status::unrelated) {
            const auto device = static_cast<Device>(communicator.device);
            return communicator.status == communicatorImage::Status::accepted && profile(device).frontend.available
                ? device : Device::automatic;
        }
        const auto clie = clieArchive(archive).device;
        // One that isn't offered yet stays unknown here, and validateFiles names it.
        if (isClieSplit(clie)) return pickerOffers(int(clie)) ? clie : Device::automatic;
        if (aximX51vArchive(archive)) return aximX51vDevice;
    }
    const auto splitDevice = Device(frondImages::model(frondImages::identify(path.toStdString())));
    if (splitDevice != Device::automatic && profile(splitDevice).frontend.available) return splitDevice;
    QFile possibleBootFlash(path);
    if (possibleBootFlash.open(QIODevice::ReadOnly) && netBookBootFlash(possibleBootFlash))
        return Device(deviceTypePsionNetBook);
    if (QFileInfo(path).isFile() && frondZodiacRom::looksLikeUpdateFile(path.toStdString()))
        for (auto device : devices)
            if (takesZodiacUpdate(device)) return device;
    return detectDevice(path);
}

// The stored images pass the same checks as an import.
inline bool ready(const QString& root, Device device) {
    if (device == Device::automatic) return false;
    if (splitFirmware(device)) return !ritaSet(root, device, ritaFamily(device)).isEmpty();
    if (isTreo(device)) return treoVariantInstalled(root, treoSelected(root));
    if (isMde(device)) return !mdeImages(root).isEmpty();
    const bool any = storedAnyFirmware(root, device);
    Unsupported unsupported{any};
    return validateFiles(device, storedPrimaryFirmware(root, device), storedNand(root, device), nullptr, any, storedPrimaryFirmware(root, device), &unsupported).isEmpty();
}

// Validates, then copies the images in (to .part files first, so a failure leaves the old ones).
// A device whose NAND is optional loses its old NAND when the new import has none.
// 'resolved' gets the device the images were stored for. anyFirmware is the "Allow unsupported ROMs" setting;
// unsupportedUsed says the ROM got in only because of it. Returns an error message or empty.
inline QString importImages(const QString& root, Device chosen, const QString& norPicked, const QString& nandPath,
                            Device* resolved = nullptr, bool anyFirmware = false, bool* unsupportedUsed = nullptr) {
    Device device = chosen;
    if (isTreo(chosen) || (chosen == Device::automatic && treoUpdater(norPicked))) {
        const auto error = importTreo(root, norPicked, anyFirmware, unsupportedUsed);
        if (error.isEmpty() && resolved) *resolved = treoDevice;
        return error;
    }
    QTemporaryDir scratch;
    QString updateError;
    const auto norPath = norPicked.isEmpty() ? norPicked : norFile(norPicked, chosen, scratch, &updateError);
    if (!updateError.isEmpty()) return updateError;
    Unsupported unsupported{anyFirmware};
    if (const auto error = validateFiles(chosen, norPath, nandPath, &device, anyFirmware, storedPrimaryFirmware(root, chosen), &unsupported);
        !error.isEmpty())
        return error;
    if (isMde(device)) {
        QFile input(norPath);
        if (!input.open(QIODevice::ReadOnly)) return QStringLiteral("Couldn't read the image.");
        const auto* image = mdeImage(input);
        // validateFiles let an image with no profile through only with the setting on.
        const auto other = image ? QString() : mdeOtherImage(input);
        if (!image && other.isEmpty()) return QStringLiteral("Choose a supported Microsoft Device Emulator image.");
        if (!QDir().mkpath(folder(root, device))) return QStringLiteral("Couldn't save the firmware.");
        QSaveFile output(mdeImagePath(root, image ? QString::fromLatin1(image->id) : other));
        if (!input.seek(0) || !output.open(QIODevice::WriteOnly)) return QStringLiteral("Couldn't save the firmware.");
        while (!input.atEnd()) {
            const auto block = input.read(65536);
            if (block.isEmpty() || output.write(block) != block.size()) return QStringLiteral("Couldn't save the firmware.");
        }
        if (!output.commit()) return QStringLiteral("Couldn't save the firmware.");
        if (resolved) *resolved = device;
        if (unsupportedUsed) *unsupportedUsed = !image;
        return {};
    }
    const bool rx1950 = profile(device).board == DeviceBoard5::s3c2442Rx1950;
    if (unsupportedUsed) *unsupportedUsed = unsupported.used && !rx1950;
    const bool markerOn = rx1950 ? anyFirmware : unsupported.used;
    const auto directory = folder(root, device);
    const bool keepNor = norPath.isEmpty();
    if (!QDir().mkpath(directory)) return QStringLiteral("Couldn't save the firmware.");
    const auto nor = storedPrimaryFirmware(root, device), nand = directory + "/nand.bin";
    // The marker is set first, so a failed write stops the import before any file changes.
    const auto marker = anyFirmwareMarker(root, device);
    const bool hadMarker = QFile::exists(marker);
    auto setMarker = [&](bool on) {
        if (!on) return !QFile::exists(marker) || QFile::remove(marker);
        if (QFile::exists(marker)) return true;
        QFile file(marker);
        return file.open(QIODevice::WriteOnly);
    };
    if (frondImages::layout(int(device)).singleImage) {
        QLockFile lock(directory + "/.firmware.lock");
        if (isClieSplit(device) && !lock.tryLock(5000)) return QStringLiteral("Couldn't lock the firmware folder.");
        if (!setMarker(markerOn)) { setMarker(hadMarker); return QStringLiteral("Couldn't save the firmware."); }
        QFile input(norPath);
        QSaveFile output(nor);
        if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly)) {
            setMarker(hadMarker);
            return QStringLiteral("Couldn't save the firmware.");
        }
        char buffer[64 * 1024];
        qint64 count;
        while ((count = input.read(buffer, sizeof(buffer))) > 0)
            if (output.write(buffer, count) != count) { setMarker(hadMarker); return QStringLiteral("Couldn't save the firmware."); }
        const auto expected = isClieSplit(device) || treoSdUpdater(device) || isPalmUpdater(device) ? input.size() : isIpaq210(device) ? qint64(ipaq210Update.bytes)
                              : isH4350(device) ? qint64(H4350Doc::rawBytes) : qint64(profile(device).nandSize);
        if (count < 0 || output.size() != expected || !output.commit()) {
            setMarker(hadMarker);
            return QStringLiteral("Couldn't save the firmware.");
        }
        if (resolved) *resolved = device;
        return {};
    }
    QLockFile lock(directory + "/.firmware.lock");
    if (!lock.tryLock(5000)) return QStringLiteral("Couldn't lock the firmware folder.");
    const auto target = std::filesystem::u8path(directory.toStdString());
    if (!frondImages::recover({std::filesystem::u8path(nor.toStdString()), target / "nand.bin"}))
        return QStringLiteral("Couldn't restore the previous firmware.");
    auto cleanup = [&] { QFile::remove(nor + ".part"); QFile::remove(nand + ".part"); };
    cleanup();
    if ((!keepNor && !QFile::copy(norPath, nor + ".part")) ||
        (!nandPath.isEmpty() && !QFile::copy(nandPath, nand + ".part")) ||
        !frondImages::install(target, frondImages::layout(int(device)),
                              ".part", keepNor, !nandPath.isEmpty(), markerOn)) {
        cleanup();
        return QStringLiteral("Couldn't save the firmware.");
    }
    if (resolved) *resolved = device;
    return {};
}
}
#endif
