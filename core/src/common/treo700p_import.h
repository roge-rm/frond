#ifndef FROND_TREO700P_IMPORT_H
#define FROND_TREO700P_IMPORT_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "device_type5.h"

// The Treo 700p and 755p boot from NOR flash on chip select 0 and keep the user store in a raw NAND.
namespace treo700pFirmware {

inline constexpr size_t splOffset = 0x80000, loaderOffset = 0x100000, romOffset = 0x200000;
inline constexpr size_t iplBytes = 2048, splBytes = 0x40000;
// The NOR images hold the flash up to the end of the ROM. The rest of the chip is erased.
inline constexpr size_t ventura = romOffset + 0x1cc0000, torino = romOffset + 0x1e60000;
// 4096 blocks of 32 pages, 512 main and 16 spare bytes each.
inline constexpr size_t nandPageBytes = 528, nandBlocks = 4096;
inline constexpr size_t nandBytes = nandPageBytes * 32 * nandBlocks;

// The model whose boot block and Palm card a NOR image holds, or deviceTypeInvalid.
inline DeviceType5 IdentifyNor(const uint8_t* bytes, size_t size) {
    if (!bytes || size < romOffset + 32 || std::memcmp(bytes + romOffset + 8, "\xef\xbe\xed\xfe", 4) != 0)
        return deviceTypeInvalid;
    if (size == ventura && std::memcmp(bytes + 0x58, "VENT", 4) == 0) return deviceTypePalmTreo700p;
    if (size == torino && std::memcmp(bytes + 0x58, "TORI", 4) == 0) return deviceTypePalmTreo755p;
    return deviceTypeInvalid;
}

// Whether a file is a ZIP, or a self-extracting one, that may hold an updater. MakeNor reads it in full.
inline bool IsArchive(const uint8_t* bytes, size_t size) {
    return bytes && size > 10u << 20 && size < 64u << 20 &&
           (std::memcmp(bytes, "PK\3\4", 4) == 0 || std::memcmp(bytes, "MZ", 2) == 0);
}

// Builds the NOR image from the bytes of an updater ZIP or EXE. stock says whether it's a version Frond knows.
// Returns an error message on failure, with model left at deviceTypeInvalid when the file isn't one of these updaters.
std::string MakeNor(const uint8_t* bytes, size_t size, std::vector<uint8_t>& nor, DeviceType5& model, bool& stock);

}

#endif
