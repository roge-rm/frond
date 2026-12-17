#pragma once
#include <cstdint>

// Fixed 512-byte blocks, CSD v1 C_SIZE and C_SIZE_MULT, shared with the SPI encoder.
// fullCSize lets C_SIZE reach 0xFFF (1 GiB at 512-byte blocks); the Maemo cards use it.
// The 68k machines keep the smaller C_SIZE, so their CSD bytes and 1 GiB refusal stay as saved.
inline bool legacyCardLayout(uint64_t blocks, uint32_t& mult, uint32_t& size, bool fullCSize = false) {
    if (blocks < 4) return false;
    for (mult = 0; mult < 8; ++mult)
        if ((blocks >> (mult + 2)) < (fullCSize ? 0x1001u : 0x1000u)) break;
    if (mult > 7) return false;
    size = (blocks >> (mult + 2)) - 1;
    return (uint64_t(1) << (mult + 2)) * (size + 1) == blocks;
}
