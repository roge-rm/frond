#include "jornada720_image.h"

#include <array>
#include <cstring>
#include <string_view>

#include "ZipfileWalker.h"
#include "jornada820_image.h"

namespace jornada720Image {
namespace {

constexpr uint32_t kernelBase = 0x80000000;
constexpr uint32_t stockRomHdr = 0x81666f4c;
constexpr size_t romHdrBytes = 84;
constexpr size_t moduleEntryBytes = 32;
constexpr size_t fileEntryBytes = 28;
constexpr std::string_view zipMagic{"PK\x03\x04", 4};
template <size_t N>
constexpr auto wideAscii(const char (&text)[N]) {
    std::array<char, 2 * (N - 1)> encoded{};
    for (size_t i = 0; i < N - 1; ++i) encoded[i * 2] = text[i];
    return encoded;
}

constexpr auto model720 = wideAscii("HP, Jornada 720,,");
constexpr auto model820 = wideAscii("HP, Jornada 820,,");
constexpr auto model680 = wideAscii("HP,Jornada 680,,");
constexpr auto stockVersion = wideAscii(" 9546, USEnglish, SAA\0");
constexpr auto stockDate = wideAscii("May  5 2000");

uint32_t read32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

template <size_t N>
constexpr std::string_view bytes(const std::array<char, N>& s) {
    return {s.data(), s.size()};
}

bool isZip(const uint8_t* data, size_t size) {
    return size >= zipMagic.size() && std::memcmp(data, zipMagic.data(), zipMagic.size()) == 0;
}

bool hasCeHeader(const uint8_t* data, size_t size) {
    return size >= headerBytes && std::memcmp(data + 0x40, "ECEC", 4) == 0;
}

Status inspectRaw(const uint8_t* data, size_t size, bool allowOther) {
    if (!IsCandidate(data, size)) return Status::unrelated;
    const std::string_view image(reinterpret_cast<const char*>(data), size);
    if (image.find(bytes(model820)) != image.npos) return Status::jornada820;
    if (image.find(bytes(model680)) != image.npos) return Status::jornada680;
    if (!hasCeHeader(data, size)) return Status::unrelated;

    const auto model = image.find(bytes(model720));
    const uint32_t hdrAddress = read32(data + 0x44);
    if (size != flashBytes)
        return model != image.npos || hdrAddress == stockRomHdr ? Status::wrongSize : Status::unrelated;
    if (model == image.npos) return Status::unrelated;

    if (hdrAddress < kernelBase + headerBytes || hdrAddress - kernelBase > size - romHdrBytes ||
        hdrAddress % 4 || (read32(data) >> 24) != 0xea)
        return Status::invalid;
    const size_t hdrOffset = hdrAddress - kernelBase;
    const auto* hdr = data + hdrOffset;
    const uint32_t end = read32(hdr + 12);
    const auto modules = read32(hdr + 16);
    const auto files = read32(hdr + 48);
    if (read32(hdr + 8) != kernelBase || end < hdrAddress + romHdrBytes || end - kernelBase > size ||
        hdr[68] != 0xc0 || hdr[69] != 0x01 || !modules)
        return Status::invalid;
    const size_t tocBytes = end - hdrAddress - romHdrBytes;
    if (modules > tocBytes / moduleEntryBytes || files > (tocBytes - modules * moduleEntryBytes) / fileEntryBytes)
        return Status::invalid;
    const auto nkName = read32(hdr + romHdrBytes + 16);
    constexpr std::string_view kernelName{"nk.exe\0", 7};
    const auto xip = image.substr(0, end - kernelBase);
    if (nkName < kernelBase || nkName > end - kernelName.size() ||
        xip.substr(nkName - kernelBase, kernelName.size()) != kernelName || model >= xip.size() ||
        xip.size() - model < bytes(model720).size())
        return Status::invalid;

    const size_t version = model + bytes(model720).size();
    if (allowOther || (hdrAddress == stockRomHdr && xip.substr(version, bytes(stockVersion).size()) == bytes(stockVersion) &&
                       xip.find(bytes(stockDate)) != xip.npos))
        return Status::accepted;
    return Status::otherFirmware;
}

Status inspectZip(const uint8_t* data, size_t size, bool allowOther, std::vector<uint8_t>* flash) {
    ZipfileWalker zip(size, const_cast<uint8_t*>(data));
    if (zip.GetState() == ZipfileWalker::stateError || zip.GetTotalEntries() > 8) return Status::unrelated;
    Status status = Status::unrelated;
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        const size_t memberBytes = zip.GetCurrentEntrySize();
        if (memberBytes < headerBytes || memberBytes > maxInputBytes) continue;
        const auto* entry = zip.GetCurrentEntryContent();
        if (!entry) continue;
        const auto result = inspectRaw(entry, memberBytes, allowOther);
        if (result == Status::unrelated) continue;
        if (status != Status::unrelated) {
            if (flash) flash->clear();
            return Status::invalid;
        }
        status = result == Status::jornada820 ? Status::jornada820Zip : result;
        if (status == Status::accepted && flash) flash->assign(entry, entry + memberBytes);
    }
    return status;
}

}  // namespace

bool IsCandidate(const uint8_t* header, size_t size) {
    if (!header || size > maxInputBytes) return false;
    // The 820 image predates the ECEC marker, so it is told by its own header words.
    return isZip(header, size) || hasCeHeader(header, size) || jornada820Image::IsCandidate(header, size);
}

Status Inspect(const uint8_t* data, size_t size, bool allowOther, std::vector<uint8_t>* flash) {
    if (flash) flash->clear();
    if (!IsCandidate(data, size)) return Status::unrelated;
    return isZip(data, size) ? inspectZip(data, size, allowOther, flash) : inspectRaw(data, size, allowOther);
}

const char* Error(Status status) {
    switch (status) {
        case Status::invalid: return "The HP Jornada 720/728 ROM header is damaged or the ZIP contains conflicting images.";
        case Status::wrongSize: return "The HP Jornada 720/728 needs the full 32 MiB flash image.";
        case Status::jornada680: return "This firmware is for the HP Jornada 680.";
        case Status::jornada820: return "This firmware is for the HP Jornada 820.";
        case Status::otherFirmware: return "This HP Jornada 720/728 image needs Allow other firmware.";
        case Status::unrelated: return "Choose an HP Jornada 720/728 flash image (.bin or ZIP).";
        case Status::jornada820Zip: return jornada820Image::zipError;
        case Status::accepted: return "";
    }
    return "";
}

}  // namespace jornada720Image
