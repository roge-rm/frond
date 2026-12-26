#ifndef FROND_TUNGSTEN_T5_IMPORT_H
#define FROND_TUNGSTEN_T5_IMPORT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tungstenT5Firmware {

constexpr size_t iplBytes = 2048;
constexpr size_t floors = 4;
constexpr size_t flashBytes = floors * 131072 * 528;

// The stock Tungsten T5 1.1 updater, as an EXE or as the ZIP it came in.
bool IsStockUpdater(const uint8_t* bytes, size_t size);
bool UpdaterSize(size_t size);
// Says whether an updater holds a Tungsten T5 ROM (halID aTT5). It unpacks the whole updater.
bool IsUpdater(const uint8_t* bytes, size_t size);
// Makes the boot block and the DiskOnChip image of a new machine. Returns an error message on failure.
std::string MakeMachine(const uint8_t* bytes, size_t size, std::vector<uint8_t>& ipl, std::vector<uint8_t>& flash);

inline bool IsIplSize(size_t size) { return size == iplBytes; }
// The boot marks and the media headers of every floor.
bool IsBootImage(const uint8_t* bytes, size_t size);

}

#endif
