#include "helen_doc_image.h"

#include <algorithm>
#include <cstring>

#include "cnand_image.h"

namespace HelenDoc {
namespace {
using namespace CnandImage;
constexpr size_t pageSize = DiskOnChip::pageSize;
constexpr size_t unitBytes = pageSize * sectorsPerUnit;
constexpr unsigned mediaUnit = 5, firstUnit = mediaUnit + 1;
constexpr unsigned totalUnits = floorCount * unitsPerFloor;
// The user disk is 0x27fe0 sectors and the 32 hidden ones its boot sector names.
constexpr unsigned userUnits = 0x28000 / sectorsPerUnit;
// One unit for the table, then the file systems.
constexpr unsigned systemUnits = 1 + rofsBytes / unitBytes;
constexpr unsigned systemSpare = 16;
constexpr unsigned systemFirst = totalUnits - systemUnits - systemSpare;
constexpr unsigned userFirstFloor = unitsPerFloor - firstUnit;
constexpr unsigned userSecondFloor = systemFirst - unitsPerFloor - firstUnit;
static_assert(systemFirst > unitsPerFloor + firstUnit && userUnits < userFirstFloor + userSecondFloor);
static_assert(rofsBytes % unitBytes == 0);

void putMediaHeaders(std::vector<uint8_t>& image) {
    constexpr uint32_t translated = 0x14000000;
    constexpr uint32_t lastVolume = 0x08000000;
    for (unsigned floor = 0; floor < floorCount; ++floor) {
        Sector header{};
        std::memcpy(header.data(), "CNAND", 6);
        put32(header.data() + 16, 2);
        put32(header.data() + 20, 1);
        std::memcpy(header.data() + 28, "6210", 4);
        put32(header.data() + 32, 75);
        put32(header.data() + 36, 1);
        put32(header.data() + 40, floor);
        std::memcpy(header.data() + 44, "6100CORE0000", 12);
        // The driver adds up the floors' counts and combines their first and last units.
        auto* user = header.data() + 60;
        auto* system = user + descriptorSize;
        if (!floor) {
            putDescriptor(user, userFirstFloor, userFirstFloor, firstUnit, 0, translated);
        } else {
            putDescriptor(user, userSecondFloor, userUnits - userFirstFloor, 0, systemFirst - 1, translated);
            putDescriptor(system, systemUnits + systemSpare, systemUnits, systemFirst, totalUnits - 1,
                          translated | lastVolume);
        }
        const unsigned first = floor * unitsPerFloor;
        // Row 4 holds the bad-block bitmap. Its last spare byte marks the all-good page as written.
        page(image, first, 8)[DiskOnChip::rowSize - 1] = 0;
        putSector(image, first + mediaUnit, 0, header.data());
        putSector(image, first + mediaUnit, 8, header.data());
    }
}

unsigned userUnit(unsigned logical) {
    return logical < userFirstFloor ? firstUnit + logical
                                    : unitsPerFloor + firstUnit + logical - userFirstFloor;
}

unsigned systemUnit(unsigned logical) { return systemFirst + logical; }

// Copies whole sectors to a disk. Units with nothing in them stay erased and read as zeros.
void putDisk(std::vector<uint8_t>& image, unsigned (*physical)(unsigned), size_t at,
             const std::vector<uint8_t>& bytes) {
    for (size_t start = 0; start < bytes.size(); start += unitBytes) {
        const size_t size = std::min(unitBytes, bytes.size() - start);
        const auto* data = bytes.data() + start;
        size_t used = size;
        while (used && !data[used - 1]) --used;
        if (!used) continue;
        const unsigned logical = (at + start) / unitBytes, unit = physical(logical);
        const unsigned last = (used - 1) / pageSize;
        for (unsigned sector = 0; sector <= last; ++sector) {
            Sector part{};
            std::memcpy(part.data(), data + sector * pageSize, std::min(pageSize, size - sector * pageSize));
            putSector(image, unit, sector, part.data());
        }
        mapUnit(image, unit, logical, last);
    }
}

std::vector<uint8_t> partitionTable(size_t rofsSize) {
    std::vector<uint8_t> table(tableBytes);
    table[0x28] = 2;
    const auto entry = [&](unsigned index, unsigned id, size_t offset, size_t size) {
        auto* at = table.data() + 0x34 + 0x28 * index;
        put32(at, id);
        put32(at + 4, offset);
        put32(at + 8, size / pageSize);
    };
    entry(0, rofsPartition, unitBytes, rofsSize);
    entry(1, rofxPartition, unitBytes + rofsSize, rofsBytes - rofsSize);
    return table;
}
}  // namespace

std::vector<uint8_t> MakeImage(const std::vector<uint8_t>& rofs, const std::vector<uint8_t>& rofx,
                               const std::vector<uint8_t>& user) {
    if (rofs.empty() || rofs.size() % pageSize || rofs.size() >= rofsBytes || rofx.empty() ||
        rofx.size() > rofsBytes - rofs.size() || user.empty() || user.size() > userUnits * unitBytes)
        return {};
    std::vector<uint8_t> image(imageSize, 0xff);
    putMediaHeaders(image);
    putDisk(image, userUnit, 0, user);
    putDisk(image, systemUnit, 0, partitionTable(rofs.size()));
    // The two run on without a gap, so the ROFx can start inside a unit.
    auto system = rofs;
    system.insert(system.end(), rofx.begin(), rofx.end());
    putDisk(image, systemUnit, unitBytes, system);
    return image;
}
}  // namespace HelenDoc
