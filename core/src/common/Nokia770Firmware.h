#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "device_profile5.h"

namespace nokia770Firmware {

constexpr size_t pageData = 2048, pageRaw = 2112;
constexpr size_t kernelOffset = 0x80000, kernelLimit = 2 * 1024 * 1024;
constexpr size_t rawOffset(size_t offset) { return offset / pageData * pageRaw + offset % pageData; }

inline size_t kernelLength(const uint8_t* header, size_t size) {
    if (!header || size < 48) return 0;
    const auto word = [header](size_t at) {
        return uint32_t(header[at]) | (uint32_t(header[at + 1]) << 8) |
               (uint32_t(header[at + 2]) << 16) | (uint32_t(header[at + 3]) << 24);
    };
    const auto length = word(44) - word(40);
    return word(36) == 0x016f2818 && length > 48 && length <= kernelLimit ? length : 0;
}

template <typename Read>
bool isNand(size_t size, Read read) {
    if (size != nokia770NandBytes5) return false;
    uint8_t cal[41], header[48];
    return read(rawOffset(0x20000), cal, sizeof(cal)) && std::memcmp(cal, "ConF", 4) == 0 &&
           std::memcmp(cal + 8, "product", 8) == 0 && std::memcmp(cal + 36, "SU-18", 5) == 0 &&
           read(rawOffset(kernelOffset), header, sizeof(header)) && kernelLength(header, sizeof(header));
}

}
