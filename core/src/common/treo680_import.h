#ifndef FROND_TREO680_IMPORT_H
#define FROND_TREO680_IMPORT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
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
// Whether it's the same boot block with the Centro's board tag.
bool IsCentroIpl(const uint8_t* bytes, size_t size);
// Whether a flash image has the loader and the volume table where MakeFlash puts them.
bool IsFlash(const uint8_t* bytes, size_t size);

// Read one raw G4 row at a time, including the spare bytes.
bool IsVerizonCentro(const std::function<bool(size_t, uint8_t*)>& readRow);

// Builds the boot block and the flash from the bytes of an updater ZIP or EXE. stock says whether it's a version
// Frond knows. Returns an error message on failure. notOne is set when the file isn't a Treo 680 updater at all.
std::string MakeFlash(const uint8_t* bytes, size_t size, std::vector<uint8_t>& ipl, std::vector<uint8_t>& flash,
                      bool& stock, bool& notOne);

// The Centro challenges its battery before it charges it or wakes up on the charger. The challenge and the answer it
// wants can come from its ROM tokens, so Frond gives it a pair of its own, and the emulated battery answers this way.
inline std::array<uint8_t, 20> BatteryAnswer(const std::array<uint8_t, 8>& challenge) {
    std::array<uint8_t, 20> answer;
    for (size_t i = 0; i < answer.size(); ++i) answer[i] = uint8_t(challenge[i % challenge.size()] ^ i);
    return answer;
}

// Builds the Centro's from a ZIP of its ROM split into PRC and PDB files, and the Treo 680's updater, which has the loaders. Its flash has the user store
// on an mDOC H3 in the second half. updater is nullptr when there's none.
std::string MakeCentroFlash(const uint8_t* rom, size_t romSize, const uint8_t* updater, size_t updaterSize,
                            std::vector<uint8_t>& ipl, std::vector<uint8_t>& flash, bool& stock);

}

#endif
