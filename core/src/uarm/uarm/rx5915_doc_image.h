#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

struct NAND;

// Lays the HP iPAQ rx5915's flash out as its TrueFFS 7.1 driver keeps it: DSK1, the OS disk, from the
// user's dump, then the 80 MB root store and the 1.78 GB iPAQ File Store. Windows mounts the root store last, so
// it is DSK3 there and in dumps, and the file store DSK2.
namespace Rx5915Doc {
using UniqueId = std::array<uint8_t, 16>;
// DSK1's size. The driver reports, and a dump holds, 96 sectors less.
constexpr unsigned diskSectors = 98304;

// Replaces everything in nand, from MdocH1::InitNand, with the root store erased and the File Store formatted and
// empty, as units leave the factory. False when the dump isn't an accepted DSK1 or
// doesn't fit. The flash then stays as it was.
bool WriteImage(NAND* nand, const uint8_t* dump, size_t size, const UniqueId& uniqueId);
// DSK1 alone from whole sectors of any contents, up to diskSectors, the other two disks with nothing written.
bool WriteDisk(NAND* nand, const uint8_t* disk, size_t size, const UniqueId& uniqueId);
// Whether every unit of DSK1 is still where WriteDisk puts it, its sectors in order. The driver moves them to other
// units when it writes to the disk, and the two calls below don't follow that.
bool DiskInPlace(NAND* nand);
// DSK1's sectors as written, and changes to them in place: the data only.
bool ReadSectors(NAND* nand, unsigned first, unsigned count, uint8_t* out);
bool WriteSectors(NAND* nand, unsigned first, unsigned count, const uint8_t* bytes);
}
