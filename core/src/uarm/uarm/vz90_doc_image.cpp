#include "vz90_doc_image.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "storage/FatImage.h"

namespace Vz90Doc {
namespace {
using Sector = std::array<uint8_t, DiskOnChip::pageSize>;

constexpr unsigned sectorsPerUnit = DiskOnChip::rowsPerBlockPair;
constexpr unsigned unitsPerFloor = DiskOnChip::rowCount / sectorsPerUnit;
constexpr unsigned mediaUnit = 5;
constexpr unsigned systemFirst = 6;
constexpr unsigned internalFirst = 32;
constexpr unsigned systemUnits = 16;
constexpr unsigned internalUnits = (95u << 20) / (sectorsPerUnit * DiskOnChip::pageSize);
constexpr unsigned tokenSector = 30, lcdConfigSector = 40;

void put16(uint8_t* at, uint16_t value) {
    at[0] = uint8_t(value);
    at[1] = uint8_t(value >> 8);
}

void put32(uint8_t* at, uint32_t value) {
    put16(at, uint16_t(value));
    put16(at + 2, uint16_t(value >> 16));
}

uint8_t* page(std::vector<uint8_t>& image, unsigned unit, unsigned sector) {
    const unsigned row = unit * sectorsPerUnit + sector / 2 + (sector % 2) * (sectorsPerUnit / 2);
    return image.data() + row * DiskOnChip::rowSize;
}

void putSector(std::vector<uint8_t>& image, unsigned unit, unsigned sector, const uint8_t* bytes) {
    std::memcpy(page(image, unit, sector), bytes, DiskOnChip::pageSize);
}

void putDescriptor(uint8_t* entry, unsigned physicalUnits, unsigned logicalUnits,
                   unsigned first, unsigned last, uint32_t flags) {
    put32(entry, physicalUnits);
    put32(entry + 4, logicalUnits);
    put32(entry + 20, first);
    put32(entry + 24, last);
    put32(entry + 28, first);
    put32(entry + 32, flags);
}

void putMediaHeaders(std::vector<uint8_t>& image) {
    constexpr uint32_t translated = 0x14000000;
    constexpr uint32_t lastVolume = 0x08000000;
    for (unsigned floor = 0; floor < floorCount; ++floor) {
        Sector header{};
        std::memcpy(header.data(), "CNAND", 6);
        put32(header.data() + 16, 2);
        put32(header.data() + 20, 1);
        put32(header.data() + 32, 75);
        put32(header.data() + 36, 1);
        std::memcpy(header.data() + 28, "6210", 4);
        std::memcpy(header.data() + 44, "6100", 4);
        std::memcpy(header.data() + 48, "CORE", 4);
        std::memcpy(header.data() + 52, "0000", 4);
        auto* system = header.data() + 60;
        auto* internal = system + 56;
        if (!floor) {
            putDescriptor(system, internalFirst - systemFirst, systemUnits,
                          systemFirst, internalFirst - 1, translated);
            putDescriptor(internal, unitsPerFloor - internalFirst, unitsPerFloor - internalFirst,
                          internalFirst, 0, translated);
        } else {
            putDescriptor(internal, unitsPerFloor - mediaUnit - 1,
                          internalUnits - (unitsPerFloor - internalFirst),
                          0, floorCount * unitsPerFloor - 1, translated | lastVolume);
        }
        put32(header.data() + 40, floor);
        const unsigned first = floor * unitsPerFloor;
        // Row 4 holds the bad-block bitmap. Set its unused spare byte to mark the all-good page written.
        page(image, first, 8)[DiskOnChip::rowSize - 1] = 0;
        const unsigned unit = first + mediaUnit;
        putSector(image, unit, 0, header.data());
        putSector(image, unit, 8, header.data());
    }
}

void mapUnit(std::vector<uint8_t>& image, unsigned physical, unsigned logical, unsigned last) {
    // CNAND finds the end of each unit's programmed sector run with a binary search.
    for (unsigned sector = 0; sector <= last; ++sector) {
        auto* spare = page(image, physical, sector) + DiskOnChip::pageSize;
        put16(spare, 0xb800 | sector);
        put16(spare + 2, sector == 0 ? logical : 0xc000 | (sector - 1));
        if (sector == 0) spare[6] = 0x70;
    }
}

void putSystemFile(std::vector<uint8_t>& image, unsigned sector, std::string_view name,
                   const uint8_t* data, size_t size) {
    Sector header{};
    put32(header.data(), 0x4261454e);
    put32(header.data() + 8, size);
    std::memcpy(header.data() + 12, name.data(), name.size());
    putSector(image, systemFirst, sector, header.data());

    Sector payload{};
    std::memcpy(payload.data(), data, size);
    putSector(image, systemFirst, sector + 1, payload.data());
    mapUnit(image, systemFirst, 0, sector + 1);
}

class InternalBlocks : public frondStorage::Blocks {
   public:
    explicit InternalBlocks(std::vector<uint8_t>& image) : image(image) {}

    int64_t length() const override { return int64_t(internalUnits) * sectorsPerUnit * DiskOnChip::pageSize; }

    void read(int64_t at, char* bytes, int64_t size) override {
        while (size) {
            const unsigned sector = at / DiskOnChip::pageSize;
            const int64_t offset = at % DiskOnChip::pageSize;
            const int64_t copied = std::min(size, int64_t(DiskOnChip::pageSize) - offset);
            const unsigned unit = sector / sectorsPerUnit;
            std::memcpy(bytes, page(image, physical(unit), sector % sectorsPerUnit) + offset, copied);
            bytes += copied;
            at += copied;
            size -= copied;
        }
    }

    void write(int64_t at, const char* bytes, int64_t size) override {
        if (at < 0 || size < 0 || at > length() || size > length() - at ||
            at % DiskOnChip::pageSize || size % DiskOnChip::pageSize)
            throw frondStorage::Error("Invalid VZ90 Internal Media FAT write.");
        for (int64_t offset = 0; offset < size; offset += DiskOnChip::pageSize) {
            const unsigned sector = (at + offset) / DiskOnChip::pageSize;
            const unsigned unit = sector / sectorsPerUnit;
            mapUnit(image, physical(unit), unit, sector % sectorsPerUnit);
            putSector(image, physical(unit), sector % sectorsPerUnit,
                      reinterpret_cast<const uint8_t*>(bytes + offset));
        }
    }

    void sync() override {}
    void commit(const frondStorage::Sectors& sectors) override {
        for (const auto& [at, bytes] : sectors)
            write(at, reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }

   private:
    static unsigned physical(unsigned unit) {
        const unsigned first = internalFirst + unit;
        // Each floor starts with reserved blocks and its own copy of the media header.
        return first < unitsPerFloor ? first : first + mediaUnit + 1;
    }

    std::vector<uint8_t>& image;
};
}

std::vector<uint8_t> MakeImage(std::string_view serial, const std::optional<LcdConfig>& lcdConfig) {
    if (serial.size() != 12 || serial.find('\0') != std::string_view::npos) return {};
    std::vector<uint8_t> image(imageSize, 0xff);
    putMediaHeaders(image);

    std::array<uint8_t, 24> token{};
    put32(token.data(), 0x736e756d);
    put32(token.data() + 4, 12);
    std::memcpy(token.data() + 8, serial.data(), serial.size());
    std::fill_n(token.data() + 20, 4, 0xff);
    putSystemFile(image, tokenSector, "TOKEN.ROM", token.data(), token.size());
    if (lcdConfig)
        putSystemFile(image, lcdConfigSector, "LCD.CFG", lcdConfig->data(), lcdConfig->size());

    InternalBlocks internal(image);
    frondStorage::FatImage::format(internal, "INTERNAL", frondStorage::fat::Stamp{});
    return image;
}
}
