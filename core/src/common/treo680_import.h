#ifndef FROND_TREO680_IMPORT_H
#define FROND_TREO680_IMPORT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The Treo 680 boots from a DiskOnChip G4, which holds the loaders, the ROM archive and the user store.
namespace treo680Firmware {

inline constexpr size_t iplBytes = 2048;
// 512 blocks of 128 pages, each page four sectors of 512 main and 16 spare bytes.
inline constexpr size_t rowBytes = 528, pageRows = 4, blockPages = 128, blocks = 512;
inline constexpr size_t flashBytes = rowBytes * pageRows * blockPages * blocks;

// Whether this is the boot block of the 680 boards that shipped.
bool IsIpl(const uint8_t* bytes, size_t size);
// Whether a flash image has the loader and the volume table where MakeFlash puts them.
bool IsFlash(const uint8_t* bytes, size_t size);

// Builds the boot block and the flash from the bytes of an updater ZIP or EXE. stock says whether it's a version
// Frond knows. Returns an error message on failure. notOne is set when the file isn't a Treo 680 updater at all.
std::string MakeFlash(const uint8_t* bytes, size_t size, std::vector<uint8_t>& ipl, std::vector<uint8_t>& flash,
                      bool& stock, bool& notOne);

}

#endif
