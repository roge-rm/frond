#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace HpLx {

inline constexpr size_t romBytes = 0x9086a8;
inline constexpr size_t dumpBytes = 32u << 20;

// Return the length of the stock CE 2.0 image inside a raw ROM or a full flash dump.
inline size_t firmwareSize(const uint8_t* data, size_t size) {
    if (!data || (size != romBytes && size != dumpBytes)) return 0;

    constexpr uint32_t base = 0x80000000;
    constexpr size_t header = 0x9066ac;
    constexpr size_t modules = header + 0x54;
    constexpr unsigned moduleCount = 125;
    constexpr char boardModule[] = "hplib.dll";

    const auto word = [data](size_t at) {
        return uint32_t(data[at]) | (uint32_t(data[at + 1]) << 8) |
               (uint32_t(data[at + 2]) << 16) | (uint32_t(data[at + 3]) << 24);
    };
    // The SH-3 reset stub loads the kernel entry and jumps there.
    if (word(0) != 0x00090009 || word(4) != 0x0009d001 || word(8) != 0x0009402b ||
        word(12) != 0x8000b578)
        return 0;
    if (word(header + 8) != base || word(header + 12) != base + romBytes ||
        word(header + 16) != moduleCount || word(header + 48) != 146)
        return 0;

    for (unsigned i = 0; i < moduleCount; ++i) {
        const size_t entry = modules + i * 32;
        const uint32_t name = word(entry + 16) - base;
        if (name > romBytes - sizeof(boardModule) ||
            std::memcmp(data + name, boardModule, sizeof(boardModule)) != 0)
            continue;

        // Both executable and object records must be inside the ROM.
        const uint32_t executable = word(entry + 20) - base;
        const uint32_t objects = word(entry + 24) - base;
        if (executable > romBytes - 0x60 || objects > romBytes - 24) return 0;
        return std::all_of(data + romBytes, data + size, [](uint8_t b) { return b == 0xff; }) ? romBytes : 0;
    }
    return 0;
}

// What --any-firmware still asks of an image for the HP 360LX: a raw ROM or full flash dump size. Returns the
// ROM's length inside it, or 0.
inline size_t layoutSize(size_t size) { return size == romBytes || size == dumpBytes ? romBytes : 0; }

}  // namespace HpLx
