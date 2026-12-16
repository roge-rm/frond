#include "x51v_doc_image.h"


#include "cnand_image.h"
#include "storage/FatImage.h"
#include "x51v_image.h"

namespace X51vDoc {
namespace {
using namespace CnandImage;
constexpr unsigned pageSize = DiskOnChip::pageSize;
constexpr unsigned mediaUnit = 5;
constexpr unsigned bootFirst = mediaUnit + 1;
constexpr unsigned bootUnits = 4;
constexpr unsigned osFirst = bootFirst + bootUnits;
constexpr unsigned osUnits = x51vImage::diskBytes / (pageSize * sectorsPerUnit);
constexpr unsigned osSpareUnits = 16;
constexpr unsigned storeFirst = osFirst + osUnits + osSpareUnits;
// The A04 driver reported 396400 sectors. CNAND describes the disk in whole units.
constexpr unsigned storeUnits = (396400 + sectorsPerUnit - 1) / sectorsPerUnit;
constexpr unsigned totalUnits = floorCount * unitsPerFloor;
constexpr unsigned storePhysicalUnits =
    unitsPerFloor - storeFirst + (floorCount - 1) * (unitsPerFloor - mediaUnit - 1);
static_assert(storeFirst < unitsPerFloor && storeUnits < storePhysicalUnits);
static_assert(x51vImage::diskBytes % (pageSize * sectorsPerUnit) == 0);

void putMediaHeaders(std::vector<uint8_t>& image) {
    constexpr uint32_t binary = 0x12000000;
    constexpr uint32_t translated = 0x14000000;
    constexpr uint32_t lastVolume = 0x08000000;
    unsigned storePhysicalBefore = 0;
    for (unsigned floor = 0; floor < floorCount; ++floor) {
        Sector header{};
        std::memcpy(header.data(), "CNAND", 6);
        put32(header.data() + 12, 1);  // Binary regions precede the translated disks.
        put32(header.data() + 16, 2);
        std::memcpy(header.data() + 28, "6320", 4);
        put32(header.data() + 32, 75);
        put32(header.data() + 36, 1);
        put32(header.data() + 40, floor);
        std::memcpy(header.data() + 44, "6100CORE0000", 12);

        auto* boot = header.data() + 60;
        auto* os = boot + descriptorSize;
        auto* store = os + descriptorSize;
        if (floor == 0) {
            putDescriptor(boot, bootUnits, bootUnits, bootFirst, osFirst - 1, binary);
            putDescriptor(os, osUnits + osSpareUnits, osUnits, osFirst, storeFirst - 1, translated);
        }
        const auto physical = unitsPerFloor - (floor ? mediaUnit + 1 : storeFirst);
        const auto physicalEnd = storePhysicalBefore + physical;
        const auto logical = physicalEnd * storeUnits / storePhysicalUnits -
                             storePhysicalBefore * storeUnits / storePhysicalUnits;
        const bool last = floor + 1 == floorCount;
        putDescriptor(store, physical, logical, floor ? 0 : storeFirst, last ? totalUnits - 1 : 0,
                      translated | (last ? lastVolume : 0));
        storePhysicalBefore = physicalEnd;

        const auto first = floor * unitsPerFloor;
        // Mark the all-good factory bitmap present. The update table is also empty.
        page(image, first, 8)[DiskOnChip::rowSize - 1] = 0;
        const auto unit = first + mediaUnit;
        putSector(image, unit, 0, header.data());
        putSector(image, unit, 8, header.data());
        Sector bbt{};
        std::memcpy(bbt.data(), "UMDBBT", 7);
        putSector(image, unit, 16, bbt.data());
    }
}

unsigned storePhysicalUnit(unsigned logical) {
    const unsigned firstFloorUnits = unitsPerFloor - storeFirst;
    if (logical < firstFloorUnits) return storeFirst + logical;
    logical -= firstFloorUnits;
    const unsigned usable = unitsPerFloor - mediaUnit - 1;
    return (1 + logical / usable) * unitsPerFloor + mediaUnit + 1 + logical % usable;
}

class StoreBlocks : public frondStorage::Blocks {
public:
    explicit StoreBlocks(std::vector<uint8_t>& image) : image(image) {}
    int64_t length() const override { return int64_t(storeUnits) * sectorsPerUnit * pageSize; }

    void read(int64_t at, char* bytes, int64_t size) override {
        checkRange(at, size);
        while (size) {
            const unsigned sector = at / pageSize;
            const auto offset = at % pageSize;
            const auto copied = std::min(size, int64_t(pageSize) - offset);
            std::memcpy(bytes, sectorData(sector) + offset, copied);
            bytes += copied;
            at += copied;
            size -= copied;
        }
    }

    void write(int64_t at, const char* bytes, int64_t size) override {
        checkRange(at, size);
        if (at % pageSize || size % pageSize)
            throw frondStorage::Error("Unaligned X51v user-store write.");
        for (int64_t offset = 0; offset < size; offset += pageSize) {
            const unsigned sector = (at + offset) / pageSize;
            const auto unit = sector / sectorsPerUnit;
            mapUnit(image, storePhysicalUnit(unit), unit, sector % sectorsPerUnit);
            std::memcpy(sectorData(sector), bytes + offset, pageSize);
        }
    }

    void sync() override {}
    void commit(const frondStorage::Sectors& sectors) override {
        for (const auto& [at, bytes] : sectors)
            write(at, reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }

    void markTransactional() {
        const auto start = frondStorage::fat::get32(sectorData(0) + 454);
        std::memcpy(sectorData(start) + 54, "TFAT16  ", 8);
    }

private:
    void checkRange(int64_t at, int64_t size) const {
        if (at < 0 || size < 0 || at > length() || size > length() - at)
            throw frondStorage::Error("X51v user-store access is out of range.");
    }

    uint8_t* sectorData(unsigned sector) {
        return page(image, storePhysicalUnit(sector / sectorsPerUnit), sector % sectorsPerUnit);
    }

    std::vector<uint8_t>& image;
};
}

std::vector<uint8_t> MakeImage(const uint8_t* os, size_t size) {
    if (!os || size != x51vImage::diskBytes) return {};
    std::vector<uint8_t> image(imageSize, 0xff);
    putMediaHeaders(image);

    for (unsigned unit = 0; unit < osUnits; ++unit) {
        const auto physical = osFirst + unit;
        for (unsigned sector = 0; sector < sectorsPerUnit; ++sector) {
            const size_t offset = (unit * sectorsPerUnit + sector) * pageSize;
            putSector(image, physical, sector, os + offset);
        }
        mapUnit(image, physical, unit, sectorsPerUnit - 1);
    }

    StoreBlocks store(image);
    // TFAT skips the root directory's first cluster when it contains the volume label.
    const auto layout = frondStorage::fatLayout(store.length(), 8);
    frondStorage::FatImage::format(store, layout, "DISKONCHIP", frondStorage::fat::Stamp{});
    store.markTransactional();
    return image;
}
}
