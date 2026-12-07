#include "h4350_doc.h"

namespace H4350Doc {
namespace {
using Symbols = std::array<uint16_t, 4>;

// RS over GF(2^10), with polynomial x^10 + x^3 + 1 and roots 510 through 513.
constexpr Symbols generator{1, 954, 768, 954};

constexpr uint16_t multiply(uint16_t a, uint16_t b) {
    uint16_t result = 0;
    while (b) {
        if (b & 1) result ^= a;
        b >>= 1;
        a <<= 1;
        if (a & 0x400) a ^= 0x409;
    }
    return result;
}

constexpr auto makeRemainders() {
    std::array<Symbols, 1024> table{};
    for (unsigned symbol = 0; symbol < table.size(); ++symbol)
        for (unsigned i = 0; i < generator.size(); ++i)
            table[symbol][i] = multiply(symbol, generator[i]);
    return table;
}
constexpr auto remainders = makeRemainders();

void addSymbol(Symbols& state, uint16_t symbol) {
    const auto& carry = remainders[state[3]];
    state = {uint16_t(symbol ^ carry[0]), uint16_t(state[0] ^ carry[1]),
             uint16_t(state[1] ^ carry[2]), uint16_t(state[2] ^ carry[3])};
}

Ecc pack(const Symbols& state, uint8_t parity) {
    const auto [a, b, c, d] = state;
    return {uint8_t(d >> 2), parity, uint8_t((c << 4) | (b >> 6)),
            uint8_t((d << 6) | (c >> 4)), uint8_t(a), uint8_t((b << 2) | (a >> 8))};
}

Symbols unpack(const Ecc& ecc) {
    return {uint16_t(ecc[4] | ((ecc[5] & 3) << 8)),
            uint16_t((ecc[5] >> 2) | ((ecc[2] & 15) << 6)),
            uint16_t((ecc[2] >> 4) | ((ecc[3] & 63) << 4)),
            uint16_t((ecc[3] >> 6) | (ecc[0] << 2))};
}

Ecc dataRemainder(const uint8_t* sector) {
    Symbols state{};
    uint8_t parity = 0;
    uint32_t bits = 0;
    unsigned count = 6;  // Pad the sector and trailing parity byte to 10-bit symbols.
    for (unsigned index = 0; index <= sectorBytes; ++index) {
        const uint8_t value = index == sectorBytes ? parity : sector[index ^ 1];
        if (index < sectorBytes) parity ^= value;
        bits = (bits << 8) | value;
        count += 8;
        if (count >= 10) {
            count -= 10;
            addSymbol(state, (bits >> count) & 0x3ff);
        }
    }
    for (unsigned i = 0; i < generator.size(); ++i) addSymbol(state, 0);
    return pack(state, parity);
}

// The hardware signature for an all-ones sector fixes the encoder's initial state.
constexpr Ecc erasedWrite{0x4b, 0x00, 0xe2, 0x0e, 0x93, 0xf7};
}

Ecc EncodeEcc(const uint8_t* sector) {
    static const Ecc erasedRemainder = [] {
        std::array<uint8_t, sectorBytes> erased;
        erased.fill(0xff);
        return dataRemainder(erased.data());
    }();
    Ecc result = dataRemainder(sector);
    for (unsigned i = 0; i < result.size(); ++i) result[i] ^= erasedRemainder[i] ^ erasedWrite[i];
    return result;
}

Ecc ReadSyndrome(const uint8_t* sector, const uint8_t* stored) {
    Ecc difference = EncodeEcc(sector);
    for (unsigned i = 0; i < difference.size(); ++i) difference[i] ^= stored[i];
    // The byte parity precedes the four check symbols in the decoder. The four
    // trailing zero symbols put the remainder in the hardware syndrome order.
    Symbols state{difference[1], 0, 0, 0};
    const Symbols check = unpack(difference);
    for (auto symbol = check.rbegin(); symbol != check.rend(); ++symbol) addSymbol(state, *symbol);
    for (unsigned i = 0; i < generator.size(); ++i) addSymbol(state, 0);
    return pack(state, difference[1]);
}
}
