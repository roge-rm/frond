#include "h4350_doc.h"

#include <algorithm>
#include <cstring>

#include "CardBacking.h"

namespace H4350Doc {
namespace {
using Sector = std::array<uint8_t, sectorBytes>;
constexpr unsigned sectorsPerUnit = 2 * pagesPerUnit;
constexpr unsigned earlyBbtPage = 2;
constexpr unsigned bootUnits = bootloaderBytes / (sectorsPerUnit * sectorBytes);
constexpr unsigned osFirst = bootFirst + bootUnits;
constexpr unsigned osSectors = 0xe000;
constexpr unsigned osUnits = osSectors / sectorsPerUnit;
constexpr unsigned binfsStart = 4;
constexpr unsigned storeSectors = 0x16fe;
constexpr unsigned storeUnits = (storeSectors + sectorsPerUnit - 1) / sectorsPerUnit;
constexpr unsigned sparesPerDisk = 8;
constexpr unsigned storeFirst = osFirst + osUnits + sparesPerDisk;
constexpr unsigned storeLast = storeFirst + storeUnits + sparesPerDisk - 1;
constexpr unsigned bbtUnit = units - 1;
static_assert(binfsStart + osBytes / sectorBytes + 47104 / sectorBytes == osSectors);
static_assert(storeLast < bbtUnit);

void put16(uint8_t* at, uint16_t value) {
    at[0] = uint8_t(value);
    at[1] = uint8_t(value >> 8);
}

void put32(uint8_t* at, uint32_t value) {
    put16(at, uint16_t(value));
    put16(at + 2, uint16_t(value >> 16));
}

uint8_t* sectorData(std::vector<uint8_t>& image, unsigned sector) {
    return image.data() + (sector / 2) * pageBytes + (sector % 2) * sectorBytes;
}

uint8_t* sectorSpare(std::vector<uint8_t>& image, unsigned sector) {
    return image.data() + (sector / 2) * pageBytes + 2 * sectorBytes + (sector % 2) * spareBytes;
}

void putSector(std::vector<uint8_t>& image, unsigned sector, const uint8_t* data) {
    std::copy_n(data, sectorBytes, sectorData(image, sector));
    auto* spare = sectorSpare(image, sector);
    const auto ecc = EncodeEcc(data);
    std::copy(ecc.begin(), ecc.end(), spare);
    spare[6] = spare[7] = 0x55;
}

void putEraseMark(std::vector<uint8_t>& image, unsigned sector) {
    auto* tail = sectorSpare(image, sector) + 8;
    put32(tail, 0);
    put16(tail + 4, 0x3c69);
    put16(tail + 6, 0x3c69);
}

void putDiskUnits(std::vector<uint8_t>& image, unsigned first, unsigned count, unsigned mapped) {
    for (unsigned unit = 0; unit < count; ++unit) {
        const unsigned sector = (first + unit) * sectorsPerUnit;
        putEraseMark(image, sector + 2);
        if (unit >= mapped) continue;

        // TrueFFS uses bit 3 for virtual-unit parity. The other three fields have even parity.
        const uint8_t parity = __builtin_parity(unit) << 3;
        auto* header = sectorSpare(image, sector) + 8;
        put16(header, unit);
        put16(header + 2, 0xffff);  // No older unit in a new chain.
        header[4] = header[5] = 0;
        header[6] = parity;
        header[7] = 0xaa;

        auto* copy = sectorSpare(image, sector + 4) + 8;
        copy[0] = parity;
        copy[1] = 0;
        put16(copy + 2, 0xffff);
        put16(copy + 4, unit);
        copy[6] = 0;
        copy[7] = 0xaa;
    }
}

void putPartition(uint8_t* at, unsigned virtualUnits, unsigned first, unsigned spare, uint32_t flags) {
    put32(at, virtualUnits);
    put32(at + 4, first);
    put32(at + 8, first + virtualUnits + spare - 1);
    put32(at + 12, flags);
    put32(at + 16, spare);
    put32(at + 20, first);
    put32(at + 24, 0);
}

void putMediaHeader(std::vector<uint8_t>& image) {
    Sector header{};
    std::memcpy(header.data(), "BNAND", 5);
    put32(header.data() + 8, 1);  // The IPL occupies one boot image unit.
    put32(header.data() + 12, 1);  // BDK0.
    put32(header.data() + 16, 2);  // TRUEFFS_DOC and TRUEFFS_DOC1.
    put32(header.data() + 24, 0);
    put32(header.data() + 28, 0x5120);
    put32(header.data() + 32, 98);
    std::fill(header.begin() + 36, header.end(), 0xff);
    putPartition(header.data() + 36, bootUnits, bootFirst, 0, 0x20000000);
    putPartition(header.data() + 64, osUnits, osFirst, sparesPerDisk, 0x40000000);
    putPartition(header.data() + 92, storeUnits, storeFirst, sparesPerDisk, 0xc0000000);

    const unsigned first = mediaUnit * sectorsPerUnit;
    putSector(image, first, header.data());
    putSector(image, first + 8, header.data());
    putEraseMark(image, first + 1);
}

void putOs(std::vector<uint8_t>& image, const uint8_t* os) {
    const unsigned first = osFirst * sectorsPerUnit;
    Sector mbr{};
    mbr[0] = 0xe9;
    mbr[1] = 0xfd;
    mbr[2] = 0xff;
    auto* partition = mbr.data() + 446;
    partition[0] = 0x80;
    partition[4] = 0x21;  // Windows CE BINFS.
    put32(partition + 8, binfsStart);
    put32(partition + 12, osSectors - binfsStart);
    put16(mbr.data() + 510, 0xaa55);
    putSector(image, first, mbr.data());
    for (unsigned i = 0; i < osBytes / sectorBytes; ++i)
        putSector(image, first + binfsStart + i, os + i * sectorBytes);

    // Reserve the factory asset area without assigning unit-specific values.
    Sector assets{};
    for (unsigned i = binfsStart + osBytes / sectorBytes; i < osSectors; ++i)
        putSector(image, first + i, assets.data());
}

void putFileStore(std::vector<uint8_t>& image) {
    constexpr unsigned fatSectors = 23;
    constexpr unsigned rootEntries = 512;
    constexpr unsigned rootSectors = rootEntries * 32 / sectorBytes;
    constexpr unsigned rootStart = 1 + 2 * fatSectors;
    constexpr unsigned first = storeFirst * sectorsPerUnit;
    constexpr char label[] = "IPAQ STORE ";
    static_assert(storeSectors - rootStart - rootSectors >= 4085);
    static_assert((storeSectors - rootStart - rootSectors + 2) * 2 <= fatSectors * sectorBytes);

    Sector boot{};
    boot[0] = 0xeb;
    boot[1] = 0x3c;
    boot[2] = 0x90;
    std::memcpy(boot.data() + 3, "MSDOS5.0", 8);
    put16(boot.data() + 11, sectorBytes);
    boot[13] = 1;  // One sector per cluster keeps the small store FAT16.
    put16(boot.data() + 14, 1);
    boot[16] = 2;
    put16(boot.data() + 17, rootEntries);
    put16(boot.data() + 19, storeSectors);
    boot[21] = 0xf8;
    put16(boot.data() + 22, fatSectors);
    put16(boot.data() + 24, 32);
    put16(boot.data() + 26, 8);
    boot[36] = 0x80;
    boot[38] = 0x29;
    std::memcpy(boot.data() + 43, label, 11);
    std::memcpy(boot.data() + 54, "FAT16   ", 8);
    put16(boot.data() + 510, 0xaa55);
    putSector(image, first, boot.data());

    Sector fat{};
    put16(fat.data(), 0xfff8);
    put16(fat.data() + 2, 0xffff);
    putSector(image, first + 1, fat.data());
    putSector(image, first + 1 + fatSectors, fat.data());

    Sector root{};
    std::memcpy(root.data(), label, 11);
    root[11] = 0x08;
    putSector(image, first + rootStart, root.data());
}

void putBadBlockTable(std::vector<uint8_t>& image) {
    constexpr unsigned first = bbtUnit * sectorsPerUnit;
    Sector entries;
    entries.fill(0xff);  // All data units are good on an image made from scratch.
    putSector(image, first, entries.data());
    entries.back() = 1;  // Reserve the unit containing the table itself.
    putSector(image, first + 1, entries.data());
    std::memcpy(sectorSpare(image, first) + 8, "MSYS_BBT", 8);
    // BDK0 reads the initial bad-block list before looking for the BNAND header.
    std::copy_n(sectorData(image, first), pageBytes, image.data() + earlyBbtPage * pageBytes);
}


}

const char* InspectImage(const uint8_t* raw, size_t size, ImageLayout& layout) {
    return InspectLayout(size, [raw](unsigned page, auto& data) {
        if (!raw) return false;
        std::copy_n(raw + page * pageBytes, data.size(), data.data());
        return true;
    }, layout);
}

const char* InspectStoredImage(const CardBacking& backing, ImageLayout& layout) {
    return InspectLayout(rawBytes, [&backing](unsigned page, auto& data) {
        return backing.Read(uint64_t(page) * 2 * sectorBytes, data.size(), data.data());
    }, layout);
}

std::vector<uint8_t> MakeImage(const uint8_t* os, const uint8_t* ipl, const uint8_t* bootloader) {
    std::vector<uint8_t> image(rawBytes, 0xff);
    if (ipl && bootloader) {
        for (unsigned i = 0; i < iplBytes / sectorBytes; ++i)
            putSector(image, i, ipl + i * sectorBytes);
        for (unsigned i = 0; i < bootloaderBytes / sectorBytes; ++i)
            putSector(image, bootFirst * sectorsPerUnit + i, bootloader + i * sectorBytes);
        for (unsigned unit = bootFirst; unit < bootFirst + bootUnits; ++unit)
            std::memcpy(sectorSpare(image, unit * sectorsPerUnit) + 8, "BIPO", 4);
    }

    putMediaHeader(image);
    putDiskUnits(image, osFirst, osUnits + sparesPerDisk, osUnits);
    putDiskUnits(image, storeFirst, storeUnits + sparesPerDisk, 1);
    putOs(image, os);
    putFileStore(image);
    putBadBlockTable(image);
    return image;
}
}
