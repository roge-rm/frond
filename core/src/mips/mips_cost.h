#pragma once

#include <cstdint>

// A forward BEQZ or BNEZ that falls through can issue with a NOP slot.
inline bool be300BranchPair(unsigned pc, unsigned op) {
    return !(pc & 7) && (op & 0xf81f8000u) == 0x10000000u;
}

// A word store needs the address before it needs the data. A forwarded
// value saves one load stall unless it also supplies the address.
inline bool be300ForwardStore(unsigned op, unsigned load) {
    return load && (op >> 26) == 43 && (op >> 16 & 31) == load && (op >> 21 & 31) != load;
}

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
    // Page numbers start at one. Direct addresses have no page cost.
    static unsigned mappedPage(uint32_t va) { return va >> 30 == 2 ? 0 : (va >> 12) + 1; }
    struct Word {
        uint32_t page{}, remaining{};
    } word;
    struct Chain {
        uint32_t pages[4]{}, next{};
        bool touch(uint32_t page) {
            unsigned i = 0;
            while (i < 4 && pages[i] && pages[i] != page) ++i;
            bool replace = i == 4;
            if (replace) --i;
            for (; i; --i) pages[i] = pages[i-1];
            pages[0] = page;
            return replace;
        }
    } chain;

    // Estimate from dependent load chains. Beyond four pages, a new page
    // slows up to five successive loads. Further replacements overlap.
    void wordLoad(uint32_t va, unsigned rs, unsigned rt, unsigned previous, uint32_t value,
                  unsigned change, unsigned replace) {
        const unsigned page = mappedPage(va);
        unsigned left = 0;
        if (previous && previous == rs && word.page && page && change) {
            // Across a loop branch, keep history on the current page or
            // when the next chain follows the last pointer to another page.
            if (word.page != chain.pages[0]) {
                if (word.page != chain.next) chain = {};
                if (chain.next || page != word.page) chain.touch(word.page);
            }
            if (page != word.page && chain.touch(page)) word.remaining = 5;
            if (word.remaining) {
                cycles += replace;
                left = word.remaining - 1;
            } else if (page != word.page) cycles += change;
            if (chain.pages[0]) chain.next = rt ? mappedPage(value) : 0;
        }
        word = rt && change ? Word{page, left} : Word{};
    }
    // TagLo format. The low ten address bits come from the virtual index.
    uint32_t instruction[2048]{}, data[1024]{};
    struct Prediction {
        uint32_t pc{}, target{};
        bool valid{};
    } history[8]{};

    // Last physical tag used in each VR4131 set with 32-byte I and 16-byte D lines.
    // CACHE and other line sizes can change the same tag slots between grants.
    struct Recent {
        struct Fetch {
            uint32_t physical, mask;
        } instruction[8]{};
        uint32_t data[512]{};
        void invalidate(bool writeOrRead, unsigned index, unsigned shift) {
            if (writeOrRead) {
                data[index & 511] = 0;
                if (shift == 5) data[(index & 255) + 256] = 0;
            } else instruction[(index >> 5) & 7].mask &= ~(1u << (index & 31));
        }
    } recent;
};
