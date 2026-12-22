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

// A chip's units: how many 512 byte sectors one has and where a sector starts in a raw image, its spare
// bytes following. The G3's two planes hold the even and odd sectors.
struct G3Units {
    static constexpr unsigned sectorsPerUnit = CnandImage::sectorsPerUnit;
    static constexpr unsigned dataSize = DiskOnChip::pageSize;
    static constexpr size_t offset(unsigned unit, unsigned sector) {
        const unsigned row = unit * sectorsPerUnit + sector / 2 + (sector % 2) * (sectorsPerUnit / 2);
        return row * DiskOnChip::rowSize;
    }
};

template <typename Units = G3Units>
uint8_t* page(std::vector<uint8_t>& image, unsigned unit, unsigned sector) {
    return image.data() + Units::offset(unit, sector);
}

template <typename Units = G3Units>
void putSector(std::vector<uint8_t>& image, unsigned unit, unsigned sector, const uint8_t* bytes) {
    std::memcpy(page<Units>(image, unit, sector), bytes, Units::dataSize);
}

struct Volume {
    unsigned physicalUnits{}, logicalUnits{}, badUnits{}, spareUnits{}, checkpointUnits{};
    unsigned first{}, last{}, firstWithCheckpoint{};
    uint32_t flags{};
};

inline void putDescriptor(uint8_t* entry, const Volume& volume) {
    put32(entry, volume.physicalUnits);
    put32(entry + 4, volume.logicalUnits);
    put32(entry + 8, volume.badUnits);
    put32(entry + 12, volume.spareUnits);
    put32(entry + 16, volume.checkpointUnits);
    put32(entry + 20, volume.first);
    put32(entry + 24, volume.last);
    put32(entry + 28, volume.firstWithCheckpoint);
    put32(entry + 32, volume.flags);
}

inline void putDescriptor(uint8_t* entry, unsigned physicalUnits, unsigned logicalUnits,
                          unsigned first, unsigned last, uint32_t flags) {
    Volume volume;
    volume.physicalUnits = physicalUnits;
    volume.logicalUnits = logicalUnits;
    volume.first = volume.firstWithCheckpoint = first;
    volume.last = last;
    volume.flags = flags;
    putDescriptor(entry, volume);
}

template <typename Units = G3Units>
void mapSector(std::vector<uint8_t>& image, unsigned physical, unsigned logical, unsigned sector) {
    auto* spare = page<Units>(image, physical, sector) + Units::dataSize;
    put16(spare, 0xb800 | sector);
    put16(spare + 2, sector == 0 ? logical : 0xc000 | (sector - 1));
    if (sector == 0) spare[6] = 0x70;
}

template <typename Units = G3Units>
void mapUnit(std::vector<uint8_t>& image, unsigned physical, unsigned logical, unsigned last) {
    // CNAND finds the end of each unit's programmed sector run with a binary search.
    for (unsigned sector = 0; sector <= last; ++sector)
        mapSector<Units>(image, physical, logical, sector);
}
}
