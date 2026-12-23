#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

struct NAND;

// Lays the HP iPAQ rx5915's flash out as its TrueFFS 7.1 driver keeps it: DSK1, the OS disk, from the
// user's dump, then the 80 MB root store and the 1.78 GB iPAQ File Store with nothing written. Windows mounts the
// root store last, so it is DSK3 there and in dumps, and the file store DSK2.
namespace Rx5915Doc {
using UniqueId = std::array<uint8_t, 16>;
// DSK1's size. The driver reports, and a dump holds, 96 sectors less.
constexpr unsigned diskSectors = 98304;

// Replaces everything in nand, from MdocH1::InitNand. False when the dump isn't an accepted DSK1 or
// doesn't fit. The flash then stays as it was.
bool WriteImage(NAND* nand, const uint8_t* dump, size_t size, const UniqueId& uniqueId);
// The same for whole sectors of any contents, up to diskSectors.
bool WriteDisk(NAND* nand, const uint8_t* disk, size_t size, const UniqueId& uniqueId);
}
