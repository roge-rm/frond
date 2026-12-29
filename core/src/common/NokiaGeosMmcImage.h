#pragma once

#include "LegacyCardGeometry.h"

namespace frondNokiaGeosMmcImage {

inline constexpr uint64_t maxBytes = 1ull << 30;

inline bool fits(uint64_t bytes) {
    uint32_t multiplier = 0, size = 0;
    return bytes >= (16u << 10) && bytes <= maxBytes && bytes % 512 == 0 &&
           legacyCardLayout(bytes / 512, multiplier, size, true);
}

}
