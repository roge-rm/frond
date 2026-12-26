#include "rx5915_doc_image.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "cnand_image.h"
#include "mdoc_h1.h"
#include "rx5915_image.h"

namespace Rx5915Doc {
namespace {
using CnandImage::put16;
using CnandImage::put32;
using CnandImage::Sector;
using CnandImage::Volume;
using Units = MdocH1::Units;

constexpr unsigned unitPages = Units::unitBytes / MdocH1::pageBytes;
constexpr unsigned unitsPerFloor = MdocH1::pagesPerFloor / unitPages;
constexpr unsigned mediaUnit = 5;  // on each floor, after the reserved units
constexpr unsigned headerCopySector = 16;
constexpr uint32_t translated = 0x14000000, lastVolume = 0x08000000;

struct Disk {
    unsigned checkpoint, first, last, logicalUnits;
};
// Two checkpoint units, which can stay erased, then the data units. Wear levelling moves data within them.
constexpr unsigned checkpointUnits = 2;
// The number at the end of a TRUEFFS_DOC registry key picks its disk here: 1 is mounted as root, 2 as the iPAQ File Store.
constexpr std::array<Disk, 3> disks{{
    {6, 8, 111, diskSectors / Units::sectorsPerUnit},
    {112, 114, 281, 160},
    {282, 284, unitsPerFloor * MdocH1::floors - 1, 3560},
}};

// How many of a disk's units from first on are on a floor and hold data or checkpoints.
constexpr unsigned UnitsOnFloor(const Disk& disk, unsigned first, unsigned floor) {
    const unsigned begin = std::max(first, floor * unitsPerFloor + mediaUnit + 1);
    const unsigned end = std::min(disk.last + 1, (floor + 1) * unitsPerFloor);
    return end > begin ? end - begin : 0;
}

// The driver adds up each count over the floors and ORs the unit numbers and flags, so a disk's own
// numbers go on the floor it starts on.
Sector MediaHeader(unsigned floor) {
    Sector header{};
    std::memcpy(header.data(), "CNAND", 6);
    put32(header.data() + 0x10, disks.size());
    std::memcpy(header.data() + 0x1c, "7120", 4);
    put32(header.data() + 0x20, 75);
    put32(header.data() + 0x24, 1);  // media units a floor
    put32(header.data() + 0x28, floor);
    std::memcpy(header.data() + 0x2c, "6100CORE0000", 12);
    for (size_t i = 0; i < disks.size(); ++i) {
        const auto& disk = disks[i];
        auto* entry = header.data() + 0x3c + i * CnandImage::descriptorSize;
        Volume volume;
        volume.physicalUnits = UnitsOnFloor(disk, disk.checkpoint, floor);
        if (disk.checkpoint / unitsPerFloor == floor) {
            unsigned dataUnits = 0;
            for (unsigned at = 0; at < MdocH1::floors; ++at) dataUnits += UnitsOnFloor(disk, disk.first, at);
            volume.logicalUnits = disk.logicalUnits;
            volume.spareUnits = dataUnits - disk.logicalUnits;
            volume.checkpointUnits = checkpointUnits;
            volume.first = disk.first;
            volume.last = disk.last;
            volume.firstWithCheckpoint = disk.checkpoint;
            volume.flags = translated | (i + 1 == disks.size() ? lastVolume : 0);
            put32(entry + 0x24, 0xff);  // no protection area
        }
        putDescriptor(entry, volume);
    }
    return header;
}

// The chip reads a sector as erased until something in it is programmed. The model takes any parity.
void SetParity(uint8_t* sector) {
    std::fill_n(sector + MdocH1::hammingOffset, 1 + MdocH1::bchBytes, 0);
}

// The driver's unit r of a die is block r and block r + 1024, one on each plane: the flash page of a unit's page.
unsigned FlashPage(unsigned unit, unsigned page) {
    const unsigned blocks = MdocH1::blocksPerPlane;
    const unsigned firstPage = unit / blocks * MdocH1::pagesPerDie + unit % blocks * MdocH1::pagesPerBlock;
    return firstPage + page / MdocH1::pagesPerBlock * blocks * MdocH1::pagesPerBlock + page % MdocH1::pagesPerBlock;
}

class Writer {
   public:
    explicit Writer(NAND* nand) : nand(nand), unit(Units::unitBytes) { Clear(); }

    void Put(unsigned sector, const uint8_t* bytes) {
        CnandImage::putSector<Units>(unit, 0, sector, bytes);
        SetParity(CnandImage::page<Units>(unit, 0, sector));
    }
    void Map(unsigned logical, unsigned last) { CnandImage::mapUnit<Units>(unit, 0, logical, last); }

    bool Write(unsigned number) {
        bool ok = true;
        for (unsigned page = 0; page < unitPages; ++page) {
            const auto* bytes = unit.data() + size_t{page} * MdocH1::pageBytes;
            if (bytes[0] == 0xff && !std::memcmp(bytes, bytes + 1, MdocH1::pageBytes - 1)) continue;
            ok = ok && MdocH1::WritePage(nand, FlashPage(number, page), bytes);
        }
        Clear();
        return ok;
    }

   private:
    void Clear() { std::fill(unit.begin(), unit.end(), 0xff); }

    NAND* nand;
    std::vector<uint8_t> unit;
};

// Each page that DSK1's sectors from first are in, with where they are in it.
template <class Visit>
bool ForSectors(unsigned first, unsigned count, Visit visit) {
    if (first > diskSectors || count > diskSectors - first) return false;
    for (unsigned n = 0; n < count;) {
        const unsigned sector = first + n;
        const size_t offset = Units::offset(0, sector % Units::sectorsPerUnit);
        const unsigned page = FlashPage(disks[0].first + sector / Units::sectorsPerUnit,
                                        unsigned(offset / MdocH1::pageBytes));
        const unsigned at = sector % MdocH1::sectorsPerPage;
        const unsigned here = std::min(count - n, MdocH1::sectorsPerPage - at);
        if (!visit(page, at, n, here)) return false;
        n += here;
    }
    return true;
}

// One sector of block 0, which the chip's own data is in.
bool WriteFactoryPage(NAND* nand, unsigned floor, unsigned page, const UniqueId* id) {
    std::array<uint8_t, MdocH1::pageBytes> bytes;
    bytes.fill(0xff);
    if (id) std::copy(id->begin(), id->end(), bytes.begin());
    SetParity(bytes.data());
    return MdocH1::WritePage(nand, floor * MdocH1::pagesPerFloor + page, bytes.data());
}

// The iPAQ File Store as Windows formats it when it asks: an extended partition holding one TFAT32 volume of
// 4 KiB clusters, whose root cluster keeps its volume label and 15 more in each sector.
constexpr uint32_t storeExtended = 3584, storeExtendedSectors = 3641344, storeLogical = 56;
constexpr uint32_t storeVolume = storeExtended + storeLogical, storeVolumeSectors = storeExtendedSectors - storeLogical;
constexpr uint32_t storeReserved = 32, storeFatSectors = 3556, storeClusterSectors = 8;
constexpr uint32_t storeFat = storeVolume + storeReserved, storeRoot = storeFat + 2 * storeFatSectors;

void PutPartition(Sector& sector, uint8_t head, uint8_t type, uint32_t start, uint32_t count) {
    auto* entry = sector.data() + 0x1be;
    const uint8_t chs[]{head, 1, 1, type, 0x3f, 0xf8, 0xf8};
    std::memcpy(entry + 1, chs, sizeof chs);
    put32(entry + 8, start);
    put32(entry + 12, count);
    sector[510] = 0x55, sector[511] = 0xaa;
}

// The volume's sectors that aren't zero, in order.
std::vector<std::pair<uint32_t, Sector>> FileStore() {
    std::vector<std::pair<uint32_t, Sector>> sectors;
    const auto add = [&](uint32_t at) -> Sector& { return sectors.emplace_back(at, Sector{}).second; };

    auto& master = add(0);
    std::memcpy(master.data(), "\xe9\xfd\xff", 3);
    PutPartition(master, 0, 0x05, storeExtended, storeExtendedSectors);
    PutPartition(add(storeExtended), 1, 0x0b, storeLogical, storeVolumeSectors);

    auto& boot = add(storeVolume);
    std::memcpy(boot.data(), "\xeb\xfe\x90MSWIN4.1", 11);
    put16(boot.data() + 11, Units::dataSize);
    boot[13] = storeClusterSectors;
    put16(boot.data() + 14, storeReserved);
    boot[16] = 2;  // FATs
    boot[21] = 0xf8;
    put16(boot.data() + 24, 1);  // sectors a track
    put16(boot.data() + 26, 1);  // heads
    put32(boot.data() + 32, storeVolumeSectors);
    put32(boot.data() + 36, storeFatSectors);
    put32(boot.data() + 44, 2);  // root cluster
    put16(boot.data() + 48, 1);  // FSInfo sector
    boot[64] = 0x80;
    boot[66] = 0x29;
    put32(boot.data() + 67, 0x0824001a);  // volume serial
    std::memcpy(boot.data() + 71, "           TFAT32  ", 19);
    boot[510] = 0x55, boot[511] = 0xaa;

    auto& info = add(storeVolume + 1);
    std::memcpy(info.data(), "RRaA", 4);
    std::memcpy(info.data() + 0x1e4, "rrAa", 4);
    std::fill_n(info.data() + 0x1e8, 8, 0xff);  // free count and next free unknown
    info[510] = 0x55, info[511] = 0xaa;

    for (unsigned copy = 0; copy < 2; ++copy) {
        auto& fat = add(storeFat + copy * storeFatSectors);
        put32(fat.data(), 0xfffffff8);
        put32(fat.data() + 4, 0x0fffffff);
        put32(fat.data() + 8, 0x0fffffff);  // the root directory's one cluster
    }

    for (unsigned n = 0; n < storeClusterSectors; ++n) {
        auto& root = add(storeRoot + n);
        for (unsigned i = 0; i < Units::dataSize / 32; ++i) {
            char name[12] = "TFAT       ";
            if (i) std::snprintf(name, sizeof name, "DONT_DEL%03u", i);
            std::memcpy(root.data() + i * 32, name, 11);
            root[i * 32 + 11] = 0x08;  // volume label
        }
    }
    return sectors;
}

// Each logical unit holds its sectors from the first up to the last that isn't zero, and no others are written.
bool WriteFileStore(NAND* nand) {
    const auto sectors = FileStore();
    Writer writer(nand);
    const Sector zero{};
    bool ok = true;
    for (size_t i = 0; ok && i < sectors.size();) {
        const unsigned logical = sectors[i].first / Units::sectorsPerUnit;
        unsigned next = 0;
        for (; i < sectors.size() && sectors[i].first / Units::sectorsPerUnit == logical; ++i) {
            const unsigned at = sectors[i].first % Units::sectorsPerUnit;
            while (next < at) writer.Put(next++, zero.data());
            writer.Put(next++, sectors[i].second.data());
        }
        writer.Map(logical, next - 1);
        ok = writer.Write(disks[2].first + logical);
    }
    return ok;
}
}

bool WriteDisk(NAND* nand, const uint8_t* disk, size_t size, const UniqueId& uniqueId) {
    constexpr size_t dataSize = Units::dataSize;
    if (!disk || !size || size % dataSize || size / dataSize > diskSectors || !MdocH1::ClearFlash(nand)) return false;

    bool ok = WriteFactoryPage(nand, 0, MdocH1::uniqueIdPage, &uniqueId);
    Writer writer(nand);
    for (unsigned floor = 0; floor < MdocH1::floors; ++floor) {
        // A 1 for each good block, so all of them are.
        ok = ok && WriteFactoryPage(nand, floor, MdocH1::factoryBadBlockPage, nullptr);
        const auto header = MediaHeader(floor);
        writer.Put(0, header.data());
        writer.Put(headerCopySector, header.data());
        ok = ok && writer.Write(floor * unitsPerFloor + mediaUnit);
    }

    const unsigned sectors = unsigned(size / dataSize);
    for (unsigned start = 0; ok && start < sectors; start += Units::sectorsPerUnit) {
        const unsigned logical = start / Units::sectorsPerUnit;
        const unsigned count = std::min(sectors - start, Units::sectorsPerUnit);
        for (unsigned sector = 0; sector < count; ++sector)
            writer.Put(sector, disk + (size_t{start} + sector) * dataSize);
        writer.Map(logical, count - 1);
        ok = writer.Write(disks[0].first + logical);
    }
    return ok;
}

bool DiskInPlace(NAND* nand) {
    const auto& disk = disks[0];
    std::array<uint8_t, MdocH1::pageBytes> bytes;
    for (unsigned unit = disk.first; unit <= disk.last; ++unit) {
        const unsigned logical = unit - disk.first;
        for (unsigned sector = 0; sector < Units::sectorsPerUnit; ++sector) {
            const size_t offset = Units::offset(0, sector);
            const unsigned at = unsigned(offset % MdocH1::pageBytes);
            if (!at && !MdocH1::ReadPage(nand, FlashPage(unit, unsigned(offset / MdocH1::pageBytes)), bytes.data())) return false;
            const auto* spare = bytes.data() + at + Units::dataSize;
            if (std::all_of(spare, spare + 6, [](uint8_t b) { return b == 0xff; })) continue;
            // CnandImage::mapSector's marks, and no unit that carries on from this one.
            std::array<uint8_t, 6> wanted;
            put16(wanted.data(), 0xb800 | sector);
            put16(wanted.data() + 2, sector ? 0xc000 | (sector - 1) : logical);
            put16(wanted.data() + 4, 0xffff);
            if (logical >= disk.logicalUnits || !std::equal(wanted.begin(), wanted.end(), spare)) return false;
        }
    }
    return true;
}

bool ReadSectors(NAND* nand, unsigned first, unsigned count, uint8_t* out) {
    std::array<uint8_t, MdocH1::pageBytes> bytes;
    return ForSectors(first, count, [&](unsigned page, unsigned at, unsigned n, unsigned here) {
        if (!MdocH1::ReadPage(nand, page, bytes.data())) return false;
        for (unsigned i = 0; i < here; ++i)
            std::memcpy(out + size_t{n + i} * Units::dataSize, bytes.data() + (at + i) * MdocH1::sectorBytes,
                        Units::dataSize);
        return true;
    });
}

bool WriteSectors(NAND* nand, unsigned first, unsigned count, const uint8_t* bytes) {
    std::array<uint8_t, MdocH1::pageBytes> page;
    return ForSectors(first, count, [&](unsigned number, unsigned at, unsigned n, unsigned here) {
        if (!MdocH1::ReadPage(nand, number, page.data())) return false;
        for (unsigned i = 0; i < here; ++i)
            std::memcpy(page.data() + (at + i) * MdocH1::sectorBytes, bytes + size_t{n + i} * Units::dataSize,
                        Units::dataSize);
        return MdocH1::WritePage(nand, number, page.data());
    });
}

bool WriteImage(NAND* nand, const uint8_t* dump, size_t size, const UniqueId& uniqueId) {
    return rx5915Image::Inspect(dump, size) == rx5915Image::Status::accepted && WriteDisk(nand, dump, size, uniqueId) &&
           WriteFileStore(nand);
}
}
