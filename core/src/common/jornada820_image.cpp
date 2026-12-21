#include "jornada820_image.h"

#include <cstring>
#include <string_view>

namespace jornada820Image {
namespace {

constexpr uint32_t kernelBase = 0x80000000;
constexpr size_t romHdrPointer = 0x389b8;
constexpr size_t romHdrOffset = 0xef0818;
constexpr size_t romHdrBytes = 84;
constexpr size_t moduleEntryBytes = 32;
constexpr size_t fileEntryBytes = 28;

uint32_t read32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

bool matchesWideAscii(const uint8_t* data, std::string_view text) {
    for (const char c : text) {
        if (data[0] != static_cast<uint8_t>(c) || data[1]) return false;
        data += 2;
    }
    return true;
}

}  // namespace

bool IsCandidate(const uint8_t* header, size_t size) {
    return header && size >= headerBytes && read32(header) == 0xea0003fe &&
           read32(header + 0x40) == 0x216f031d;
}

Status Inspect(const uint8_t* data, size_t size, std::vector<uint8_t>* mapped) {
    if (mapped) mapped->clear();
    if (!IsCandidate(data, size)) return Status::unrelated;
    if (size != romBytes) return Status::wrongSize;

    const auto* hdr = data + romHdrOffset;
    const uint32_t modules = read32(hdr + 16);
    const uint32_t files = read32(hdr + 48);
    const size_t tocBytes = romBytes - romHdrOffset - romHdrBytes;
    if (read32(data + romHdrPointer) != kernelBase + romHdrOffset ||
        read32(hdr + 8) != kernelBase || read32(hdr + 12) != kernelBase + romBytes ||
        !modules || modules > tocBytes / moduleEntryBytes ||
        files > (tocBytes - modules * moduleEntryBytes) / fileEntryBytes)
        return Status::invalid;

    const uint32_t nkName = read32(hdr + romHdrBytes + 16);
    constexpr std::string_view name{"nk.exe\0", 7};
    if (nkName < kernelBase || nkName - kernelBase > romBytes - name.size() ||
        std::memcmp(data + (nkName - kernelBase), name.data(), name.size()) != 0 ||
        !matchesWideAscii(data + 0x38fa0, "HP, Jornada 820,, 8262, USEnglish, SAA") ||
        !matchesWideAscii(data + 0x37f46, "Aug 13 1998"))
        return Status::invalid;

    if (mapped) {
        mapped->assign(data, data + size);
        mapped->resize(mappedBytes, 0xff);
    }
    return Status::accepted;
}

const char* Error(Status status) {
    switch (status) {
        case Status::unrelated: return "Choose the stock English HP Jornada 820 ROM dump.";
        case Status::wrongSize: return "The HP Jornada 820 ROM dump needs to be 15,680,824 bytes.";
        case Status::invalid: return "The file doesn't match the stock English HP Jornada 820 ROM.";
        case Status::accepted: return "";
    }
    return "";
}

}  // namespace jornada820Image
