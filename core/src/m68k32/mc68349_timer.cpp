#include "mc68349_timer.h"

#include <algorithm>

namespace Mc68349 {

uint16_t Timer::read(unsigned offset) const {
    switch (offset) {
        case 0: return module;
        case 4: return vector;
        case 6: return control;
        case 8:
            return events | ((events & control & 0x7000) ? 0x8000 : 0) | (!gate ? 0x0800 : 0) |
                   (active() ? 0x0400 : 0) | (output ? 0x0200 : 0) |
                   (compareOutput ? 0x0100 : 0) | prescaler;
        case 10: return captured;
        case 12: return preload[0];
        case 14: return preload[1];
        case 16: return compareValue;
        default: return 0;
    }
}

void Timer::write(unsigned offset, uint16_t value, uint16_t mask) {
    if (!offset) {
        module = mergeRegister(module, value, mask & 0xe08f);
        return;
    }
    if (module & 0x8000) return;
    switch (offset) {
        case 4: vector = mergeRegister(vector, value, mask & 0x07ff); break;
        case 6: {
            control = mergeRegister(control, value, mask);
            if (!(control & 0x8000)) {
                captured = counter = 0;
                prescaler = 0xff;
                halfClock = usingSecondPreload = finished = compareOutput = measuring = false;
                reload = true;
                output = (control & 3) == 3;
            }
            break;
        }
        case 8: events &= ~(value & mask & 0x7000); break;
        case 10: break;
        case 12: case 14: {
            auto& target = preload[(offset - 12) / 2];
            target = mergeRegister(target, value, mask);
            break;
        }
        case 16: compareValue = mergeRegister(compareValue, value, mask); break;
    }
}

void Timer::resetRegisters() {
    const auto config = module;
    const bool oldGate = gate;
    *this = {};
    module = config;
    gate = oldGate;
}

bool Timer::active() const {
    const unsigned mode = (control >> 2) & 7;
    if (module & 0x8000) return false;
    if (mode == 7) return (control & 0x0200) && gate;
    if ((control & 0x8200) != 0x8200 || finished) return false;
    if (mode == 4 || mode == 5) return measuring;
    return !(control & 0x0800) || gate || !mode;
}

void Timer::pulseOutput(bool compare) {
    switch (control & 3) {
        case 1: output = !output; break;
        case 2: output = compare; break;
        case 3: output = !compare; break;
    }
}

void Timer::advanceSelected(unsigned clocks) {
    const unsigned mode = (control >> 2) & 7;
    if (!active() || mode == 7) return;
    const unsigned tap = (control >> 5) & 7;
    const unsigned divider = control & 0x400 ? (tap ? 1u << tap : 256) : 1;
    const unsigned phase = (0xff - prescaler) & (divider - 1);
    auto ticks = (uint64_t{clocks} + phase) / divider;
    prescaler -= clocks;
    while (ticks && !finished) {
        if (reload) {
            counter = mode >= 4 ? 0xffff : preload[usingSecondPreload];
            reload = false;
            --ticks;
            if (counter) continue;
        }
        const bool compare = compareValue && compareValue < counter;
        const unsigned distance = compare ? counter - compareValue : counter;
        const auto count = std::min<uint64_t>(distance, ticks);
        counter -= count;
        ticks -= count;
        if (count != distance) break;
        if (!compare || !mode) pulseOutput(compare);
        if (compare) {
            events |= 0x1000;
            compareOutput = true;
        } else {
            events |= 0x4000;
            compareOutput = false;
            reload = true;
            if (mode == 3 && usingSecondPreload) finished = true;
            if (mode == 2 || mode == 3) usingSecondPreload = !usingSecondPreload;
        }
    }
    if (mode || !(events & 0x2000)) captured = counter;
}

void Timer::advance(unsigned systemClocks) {
    const uint64_t clocks = uint64_t{systemClocks} + halfClock;
    halfClock = clocks & 1;
    if (!(control & 0x100)) advanceSelected(clocks / 2);
}

void Timer::externalClocks(unsigned clocks) {
    if (control & 0x100) advanceSelected(clocks);
}

void Timer::setGate(bool asserted) {
    if (asserted == gate) return;
    gate = asserted;
    if (!(control & 0x0800) || (control & 0x8200) != 0x8200) return;
    const unsigned mode = (control >> 2) & 7;
    if (mode == 4 || mode == 5) {
        if (gate && !finished && !measuring) {
            measuring = true;
            return;
        }
        if (measuring && gate == (mode == 5)) {
            measuring = false;
            finished = true;
            events |= 0x2000;
        }
    } else if (!gate) {
        events |= 0x2000;
    }
}

Interrupt Timer::interrupt() const {
    if ((events & control & 0x7000) == 0) return {};
    return {uint8_t(vector >> 8), uint8_t(module & 15), uint8_t(vector)};
}

}  // namespace Mc68349
