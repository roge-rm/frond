#include "h4350_doc.h"

#include <algorithm>
#include <cstring>

#include "CardBacking.h"
#include "storage/FatImage.h"

namespace H4350Doc {
namespace {
using Sector = std::array<uint8_t, sectorBytes>;
constexpr unsigned sectorsPerUnit = 2 * pagesPerUnit;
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
    WriteSectorEcc(data, sectorSpare(image, sector));
}

void putEraseMark(std::vector<uint8_t>& image, unsigned sector) {
    auto* tail = sectorSpare(image, sector) + 8;
    put32(tail, 0);
    put16(tail + 4, 0x3c69);
    put16(tail + 6, 0x3c69);
}

void putDiskUnitHeader(std::vector<uint8_t>& image, unsigned sector, unsigned unit) {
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

void putDiskUnits(std::vector<uint8_t>& image, unsigned first, unsigned count, unsigned mapped) {
    for (unsigned unit = 0; unit < count; ++unit) {
        const unsigned sector = (first + unit) * sectorsPerUnit;
        putEraseMark(image, sector + 2);
        if (unit < mapped) putDiskUnitHeader(image, sector, unit);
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

constexpr unsigned clieSpareUnits = 8;
constexpr unsigned clieBbtUnit = units - 1;

struct ClieVolume {
    unsigned first;
    unsigned mapped;
};

constexpr unsigned systemUnits = 64;  // 2 MiB for the system files.
constexpr unsigned dataFirst = mediaUnit + 1;
constexpr unsigned systemFirst = clieBbtUnit - systemUnits - clieSpareUnits;
constexpr ClieVolume backup{dataFirst, systemFirst - clieSpareUnits - dataFirst};
constexpr ClieVolume system{systemFirst, systemUnits};
constexpr ClieVolume internal{units + dataFirst, 29 * 32};  // 29 MiB as on the English UX50.
static_assert(internal.first + internal.mapped + clieSpareUnits <= units + clieBbtUnit);

class ClieFatBlocks : public frondStorage::Blocks {
   public:
    ClieFatBlocks(std::vector<uint8_t>& image, ClieVolume volume)
        : image(image), first(volume.first * sectorsPerUnit), count(volume.mapped * sectorsPerUnit) {}

    int64_t length() const override { return int64_t(count) * sectorBytes; }

    void read(int64_t at, char* bytes, int64_t size) override {
        while (size) {
            const auto offset = at % sectorBytes;
            const auto copied = std::min(size, sectorBytes - offset);
            std::memcpy(bytes, sectorData(image, first + at / sectorBytes) + offset, copied);
            bytes += copied;
            at += copied;
            size -= copied;
        }
    }

    void write(int64_t at, const char* bytes, int64_t size) override {
        if (at < 0 || size < 0 || at > length() || size > length() - at ||
            at % sectorBytes || size % sectorBytes)
            throw frondStorage::Error("Invalid CLIÉ NAND FAT write.");
        for (int64_t offset = 0; offset < size; offset += sectorBytes) {
            const unsigned sector = (at + offset) / sectorBytes;
            const unsigned unit = sector / sectorsPerUnit;
            putDiskUnitHeader(image, first + unit * sectorsPerUnit, unit);
            putSector(image, first + sector, reinterpret_cast<const uint8_t*>(bytes + offset));
        }
    }

    void sync() override {}
    void commit(const frondStorage::Sectors& sectors) override {
        for (const auto& [at, bytes] : sectors)
            write(at, reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }

   private:
    std::vector<uint8_t>& image;
    const unsigned first;
    const unsigned count;
};

void putClieMediaHeader(std::vector<uint8_t>& image) {
    const auto header = ClieMediaHeader();
    for (unsigned device = 0; device < clieUnits / units; ++device) {
        const unsigned first = (device * units + mediaUnit) * sectorsPerUnit;
        putSector(image, first, header.data());
        putSector(image, first + 8, header.data());
        putEraseMark(image, first + 1);
    }
}

void putClieBadBlockTable(std::vector<uint8_t>& image) {
    for (unsigned device = 0; device < clieUnits / units; ++device) {
        const unsigned first = (device * units + clieBbtUnit) * sectorsPerUnit;
        Sector entries;
        entries.fill(0xff);
        std::fill_n(entries.begin(), mediaUnit, 1);
        putSector(image, first, entries.data());
        entries.fill(0xff);
        entries.back() = 1;
        putSector(image, first + 1, entries.data());
        std::memcpy(sectorSpare(image, first) + 8, "MSYS_BBT", 8);
    }
}

}

void WriteSectorEcc(const uint8_t* data, uint8_t* spare) {
    const auto ecc = EncodeEcc(data);
    std::copy(ecc.begin(), ecc.end(), spare);
    spare[6] = spare[7] = 0x55;
}

std::array<uint8_t, sectorBytes> ClieMediaHeader() {
    Sector header{};
    std::memcpy(header.data(), "BNAND", 6);
    put32(header.data() + 8, 1);
    put32(header.data() + 16, 3);
    std::memcpy(header.data() + 28, "5140", 4);
    put32(header.data() + 32, 98);
    std::fill(header.begin() + 36, header.end(), 0xff);
    putPartition(header.data() + 36, backup.mapped, backup.first, clieSpareUnits, 0x40000000);
    putPartition(header.data() + 64, system.mapped, system.first, clieSpareUnits, 0x40000000);
    putPartition(header.data() + 92, internal.mapped, internal.first, clieSpareUnits, 0xc0000000);
    return header;
}

std::vector<uint8_t> MakeClieImage(
    std::string_view serial, const std::function<void(frondStorage::Blocks&)>& fillInternal) {
    if (serial.size() != 12 || serial.find('\0') != std::string_view::npos) return {};

    std::vector<uint8_t> image(clieRawBytes, 0xff);
    putClieMediaHeader(image);
    putClieBadBlockTable(image);
    // The Millennium Plus MTD reads packed two-bit entries at local byte 0x800.
    // An erased pair marks a good unit. The MTD reserves the first three units.
    std::array<uint8_t, sectorBytes> packedBbt;
    packedBbt.fill(0xff);
    for (unsigned device = 0; device < 2; ++device)
        putSector(image, (device * units * pagesPerUnit + earlyBbtPage) * 2, packedBbt.data());
    for (const auto volume : {backup, system})
        putDiskUnits(image, volume.first, volume.mapped + clieSpareUnits, volume.mapped);
    // Map Internal Media units as FAT writes them so TrueFFS starts with free erase units.
    putDiskUnits(image, internal.first, internal.mapped + clieSpareUnits, 0);

    ClieFatBlocks systemBlocks(image, system);
    ClieFatBlocks internalBlocks(image, internal);
    constexpr frondStorage::fat::Stamp date{};
    frondStorage::FatImage::format(systemBlocks, "CLIE SYSTEM", date);
    frondStorage::FatImage::format(internalBlocks, "INTERNAL", date);
    if (fillInternal) fillInternal(internalBlocks);

    std::array<uint8_t, 24> token{};
    put32(token.data(), 0x736e756d);  // snum, read as a little-endian Palm word.
    put32(token.data() + 4, 12);
    std::copy(serial.begin(), serial.end(), token.begin() + 8);
    std::fill(token.begin() + 20, token.end(), 0xff);
    const auto* remaining = token.data();
    frondStorage::FatImage(systemBlocks).add("/", "TOKEN.ROM", [&](char* dest, int64_t size) {
        std::memcpy(dest, remaining, size);
        remaining += size;
        return size;
    }, token.size(), date);
    return image;
}

std::vector<uint8_t> MakeP900Image(const std::vector<uint8_t>& fat) {
    if (fat.size() % sectorBytes || fat.size() > p900DiskSectors * sectorBytes) return {};
    std::vector<uint8_t> image(rawBytes, 0xff);
    if (fat.empty()) return image;

    constexpr unsigned mapped = (p900DiskSectors + sectorsPerUnit - 1) / sectorsPerUnit;
    constexpr unsigned spare = units - p900FirstUnit - mapped - 1;
    static_assert(spare > 0);
    constexpr unsigned first = mediaUnit * sectorsPerUnit;
    Sector header{};
    std::memcpy(header.data(), "BNAND", 6);
    put32(header.data() + 8, 1);
    put32(header.data() + 16, 1);
    put32(header.data() + 28, 0x5120);
    put32(header.data() + 32, 98);
    std::fill(header.begin() + 36, header.end(), 0xff);
    putPartition(header.data() + 36, mapped, p900FirstUnit, spare, 0xc0000000);
    putSector(image, first, header.data());
    putSector(image, first + 8, header.data());
    putEraseMark(image, first + 1);
    putDiskUnits(image, p900FirstUnit, mapped + spare, mapped);
    putBadBlockTable(image);

    const Sector empty{};
    for (unsigned i = 0; i < mapped * sectorsPerUnit; ++i) {
        const size_t offset = size_t(i) * sectorBytes;
        putSector(image, p900FirstUnit * sectorsPerUnit + i,
                  offset < fat.size() ? fat.data() + offset : empty.data());
    }
    return image;
}

std::vector<uint8_t> MakeP910Image(const std::vector<uint8_t>& fat) {
    constexpr unsigned sectors = 125184;
    // Stock R5B01 scans the BNAND headers at row 256 of each floor.
    constexpr unsigned p910MediaUnit = 8;
    constexpr unsigned firstUnit = p910MediaUnit + 1;
    constexpr unsigned mapped = sectors / sectorsPerUnit;
    constexpr unsigned lastUnit = clieUnits - 2;
    // Floor 0's BBT and floor 1's initial blocks lie inside the physical range.
    constexpr unsigned reserved = 1 + firstUnit;
    constexpr unsigned spare = lastUnit + 1 - firstUnit - mapped - reserved;
    static_assert(sectors % sectorsPerUnit == 0 && spare > 0);
    if (fat.size() != sectors * sectorBytes) return {};

    std::vector<uint8_t> image(clieRawBytes, 0xff);
    constexpr unsigned first = p910MediaUnit * sectorsPerUnit;
    Sector header{};
    std::memcpy(header.data(), "BNAND", 6);
    put32(header.data() + 8, 1);
    put32(header.data() + 16, 1);
    put32(header.data() + 28, 0x5120);
    put32(header.data() + 32, 98);
    std::fill(header.begin() + 36, header.end(), 0xff);
    putPartition(header.data() + 36, mapped, firstUnit, spare, 0xc0000000);
    put32(header.data() + 44, lastUnit);
    putClieBadBlockTable(image);
    for (unsigned floor = 0; floor < clieUnits / units; ++floor) {
        const unsigned floorFirst = floor * units * sectorsPerUnit;
        putSector(image, floorFirst + first, header.data());
        putSector(image, floorFirst + first + 8, header.data());
        putEraseMark(image, floorFirst + first + 1);
        const unsigned bbt = floorFirst + clieBbtUnit * sectorsPerUnit;
        const unsigned earlyBbt = floor * units * pagesPerUnit + earlyBbtPage;
        std::copy_n(sectorData(image, bbt), pageBytes, image.data() + earlyBbt * pageBytes);
    }
    unsigned logical = 0;
    for (unsigned physical = firstUnit; physical < clieUnits; ++physical) {
        const unsigned local = physical % units;
        if (local < firstUnit || local == clieBbtUnit) continue;
        const unsigned sector = physical * sectorsPerUnit;
        putEraseMark(image, sector + 2);
        if (logical == mapped) continue;
        putDiskUnitHeader(image, sector, logical);
        for (unsigned i = 0; i < sectorsPerUnit; ++i)
            putSector(image, sector + i, fat.data() + size_t(logical * sectorsPerUnit + i) * sectorBytes);
        ++logical;
    }
    return image;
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
