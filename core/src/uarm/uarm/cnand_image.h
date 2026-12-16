#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "mmiodev_DiskOnChip.h"
#include "storage/FatNames.h"

namespace CnandImage {
using Sector = std::array<uint8_t, DiskOnChip::pageSize>;
using frondStorage::fat::put16;
using frondStorage::fat::put32;

constexpr unsigned sectorsPerUnit = DiskOnChip::rowsPerBlockPair;
constexpr unsigned unitsPerFloor = DiskOnChip::rowCount / sectorsPerUnit;
constexpr unsigned descriptorSize = 56;

inline uint8_t* page(std::vector<uint8_t>& image, unsigned unit, unsigned sector) {
    const unsigned row = unit * sectorsPerUnit + sector / 2 + (sector % 2) * (sectorsPerUnit / 2);
    return image.data() + row * DiskOnChip::rowSize;
}

inline void putSector(std::vector<uint8_t>& image, unsigned unit, unsigned sector, const uint8_t* bytes) {
    std::memcpy(page(image, unit, sector), bytes, DiskOnChip::pageSize);
}

inline void putDescriptor(uint8_t* entry, unsigned physicalUnits, unsigned logicalUnits,
                          unsigned first, unsigned last, uint32_t flags) {
    put32(entry, physicalUnits);
    put32(entry + 4, logicalUnits);
    put32(entry + 20, first);
    put32(entry + 24, last);
    put32(entry + 28, first);
    put32(entry + 32, flags);
}

inline void mapSector(std::vector<uint8_t>& image, unsigned physical, unsigned logical, unsigned sector) {
    auto* spare = page(image, physical, sector) + DiskOnChip::pageSize;
    put16(spare, 0xb800 | sector);
    put16(spare + 2, sector == 0 ? logical : 0xc000 | (sector - 1));
    if (sector == 0) spare[6] = 0x70;
}

inline void mapUnit(std::vector<uint8_t>& image, unsigned physical, unsigned logical, unsigned last) {
    // CNAND finds the end of each unit's programmed sector run with a binary search.
    for (unsigned sector = 0; sector <= last; ++sector)
        mapSector(image, physical, logical, sector);
}
}
