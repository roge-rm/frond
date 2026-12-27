#pragma once
#include "SessionStore.h"
#include "FirmwareInput.h"
#include <QCryptographicHash>
#include <zlib.h>

namespace frondAudio {
// Read only the compressed metadata and NOR prefix, with fixed-size buffers and bounded input.
// Calls take(bytes, count) with the session's NOR in order; false when the session has none. metadata, if given,
// gets the session's metadata records.
template <class Take> inline bool sessionNorStream(const QString& path, Take take, QByteArray* metadata = nullptr) {
    const auto frond = QFileInfo(path).isDir() ? frondSessions::sessionFrondIn(path) : path;
    const auto header = frondSessions::readHeader(frond);
    if (!frondSessions::openable(header)) return false;
    QFile file(frond);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(48)) return false;
    quint64 skip = 0, left = 0;
    if (header.version >= 7) {
        const auto sizes = file.read(40);
        if (sizes.size() != 40) return false;
        auto size64 = [&](int offset) {
            quint64 n = 0;
            for (int i = 0; i < 8; ++i) n |= quint64(uchar(sizes[offset + i])) << (8 * i);
            return n;
        };
        skip = size64(0); left = size64(8);
        const auto count = file.read(4);
        if (count.size() != 4) return false;
        const quint32 media = quint32(uchar(count[0])) | (quint32(uchar(count[1])) << 8) |
                              (quint32(uchar(count[2])) << 16) | (quint32(uchar(count[3])) << 24);
        const qint64 descriptorSize = header.version >= 8 ? 100 : 92;
        if (media && !file.seek(file.pos() + qint64(media) * descriptorSize)) return false;
    } else {
        const auto sizes = file.read(24);
        if (sizes.size() != 24) return false;
        auto sizeAt = [&](int offset) {
            return quint32(uchar(sizes[offset])) | (quint32(uchar(sizes[offset + 1])) << 8) |
                   (quint32(uchar(sizes[offset + 2])) << 16) | (quint32(uchar(sizes[offset + 3])) << 24);
        };
        skip = sizeAt(0); left = sizeAt(4);
    }
    const auto& profile = frondFirmware::profile(frondFirmware::deviceFromId(header.device));
    if (skip > (1u << 20) || !deviceProfileNorSizeSupported5(profile.deviceType, left) || !left) return false;
    quint64 inputLeft = 2 * (skip + left) + 65536;
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) return false;
    char input[65536], output[65536];
    bool valid = true;
    while (left && valid) {
        if (!stream.avail_in) {
            const auto count = file.read(input, qint64(std::min<quint64>(sizeof(input), inputLeft)));
            if (count <= 0) { valid = false; break; }
            inputLeft -= quint64(count);
            stream.next_in = reinterpret_cast<Bytef*>(input); stream.avail_in = uInt(count);
        }
        stream.next_out = reinterpret_cast<Bytef*>(output);
        stream.avail_out = uInt(std::min<quint64>(sizeof(output), skip + left));
        const auto capacity = stream.avail_out;
        const auto before = stream.avail_in;
        const auto status = inflate(&stream, Z_NO_FLUSH);
        const quint64 count = capacity - stream.avail_out;
        const auto skipped = std::min(skip, count); skip -= skipped;
        if (metadata && skipped) metadata->append(output, qsizetype(skipped));
        const auto used = std::min(left, count - skipped);
        if (used) take(output + skipped, qsizetype(used));
        left -= used;
        valid = (status == Z_OK || status == Z_STREAM_END) &&
                (count || stream.avail_in != before) && (status != Z_STREAM_END || !left);
    }
    inflateEnd(&stream);
    return valid && !left;
}
inline const deviceEmulator::ImageProfile* sessionMdeImage(const QString& path) {
    QCryptographicHash digest(QCryptographicHash::Sha256);
    if (!sessionNorStream(path, [&](const char* data, qsizetype n) {
        digest.addData(QByteArrayView(data, n));
    })) return nullptr;
    return deviceEmulator::FindImageByHash(digest.result().toHex().toStdString());
}

inline QByteArray sessionNorMd5(const QString& path) {
    QCryptographicHash digest(QCryptographicHash::Md5);
    if (!sessionNorStream(path, [&](const char* data, qsizetype n) { digest.addData(QByteArrayView(data, n)); })) return {};
    return digest.result().toHex();
}
inline QByteArray sessionNor(const QString& path) {
    QByteArray nor;
    if (!sessionNorStream(path, [&](const char* data, qsizetype n) { nor.append(data, n); })) return {};
    return nor;
}

inline bool emateDiagnostics(frondFirmware::Device device, const QString& session, const QString& nor) {
    if (int(device) != deviceTypeEmate300) return false;
    if (session.isEmpty()) {
        QFile file(nor);
        return file.open(QIODevice::ReadOnly) && frondFirmware::detectNewton(file).otherFirmware();
    }
    QByteArray metadata;
    return sessionNorStream(session, [](const char*, qsizetype) {}, &metadata) &&
           metadata.split('\n').contains("any-firmware");
}

// The rx5915's Language setting as a saved session has it ("rom-language english", core MachineSession.h), or empty for
// the ROM's own.
inline QString romLanguage(frondFirmware::Device device, const QString& session) {
    if (!frondFirmware::isRx5915(device) || session.isEmpty()) return {};
    QByteArray metadata;
    const bool english = sessionNorStream(session, [](const char*, qsizetype) {}, &metadata) &&
                         metadata.split('\n').contains("rom-language english");
    return english ? QStringLiteral("english") : QString();
}

// The Treo firmware a saved session runs: Unknown for a machine made on other firmware (its "any-firmware" record,
// core MachineSession.h), even with a stock IPL; old sessions without the record go by the IPL.
inline treo650Firmware::Variant sessionTreoVariant(const QString& path) {
    QByteArray nor, metadata;
    if (!sessionNorStream(path, [&](const char* data, qsizetype n) { nor.append(data, n); }, &metadata)) return {};
    if (metadata.split('\n').contains("any-firmware")) return treo650Firmware::Variant::Unknown;
    return frondFirmware::treoIpl(nor);
}

inline QByteArray norMd5(frondFirmware::Device device, const QString& session, const QString& nor) {
    if (device == frondFirmware::Device::automatic) return {};
    if (!session.isEmpty()) return sessionNorMd5(session);
    QFile file(nor);
    if (!deviceProfileNorSizeSupported5(int(device), QFileInfo(nor).size()) || !file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash digest(QCryptographicHash::Md5);
    if (!digest.addData(&file)) return {};
    return digest.result().toHex();
}
inline bool matchesNor(frondFirmware::Device device, const QString& session, const QString& nor,
                       const QByteArray& expected) {
    return !expected.isEmpty() && norMd5(device, session, nor) == expected;
}
inline bool qualified(frondFirmware::Device device, const QString& session, const QString& nor) {
    const auto& profile = frondFirmware::profile(device);
    if (device == frondFirmware::deviceFromId("sony-clie-tg50") || !profile.capabilities.fastAudio) return false;
    const auto md5 = norMd5(device, session, nor);
    if (md5.isEmpty()) return false;
    if (md5 == profile.frontend.fastAudioNorMd5) return true;
    for (const auto& variant : deviceFirmwareVariants5)
        if (int(variant.deviceType) == int(device) && md5 == variant.fastAudioNorMd5) return true;
    return false;
}
// Machines whose core refuses both low-latency options, so the setting isn't shown for them.
inline bool lowLatencyRefused(frondFirmware::Device device) {
    if (device == frondFirmware::Device::automatic) return false;
    const auto board = frondFirmware::profile(device).board;
    return board == DeviceBoard5::imx1Zodiac || board == DeviceBoard5::imx1ClieTj || board == DeviceBoard5::s3c2410Z22 ||
           deviceTypeIsPalmOmap15xx5(int(device));
}
// ARM devices use the preview on qualified firmware, otherwise the queue limits only.
inline bool lowLatencyAvailable(frondFirmware::Device device) {
    if (device == frondFirmware::Device::automatic || lowLatencyRefused(device)) return false;
    const auto board = frondFirmware::profile(device).board;
    const auto caps = frondFirmware::capabilities(device);
    return caps.sound && (deviceProfileRunnerEligible5(int(device)) || board == DeviceBoard5::s3c2442Rx1950 ||
                          board == DeviceBoard5::s3c2442Rx5915 ||
                          board == DeviceBoard5::pxa270Spitz || board == DeviceBoard5::pxa255H4350 ||
                          board == DeviceBoard5::pxa310Ipaq210);
}
inline QString lowLatencyOption(frondFirmware::Device device, const QString& session, const QString& nor) {
    if (!lowLatencyAvailable(device)) return {};
    return qualified(device, session, nor) ? QStringLiteral("--fast-audio") : QStringLiteral("--low-latency-queue");
}

// Whether the machine's firmware takes the Power button: the de-NVFS E2 image doesn't, and the core
// drops the key. A saved machine is told by the NOR it holds, a new one by the NOR file's layout.
inline bool powerButtonSupported(frondFirmware::Device device, const QString& session, const QString& nor) {
    if (frondFirmware::isRita(device) || int(device) == deviceTypeNewtonMp2000 || int(device) == deviceTypeNewtonMp2100) return false;
    bool hasVariant = false;
    for (const auto& variant : deviceFirmwareVariants5) hasVariant = hasVariant || (int(variant.deviceType) == int(device) && variant.disableSleep);
    if (!hasVariant) return true;
    if (!session.isEmpty()) {
        const auto bytes = sessionNor(session);
        const auto info = deviceProfileInspectNor5(uint64_t(bytes.size()), [&](uint64_t at, uint8_t* out, size_t count) {
            if (at > uint64_t(bytes.size()) || count > uint64_t(bytes.size()) - at) return false;
            std::memcpy(out, bytes.constData() + at, count);
            return true;
        });
        return !(info.variant && info.variant->disableSleep);
    }
    QFile file(nor);
    if (!file.open(QIODevice::ReadOnly)) return true;
    const auto info = frondFirmware::inspectNor(file);
    return !(info.variant && info.variant->disableSleep);
}
}
