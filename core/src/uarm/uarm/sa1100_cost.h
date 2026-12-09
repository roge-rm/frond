#ifndef FROND_SA1100_COST_H
#define FROND_SA1100_COST_H

#include <cstdint>

// Intel SA-1100/1110 Developer's Manuals, table 8-1, with the 3.6864 MHz crystal.
constexpr uint32_t sa1100ClockHz(uint32_t ppcr) {
    const uint32_t ccf = ppcr & 31;
    return ccf < 12 ? 3'686'400u * (16 + 4 * ccf) : 0;
}

enum class Sa1100Bus { read, fill, write, bufferedWrite, writeback, drain };

struct Sa1100WriteBuffer {
    static constexpr uint32_t firstWord = 6, nextWord = 2;

    static constexpr unsigned entries = 8;
    uint64_t ready[entries];
    unsigned next;

    uint64_t drainedAt(uint64_t now) const {
        // Each enqueued write completes after the preceding one, including when the ring wraps.
        const uint64_t last = ready[(next + entries - 1) % entries];
        return last > now ? last : now;
    }

    uint32_t charge(Sa1100Bus op, uint64_t now) {
        // Core clocks for a memory bus at half clock, pending the board's burst timing.
        const uint64_t drained = drainedAt(now);
        switch (op) {
            case Sa1100Bus::read:
            case Sa1100Bus::write:
                return drained - now + firstWord;
            case Sa1100Bus::fill:
                return drained - now + firstWord + 7 * nextWord;
            case Sa1100Bus::bufferedWrite:
            case Sa1100Bus::writeback: {
                const uint64_t issue = ready[next] > now ? ready[next] : now;
                ready[next] = drained + firstWord + (op == Sa1100Bus::writeback ? 3 * nextWord : 0);
                next = (next + 1) % entries;
                return issue - now;
            }
            case Sa1100Bus::drain:
                return drained - now;
        }
        return 0;
    }
};

#endif
