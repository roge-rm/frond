#ifndef FROND_GEOFOX_KEYS_H
#define FROND_GEOFOX_KEYS_H

#include <array>
#include <cstdint>

namespace geofoxKeys {
constexpr unsigned columns = 8, rows = 12;

inline uint16_t scan(const std::array<uint16_t, columns>& matrix, uint8_t kscan) {
    if (kscan >= 8 && kscan < 16) return matrix[kscan - 8] & 0xfff;
    if (kscan != 0) return 0;

    uint16_t pressed = 0;
    for (const auto column : matrix) pressed |= column;
    return pressed & 0xfff;
}
}

#endif
