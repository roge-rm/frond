#ifndef FROND_SPITZ_FONT_ROM_H
#define FROND_SPITZ_FONT_ROM_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <vector>

#include "../../common/storage/ZaurusLcFonts.h"

namespace frondZaurusFontRom {

inline constexpr size_t directoryOffset = 0x80000;

inline void store32(uint8_t* dest, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) dest[i] = value >> (8 * i);
}

// Sharp stores aligned offsets relative to the end of each resource table. Fills an empty CS0
// window with a resource directory holding the look-alike LC Fonts (storage/ZaurusLcFonts.h).
inline bool fillFallback(uint8_t* cs0, size_t size) {
    constexpr size_t fontCount = sizeof frondZaurusLcFonts::heights / sizeof *frondZaurusLcFonts::heights;
    if (!cs0 || size != (8u << 20)) return false;
    std::vector<std::vector<uint8_t>> fonts;
    try {
        fonts = frondZaurusLcFonts::qpfs();
    } catch (const std::exception&) {
        return false;
    }
    size_t needed = 24 + 4 + 20 + 4 * fontCount;
    for (const auto& qpf : fonts) needed += (4 + qpf.size() + 3) & ~size_t(3);
    auto* directory = cs0 + directoryOffset;
    if (needed > size - directoryOffset ||
        !std::all_of(directory, directory + needed, [](uint8_t byte) { return byte == 0xff; }))
        return false;

    std::memcpy(directory, "ROM_DATA_BLOCK\0", 16);
    store32(directory + 16, 1);
    store32(directory + 20, 0);

    auto* resource = directory + 24;
    auto* qpf = resource + 4;
    std::memcpy(qpf, "C700_QPF_DATA\0\0", 16);
    store32(qpf + 16, fontCount);

    auto* records = qpf + 20 + 4 * fontCount;
    unsigned offset = 0;
    for (unsigned i = 0; i < fontCount; ++i) {
        store32(qpf + 20 + i * 4, offset);
        const auto& font = fonts[i];
        store32(records + offset, uint32_t(font.size()));
        std::memcpy(records + offset + 4, font.data(), font.size());
        const auto padded = unsigned((4 + font.size() + 3) & ~size_t(3));
        offset += padded;
    }
    store32(resource, records - qpf + offset);
    return true;
}

}  // namespace frondZaurusFontRom

#endif
