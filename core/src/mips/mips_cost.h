#pragma once

#include <cstdint>

struct MipsTiming {
    unsigned mult, dmult, div, ddiv, afterMove, taken, compactTaken;
};

// Intervening clocks before an accumulate, then branch delay including the slot.
// U15509E, chapter 4 and the MACC and MADD16 hazard tables.
inline constexpr MipsTiming vr4110Timing{1, 4, 36, 68, 2, 1, 1};
inline constexpr MipsTiming vr4120Timing{1, 3, 36, 68, 2, 2, 3};

inline constexpr MipsTiming vr4130Timing{1, 3, 36, 68, 2, 2, 3};

struct MipsCost {
    uint32_t pairPc{}, pairDest{}, previousLoad{};
    bool pair{};
    uint64_t cycles{}, mdReady{}, accumulateReady{};
    unsigned load{};
    bool store{};
    // TagLo format. The low ten address bits come from the virtual index.
    uint32_t instruction[2048]{}, data[1024]{};
    struct Prediction {
        uint32_t pc{}, target{};
        bool valid{};
    } history[8]{};
};
