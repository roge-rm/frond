#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string_view>

#include "sync/Sha256.h"

namespace a300Firmware {
inline constexpr size_t norBytes = 16u << 20;
inline constexpr size_t updaterBytes = norBytes - (128u << 10);

inline constexpr std::string_view stockHashes[] = {
    "cbb1a64330466def751a08c16672f28985f13482b917497e3cfaf6b65b64c7b0",
    "73c6c27e610ba61517026831f2533033bca6b52023428f51c70a9d64e1ecabb6",
    "06820c41ea1a3c82c27e2e34962aca2c8f98e59e61c879f2af3a81a19c753c9e",
};

inline bool IsStock(const uint8_t* data, size_t size) {
    if (!data || (size != updaterBytes && size != norBytes)) return false;
    if (std::memcmp(data, "\xfe\x03\x00\xea", 4) ||
        std::memcmp(data + 0x60024, "\x18\x28\x6f\x01", 4) ||
        std::memcmp(data + 0x160000, "\x45\x3d\xcd\x28", 4))
        return false;
    if (size == norBytes && !std::all_of(data + updaterBytes, data + size, [](uint8_t byte) {
            return byte == 0xff;
        }))
        return false;
    const auto hash = frondSync::Sha256Hex(data, updaterBytes);
    return std::find(std::begin(stockHashes), std::end(stockHashes), hash) != std::end(stockHashes);
}
}
