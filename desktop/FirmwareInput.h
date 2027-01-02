#ifndef FROND_FIRMWARE_INPUT_H
#define FROND_FIRMWARE_INPUT_H

#include "../core/src/common/HostAudio.h"
#include "../core/src/common/HostInput.h"
#include "../core/src/common/device_emulator_firmware.h"
#include "../core/src/uarm/uarm/ipaq210_nand_image.h"
#include "../core/src/common/Nokia770Firmware.h"
#include "../core/src/common/Nokia9210Firmware.h"
#include "../core/src/common/NokiaN8x0Firmware.h"
#include "../core/src/common/NokiaN900Firmware.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <vector>
#include "clie_hhe_import.h"
#include "device_profile5.h"
#include "Firmware.h"
#include "net/WifiModels.h"
#include "be300_image.h"
#include "a300_firmware.h"
#include "ZipfileWalker.h"
#include "h4350_firmware.h"
#include "treo650_firmware.h"
#include "hplx_firmware.h"
#include "sibo_firmware.h"
#include "storage/Container.h"
#include "x51v_image.h"
#include "newton_image.h"
#include "jornada720_image.h"
#include "jornada820_image.h"
#include "magiccap_image.h"
#include "communicator_image.h"
#include "p900_image.h"
#include "rx5915_image.h"
#include "lifedrive_import.h"
#include "tungsten_t5_import.h"
#include "nokia_e90_image.h"
#include "nokia_s80_image.h"

namespace frondFirmware {
// The devices the desktop starts. Settings and the core get the device's fixed name from
// device_profile5.h, never this enum.
enum class Device { automatic = -1, tx = deviceTypeTX, e2 = deviceTypeE2, zire31 = deviceTypeZire31, z22 = deviceTypePalmZ22, zire72 = deviceTypeZire72,
                    zaurus = deviceTypeSpitz, zaurusC1000 = deviceTypeAkita,
                    zaurusC3100 = deviceTypeBorzoi, zaurusC3200 = deviceTypeTerrier };
// The Dana and the Dana Wireless share one board, ROM, art and keyboard.
inline constexpr Device nokia770Device = static_cast<Device>(deviceTypeNokia770);
inline bool isNokia770(Device device) { return device == nokia770Device; }
inline bool isNokiaN8x0(Device device) { return deviceTypeIsN8x05(int(device)); }
inline bool isNokiaN900(Device device) { return int(device) == deviceTypeNokiaN900; }
inline bool isMaemo(Device device) { return deviceTypeIsMaemo5(int(device)); }
inline bool isMaemoSlider(Device device) { return int(device) == deviceTypeNokiaN810 || isNokiaN900(device); }
inline bool nokiaN900Nand(QFile& file) {
    return nokiaN900Firmware::matches(size_t(file.size()), [&](size_t at, uint8_t* data, size_t bytes) {
        return file.seek(qint64(at)) && file.read(reinterpret_cast<char*>(data), qint64(bytes)) == qint64(bytes);
    });
}
inline Device nokiaN8x0Nand(QFile& file) {
    return static_cast<Device>(nokiaN8x0Firmware::model(size_t(file.size()), [&](size_t offset, uint8_t* bytes, size_t count) {
        return file.seek(qint64(offset)) && file.read(reinterpret_cast<char*>(bytes), qint64(count)) == qint64(count);
    }));
}
inline bool nokia770Nand(QFile& file) {
    return nokia770Firmware::isNand(size_t(file.size()), [&](size_t offset, uint8_t* bytes, size_t count) {
        return file.seek(qint64(offset)) && file.read(reinterpret_cast<char*>(bytes), qint64(count)) == qint64(count);
    });
}
inline bool isA300(Device device) { return int(device) == deviceTypeA300; }
inline bool isTosa(Device device) { return int(device) == deviceTypeTosa; }
inline bool isZaurus(Device device) { return deviceTypeIsZaurus5(int(device)) || isTosa(device); }
inline bool isCollie(Device device) { return int(device) == deviceTypeZaurusCollie; }
inline bool zaurusPcLink(Device device) { return isZaurus(device) || isCollie(device) || isA300(device); }
inline bool hasZaurusMicrodrive(Device device) { return deviceTypeHasZaurusMicrodrive5(int(device)); }
inline bool isLifeDrive(Device device) { return int(device) == deviceTypePalmLifeDrive; }
// The machine folder holds the device's internal disk, so it only copies whole and stopped.
inline bool hasInternalDisk(Device device) { return isZaurus(device) || isLifeDrive(device); }
inline bool hasCompactFlash(Device device) { return deviceTypeHasCompactFlash5(int(device)); }
inline bool hasCompactFlash(const QString& id) {
    const auto* profile = deviceProfileNamed5(id.toLatin1().constData());
    return profile && deviceTypeHasCompactFlash5(profile->deviceType);
}
inline bool isDana(Device device) { return device != Device::automatic && deviceTypeIsDana5(int(device)); }
inline constexpr Device tungstenTDevice = static_cast<Device>(deviceTypeTungstenT);
inline constexpr Device tungstenT2Device = static_cast<Device>(deviceTypeTungstenT2);
inline bool isTungstenSlider(Device device) { return deviceTypeIsTungstenSlider5(int(device)); }
inline bool hasSlider(Device device) { return deviceTypeHasSlider5(int(device)); }
// The Zire 71 starts with its camera covered.
inline bool keyboardShownByDefault(Device device) { return int(device) != deviceTypePalmZire71; }
inline constexpr Device treoDevice = static_cast<Device>(deviceTypeTreo650);
inline constexpr Device tungstenT5Device = static_cast<Device>(deviceTypePalmTungstenT5);
inline constexpr Device lifeDriveDevice = static_cast<Device>(deviceTypePalmLifeDrive);
// Takes Palm's updater, kept as it is. The core makes the new machine's storage from it.
inline bool isPalmUpdater(Device device) { return device == tungstenT5Device || device == lifeDriveDevice; }

struct PalmUpdater {
    Device device{Device::automatic};
    bool stock{false};
};
// Reading and unpacking an updater is slow, so each file is looked at once. other also takes one that isn't
// the stock updater.
inline PalmUpdater palmUpdater(QFile& file, bool other = false) {
    const auto size = size_t(file.size());
    if (!frondImages::candidate(size, other)) return {};
    struct Seen { QDateTime modified; size_t size{}; bool other{}; PalmUpdater updater; };
    static thread_local QHash<QString, Seen> seen;
    const QFileInfo info(file);
    auto& last = seen[info.absoluteFilePath()];
    if (last.size == size && last.modified == info.lastModified() && (last.other || !other || last.updater.stock)) return last.updater;
    if (!file.seek(0)) return {};
    const auto data = file.readAll();
    const auto* bytes = reinterpret_cast<const uint8_t*>(data.constData());
    const auto length = size_t(data.size());
    const auto found = frondImages::inspect(bytes, length, other);
    const PalmUpdater updater{Device(found.device), found.stock};
    last = {info.lastModified(), size, other, updater};
    return updater;
}
inline constexpr Device treo600Device = static_cast<Device>(deviceTypePalmTreo600);
inline bool isTreo(Device device) { return device == treoDevice; }
inline treo650Firmware::Variant treoIpl(const QByteArray& bytes) {
    return treo650Firmware::identifyIpl(reinterpret_cast<const uint8_t*>(bytes.constData()), bytes.size());
}
inline treo650Firmware::Variant treoVariant(const QString& path) {
    QFile file(path);
    if (file.size() != treo650IplBytes5 || !file.open(QIODevice::ReadOnly))
        return treo650Firmware::Variant::Unknown;
    return treoIpl(file.readAll());
}
// anyIpl (an unsupported updater) takes an IPL of the right size; the flash image is checked either way.
inline bool treoPair(const QString& ipl, const QString& flash, bool anyIpl = false) {
    QFile file(flash);
    return (anyIpl ? treo650Firmware::iplLayout(size_t(QFileInfo(ipl).size())) : treoVariant(ipl) != treo650Firmware::Variant::Unknown) &&
        file.size() == treo650DiskOnChipBytes5 &&
        file.open(QIODevice::ReadOnly) && file.seek(13 * 128 * 528) && file.read(6) == QByteArray("CNAND", 6) &&
        file.seek(5 * 128 * 528 + 512) && file.read(4) == "BIPO";
}

inline bool isGeofox(Device device) { return int(device) == deviceTypeGeofoxOne; }
inline bool isSibo(Device device) { return deviceTypeIsSibo5(int(device)); }
inline constexpr Device mdeDevice = static_cast<Device>(deviceTypeMicrosoftDeviceEmulator);
inline bool isMde(Device device) { return device == mdeDevice; }
inline constexpr Device ipaq210Device = static_cast<Device>(deviceTypeIpaq210);
inline bool isIpaq210(Device device) { return device == ipaq210Device; }
inline bool isClieNx73(Device device) { return deviceTypeIsClieNx73Board5(int(device)); }
// A CF slot that also takes a network card.
inline bool hasCfNetworkSlot(Device device) { return deviceTypeIsZaurus5(int(device)) || isIpaq210(device) || isClieNx73(device); }
inline constexpr Device aximX51vDevice = static_cast<Device>(deviceTypeAximX51v);

inline x51vImage::Status aximX51vImage(QFile& file) {
    const auto size = file.size();
    if (size < 4 || size > qint64(x51vImage::maxInputBytes) || !file.seek(0))
        return x51vImage::Status::unrelated;
    const auto header = file.peek(x51vImage::probeBytes);
    if (!x51vImage::IsCandidate(reinterpret_cast<const uint8_t*>(header.constData()), header.size(), size_t(size)))
        return x51vImage::Status::unrelated;
    const auto bytes = file.readAll();
    return x51vImage::Inspect(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
}
inline constexpr Device jornada720Device = static_cast<Device>(deviceTypeHpJornada720);
inline constexpr Device jornada820Device = static_cast<Device>(deviceTypeHpJornada820);

inline jornada820Image::Status jornada820Firmware(QFile& file) {
    const auto size = file.size();
    if (size < qint64(jornada820Image::headerBytes) || !file.seek(0))
        return jornada820Image::Status::unrelated;
    const auto header = file.peek(jornada820Image::headerBytes);
    if (header.size() != qint64(jornada820Image::headerBytes) ||
        !jornada820Image::IsCandidate(reinterpret_cast<const uint8_t*>(header.constData()), size_t(size)))
        return jornada820Image::Status::unrelated;
    if (size != qint64(jornada820Image::romBytes)) return jornada820Image::Status::wrongSize;
    const auto bytes = file.readAll();
    return jornada820Image::Inspect(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
}

inline jornada720Image::Status jornadaImage(QFile& file) {
    const auto size = file.size();
    if (size < 4 || size > qint64(jornada720Image::maxInputBytes) || !file.seek(0))
        return jornada720Image::Status::unrelated;
    const auto header = file.peek(jornada720Image::headerBytes);
    if (header.size() != std::min<qint64>(size, jornada720Image::headerBytes) ||
        !jornada720Image::IsCandidate(reinterpret_cast<const uint8_t*>(header.constData()), size_t(size)))
        return jornada720Image::Status::unrelated;
    const auto bytes = file.readAll();
    return jornada720Image::Inspect(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
}

inline constexpr DeviceFirmwareFile5 ipaq210Update{
    "HPImage.bin", ipaq210Nand::imageBytes, ipaq210Nand::firmwareSha256, 0};
inline bool ipaq210UpdateCandidate(QFile& file) {
    return file.size() == qint64(ipaq210Update.bytes) && file.seek(0) &&
           file.peek(8) == QByteArray("\x01\x01\x03\x00HMIT", 8);
}

inline const deviceEmulator::ImageProfile* mdeImage(QFile& file) {
    if (!file.seek(0)) return nullptr;
    const auto prefix = file.peek(7);
    if (!deviceEmulator::IsImageCandidate(reinterpret_cast<const uint8_t*>(prefix.constData()), prefix.size(), file.size()))
        return nullptr;
    const auto data = file.read(deviceEmulator::maxImageSize);
    std::string why;
    return deviceEmulator::Identify(reinterpret_cast<const uint8_t*>(data.constData()), data.size(), why);
}

// An image built for the Device Emulator that has no profile, taken with "Allow unsupported ROMs": its
// other-<hash> id (deviceEmulator::OtherImageId), or empty.
inline QString mdeOtherImage(QFile& file) {
    if (!file.seek(0)) return {};
    const auto prefix = file.peek(7);
    if (!deviceEmulator::IsImageCandidate(reinterpret_cast<const uint8_t*>(prefix.constData()), prefix.size(), file.size()))
        return {};
    const auto data = file.read(deviceEmulator::maxImageSize);
    const auto* bytes = reinterpret_cast<const uint8_t*>(data.constData());
    std::string why;
    if (deviceEmulator::Identify(bytes, data.size(), why) || !deviceEmulator::IsCustomImage(bytes, data.size(), why)) return {};
    return QString::fromStdString(deviceEmulator::OtherImageId(bytes, data.size()));
}

inline constexpr Device h4350Device = static_cast<Device>(deviceTypeH4350);
inline bool isH4350(Device device) { return device == h4350Device; }
inline bool isClieHhe(Device device) {
    const auto* p = deviceProfile5(int(device));
    return p && p->cohort == DeviceCohort5::clieHhe;
}
// Takes one Sony split ROM ZIP, kept as it is.
inline bool isClieSplit(Device device) {
    const auto* p = deviceProfile5(int(device));
    return p && (p->detect == DeviceDetect5::clieHheSplit || deviceTypeIsClieNx5(int(device)));
}

struct ClieArchive {
    Device device{Device::automatic};
    bool supported{false};
    QString error;
};

// The picker asks about the same ZIP on several signals. Hash and inspect it once per file version.
inline ClieArchive clieArchive(QFile& file) {
    if (file.size() > qint64(clieHheFirmware::maxArchiveSize) || !file.seek(0) ||
        file.peek(4) != QByteArray("PK\x03\x04", 4)) return {};
    struct Inspected { QString path; QDateTime modified; qint64 size{}; ClieArchive archive; };
    static thread_local Inspected last;
    const QFileInfo info(file);
    if (last.path == info.absoluteFilePath() && last.modified == info.lastModified() && last.size == file.size())
        return last.archive;
    const auto data = file.readAll();
    clieHheFirmware::SplitRomInfo rom;
    std::string error;
    ClieArchive archive;
    if (clieHheFirmware::Inspect(reinterpret_cast<const uint8_t*>(data.constData()), data.size(), rom, error, true)) {
        switch (rom.model) {
            case clieHheFirmware::Model::ux40: archive.device = Device(deviceTypeClieUX40); break;
            case clieHheFirmware::Model::ux50: archive.device = Device(deviceTypeClieUX50); break;
            case clieHheFirmware::Model::th55: archive.device = Device(deviceTypeClieTH55); break;
            case clieHheFirmware::Model::vz90: archive.device = Device(deviceTypeClieVZ90); break;
            case clieHheFirmware::Model::tj25: archive.device = Device(deviceTypeClieTJ25); break;
            case clieHheFirmware::Model::tj27: archive.device = Device(deviceTypeClieTJ27); break;
            case clieHheFirmware::Model::tj35: archive.device = Device(deviceTypeClieTJ35); break;
            case clieHheFirmware::Model::tj37: archive.device = Device(deviceTypeClieTJ37); break;
            case clieHheFirmware::Model::nx60: archive.device = Device(deviceTypeClieNX60); break;
            case clieHheFirmware::Model::nx70v: archive.device = Device(deviceTypeClieNX70V); break;
            case clieHheFirmware::Model::nx73v: archive.device = Device(deviceTypeClieNX73V); break;
            case clieHheFirmware::Model::nx80v: archive.device = Device(deviceTypeClieNX80V); break;
            case clieHheFirmware::Model::nz90: archive.device = Device(deviceTypeClieNZ90); break;
        }
        archive.supported = rom.supported;
    } else {
        archive.error = QString::fromStdString(error);
    }
    last = {info.absoluteFilePath(), info.lastModified(), file.size(), archive};
    return archive;
}

// What rx5915Image makes of a file. Only files that start like one of its cases are read whole.
inline rx5915Image::Status rx5915Firmware(QFile& file, rx5915Image::Info* info = nullptr) {
    const auto size = file.size();
    if (size < 512 || size > qint64(rx5915Image::maxInputBytes) || !file.seek(0)) return rx5915Image::Status::unrelated;
    const auto head = file.read(rx5915Image::headBytes);
    if (!rx5915Image::IsCandidate(reinterpret_cast<const uint8_t*>(head.constData()), size_t(head.size()), uint64_t(size)) ||
        !file.seek(0))
        return rx5915Image::Status::unrelated;
    const auto bytes = file.readAll();
    return rx5915Image::Inspect(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()), info);
}

inline bool isHp360lx(Device device) { return int(device) == deviceTypeHp360lx; }
inline bool isPsionPro(Device device) { return int(device) == deviceTypePsion5mxPro; }
inline bool isNetBook(Device device) { return int(device) == deviceTypePsionNetBook; }
inline bool isLinda(Device device) { return deviceTypeIsLinda5(int(device)); }
inline bool isNetPad(Device device) { return int(device) == deviceTypePsionNetPad; }
inline bool psionBootSetup(Device device) { return isPsionPro(device) || isNetBook(device); }
inline bool isRita(Device device) {
    const auto* profile = deviceProfile5(int(device));
    return profile && profile->board == DeviceBoard5::rita;
}
inline bool pickerOffers(int type) {
    return deviceProfileSupportsDesktop5(type) || isRita(Device(type));
}
inline const auto devices = [] {
    std::vector<Device> result;
    for (const auto& p : deviceProfiles5)
        if (pickerOffers(p.deviceType)) result.push_back(static_cast<Device>(p.deviceType));
    return result;
}();

inline const DeviceProfile5& profile(Device device);
// The devices of a picker group, oldest release first; the Zodiac 2 follows the Zodiac 1 and the table order breaks any other tie.
inline std::vector<Device> devicesInGroup(DeviceGroup5 group) {
    std::vector<Device> result;
    for (const auto& p : deviceProfiles5)
        if (p.group == group && (pickerOffers(p.deviceType) || p.support == DeviceSupport5::staged))
            result.push_back(static_cast<Device>(p.deviceType));
    std::stable_sort(result.begin(), result.end(), [](Device a, Device b) {
        const auto &pa = *deviceProfile5(int(a)), &pb = *deviceProfile5(int(b));
        return pa.released != pb.released ? pa.released < pb.released
                                           : deviceProfilePickerRank5(int(a)) < deviceProfilePickerRank5(int(b));
    });
    return result;
}

inline const DeviceProfile5& profile(Device device) {
    const auto* p = deviceProfile5(int(device));
    return p ? *p : *deviceProfile5(deviceTypeTX);
}

// The fixed name, like palm-tx; empty for automatic.
inline QString deviceId(Device device) {
    return device == Device::automatic ? QString() : QString::fromLatin1(profile(device).name);
}

// The device for a fixed name; automatic for an empty or unknown one.
inline Device deviceFromId(const QString& id) {
    for (auto device : devices)
        if (id == QLatin1String(profile(device).name)) return device;
    return Device::automatic;
}

inline bool nandBootDevice(Device device) {
    return device != Device::automatic && profile(device).detect == DeviceDetect5::nandBoot;
}

inline bool singleNandDevice(Device device) { return nandBootDevice(device) || isH4350(device) || isMaemo(device); }

inline QString deviceName(Device device) { return QString::fromUtf8(profile(device).displayName); }
inline bool isRx5915(Device device) { return int(device) == deviceTypeRx5915; }
inline bool isZodiac(Device device) {
    return device != Device::automatic && profile(device).board == DeviceBoard5::imx1Zodiac;
}

// The cores take --gdb on the PXA devices and the 68k ones.
inline bool gdbServer(Device device) {
    if (device == Device::automatic) return true;
    const auto board = profile(device).board;
    return board != DeviceBoard5::omap2420NokiaE90 && board != DeviceBoard5::imx1Zodiac &&
           board != DeviceBoard5::s3c2442Rx1950 && !isRx5915(device) && !isCollie(device) &&
           board != DeviceBoard5::s3c2410Z22 && !deviceTypeIsPsionEpoc5(int(device)) && !isHp360lx(device) &&
           !isSibo(device) && !isMde(device) && !isIpaq210(device) && (!isClieSplit(device) || deviceTypeIsClieNx5(int(device))) && !isMaemo(device) &&
           !deviceTypeIsJornada5(int(device));
}

// Which settings a device supports, from the device table.
using Capabilities = DeviceCapabilities5;
inline Capabilities capabilities(Device device) {
    return profile(device).capabilities;
}
// The peripheral rows: a part the device has (shown) and one Frond runs (usable). A part it has that Frond
// doesn't run yet is greyed with hardwareReason().
inline bool has(Device device, DeviceHardware5 part) { return deviceProfileHas5(profile(device), part); }
inline bool runs(Device device, DeviceHardware5 part) {
    if (isRita(device) && part == DeviceHardware5::battery) return true;
    return deviceProfileRuns5(profile(device), part);
}
inline bool isNokiaGeos(Device device) {
    const auto* profile = deviceProfile5(int(device));
    return profile && profile->cohort == DeviceCohort5::communicatorFlash;
}
inline bool isNokiaGeosMmc(Device device) {
    return int(device) == deviceTypeNokia9110 || int(device) == deviceTypeNokia9110i;
}
// A machine that folds shut to a cover screen, which the core's fold command opens and closes.
inline bool folds(Device device) { return device != Device::automatic && deviceTypeIsNokiaCommunicator5(int(device)); }
inline bool splitFirmware(Device device) { return isRita(device) || deviceTypeIsNokiaS80v25(int(device)) || int(device) == deviceTypeNokiaE90; }
// The Network modes a device offers, as the core's network-mode names: none when it has no emulated network,
// Disabled and Virtual Wi-Fi when it is Wi-Fi only (the Palm modes do nothing there), else all of them.
inline const QStringList wifiModes{"open", "wpa2", "wpa", "mixed", "wep"};
inline QStringList wifiSecurityModes(Device device) {
    return frondNet::WifiModels::AccessPoint(int(device)) ? wifiModes : QStringList{};
}
inline bool wifiDriverMode(Device device, const QString& mode) {
    return mode != "open" && !(device == ipaq210Device && (mode == "wpa2" || mode == "wpa"));
}
inline bool secureWifi(Device device) {
    return !wifiSecurityModes(device).isEmpty();
}
inline QString wifiPasswordText(const QString& mode) {
    return mode == "wep" ? QStringLiteral("ASCII key: Frond") : QStringLiteral("Password: FrondWifi");
}
inline QString wifiLabel(const QString& mode) {
    if (mode == "wep") return QStringLiteral("WEP");
    if (mode == "wpa") return QStringLiteral("WPA (TKIP)");
    if (mode == "wpa2") return QStringLiteral("WPA2 (CCMP)");
    if (mode == "mixed") return QStringLiteral("WPA + WPA2");
    return QStringLiteral("Open");
}
inline QString wifiChoice(Device device, const QString& mode) {
    return (wifiDriverMode(device, mode) ? QStringLiteral("Developer ") : QString()) + wifiLabel(mode);
}
inline QStringList networkModes(Device device) {
    // The Tungsten W and Nokia configure their mobile data in the guest.
    if (!runs(device, DeviceHardware5::network) || int(device) == deviceTypePalmTungstenW || folds(device)) return {};
    if (isNokiaGeos(device)) return {"disabled", "internet"};
    const auto& caps = capabilities(device);
    const bool wifiOnly = caps.wifiOnlyNetwork || (deviceProfileHasPalmSdioWifi5(int(device)) && !caps.network);
    QStringList modes{"disabled", "wireless"};
    if (!wifiOnly) modes << "internet" << "connected" << "timeout" << "disconnected";
    return modes;
}
// Blazer 2 on the Treo 180, 180g, 270 and 300 reaches web pages through Frond's SPIN proxy.
inline bool webPages(Device device) {
    const int type = int(device);
    return type == deviceTypeTreo180 || type == deviceTypeTreo180g || type == deviceTypeTreo270 || type == deviceTypeTreo300;
}
inline QString networkModeLabel(const QString& mode) {
    if (mode == "wireless") return QCoreApplication::translate("Network", "Virtual Wi-Fi (Frond)");
    if (mode == "internet") return QCoreApplication::translate("Network", "Internet via host");
    if (mode == "connected") return QCoreApplication::translate("Network", "Simulated echo server");
    if (mode == "timeout") return QCoreApplication::translate("Network", "Simulated connection timeout");
    if (mode == "disconnected") return QCoreApplication::translate("Network", "Simulated disconnection");
    return QCoreApplication::translate("Network", "Disabled");
}
inline QString hardwareReason() { return QString::fromLatin1(deviceHardwareReason5); }
inline QString imageReason() { return QString::fromLatin1(deviceImageReason5); }
// The tooltip of a part's row: the reason when it's greyed, else tip.
inline QString hardwareTip(Device device, DeviceHardware5 part, const QString& tip = {}) {
    if (isH4350(device) && part == DeviceHardware5::usb) return QString::fromLatin1(h4350UsbReason5);
    if (!has(device, part) || runs(device, part)) return tip;
    if (isRita(device) && part == DeviceHardware5::infrared)
        return QCoreApplication::translate("MachineSettings", "Infrared contact beaming is unavailable.");
    if (isRita(device) && part == DeviceHardware5::bluetooth)
        return QCoreApplication::translate("MachineSettings", "Bluetooth contact beaming is unavailable.");
    return hardwareReason();
}
// Palm's infrared keyboard. The Dana, Treo, Psion, HP 360LX and Zaurus use their built-in keyboards.
inline bool infraredKeyboard(Device device) { return runs(device, DeviceHardware5::infraredKeyboard); }
// The Palm Portable Keyboard on the serial port.
inline bool directPpp(Device device) { return device != Device::automatic && deviceProfileDirectPpp5(int(device)); }
inline bool serialKeyboard(Device device) { return frondInput::HostInput(int(device)).serialKeyboard; }

// DragonBall devices run in frond-68k. Their capabilities list all the hardware they have, so
// controls for anything else are hidden rather than greyed.
inline bool runs68k(Device device) { return device != Device::automatic && deviceProfileRuns68k5(int(device)); }
inline bool palmCfModem(Device device) {
    return runs68k(device) && runs(device, DeviceHardware5::compactFlashModem);
}
// A 68k device whose slots take linked card files through frond-68k's sd-, sd2- and ms- commands:
// the Dana's two slots and a VZ Palm's one.
inline bool linkedCards(Device device) {
    return runs68k(device) && (deviceProfileLinkedCards5(profile(device)) || deviceProfileLinkedStick5(profile(device)));
}
// A 68k grey LCD has a contrast setting; a colour one is shown as the guest draws it.
inline bool lcdContrast(Device device) { return runs68k(device) && !deviceProfileColourLcd5(int(device)); }

// Install, the application list and database access use guest calls. Callers also check palmOs.
inline bool guestServices(Device) { return true; }
// Palm OS device profiles use the core's Palm guest services.
inline bool palmOs(Device device) {
    return device == Device::automatic || deviceProfileOs5(profile(device)) == DeviceOs5::palmOs;
}
// Windows CE installs through the SD card.
inline bool installsToCard(Device device) {
    return isH4350(device) || isRx5915(device) || (device != Device::automatic && (profile(device).board == DeviceBoard5::s3c2442Rx1950 || isIpaq210(device)));
}
// A Psion (EPOC): installs .sis files and reaches its C: drive over the PLP link.
inline bool isPsion(Device device) {
    return deviceTypeIsPsionEpoc5(int(device)) || isSibo(device);
}
inline bool psionCaseSwitch(Device device) { return deviceTypeIsPsionEpoc5(int(device)) && !isGeofox(device) && !isNetPad(device); }
// Devices drawn as a whole case (SIBO and the Psions with CF): the core always fits them to its window,
// so Screen only scales the LCD into the same space.
inline bool caseFitsWindow(Device device) { return isSibo(device) || (isPsion(device) && hasCompactFlash(device)); }
inline bool psionLink(Device device) { return deviceTypeIsPsionEpoc5(int(device)) && capabilities(device).serial; }
// Frond Printer on the serial port: the Psions and the HP 360LX's COM1.
inline bool infraredPrinter(Device device) {
    const auto& selected = profile(device);
    if (selected.cohort == DeviceCohort5::communicatorFlash || deviceTypeIsNewton5(int(device)))
        return deviceProfileInfraredPrinter5(selected);
    return !isLinda(device) && !isRita(device);
}
inline bool serialPrinter(Device device) { return psionLink(device) || ((isSibo(device) || isHp360lx(device)) && capabilities(device).serial); }
inline bool headphonesSupported(Device device) {
    return frondAudio::HostAudio(int(device)).headphones;
}
// Windows CE hard reset clears RAM or starts the stock clean boot.
inline bool ceHardReset(Device device) {
    return int(device) == deviceTypeCasioBe300 || installsToCard(device) || isHp360lx(device) || isMde(device) || int(device) == deviceTypeAximX51v ||
           deviceTypeIsJornada5(int(device));
}
// The infrared phone links on Windows CE but its infrared dial-up isn't checked there, so the choice is greyed.
inline bool irPhoneUnchecked(Device device) {
    const int type = int(device);
    return isHp360lx(device) || type == deviceTypeAximX51v || type == deviceTypeH4350 ||
           type == deviceTypeRx1950 || type == deviceTypeHpJornada820;
}
inline bool irPcLink(Device device) {
    return deviceTypeIsJornada5(int(device)) && irPhoneUnchecked(device);
}
// The device's USB is a network link (RNDIS) with no host endpoint: on or off.
inline bool usbNetwork(Device device) {
    return device != Device::automatic && !palmOs(device) && !isA300(device) && !isCollie(device) && !deviceTypeIsJornada5(int(device));
}
// These cores start on Fast and need an explicit Exact override.
inline bool coreDefaultsFast(Device device) {
    return isNokiaGeos(device) || isA300(device) || isCollie(device) || splitFirmware(device) || isZaurus(device) || device == Device::zire31 || nandBootDevice(device) || deviceTypeIsPsionEpoc5(int(device)) ||
           deviceTypeIsPsion5mxFamily5(int(device)) || deviceTypeIsPxaTreo5(int(device)) || isPalmUpdater(device) || int(device) == deviceTypePalmTungstenC || int(device) == deviceTypePalmTungstenT3 || isMde(device) || isH4350(device) || isIpaq210(device) || device == aximX51vDevice || deviceTypeIsPalmOmap15xx5(int(device)) || (isClieSplit(device) && !deviceTypeIsClieNx5(int(device))) || isNokiaN8x0(device) || isRx5915(device);
}
// A 68k device has no JIT to pick and the HP 360LX and Jornadas always run Exact.
inline bool engineChoice(Device device) {
    return !runs68k(device) && !isHp360lx(device) && !deviceTypeIsJornada5(int(device)) && !deviceTypeIsNewton5(int(device)) &&
           profile(device).cohort != DeviceCohort5::magiccapRom;
}

// These devices start on the Fast engine, as they can fall behind Original speed on Exact.
inline bool fastByDefault(Device device) {
    return coreDefaultsFast(device) || device == Device::tx || device == Device::zire72 ||
           device == Device::e2 || int(device) == deviceTypeFrankenE2 || deviceTypeIsClieTg5(int(device)) ||
           (device != Device::automatic && (profile(device).board == DeviceBoard5::imx1Zodiac ||
                                            profile(device).board == DeviceBoard5::s3c2442Rx1950 ||
                                            profile(device).board == DeviceBoard5::windermereRevo));
}
// Whether the file at path is the firmware file by size and SHA-256. The hash of a file is kept by path,
// size and modified time, so checking the 67 MB CEOS.nbf again (each time the dialog validates) is free.
// UI thread only.
inline bool firmwareFileMatches(const QString& path, const DeviceFirmwareFile5& expected) {
    const QFileInfo info(path);
    if (!info.isFile() || info.size() != qint64(expected.bytes)) return false;
    struct Hashed { qint64 size; QDateTime modified; QByteArray sha256; };
    static QHash<QString, Hashed> hashes;
    const QString key = info.absoluteFilePath();
    const QDateTime modified = info.lastModified();
    auto it = hashes.constFind(key);
    if (it == hashes.constEnd() || it->size != info.size() || it->modified != modified) {
        QFile file(path);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file)) return false;
        it = hashes.insert(key, {info.size(), modified, hash.result().toHex()});
    }
    return it->sha256 == QByteArray(expected.sha256);
}

inline bool treoSdUpdater(Device d) {
    return int(d) == deviceTypePalmTreo680 || deviceTypeIsTreo700p5(int(d));
}

inline Device treoArchive(const QString& path) {
    static constexpr struct { DeviceType5 model; DeviceFirmwareFile5 file; } archives[] = {
        {deviceTypePalmTreo680, {"Treo680_2_11_ATT_SDupdater.zip", 19243365, "fc295cd2f8ad48a705731daa54276f7a4b91a7ca80c959ee08a7f1085b23de6f", 0}},
        {deviceTypePalmTreo680, {"Treo680_2_12_ROW_SDupdater.zip", 23895615, "5551f3672b5ba0df8e4bd7a7f2e8d1f08fdb452d77d336cdd7201f67a75cd1ed", 0}},
        {deviceTypePalmTreo700p, {"SprintTreo700pSDUpdate.zip", 17692276, "1c51bd293b8b5e0ecb5f5c9ad66b8ef7faa32543fddfa25d9881b8660452a280", 0}},
        {deviceTypePalmTreo755p, {"Treo755p_1_07_SPNT_SDupdater.zip", 18859886, "801bc93aca64896d463652a6b020452e7f6b02c13804dfc9001cc7b0d944948c", 0}},
        {deviceTypePalmCentro, {"Palm-CentroCDMA.split_.zip", 15647246, "b1534375edbffbb5fa7ea834ae12042617e9f4aaad482262dbd594cc995bea25", 0}},
        {deviceTypePalmCentro, {"Palm-CentroGSM.split_.zip", 15991642, "c67e0202cd7d86b18231c8ac35555487d16ec1a0e3b3d9bfc4c54acb87c749fa", 0}},
    };
    for (const auto& entry : archives)
        if (firmwareFileMatches(path, entry.file)) return Device(entry.model);
    return Device::automatic;
}

inline bool firmwareArchiveMatches(QFile& file, const DeviceFirmwareFile5& expected) {
    constexpr qint64 zipOverhead = 1 << 20;
    if (file.size() > qint64(expected.bytes) + zipOverhead || !file.seek(0) || file.peek(4) != "PK\x03\x04")
        return false;
    auto image = file.readAll();
    ZipfileWalker zip(size_t(image.size()), reinterpret_cast<uint8_t*>(image.data()));
    bool found = false;
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        if (std::strcmp(zip.GetCurrentEntryName(), expected.name)) continue;
        if (found || zip.GetCurrentEntrySize() != expected.bytes) return false;
        const auto* content = zip.GetCurrentEntryContent();
        if (!content || frondSync::Sha256Hex(content, expected.bytes) != expected.sha256) return false;
        found = true;
    }
    return found && zip.GetState() == ZipfileWalker::stateDone;
}

inline bool netBookBootFlash(QFile& file) {
    return firmwareFileMatches(file.fileName(), psionNetBookBootFlash5) ||
           firmwareArchiveMatches(file, psionNetBookBootFlash5);
}

inline QString validatePsionProBoot(const QString& path, bool cardImage) {
    if (path.isEmpty()) return cardImage ? QStringLiteral("Choose a CompactFlash boot card image.")
                                        : QStringLiteral("Choose a Series 5mx Pro OS image (SYS$ROM.BIN).");
    if (!cardImage) {
        if (firmwareFileMatches(path, psion5mxProGermanOs5) || firmwareFileMatches(path, psion5mxProEnglishOs5)) return {};
        return QStringLiteral("Choose an intact Series 5mx Pro 1.05 (319) OS image.");
    }
    QFile file(path);
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly) || !frondSdFile::validClassicSize(file.size()))
        return QStringLiteral("Choose a raw CompactFlash image with 512-byte sectors, up to 2 GiB.");
    const auto header = file.peek(7);
    if (header == "FRONDCF" || header == "FRONDSD")
        return QStringLiteral("Choose a raw CompactFlash image with 512-byte sectors, up to 2 GiB.");
    return {};
}

inline QString validatePsionBoot(Device device, const QString& path, bool cardImage) {
    if (!isNetBook(device) || cardImage) return validatePsionProBoot(path, cardImage);
    QFile file(path);
    if (firmwareFileMatches(path, psionNetBookOs5) ||
        (file.open(QIODevice::ReadOnly) && firmwareArchiveMatches(file, psionNetBookOs5))) return {};
    return QStringLiteral("Choose an intact netBook OS.IMG or nb_450uk.zip (1.05 build 450 UK).");
}

// The rx1950's OS image: HP's CEOS.nbf (by SHA-256), another .nbf that rx1950NandImage can lay out (a header, then
// 512-byte sectors each with 8 bytes of SectorInfo, the logical sector erased or inside the NAND), or neither.
// Kept by path, size and modified time like firmwareFileMatches. UI thread only.
enum class Rx1950Os { unusable, hp, other };
inline Rx1950Os rx1950OsImage(const QString& path) {
    constexpr qint64 header = 0xa5a, sector = 520, maxSectors = (4096 - 21) * 32;
    const QFileInfo info(path);
    if (!info.isFile() || info.size() < header || (info.size() - header) % sector || (info.size() - header) / sector > maxSectors)
        return Rx1950Os::unusable;
    if (firmwareFileMatches(path, rx1950Ceos5)) return Rx1950Os::hp;
    struct Scanned { qint64 size; QDateTime modified; bool ok; };
    static QHash<QString, Scanned> scans;
    const QString key = info.absoluteFilePath();
    auto it = scans.constFind(key);
    if (it == scans.constEnd() || it->size != info.size() || it->modified != info.lastModified()) {
        bool ok = false;
        QFile file(path);
        if (file.open(QIODevice::ReadOnly) && file.seek(header)) {
            ok = true;
            while (ok && !file.atEnd()) {
                const QByteArray chunk = file.read(sector * 2000);
                if (chunk.isEmpty() || chunk.size() % sector) { ok = false; break; }
                for (qint64 at = 0; at < chunk.size(); at += sector) {
                    const auto* p = reinterpret_cast<const uint8_t*>(chunk.constData() + at + 512);
                    const uint32_t logical = p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
                    if (logical != 0xffffffffu && logical >= uint32_t(maxSectors)) { ok = false; break; }
                }
            }
        }
        it = scans.insert(key, {info.size(), info.lastModified(), ok});
    }
    return it->ok ? Rx1950Os::other : Rx1950Os::unusable;
}
inline QString rx1950OsMissing() { return QStringLiteral("Choose the OS image (CEOS.nbf) for the HP iPAQ rx1950."); }
inline QString rx1950OsUnusable() {
    return QStringLiteral("The OS image isn't a usable .nbf (512-byte sectors with SectorInfo). Choose CEOS.nbf or another OS .nbf.");
}
inline QString rx1950OsWarning() { return QStringLiteral("This OS image isn't HP's tested CEOS.nbf, so it may not boot."); }
// A warning for an OS image that isn't HP's, or nothing.
inline QString importWarning(Device device, const QString& nandPath, bool anyFirmware = false) {
    if (anyFirmware || device == Device::automatic || profile(device).board != DeviceBoard5::s3c2442Rx1950 || nandPath.isEmpty()) return {};
    return rx1950OsImage(nandPath) == Rx1950Os::other ? rx1950OsWarning() : QString();
}

// No serial port: left out rather than greyed.
inline bool serialAbsent(Device device) { return !has(device, DeviceHardware5::serial); }
// The connector or cradle has a separate HotSync button on these boards.
inline bool hasHotSyncButton(Device device) { return deviceProfileHasHotSyncButton5(int(device)); }

// A voice or record key the Record button holds down.
inline bool hasVoiceKey(Device device) { return deviceProfileHasVoiceKey5(int(device)); }

// A 68k ROM's big-endian card header, read the way frond-68k reads it before its own full check.
inline Device68kRomInfo5 inspectRom68k(QFile& rom) {
    return deviceProfileInspect68kRom5(rom.size(), [&](uint64_t at, uint8_t* bytes, size_t count) {
        return rom.seek(at) && rom.read(reinterpret_cast<char*>(bytes), count) == qint64(count);
    });
}

// Looks for the Palm card header the way the core does (every 32 KiB) and says
// whether it names an E2 or a Zire 72. 'other' is a header for another device, 'none' no header.
// A Zire 72 NOR has a small card at 0x0 and a big card at 0x20000 to the end, both PalmCard aZ72.
enum class Header { none, e2, e2WrongPlace, zire72, zire72BadLayout, other };
inline DeviceNorInfo5 inspectNor(QFile& nor) {
    return deviceProfileInspectNor5(nor.size(), [&](uint64_t at, uint8_t* bytes, size_t count) {
        return nor.seek(at) && nor.read(reinterpret_cast<char*>(bytes), count) == qint64(count);
    });
}
inline Header norHeader(QFile& nor) {
    const auto info = inspectNor(nor);
    if (!info.profile) return info.hasHeader ? Header::other : Header::none;
    if (info.profile->deviceType == deviceTypeE2) return info.validLayout ? Header::e2 : Header::e2WrongPlace;
    if (info.profile->deviceType == deviceTypeZire72) return info.validLayout ? Header::zire72 : Header::zire72BadLayout;
    return Header::other;
}

inline QString h4350ImageError(QFile& file) {
    H4350Doc::ImageLayout layout;
    const auto* error = H4350Doc::InspectLayout(file.size(), [&](unsigned page, auto& data) {
        return file.seek(qint64(page) * H4350Doc::pageBytes) &&
               file.read(reinterpret_cast<char*>(data.data()), data.size()) == qint64(data.size());
    }, layout);
    return error ? QString::fromLatin1(error) : QString();
}

inline bool z22Nand(QFile& file) {
    return palmZ22NandImage5(file.size(), [&](size_t at, uint8_t* bytes, size_t count) {
        return file.seek(at) && file.read(reinterpret_cast<char*>(bytes), count) == qint64(count);
    });
}

// The Z22 boot signatures at any image size, for the unsupported setting.
inline bool z22NandHeader(QFile& file) {
    return file.size() >= qint64(palmZ22NandHeaderBytes5) && palmZ22NandHeader5([&](size_t at, uint8_t* bytes, size_t count) {
        return file.seek(at) && file.read(reinterpret_cast<char*>(bytes), count) == qint64(count);
    });
}

// An EPOC ROM image's kind from its header (deviceProfileEpocRom5).
inline DeviceEpocRom5 epocRom(QFile& rom) {
    const qint64 size = rom.size();
    if (size == qint64(psionSeries5RomBytes5)) {
        if (!rom.seek(0)) return DeviceEpocRom5::none;
        const auto header = rom.read(psionSeries5HeaderBytes5);
        constexpr auto nameBytes = sizeof(psionSeries5RomName5) - 1;
        if (!rom.seek(psionSeries5NameOffset5)) return DeviceEpocRom5::none;
        const auto name145 = rom.read(nameBytes);
        if (!rom.seek(psionSeries5EarlyNameOffset5)) return DeviceEpocRom5::none;
        const auto name113 = rom.read(nameBytes);
        if (header.size() != psionSeries5HeaderBytes5 || name145.size() != nameBytes || name113.size() != nameBytes)
            return DeviceEpocRom5::none;
        const auto kind = deviceProfilePsionSeries5Rom5(reinterpret_cast<const uint8_t*>(header.constData()),
                                                       reinterpret_cast<const uint8_t*>(name145.constData()),
                                                       reinterpret_cast<const uint8_t*>(name113.constData()));
        if (kind == DeviceEpocRom5::series5Early && firmwareFileMatches(rom.fileName(), psionSeries5Build113Firmware5))
            return DeviceEpocRom5::series5EarlyRepaired;
        return kind;
    }
    if (netBookBootFlash(rom)) return DeviceEpocRom5::netBook;
    if (size == (4 << 20) + 0x100 && rom.seek(0)) {
        const auto image = rom.readAll();
        if (image.size() == size)
            return deviceProfileEpocRom5(reinterpret_cast<const uint8_t*>(image.constData()), size_t(size));
        return DeviceEpocRom5::none;
    }
    if (size == qint64(psionNetPad247Updater5.bytes))
        return firmwareFileMatches(rom.fileName(), psionNetPad247Updater5) ? DeviceEpocRom5::netPad247 : DeviceEpocRom5::none;
    const bool bootFlash = size == qint64(psion5mxProBootFlash5.bytes);
    if (!bootFlash && size != (8 << 20) && size != (12 << 20) && size != (16 << 20) &&
        size != qint64(psion5mxBuild254RomBytes5))
        return DeviceEpocRom5::none;
    if (!rom.seek(0)) return DeviceEpocRom5::none;
    const qint64 headerBytes = bootFlash ? psion5mxProBootHeaderBytes5 : size == (8 << 20) ? osarisHeaderBytes5 : 0x94;
    const QByteArray header = rom.read(headerBytes);
    if (size == qint64(psionNetPadFirmware5.bytes) && header.size() == headerBytes &&
        deviceProfilePsionNetPadHeader5(reinterpret_cast<const uint8_t*>(header.constData()), size_t(header.size())))
        return firmwareFileMatches(rom.fileName(), psionNetPadFirmware5) ? DeviceEpocRom5::netPad : DeviceEpocRom5::none;
    if (size == qint64(psionNetPad247Flash5.bytes) && header.size() == headerBytes &&
        deviceProfilePsionNetPad247Header5(reinterpret_cast<const uint8_t*>(header.constData()), size_t(header.size())))
        return firmwareFileMatches(rom.fileName(), psionNetPad247Flash5) ? DeviceEpocRom5::netPad247 : DeviceEpocRom5::none;
    if ((size == (12 << 20) || size == (16 << 20)) && header.left(4) == QByteArray::fromHex("3e0000ea") &&
        header.mid(12, 4) == QByteArray::fromHex("80ffbf00")) {
        if (!rom.seek(0)) return DeviceEpocRom5::none;
        const auto image = rom.readAll();
        return image.size() == size
            ? deviceProfileEpocRom5(reinterpret_cast<const uint8_t*>(image.constData()), size_t(size))
            : DeviceEpocRom5::none;
    }
    return header.size() == headerBytes ? deviceProfileEpocRom5(reinterpret_cast<const uint8_t*>(header.constData()), size_t(size))
                                        : DeviceEpocRom5::none;
}

// "a" or "an" for a device name in a sentence.
inline QString aOrAn(const QString& name) {
    return name.startsWith(QLatin1String("HP")) || (!name.isEmpty() && QStringLiteral("AEIOUaeiou").contains(name[0])) ? QStringLiteral("an")
                                                                                                                         : QStringLiteral("a");
}

// "Allow unsupported ROMs": with allowed on, a ROM that fails the identity checks is taken once a device is chosen.
// used says one was; the caller shows warning() and the machine gets the any-firmware marker.
struct Unsupported {
    bool allowed{false};
    bool used{false};
    // True when the identity error can be let through.
    bool tolerate() {
        if (allowed) used = true;
        return allowed;
    }
};
inline QString unsupportedWarning() { return QStringLiteral("Frond doesn't recognize this ROM. It may not start."); }

// Check a Psion ROM against the chosen machine.
inline QString validateEpocRom(Device device, DeviceEpocRom5 rom, const QString& nandPath, Unsupported* unsupported = nullptr) {
    const auto name = deviceName(device);
    if (rom == DeviceEpocRom5::series5Early) return QStringLiteral("This Series 5 build 113 dump can't start. Its loader code is damaged and Frond only repairs the supported dump.");
    if (rom == DeviceEpocRom5::series7Patch)
        return QStringLiteral("This is a Series 7 updater. Choose a Series 7 ROM image.");
    if (rom == DeviceEpocRom5::none && isNetPad(device))
        return QStringLiteral("Choose the German netPad 1.40(174) ROM or English 1.75(247) updater.");
    if (rom == DeviceEpocRom5::none && isNetBook(device))
        return QStringLiteral("Choose the netBook v011 boot flash (nb_bl_v011.bin or netbook.zip).");
    if (rom == DeviceEpocRom5::none) return QStringLiteral("This file isn't a %1 ROM image. Choose another file.").arg(name);
    if (!deviceProfileTakesEpocRom5(int(device), rom) &&
        !(device != Device(deviceTypePsionNetPad) && !deviceTypeIsPsionThera5(int(device)) &&
          rom != DeviceEpocRom5::series5mxPro && rom != DeviceEpocRom5::series7 &&
          rom != DeviceEpocRom5::netBook && rom != DeviceEpocRom5::netPad && rom != DeviceEpocRom5::netPad247 &&
          unsupported && unsupported->tolerate())) {
        if (rom == DeviceEpocRom5::revo)
            return QStringLiteral("This is a Psion Revo ROM image. Choose Psion Revo or Psion Revo Plus.");
        if (rom == DeviceEpocRom5::osaris)
            return QStringLiteral("This is an Oregon Osaris ROM image. Choose Oregon Osaris.");
        const auto required = deviceName(static_cast<Device>(deviceProfileEpocDevice5(rom)));
        if (rom == DeviceEpocRom5::series5mxPro || rom == DeviceEpocRom5::netBook)
            return QStringLiteral("This bootloader is for the %1. Choose %1.").arg(required);
        return QStringLiteral("This is %1 %2 ROM image. Choose %2.").arg(aOrAn(required), required);
    }
    if (!nandPath.isEmpty()) return QStringLiteral("The %1 has no NAND. Leave the NAND image empty.").arg(name);
    return {};
}

inline bool hp360lxRom(QFile& rom) {
    if (rom.size() != qint64(HpLx::romBytes) && rom.size() != qint64(HpLx::dumpBytes)) return false;
    if (!rom.seek(0)) return false;
    const auto bytes = rom.readAll();
    return bytes.size() == rom.size() &&
           HpLx::firmwareSize(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
}

inline DeviceType5 siboRom(QFile& rom) {
    if ((rom.size() != qint64(siboRomBytes5) && rom.size() != qint64(siboRomBytes5 / 2) &&
         rom.size() != qint64(siboRomBytes5 / 4)) || !rom.seek(0)) return deviceTypeInvalid;
    const auto data = rom.readAll();
    const auto* image = sibo::detectFirmware(reinterpret_cast<const uint8_t*>(data.constData()), size_t(data.size()));
    return image ? image->type : deviceTypeInvalid;
}

// A ROM of the chosen SIBO model's size with a V30 reset jump, for "Allow unsupported ROMs".
inline bool siboLayout(Device device, QFile& rom) {
    if (!isSibo(device) || rom.size() != qint64(profile(device).norSize) || !rom.seek(0)) return false;
    const auto data = rom.readAll();
    return sibo::romLayout(DeviceType5(int(device)), reinterpret_cast<const uint8_t*>(data.constData()), size_t(data.size()));
}

inline newtonImage::Result detectNewton(QFile& rom) {
    if (rom.size() < 4 || rom.size() > qint64(newtonImage::maxInputBytes) || !rom.seek(0)) return {};
    auto bytes = rom.readAll();
    return newtonImage::Inspect(reinterpret_cast<uint8_t*>(bytes.data()), size_t(bytes.size()));
}

inline magiccapImage::Result magiccapRom(QFile& rom) {
    if (!rom.seek(0)) return {magiccapImage::Status::unrelated};
    const auto header = rom.peek(magiccapImage::headerBytes);
    if (header.size() != magiccapImage::headerBytes ||
        !magiccapImage::IsCandidate(reinterpret_cast<const uint8_t*>(header.constData()), size_t(rom.size())))
        return {magiccapImage::Status::unrelated};
    const auto bytes = rom.readAll();
    if (bytes.size() != rom.size()) return {magiccapImage::Status::unrelated};
    return magiccapImage::Inspect(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
}

inline std::optional<communicatorImage::Image> communicatorPieces(const QString& path) {
    const QFileInfo first(path);
    if (first.suffix() != "001" || first.size() != qint64(communicatorImage::pieceBytes[0])) return std::nullopt;
    std::array<communicatorImage::Bytes, 3> pieces;
    auto base = first.absoluteFilePath();
    base.chop(3);
    for (size_t i = 0; i < pieces.size(); ++i) {
        QFile file(base + QStringLiteral("00%1").arg(i + 1));
        const auto size = qint64(communicatorImage::pieceBytes[i]);
        if (!file.open(QIODevice::ReadOnly) || file.size() != size)
            return communicatorImage::Image{{communicatorImage::Status::invalidPieces}, {}, {}};
        const auto bytes = file.read(size);
        if (bytes.size() != size)
            return communicatorImage::Image{{communicatorImage::Status::invalidPieces}, {}, {}};
        pieces[i].assign(bytes.begin(), bytes.end());
    }
    return communicatorImage::importPieces(pieces);
}

inline communicatorImage::Detection communicatorRom(QFile& rom) {
    if (auto split = communicatorPieces(rom.fileName())) return split->detection;
    const auto size = rom.size();
    if (size != qint64(communicatorImage::osFlashBytes) && size != 4030464 && size != 984120 && size != 65608)
        return {};
    if (!rom.seek(0)) return {};
    const auto bytes = rom.read(size);
    if (bytes.size() != size) return {};
    return communicatorImage::inspect(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(size));
}

inline bool a300Stock(QFile& nor) {
    if (nor.size() != qint64(a300Firmware::updaterBytes) && nor.size() != qint64(a300Firmware::norBytes)) return false;
    if (!nor.seek(0) || nor.peek(4) != QByteArray("\xfe\x03\x00\xea", 4)) return false;
    const auto bytes = nor.readAll();
    return bytes.size() == nor.size() &&
           a300Firmware::IsStock(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
}

inline Device lindaImage(QFile& nor) {
    using namespace nokia9210Firmware;
    const auto size = nor.size();
    if ((size != packedSize(Model::nokia9210) && size != packedSize(Model::nokia9210i)) ||
        !nor.peek(4).endsWith(char(0xea))) return Device::automatic;
    const auto bytes = nor.peek(size);
    if (bytes.size() != size) return Device::automatic;
    const auto model = identify(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
    if (model == Model::nokia9210) return Device(deviceTypeNokia9210);
    if (model == Model::nokia9210i) return Device(deviceTypeNokia9210i);
    return Device::automatic;
}

inline Device detectDevice(const QString& norPath) {
    if (QFileInfo(norPath).size() == 16384 && be300Image::acceptsFiles(norPath.toStdString()))
        return Device(deviceTypeCasioBe300);
    if (auto model = treoArchive(norPath); model != Device::automatic) return model;
    QFile nor(norPath);
    if (!QFileInfo(norPath).isFile() || !nor.open(QIODevice::ReadOnly)) return Device::automatic;
    if (const auto linda = lindaImage(nor); isLinda(linda))
        return pickerOffers(int(linda)) ? linda : Device::automatic;
    if (const auto updater = palmUpdater(nor); updater.device != Device::automatic)
        return pickerOffers(int(updater.device)) ? updater.device : Device::automatic;
    if (a300Stock(nor))
        return static_cast<Device>(deviceTypeA300);
    if (rx5915Firmware(nor) == rx5915Image::Status::accepted) return static_cast<Device>(deviceTypeRx5915);
    if (const auto newton = detectNewton(nor); newton.bootable(true))
        return static_cast<Device>(newton.device);
    const auto communicator = communicatorRom(nor);
    if (communicator.status == communicatorImage::Status::accepted &&
        profile(static_cast<Device>(communicator.device)).frontend.available)
        return static_cast<Device>(communicator.device);
    if (communicator.status != communicatorImage::Status::unrelated) return Device::automatic;
    const auto magiccap = magiccapRom(nor);
    if (magiccap.status != magiccapImage::Status::unrelated) {
        if (magiccap.status == magiccapImage::Status::accepted ||
            magiccap.status == magiccapImage::Status::otherFirmware)
            return static_cast<Device>(magiccap.device);
        return Device::automatic;
    }
    switch (p900Image::DetectCore(norPath.toStdU16String())) {
        case p900Image::Model::p800: return Device(deviceTypeSonyEricssonP800);
        case p900Image::Model::p900: return Device(deviceTypeSonyEricssonP900);
        case p900Image::Model::p910: return Device(deviceTypeSonyEricssonP910);
        case p900Image::Model::unknown: break;
    }
    if (nor.size() <= qint64(nokiaS80Image::maxFlashFileBytes) &&
        nor.seek(0) && nor.peek(1) == QByteArray(1, char(0xa2))) {
        const auto bytes = nor.readAll();
        const auto model = nokiaS80Image::DetectCore(std::string_view(bytes.constData(), bytes.size()));
        if (model == nokiaS80Image::Model::nokia9300 && pickerOffers(deviceTypeNokia9300))
            return Device(deviceTypeNokia9300);
        if (model == nokiaS80Image::Model::nokia9500 && pickerOffers(deviceTypeNokia9500))
            return Device(deviceTypeNokia9500);
        if (model == nokiaS80Image::Model::nokia9300i && pickerOffers(deviceTypeNokia9300i))
            return Device(deviceTypeNokia9300i);
    }
    // Any of the E90's three files does, as they can be picked in any order.
    if (pickerOffers(deviceTypeNokiaE90) && nor.size() <= qint64(nokiaE90Image::maxFlashFileBytes) &&
        nor.seek(0) && nor.peek(1) == QByteArray(1, char(0xb2))) {
        const auto bytes = nor.readAll();
        if (nokiaE90Image::LooksLikePart(std::string_view(bytes.constData(), bytes.size()))) return Device(deviceTypeNokiaE90);
    }
    if (nokiaN900Nand(nor)) return static_cast<Device>(deviceTypeNokiaN900);
    if (const auto n8x0 = nokiaN8x0Nand(nor); n8x0 != Device::automatic) return n8x0;
    if (nokia770Nand(nor)) return nokia770Device;
    const auto axim = aximX51vImage(nor);
    if (axim == x51vImage::Status::accepted || axim == x51vImage::Status::otherFirmware) return aximX51vDevice;
    if (jornada820Firmware(nor) == jornada820Image::Status::accepted) return jornada820Device;
    const auto jornada = jornadaImage(nor);
    if (jornada == jornada720Image::Status::accepted || jornada == jornada720Image::Status::otherFirmware)
        return jornada720Device;
    if (const auto archive = clieArchive(nor); pickerOffers(int(archive.device))) return archive.device;
    if (pickerOffers(deviceTypeIpaq210) && ipaq210UpdateCandidate(nor)) return ipaq210Device;
    if (mdeImage(nor) || !mdeOtherImage(nor).isEmpty()) return mdeDevice;
    if (pickerOffers(deviceTypeH4350) && h4350ImageError(nor).isEmpty()) return h4350Device;
    if (deviceProfile5(deviceTypePalmZ22)->frontend.available && z22Nand(nor)) return Device::z22;
    if (const auto sibo = siboRom(nor); sibo != deviceTypeInvalid && pickerOffers(sibo)) return static_cast<Device>(sibo);
    if (pickerOffers(deviceTypeHp360lx) && hp360lxRom(nor)) return static_cast<Device>(deviceTypeHp360lx);
    if (const auto epoc = deviceProfileEpocDevice5(epocRom(nor)); epoc != deviceTypeInvalid)
        return pickerOffers(epoc) ? static_cast<Device>(epoc) : Device::automatic;
    const auto info = inspectNor(nor);
    if (info.profile && info.profile->frontend.available) return static_cast<Device>(info.profile->deviceType);
    const auto rom68k = inspectRom68k(nor);
    if (rom68k.profile && rom68k.profile->frontend.available) return static_cast<Device>(rom68k.profile->deviceType);
    if (!rom68k.upstream.model.empty()) return Device::automatic;
    for (auto device : devices) {
        const auto& p = profile(device);
        if (p.detect == DeviceDetect5::norSize && size_t(nor.size()) == p.norSize) return device;
    }
    return Device::automatic;
}

// A 68k device takes one ROM file and no NAND. The header check only; frond-68k checks the rest.
inline QString validateRom68k(Device device, QFile& rom, const QString& nandPath, Unsupported* unsupported = nullptr) {
    const auto info = inspectRom68k(rom);
    const auto name = deviceName(device);
    if (!info.hasHeader) return QStringLiteral("This file isn't a %1 ROM.").arg(name);
    if (info.visorPlatinumRom) return QStringLiteral("Choose an original Handspring Visor ROM or a full Visor Platinum dump.");
    const bool tolerated = (!info.profile || !deviceProfileTakes68kRom5(profile(device), info)) && unsupported && unsupported->tolerate();
    if (!info.profile && !tolerated) return QStringLiteral("This ROM isn't one the %1 can run. To try it anyway, turn on Allow unsupported ROMs in Settings.").arg(name);
    // The Dana Wireless runs the Dana's ROM, and the EZ devices share ROMs the header can't tell apart.
    if (!tolerated && !deviceProfileTakes68kRom5(profile(device), info))
        return QStringLiteral("This is %1 %2 ROM. Choose %2.").arg(aOrAn(QString::fromUtf8(info.profile->displayName)), QString::fromUtf8(info.profile->displayName));
    if (!nandPath.isEmpty()) return QStringLiteral("The %1 has no NAND. Leave the NAND image empty.").arg(name);
    return {};
}

inline QString palmUpdaterChoose(Device device) {
    return device == lifeDriveDevice ? QStringLiteral("Choose Palm's LifeDrive 2.0 updater, the ZIP or the EXE.")
                                     : QStringLiteral("Choose Palm's Tungsten T5 1.1 updater, the ZIP or the EXE.");
}

// Readability, geometry and which device the NOR header names; no boot claim.
// A chosen device is never swapped for another one. 'resolved' gets the device to start.
// With anyFirmware on, the rx1950 takes any NOR of HP's size, and an empty one reuses storedNorPath.
inline QString validateFiles(Device chosen, const QString& norPicked, const QString& nandPath, Device* resolved = nullptr,
                             bool anyFirmware = false, const QString& storedNorPath = {}, Unsupported* unsupported = nullptr) {
    if (isTreo(chosen)) {
        if (!treoPair(norPicked, nandPath) && !(treoPair(norPicked, nandPath, true) && unsupported && unsupported->tolerate()))
            return QStringLiteral("Choose a Palm Treo 650 GSM 1.20 or Sprint 1.12 updater.");
        if (resolved) *resolved = chosen;
        return {};
    }
    const bool anyRx1950 = anyFirmware && chosen != Device::automatic && profile(chosen).board == DeviceBoard5::s3c2442Rx1950;
    if (anyRx1950 && norPicked.isEmpty() && !QFileInfo(storedNorPath).isFile())
        return QStringLiteral("Choose a NOR image (CEBL.nbf). There's no earlier one to reuse.");
    const QString norPath = anyRx1950 && norPicked.isEmpty() ? storedNorPath : norPicked;
    QFile nor(norPath);
    if (!QFileInfo(norPath).isFile() || !nor.open(QIODevice::ReadOnly))
        return isPsionPro(chosen) ? QStringLiteral("Choose the Series 5mx Pro v1.09 bootloader image.")
                 : nandBootDevice(chosen) ? QStringLiteral("Choose a readable Palm Z22 NAND image.")
                 : isIpaq210(chosen) ? QStringLiteral("Choose HPImage.bin for the HP iPAQ 210.")
                 : isRx5915(chosen) ? QStringLiteral("Choose the DSK1 dump of the HP iPAQ rx5915.")
                 : isPalmUpdater(chosen) ? palmUpdaterChoose(chosen)
                                      : QStringLiteral("Choose a readable firmware file.");
    if (const auto linda = lindaImage(nor); isLinda(chosen) || isLinda(linda)) {
        if (!isLinda(linda)) return QStringLiteral("Choose a packed NOR image for %1.").arg(deviceName(chosen));
        if ((chosen != Device::automatic && chosen != linda) || !pickerOffers(int(linda)))
            return QStringLiteral("This is a %1 NOR image.").arg(deviceName(linda));
        if (!nandPath.isEmpty()) return QStringLiteral("Choose just the packed NOR image.");
        if (resolved) *resolved = linda;
        return {};
    }
    if (int(chosen) == deviceTypeCasioBe300 ||
        (chosen == Device::automatic && nor.size() == 16384 && be300Image::acceptsFiles(norPath.toStdString()))) {
        if (nandPath.isEmpty() || !be300Image::acceptsFiles(norPath.toStdString(), nandPath.toStdString()))
            return QStringLiteral("Choose the BE-300 boot ROM and Windows CE 3.0 NAND image.");
        if (resolved) *resolved = Device(deviceTypeCasioBe300);
        return {};
    }
    const auto model = treoArchive(norPath);
    if (model != Device::automatic || treoSdUpdater(chosen) || int(chosen) == deviceTypePalmCentro) {
        if (model == Device::automatic || (chosen != Device::automatic && chosen != model))
            return int(chosen) == deviceTypePalmCentro ? QStringLiteral("Choose a Palm Centro split ROM ZIP.")
                : QStringLiteral("Choose the Palm SD updater ZIP for %1.").arg(deviceName(chosen));
        if (int(model) == deviceTypePalmCentro) {
            if (int(treoArchive(nandPath)) != deviceTypePalmTreo680)
                return QStringLiteral("Choose the Treo 680 SD updater ZIP for the Centro loaders.");
        } else if (!nandPath.isEmpty()) return QStringLiteral("Choose only the SD updater ZIP.");
        if (resolved) *resolved = model;
        return {};
    }
    const auto updater = palmUpdater(nor, isPalmUpdater(chosen));
    if (isPalmUpdater(chosen) || updater.device != Device::automatic) {
        if (updater.device == Device::automatic) return palmUpdaterChoose(chosen);
        if (chosen != Device::automatic && chosen != updater.device)
            return QStringLiteral("This firmware is for the %1. Choose %1.").arg(deviceName(updater.device));
        if (!pickerOffers(int(updater.device)))
            return QStringLiteral("The %1 isn't available yet.").arg(deviceName(updater.device));
        if (!nandPath.isEmpty()) return QStringLiteral("The %1 takes one firmware updater.").arg(deviceName(updater.device));
        if (!updater.stock && !(unsupported && unsupported->tolerate()))
            return QStringLiteral("This firmware updater needs Allow unsupported ROMs in Settings.");
        if (resolved) *resolved = updater.device;
        return {};
    }
    const bool a300Image = a300Stock(nor);
    if (isA300(chosen) || a300Image) {
        if (chosen != Device::automatic && !isA300(chosen))
            return QStringLiteral("This firmware is for the Sharp Zaurus SL-A300.");
        if (!a300Image) return QStringLiteral("Choose the stock SL-A300 all.nb0 for Sharp 1.10, 1.20 or 1.50.");
        if (!nandPath.isEmpty()) return QStringLiteral("The Sharp Zaurus SL-A300 takes one NOR image.");
        if (resolved) *resolved = static_cast<Device>(deviceTypeA300);
        return {};
    }
    rx5915Image::Info rx5915;
    const auto rx5915Status = rx5915Firmware(nor, &rx5915);
    if (rx5915Status == rx5915Image::Status::accepted && (chosen == Device::automatic || isRx5915(chosen))) {
        if (!nandPath.isEmpty()) return QStringLiteral("The HP iPAQ rx5915 takes one firmware image.");
        if (resolved) *resolved = static_cast<Device>(deviceTypeRx5915);
        return {};
    }
    if (isRx5915(chosen) || rx5915Status == rx5915Image::Status::accepted ||
        (rx5915Status == rx5915Image::Status::userStore && chosen == Device::automatic))
        return QString::fromStdString(rx5915Image::Message(rx5915Status, rx5915));
    const auto newton = detectNewton(nor);
    if (newton.bootable(anyFirmware || (unsupported && unsupported->allowed))) {
        if (chosen != Device::automatic && int(chosen) != newton.device)
            return QStringLiteral("This Newton firmware is for a different model.");
        if (!nandPath.isEmpty()) return QStringLiteral("Choose a single Newton firmware image for this model.");
        if (newton.otherFirmware() && unsupported) unsupported->tolerate();
        if (resolved) *resolved = static_cast<Device>(newton.device);
        return {};
    }
    if (newton.status != newtonImage::Status::unrelated || deviceTypeIsNewton5(int(chosen)))
        return QString::fromUtf8(newtonImage::Error(newton.status));
    if (const auto* message = p900Image::StagedImportError(norPath.toStdU16String(), false, isRita(chosen)))
        return QString::fromUtf8(message);
    const auto communicator = communicatorRom(nor);
    if (isNokiaGeos(chosen) || communicator.status != communicatorImage::Status::unrelated) {
        if (communicator.status != communicatorImage::Status::accepted)
            return QString::fromUtf8(communicatorImage::error(communicator.status));
        const auto detected = static_cast<Device>(communicator.device);
        if (!isNokiaGeos(detected) || !profile(detected).frontend.available)
            return QStringLiteral("The %1 isn't supported yet.").arg(deviceName(detected));
        if (chosen != Device::automatic && chosen != detected)
            return QStringLiteral("This firmware is for the %1.").arg(deviceName(detected));
        if (!nandPath.isEmpty()) return QStringLiteral("Choose one Nokia Communicator PDA flash image.");
        if (resolved) *resolved = detected;
        return {};
    }
    const auto magiccap = magiccapRom(nor);
    if (magiccap.status != magiccapImage::Status::unrelated) {
        using magiccapImage::Status;
        if (magiccap.status != Status::accepted &&
            (magiccap.status != Status::otherFirmware || !anyFirmware))
            return QString::fromUtf8(magiccapImage::Error(magiccap.status));
        const auto detected = static_cast<Device>(magiccap.device);
        if (chosen != Device::automatic && chosen != detected)
            return QStringLiteral("This firmware is for the %1.").arg(deviceName(detected));
        if (!nandPath.isEmpty()) return QStringLiteral("Magic Cap takes one firmware image.");
        if (magiccap.status == Status::otherFirmware && unsupported && !unsupported->tolerate())
            return QString::fromUtf8(magiccapImage::Error(magiccap.status));
        if (resolved) *resolved = detected;
        return {};
    }
    if (chosen != Device::automatic && profile(chosen).cohort == DeviceCohort5::magiccapRom)
        return QStringLiteral("Choose a known Magic Cap ROM.");
    const auto axim = aximX51vImage(nor);
    if (chosen == aximX51vDevice || axim == x51vImage::Status::accepted ||
        axim == x51vImage::Status::otherFirmware || axim == x51vImage::Status::updater) {
        if (axim == x51vImage::Status::updater)
            return QString::fromUtf8(x51vImage::Error(axim));
        if (chosen != Device::automatic && chosen != aximX51vDevice)
            return QStringLiteral("This firmware is for the Dell Axim X51v.");
        if (axim == x51vImage::Status::otherFirmware && !(anyFirmware && (!unsupported || unsupported->tolerate())))
            return QStringLiteral("This Axim X51v image needs Allow unsupported ROMs in Settings.");
        if (axim != x51vImage::Status::accepted && axim != x51vImage::Status::otherFirmware)
            return QString::fromUtf8(x51vImage::Error(axim));
        if (!nandPath.isEmpty()) return QStringLiteral("The Dell Axim X51v takes one firmware image.");
        if (resolved) *resolved = aximX51vDevice;
        return {};
    }
    const auto jornada820 = jornada820Firmware(nor);
    if (chosen == jornada820Device || jornada820 != jornada820Image::Status::unrelated) {
        if (jornada820 == jornada820Image::Status::unrelated && jornadaImage(nor) == jornada720Image::Status::jornada820Zip)
            return QString::fromUtf8(jornada820Image::zipError);
        if (jornada820 != jornada820Image::Status::accepted)
            return QString::fromUtf8(jornada820Image::Error(jornada820));
        if (chosen != Device::automatic && chosen != jornada820Device)
            return QStringLiteral("This firmware is for the HP Jornada 820.");
        if (!pickerOffers(int(jornada820Device))) return QStringLiteral("The HP Jornada 820 isn't available yet.");
        if (!nandPath.isEmpty()) return QStringLiteral("The HP Jornada 820 takes one firmware image.");
        if (resolved) *resolved = jornada820Device;
        return {};
    }
    const auto jornada = jornadaImage(nor);
    const bool chosenJornada = chosen != Device::automatic && profile(chosen).detect == DeviceDetect5::jornada720Rom;
    if (chosenJornada || jornada != jornada720Image::Status::unrelated) {
        const bool otherJornada = jornada == jornada720Image::Status::otherFirmware;
        if (jornada != jornada720Image::Status::accepted && !otherJornada)
            return QString::fromUtf8(jornada720Image::Error(jornada));
        if (!chosenJornada && chosen != Device::automatic)
            return QStringLiteral("This firmware is for the HP Jornada 720/728.");
        const auto target = chosenJornada ? chosen : jornada720Device;
        if (!pickerOffers(int(target))) return QStringLiteral("The HP Jornada 720/728 isn't available yet.");
        if (!nandPath.isEmpty()) return QStringLiteral("The HP Jornada 720/728 takes one firmware image.");
        if (otherJornada && !(anyFirmware && (!unsupported || unsupported->tolerate())))
            return QStringLiteral("This HP Jornada 720/728 image needs Allow unsupported ROMs in Settings.");
        if (resolved) *resolved = target;
        return {};
    }
    const auto clie = clieArchive(nor);
    if (isClieSplit(chosen) || clie.device != Device::automatic) {
        if (clie.device == Device::automatic)
            return clie.error.isEmpty() ? QStringLiteral("Choose the Sony CLIÉ split ROM ZIP archive.") : clie.error;
        if (chosen != Device::automatic && chosen != clie.device)
            return QStringLiteral("This firmware is for the %1. Choose %1.").arg(deviceName(clie.device));
        if (!pickerOffers(int(clie.device)))
            return QStringLiteral("The %1 isn't available yet.").arg(deviceName(clie.device));
        if (!nandPath.isEmpty()) return QStringLiteral("The %1 takes one firmware archive.").arg(deviceName(clie.device));
        if (!clie.supported && !(anyFirmware && (!unsupported || unsupported->tolerate())))
            return QStringLiteral("This firmware archive needs Allow unsupported ROMs in Settings.");
        if (resolved) *resolved = clie.device;
        return {};
    }
    const bool hpUpdate = ipaq210UpdateCandidate(nor);
    if (hpUpdate || isIpaq210(chosen)) {
        if (chosen != Device::automatic && !isIpaq210(chosen))
            return QStringLiteral("This is an HP iPAQ 210 update. Choose HP iPAQ 210.");
        if (!hpUpdate) {
            if (nor.peek(6) == QByteArray("Rar!\x1a\x07", 6))
                return QStringLiteral("Extract HPImage.bin from the iPAQ 210 firmware archive first.");
            return QStringLiteral("Choose HPImage.bin from the HP iPAQ 210 firmware archive.");
        }
        if (!firmwareFileMatches(norPath, ipaq210Update))
            return QStringLiteral("HPImage.bin doesn't match the supported HP iPAQ 210 update.");
        if (!nandPath.isEmpty()) return QStringLiteral("The HP iPAQ 210 takes one firmware image.");
        if (resolved) *resolved = ipaq210Device;
        return {};
    }
    const auto* mde = mdeImage(nor);
    const bool otherMde = !mde && !mdeOtherImage(nor).isEmpty();
    if (mde || otherMde || isMde(chosen)) {
        if (!mde && !(otherMde && unsupported && unsupported->tolerate()))
            return QStringLiteral("Choose a supported Microsoft Device Emulator image.");
        if (chosen != Device::automatic && !isMde(chosen))
            return QStringLiteral("This is a Microsoft Device Emulator image.");
        if (!nandPath.isEmpty()) return QStringLiteral("Microsoft Device Emulator takes one image.");
        if (resolved) *resolved = mdeDevice;
        return {};
    }
    if (isH4350(chosen) || nor.size() == qint64(H4350Doc::rawBytes)) {
        const auto error = h4350ImageError(nor);
        if (isH4350(chosen) && !error.isEmpty()) return error;
        if (error.isEmpty()) {
            if (chosen != Device::automatic && !isH4350(chosen))
                return QStringLiteral("This is an HP iPAQ h4350 DiskOnChip image. Choose HP iPAQ h4350.");
            if (!nandPath.isEmpty()) return QStringLiteral("The HP iPAQ h4350 takes one DiskOnChip image.");
            if (resolved) *resolved = h4350Device;
            return {};
        }
    }
    if (isNokiaN900(chosen) || nokiaN900Nand(nor))
        return QStringLiteral("Prepare the Nokia N900 machine with frond --prepare-n900, then use Import machine.");
    const auto n8x0 = nokiaN8x0Nand(nor);
    if (n8x0 != Device::automatic || isNokiaN8x0(chosen)) {
        if (n8x0 == Device::automatic) return QStringLiteral("Choose the Nokia N800 or N810 onenand.bin made by tools/nokia-n8x0-import.py.");
        if (chosen != Device::automatic && chosen != n8x0)
            return QStringLiteral("This firmware is for %1. Choose %1.").arg(deviceName(n8x0));
        if (!nandPath.isEmpty()) return QStringLiteral("The Nokia N800 and N810 take one OneNAND image.");
        if (resolved) *resolved = n8x0;
        return {};
    }
    const bool nokia = nokia770Nand(nor);
    if (nokia || isNokia770(chosen)) {
        if (!nokia) return QStringLiteral("Choose the Nokia 770 nand.bin made by tools/nokia-770-import.py.");
        if (chosen != Device::automatic && !isNokia770(chosen))
            return QStringLiteral("This is a Nokia 770 NAND image. Choose Nokia 770.");
        if (!nandPath.isEmpty()) return QStringLiteral("The Nokia 770 takes one NAND image.");
        if (resolved) *resolved = nokia770Device;
        return {};
    }
    const bool bootNand = z22Nand(nor);
    if (bootNand || nandBootDevice(chosen)) {
        if (bootNand && !deviceProfile5(deviceTypePalmZ22)->frontend.available)
            return QStringLiteral("The Palm Z22 isn't available yet.");
        if (chosen != Device::automatic && chosen != Device::z22)
            return QStringLiteral("This is a Palm Z22 NAND image. Choose Palm Z22.");
        // An unsupported Z22 NAND still needs the raw size with spare bytes.
        // An unsupported Z22 NAND takes any size that holds the boot headers (the core pads or cuts it), or the raw size without them.
        if (!bootNand && !(chosen == Device::z22 && (nor.size() == qint64(palmZ22NandBytes5) || z22NandHeader(nor)) && unsupported && unsupported->tolerate()))
            return QStringLiteral("Choose a raw 34,603,008-byte Palm Z22 NAND image with spare bytes.");
        if (!nandPath.isEmpty()) return QStringLiteral("The Palm Z22 takes one NAND image.");
        if (resolved) *resolved = Device::z22;
        return {};
    }
    const auto sibo = siboRom(nor);
    if (sibo != deviceTypeInvalid || isSibo(chosen)) {
        // An unsupported ROM still needs the chosen model's size and reset jump.
        const bool known = sibo != deviceTypeInvalid && (chosen == Device::automatic || chosen == static_cast<Device>(sibo));
        const bool other = !known && siboLayout(chosen, nor) && unsupported && unsupported->tolerate();
        if (sibo == deviceTypeInvalid && !other) return QStringLiteral("Choose a supported stock Psion SIBO ROM.");
        const auto device = other ? chosen : static_cast<Device>(sibo);
        if (chosen != Device::automatic && chosen != device)
            return QStringLiteral("This is a %1 ROM. Choose %1.").arg(deviceName(device));
        if (!nandPath.isEmpty()) return QStringLiteral("This machine takes one ROM image.");
        if (resolved) *resolved = device;
        return {};
    }
    const bool hpRom = hp360lxRom(nor);
    if (hpRom || isHp360lx(chosen)) {
        const auto hp = static_cast<Device>(deviceTypeHp360lx);
        // An unsupported image still needs the ROM's or the flash dump's size.
        if (!hpRom && !(isHp360lx(chosen) && HpLx::layoutSize(size_t(nor.size())) && unsupported && unsupported->tolerate()))
            return QStringLiteral("Choose a stock Windows CE 2.0 ROM or a full HP 360LX flash dump.");
        if (!pickerOffers(deviceTypeHp360lx)) return QStringLiteral("The HP 360LX isn't available yet.");
        if (chosen != Device::automatic && chosen != hp)
            return QStringLiteral("This is an HP 360LX ROM. Choose HP 360LX.");
        if (!nandPath.isEmpty()) return QStringLiteral("The HP 360LX takes one ROM image.");
        if (resolved) *resolved = hp;
        return {};
    }
    const auto header = norHeader(nor);
    const auto detected = inspectNor(nor).profile;
    constexpr auto collie = static_cast<Device>(deviceTypeZaurusCollie);
    const bool collieImage = detected && detected->deviceType == deviceTypeZaurusCollie;
    if (collieImage || isCollie(chosen)) {
        if (!collieImage) return QStringLiteral("Choose a complete 16 MiB Sharp SL-5500 NOR image.");
        if (chosen != Device::automatic && chosen != collie)
            return QStringLiteral("This firmware is for the Sharp Zaurus SL-5500.");
        if (!pickerOffers(deviceTypeZaurusCollie))
            return QStringLiteral("The Sharp Zaurus SL-5500 isn't available yet.");
        if (!nandPath.isEmpty()) return QStringLiteral("The Sharp Zaurus SL-5500 takes one firmware image.");
        if (resolved) *resolved = collie;
        return {};
    }
    if (detected && !detected->frontend.available)
        return QStringLiteral("The %1 isn't supported yet. Choose another device.").arg(QString::fromUtf8(detected->displayName));
    const auto epoc = epocRom(nor);
    if (epoc == DeviceEpocRom5::series5Early || epoc == DeviceEpocRom5::series7Patch)
        return validateEpocRom(chosen, epoc, nandPath);
    Device device = chosen;
    if (device == Device::automatic) {
        device = detectDevice(norPath);
        if (device == Device::automatic)
            return QStringLiteral("Frond can't tell which device this firmware is for. Choose the device.");
    }
    if (isClieSplit(device)) return QStringLiteral("Choose the Sony CLIÉ split ROM ZIP archive.");
    if (profile(device).board == DeviceBoard5::s3c2442Rx1950) {
        if (nandPath.isEmpty()) return rx1950OsMissing();
        if (anyFirmware && QFileInfo(norPath).size() != qint64(rx1950Cebl5.bytes))
            return QStringLiteral("The NOR image must be a 264,794-byte CEBL.nbf.");
        if (!anyFirmware && !firmwareFileMatches(norPath, rx1950Cebl5))
            return QStringLiteral("The NOR image must be CEBL.nbf from HP's WM5 ROM 1.01.00 ENG.");
        if (rx1950OsImage(nandPath) == Rx1950Os::unusable) return rx1950OsUnusable();
        if (resolved) *resolved = device;
        return {};
    }
    if (runs68k(device)) {
        const auto error = validateRom68k(device, nor, nandPath, unsupported);
        if (error.isEmpty() && resolved) *resolved = device;
        return error;
    }
    if (isPsion(device) || epoc != DeviceEpocRom5::none) {
        const auto error = validateEpocRom(device, epoc, nandPath, isPsion(device) && !isPsionPro(device) ? unsupported : nullptr);
        if (isPsionPro(device) && (epoc == DeviceEpocRom5::none ||
                                   (error.isEmpty() && !firmwareFileMatches(norPath, psion5mxProBootFlash5))))
            return QStringLiteral("Choose the Series 5mx Pro v1.09 bootloader image.");
        if (!error.isEmpty()) return error;
        if (resolved) *resolved = device;
        return {};
    }
    if (const auto rom68k = inspectRom68k(nor); rom68k.profile && rom68k.profile->frontend.available)
        return QStringLiteral("This is %1 %2 ROM. Choose %2.").arg(aOrAn(QString::fromUtf8(rom68k.profile->displayName)), QString::fromUtf8(rom68k.profile->displayName));
    // The identity checks below stop at an unsupported ROM when the setting allows it; sizes and layout still apply.
    auto identity = [&](bool bad) { return bad && !(unsupported && chosen != Device::automatic && unsupported->tolerate()); };
    if (device == Device::tx && identity(header == Header::e2 || header == Header::e2WrongPlace))
        return QStringLiteral("This is a Tungsten E2 NOR image. Choose Tungsten E2.");
    if (identity(device != Device::zire72 && (header == Header::zire72 || header == Header::zire72BadLayout)))
        return QStringLiteral("This is a Zire 72 NOR image. Choose Zire 72.");
    if (device == Device::zire72 && size_t(nor.size()) != profile(device).norSize)
        return QStringLiteral("Choose a 14,942,208-byte NOR image for the Zire 72.");
    if (device == Device::zire72 && identity(header != Header::zire72))
        return header == Header::zire72BadLayout ? QStringLiteral("This Zire 72 NOR image doesn't have a small card at 0x0 and a big card at 0x20000.")
               : header == Header::none ? QStringLiteral("This NOR image has no Zire 72 header. Check the device choice.")
                                        : QStringLiteral("This NOR image is not for a Zire 72.");
    if (device == Device::zire72 && !nandPath.isEmpty())
        return QStringLiteral("The Zire 72 has no NAND. Leave the NAND image empty.");
    if (device == Device::e2 && header != Header::e2) {
        const auto other = inspectNor(nor).profile;
        if (other && other != &profile(device) && other->deviceType != deviceTypeZire72 && identity(true))
            return QStringLiteral("This is %1 %2 NOR image. Choose %2.").arg(aOrAn(QString::fromUtf8(other->displayName)), QString::fromUtf8(other->displayName));
    }
    if (device == Device::e2 && identity(header != Header::e2))
        return header == Header::e2WrongPlace ? QStringLiteral("This E2 NOR image doesn't have its header at 0x20000.")
               : header == Header::other ? QStringLiteral("This NOR image is not for a Tungsten E2.")
                                         : QStringLiteral("This NOR image has no Tungsten E2 header. Check the device choice.");
    const auto info = inspectNor(nor);
    const auto& selected = profile(device);
    const bool takesRom = info.profile && deviceProfileTakesArmRom5(selected.deviceType, info.profile->deviceType);
    if (isTungstenSlider(device) && (!takesRom || !info.validLayout))
        return QStringLiteral("Choose the stock %1 split ROM ZIP.").arg(deviceName(device));
    if (info.profile && !takesRom && info.profile->deviceType != deviceTypeE2 &&
        info.profile->deviceType != deviceTypeZire72 && identity(true))
        return QStringLiteral("This is %1 %2 NOR image. Choose %2.").arg(aOrAn(QString::fromUtf8(info.profile->displayName)), QString::fromUtf8(info.profile->displayName));
    if (device != Device::tx && device != Device::e2 && device != Device::zire72) {
        if (info.profile && !takesRom && identity(true))
            return QStringLiteral("This is %1 %2 NOR image. Choose %2.").arg(aOrAn(QString::fromUtf8(info.profile->displayName)), QString::fromUtf8(info.profile->displayName));
        if (selected.detect == DeviceDetect5::cardHeader && !takesRom && identity(true))
            return QStringLiteral("This NOR image has no %1 header.").arg(deviceName(device));
        if (!info.validLayout) return QStringLiteral("This %1 NOR image has an invalid card layout.").arg(deviceName(device));
        if (!selected.nandSize && !nandPath.isEmpty()) return QStringLiteral("This device has no NAND. Leave the NAND image empty.");
    }
    const auto* profile = &frondFirmware::profile(device);
    const bool nandGiven = !nandPath.isEmpty();
    QFile nand(nandPath);
    if (frondImages::layout(int(device)).nand == frondImages::Companion::Required || nandGiven) {
        if (!QFileInfo(nandPath).isFile() || !nand.open(QIODevice::ReadOnly))
            return device == Device::tx ? QStringLiteral("Choose readable NOR and NAND firmware files for the Palm TX.")
                                        : QStringLiteral("Choose a readable NAND file, or leave it empty.");
    }
    if (nandGiven && z22Nand(nand)) return QStringLiteral("This NAND image is for the Palm Z22.");
    if (nandGiven && h4350ImageError(nand).isEmpty())
        return QStringLiteral("This DiskOnChip image is for the HP iPAQ h4350.");
    if (deviceProfileValidateFirmware5(profile->deviceType, nor.size(), nandGiven ? nand.size() : profile->nandSize,
                                       false, nandGiven, info.variant) != DeviceFirmwareError5::none)
        return device == Device::tx ? QStringLiteral("Choose a 16 MiB NOR image and a 132 MiB raw NAND image for the Palm TX.")
               : device == Device::zire72 ? QStringLiteral("Choose a 14,942,208-byte NOR image for the Zire 72.")
                                    : device != Device::e2 ? QStringLiteral("The firmware sizes do not match %1.").arg(deviceName(device))
                                    : nor.size() != qint64(info.variant ? info.variant->norSize : profile->norSize)
                                          ? QStringLiteral("Choose an 8 MiB NOR image or a supported de-NVFS image for the Tungsten E2.")
                                          : QStringLiteral("The Tungsten E2 NAND image must be a raw 34,603,008-byte file, or empty.");
    if (resolved) *resolved = device;
    return {};
}

inline QString validateTxFiles(const QString& norPath, const QString& nandPath) {
    return validateFiles(Device::tx, norPath, nandPath);
}
}
#endif
