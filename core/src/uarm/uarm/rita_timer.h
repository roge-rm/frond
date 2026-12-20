#ifndef FROND_RITA_TIMER_H
#define FROND_RITA_TIMER_H

#include <array>
#include <cstdint>

class RitaIntc;

class RitaTimer {
   public:
    uint32_t read(unsigned offset, uint64_t clocks) const;
    void write(unsigned offset, uint32_t value, uint32_t mask, RitaIntc& intc);
    void advance(uint64_t clocks, RitaIntc& intc);
    static uint32_t clocksToTick(uint64_t clocks);
    template <typename A> void archive(A& a) {
        a.DoBuffer32(hs.data(), hs.size()).DoBuffer32(slowRegs.data(), slowRegs.size())
            .Do32(lastCounter).Do32(watchdogFeed);
    }

   private:
    std::array<uint32_t, 9> hs{};
    std::array<uint32_t, 16> slowRegs{};
    uint32_t lastCounter = 0;
    uint32_t watchdogFeed = 0;
};

#endif
