#include "rita_timer.h"

#include "rita_intc.h"

namespace {
constexpr uint32_t coreHz = 156'000'000;
constexpr uint32_t counterHz = 32768;
constexpr uint32_t compareBits[] = {1, 8, 0x40};
}

uint32_t RitaTimer::clocksToTick(uint64_t clocks) {
    const uint32_t phase = (clocks % coreHz * counterHz) % coreHz;
    return (coreHz - phase + counterHz - 1) / counterHz;
}

uint32_t RitaTimer::read(unsigned offset, uint64_t clocks) const {
    if (offset == 8) return uint32_t(clocks / coreHz * counterHz +
                                     clocks % coreHz * counterHz / coreHz);
    if (offset < 0x100) return hs[offset / 4];
    return slowRegs[(offset - 0x100) / 4];
}

void RitaTimer::write(unsigned offset, uint32_t value, uint32_t mask, RitaIntc& intc) {
    auto& reg = offset < 0x100 ? hs[offset / 4] : slowRegs[(offset - 0x100) / 4];
    if (offset == 0) {
        reg &= ~(value & mask & 7);
        for (unsigned i = 0; i < 3; ++i)
            if (value & mask & (1u << i)) intc.set(1 + i, false);
    } else if (offset != 8) {
        // EKern pulses bit 1 after each kernel tick, and programs the timeout at +0x518.
        if (offset == 0x104 && (value & mask & 2) && !(reg & 2)) {
            watchdogFeed = lastCounter;
            intc.set(4, false);
        }
        reg = (reg & ~mask) | (value & mask);
    }
}

void RitaTimer::advance(uint64_t clocks, RitaIntc& intc) {
    const uint32_t counter = read(8, clocks);
    const uint32_t span = counter - lastCounter;
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t distance = hs[6 + i] - lastCounter;
        if ((hs[5] & compareBits[i]) && distance && distance <= span) {
            hs[0] |= 1u << i;
            intc.set(1 + i, true);
        }
    }
    const uint32_t timeout = slowRegs[0x18 / 4];
    if ((slowRegs[0] & 1) && timeout && counter - watchdogFeed >= timeout)
        intc.set(4, true);
    lastCounter = counter;
}
