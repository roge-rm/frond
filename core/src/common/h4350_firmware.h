#ifndef FROND_H4350_FIRMWARE_H
#define FROND_H4350_FIRMWARE_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace H4350Doc {
constexpr unsigned sectorBytes = 512;
constexpr unsigned spareBytes = 16;
constexpr unsigned pageBytes = 2 * (sectorBytes + spareBytes);
constexpr unsigned pagesPerUnit = 32;
constexpr unsigned units = 1024;
constexpr unsigned dataBytes = units * pagesPerUnit * 2 * sectorBytes;
constexpr unsigned rawBytes = units * pagesPerUnit * pageBytes;
constexpr unsigned iplBytes = 1024;
constexpr unsigned kernelBytes = 0x00180000;
constexpr unsigned mediaUnit = 3;
constexpr unsigned legacyMediaUnit = 1;
constexpr unsigned bootFirst = 4;  // The h4350 IPL starts its BDK scan at page 0x80.

struct ImageLayout {
    unsigned kernelFirstPage{};
    bool directKernel{};
};

inline uint32_t imageWord(const uint8_t* at) {
    return uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24;
}

// Reads the first 1,024 bytes of each requested dual page.
template <typename Read>
const char* InspectLayout(size_t size, Read read, ImageLayout& layout) {
    if (size != rawBytes) return "Choose the raw DiskOnChip image made by tools/ipaq-h4350-import.py.";
    std::array<uint8_t, iplBytes> page;
    if (!read(0, page)) return "Could not read the h4350 DOC IPL";
    const bool direct = std::all_of(page.begin(), page.end(), [](uint8_t value) { return value == 0xff; });
    if (!read(mediaUnit * pagesPerUnit, page)) return "Could not read the h4350 DOC partition header";
    const auto* header = page.data();
    const bool legacy = std::memcmp(header, "BNAND", 6) != 0;
    if (legacy && !read(legacyMediaUnit * pagesPerUnit, page)) return "Could not read the h4350 DOC partition header";
    if (std::memcmp(header, "BNAND", 6) || imageWord(header + 12) != 1 || imageWord(header + 16) != 2)
        return "Invalid h4350 DOC partition header";

    const unsigned firstBootUnit = imageWord(header + 40);
    if (!direct && (legacy || firstBootUnit < bootFirst))
        return "Regenerate this cold-boot DOC image with tools/ipaq-h4350-import.py and your IPL and bootloader";

    const auto* partition = header + 64;
    const unsigned virtualUnits = imageWord(partition);
    const unsigned firstUnit = imageWord(partition + 4);
    const unsigned lastUnit = imageWord(partition + 8);
    if (firstUnit <= mediaUnit || lastUnit < firstUnit || lastUnit >= units ||
        !virtualUnits || virtualUnits > lastUnit - firstUnit + 1 || !(imageWord(partition + 12) & 0x40000000))
        return "Invalid h4350 DOC BINFS partition";

    if (!read(firstUnit * pagesPerUnit, page)) return "Could not read the h4350 DOC BINFS boot record";
    const auto* mbr = page.data();
    const unsigned start = imageWord(mbr + 454);
    const unsigned count = imageWord(mbr + 458);
    const unsigned capacity = virtualUnits * 2 * pagesPerUnit;
    if (mbr[510] != 0x55 || mbr[511] != 0xaa || mbr[450] != 0x21 ||
        start < 2 || (start & 1) || start >= capacity || count > capacity - start ||
        count < kernelBytes / sectorBytes)
        return "Invalid h4350 DOC BINFS boot record";

    const unsigned kernelPage = firstUnit * pagesPerUnit + start / 2;
    if (!read(kernelPage, page) || std::memcmp(page.data() + 0x40, "ECEC", 4))
        return "Missing h4350 kernel XIP signature";
    layout = {kernelPage, direct};
    return nullptr;
}
}

#endif
