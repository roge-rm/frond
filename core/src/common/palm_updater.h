#ifndef FROND_PALM_UPDATER_H
#define FROND_PALM_UPDATER_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

// What the palmOne DiskOnChip updaters share: the installer's parts and the flash image made from them.
namespace palmUpdater {

using Bytes = std::vector<uint8_t>;
using View = std::string_view;
constexpr size_t maxUpdater = 32u << 20;
constexpr size_t page = 512, row = 528, rows = 131072, pairRows = 128;
constexpr size_t pairsPerFloor = rows / pairRows;
constexpr size_t partition = 1, firstVolume = 16;

struct InvalidUpdater {};

void Require(bool condition);
View AsView(const Bytes& bytes);
View Slice(View input, size_t offset, size_t size);
uint32_t Little(View input, size_t offset, size_t width);
void Put(Bytes& bytes, size_t at, uint32_t value, size_t width);
void Copy(Bytes& bytes, size_t at, View payload);
size_t DivRoundUp(size_t value, size_t divisor);

// The updater's executable, read from the file itself or from a ZIP that holds one.
Bytes ReadUpdater(const std::filesystem::path& path);
Bytes UpdaterExecutable(const uint8_t* bytes, size_t size);

// The named ROM databases in the installer, in the order asked for. Throws InvalidUpdater if one is missing.
std::vector<Bytes> ReadDatabases(View exe, const std::vector<View>& names, size_t cabinetOffset = 0);
// Joins a ROM file split over several databases. The first one starts with "HACKSPLIT:NN:" and the total size.
Bytes JoinParts(const Bytes* parts, size_t count);

// Writes the MBR of a disk with one partition that starts at sector 1.
void Partition(Bytes& disk, uint8_t type, size_t sectors);
// The first sectors of an empty FAT16 disk, up to the end of its FATs.
Bytes NvfsHeader(size_t sectors);

struct FlashVolume {
    size_t units;       // logical units of one block pair
    size_t spareUnits;
    bool reliable;      // 32 KiB in a block pair instead of 64 KiB
    bool mapFree;       // maps the sectors past the end of disk too, as zeros
    Bytes disk;
};

size_t UnitSectors(bool reliable);
// Block pairs from the start of a volume at pair first to the end of the chip, less each later floor's own pairs.
size_t PairsFrom(size_t first, size_t floors);
// The pair that is count usable pairs after first.
size_t PairAfter(size_t first, size_t count);
Bytes MakeFlash(View spl, const std::vector<FlashVolume>& volumes, size_t floors, size_t transferUnits);

}

#endif
