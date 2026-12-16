#ifndef FROND_CORTEX_A8_CACHE_H
#define FROND_CORTEX_A8_CACHE_H

#include <array>
#include <cstdint>
#include <cstring>

// The 16 KiB Cortex-A8 L1 caches are physically tagged. The instruction cache
// indexes by VA and the data cache by PA.
struct CortexA8L1Cache {
    static constexpr unsigned lineBytes = 64;
    static constexpr unsigned setCount = 64;
    static constexpr unsigned wayCount = 4;
    static constexpr uint32_t invalid = 1;

    struct Line {
        uint32_t physical;
        bool dirty;
        std::array<uint32_t, lineBytes / sizeof(uint32_t)> words;
    };

    std::array<std::array<Line, wayCount>, setCount> sets;
    std::array<uint8_t, setCount> next;

    void clear() {
        next.fill(0);
        for (auto& set : sets)
            for (auto& line : set) {
                line.physical = invalid;
                line.dirty = false;
                line.words.fill(0);
            }
    }

    unsigned setIndex(uint32_t address) const { return address / lineBytes % setCount; }
    uint32_t lineAddress(uint32_t address) const { return address & ~(lineBytes - 1u); }

    Line* find(uint32_t va, uint32_t pa) {
        for (auto& line : sets[setIndex(va)])
            if (line.physical == lineAddress(pa)) return &line;
        return nullptr;
    }

    Line& select(uint32_t va) {
        const unsigned index = setIndex(va);
        auto& set = sets[index];
        for (auto& line : set)
            if (line.physical == invalid) return line;
        // Replacement is deterministic so a saved guest can continue with the same cache.
        Line& victim = set[next[index]];
        next[index] = (next[index] + 1) % wayCount;
        return victim;
    }

    void invalidate(uint32_t va, uint32_t pa) {
        if (auto* line = find(va, pa)) {
            line->physical = invalid;
            line->dirty = false;
            line->words.fill(0);
        }
    }
};

#endif
