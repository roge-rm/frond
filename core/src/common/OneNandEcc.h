#ifndef FROND_ONENAND_ECC_H
#define FROND_ONENAND_ECC_H

#include <cstdint>

// The three parity bytes OneNAND keeps for 512 bytes of data: twelve pairs of column and row bits.
inline void oneNandEcc(const uint8_t* data, uint8_t* dest) {
    unsigned indexParity = 0;
    uint8_t columns = 0;
    for (unsigned i = 0; i < 512; ++i) {
        columns ^= data[i];
        if (__builtin_parity(data[i])) indexParity ^= i << 3;
    }
    for (unsigned bit = 0; bit < 8; ++bit)
        if (columns & (1u << bit)) indexParity ^= bit;
    const unsigned parity = __builtin_parity(columns);
    unsigned ecc = 0xffffff;
    for (unsigned i = 0; i < 12; ++i) {
        const unsigned odd = (indexParity >> i) & 1;
        ecc ^= ((odd << 1) | (odd ^ parity)) << (2 * i);
    }
    for (unsigned i = 0; i < 3; ++i) dest[i] = uint8_t(ecc >> (8 * i));
}

#endif
