#pragma once
#include "SdImage.h"
#include "storage/Fat32Writer.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <stdexcept>
#include <vector>

// New SDHC cards: an MBR partition and FAT32, laid out as the SD Association's File System
// Specification formats a 4 to 32 GB card. The partition starts at 8192 sectors (one 4 MiB
// boundary unit), clusters are 32 KiB and the reserved sectors push the data area onto a
// boundary unit.
namespace frondSd {

// "32 GB" is 30436 MiB, about a real 32 GB card; 32 GiB is past SDHC's largest C_SIZE (0xFF5F).
constexpr unsigned sdhcCardMibs[] = {4096, 8192, 16384, 30436};
inline bool validSdhcMib(unsigned mib) {
    for (unsigned size : sdhcCardMibs)
        if (mib == size) return true;
    return false;
}

// Cylinder, head and sector for an MBR entry, 63 sectors per track; past cylinder 1023 it
// holds the largest value.
inline void putChs(uint8_t* p, uint32_t lba, uint32_t heads) {
    uint32_t cylinder = lba / (heads * 63), head = lba / 63 % heads, sector = lba % 63 + 1;
    if (cylinder > 1023) cylinder = 1023, head = heads - 1, sector = 63;
    p[0] = uint8_t(head);
    p[1] = uint8_t(sector | (cylinder >> 8 << 6));
    p[2] = uint8_t(cylinder);
}

inline frondFat32::Geometry sdhcGeometry(uint32_t partitionSectors, uint16_t heads, uint32_t cluster = 64) {
    constexpr uint32_t unit = 8192, minReserved = 9;
    frondFat32::Geometry g;
    g.sectors = partitionSectors;
    g.clusterSectors = cluster;
    g.heads = heads;
    uint32_t fat = 1, system = 0;
    for (;;) {
        system = (2 * fat + minReserved + unit - 1) / unit * unit;
        g.clusters = (partitionSectors - system) / cluster;
        const uint32_t need = uint32_t((uint64_t(g.clusters) + 2) * 4 + 511) / 512;
        if (need <= fat) { fat = need; break; }
        fat = need;
    }
    g.fatSectors = fat;
    g.reserved = system - 2 * fat;
    return g;
}

// The non-zero sectors of the partition table and FAT32 volume, in ascending order.
inline std::vector<LayoutSector> fat32CardLayout(unsigned mib, uint32_t cluster) {
    constexpr uint32_t start = 8192;
    const uint32_t total = uint32_t((uint64_t(mib) << 20) / 512), sectors = total - start;
    // 128 heads up to 4032 MiB, 255 above.
    const uint16_t heads = mib <= 4032 ? 128 : 255;
    std::map<uint32_t, std::array<uint8_t, 512>> written;
    auto write = [&](uint64_t offset, const uint8_t* data, size_t size) {
        for (size_t at = 0; at < size; at += 512) {
            std::array<uint8_t, 512> sector{};
            std::memcpy(sector.data(), data + at, 512);
            written[uint32_t((offset + at) / 512)] = sector;
        }
    };
    frondFat32::Writer fat(write, uint64_t(start) * 512, sdhcGeometry(sectors, heads, cluster), start, 0);
    fat.finish({});
    std::array<uint8_t, 512> mbr{};
    auto* partition = mbr.data() + 446;
    putChs(partition + 1, start, heads);
    // FAT32 type 0x0b for a card that ends below 8032.5 MiB, 0x0c (LBA) past it.
    partition[4] = total < 16450560 ? 0x0b : 0x0c;
    putChs(partition + 5, total - 1, heads);
    put32(partition + 8, start);
    put32(partition + 12, sectors);
    mbr[510] = 0x55;
    mbr[511] = 0xaa;
    written[0] = mbr;
    static const std::array<uint8_t, 512> zero{};
    std::vector<LayoutSector> out;
    for (const auto& [index, bytes] : written)
        if (bytes != zero) out.push_back({index, bytes});
    return out;
}

inline std::vector<LayoutSector> sdhcLayout(unsigned mib) {
    if (!validSdhcMib(mib)) throw std::runtime_error("Choose a 4096, 8192, 16384 or 30436 MiB card.");
    return fat32CardLayout(mib, 64);
}

}  // namespace frondSd
