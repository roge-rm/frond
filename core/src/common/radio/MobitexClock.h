#ifndef FROND_MOBITEX_CLOCK_H
#define FROND_MOBITEX_CLOCK_H

#include <algorithm>
#include <cstdint>

namespace frondRadio {

class MobitexClock {
   public:
    void Reset(uint64_t cycles, uint32_t clocksPerSecond) {
        lastCycle = cycles;
        rate = std::max(1u, clocksPerSecond);
        nanos = 0;
        remainder = 0;
    }

    void SetRate(uint64_t cycles, uint32_t clocksPerSecond) {
        clocksPerSecond = std::max(1u, clocksPerSecond);
        if (rate == clocksPerSecond) return;
        Now(cycles);
        // Carry the fraction of a nanosecond into the new cycle rate.
        remainder = uint64_t(remainder) * clocksPerSecond / rate;
        rate = clocksPerSecond;
    }

    uint64_t Now(uint64_t cycles) {
        if (cycles > lastCycle) {
            constexpr uint64_t nanosPerSecond = 1'000'000'000;
            const auto delta = cycles - lastCycle;
            const auto partial = (delta % rate) * nanosPerSecond + remainder;
            nanos += (delta / rate) * nanosPerSecond + partial / rate;
            remainder = partial % rate;
            lastCycle = cycles;
        }
        return nanos;
    }

    template <typename Chunk>
    void Save(Chunk& chunk, uint64_t cycles) {
        chunk.Put64(Now(cycles));
        chunk.Put32(rate);
        chunk.Put32(remainder);
    }

    template <typename Chunk>
    bool Load(Chunk& chunk, uint64_t cycles, uint32_t clocksPerSecond) {
        const auto elapsed = chunk.Get64();
        const auto savedRate = chunk.Get32();
        const auto savedRemainder = chunk.Get32();
        if (!savedRate || savedRemainder >= savedRate) return false;

        lastCycle = cycles;
        nanos = elapsed;
        rate = savedRate;
        remainder = savedRemainder;
        SetRate(cycles, clocksPerSecond);
        return true;
    }

   private:
    uint64_t lastCycle{0};
    uint64_t nanos{0};
    uint32_t rate{1};
    uint32_t remainder{0};
};

}  // namespace frondRadio

#endif
