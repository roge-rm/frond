#include "sh7707_cpg.h"

namespace Sh7707 {
namespace {

constexpr uint32_t frqcrAddress = 0xffffff80;
constexpr uint32_t stbcrAddress = 0xffffff82;
constexpr uint32_t wtcntAddress = 0xffffff84;
constexpr uint32_t wtcsrAddress = 0xffffff86;
constexpr uint32_t stbcr2Address = 0xffffff88;
constexpr uint32_t stbcr3Address = 0xffffff8a;
constexpr uint8_t standby = 0x80;
constexpr uint8_t watchdogEnable = 0x80;
constexpr uint8_t watchdogMode = 0x40;
constexpr uint8_t manualReset = 0x20;
constexpr uint8_t watchdogOverflow = 0x10;
constexpr uint8_t intervalOverflow = 0x08;
constexpr unsigned clockShifts[] = {0, 1, 2, 0};
constexpr unsigned watchdogShifts[] = {0, 2, 4, 5, 6, 8, 10, 12};

}  // namespace

Cpg::Cpg(ClockInput input) : input(input) { updateRunningClocks(); }

void Cpg::reset(bool powerOn, bool watchdog) {
    mode = Power::running;
    pllSettling = standbyGuard = wakeAwaitingHandler = false;
    watchdogPhase = 0;
    if (powerOn) {
        stbcr = stbcr2 = stbcr3 = 0;
        if (!watchdog) {
            frqcr = 0x0102;
            wtcnt = wtcsr = 0;
            updateRunningClocks();
        }
    }
}

unsigned Cpg::multiplier(uint16_t control) const {
    return (input.mode < 3 || (control & 0x80)) ? 1u << clockShifts[(control >> 4) & 3] : 1;
}

void Cpg::updateRunningClocks() {
    uint32_t base = input.hz;
    switch (input.mode) {
        case 1: base *= 4; break;
        case 5: base /= 2; break;
        case 6: base = 14'745'600; break;
        case 7: base = 11'075'600; break;
    }
    const uint32_t pll = base * multiplier(frqcr);
    runningClocks = {
        pll >> clockShifts[(frqcr >> 2) & 3],
        base,
        (input.mode < 3 ? pll : base) >> clockShifts[frqcr & 3],
        input.rtcOscillator ? 32'768u : 0,
    };
}

ClockRates Cpg::stoppedClocks() const {
    if (mode == Power::standby) return {0, 0, 0, runningClocks.rtc};
    const bool quarter = quarterBus();
    return {0, runningClocks.bus >> (quarter ? 2 : 0), runningClocks.peripheral, runningClocks.rtc, quarter};
}

bool Cpg::read(uint32_t address, unsigned size, uint32_t& value) const {
    if (address == frqcrAddress && size == 2) {
        value = frqcr;
        return true;
    }
    if (size != 1) return false;
    switch (address) {
        case stbcrAddress: value = stbcr; break;
        case wtcntAddress: value = wtcnt; break;
        case wtcsrAddress: value = wtcsr; break;
        case stbcr2Address: value = stbcr2; break;
        case stbcr3Address: value = stbcr3; break;
        default: return false;
    }
    return true;
}

bool Cpg::write(uint32_t address, unsigned size, uint32_t value) {
    if (size == 1) {
        switch (address) {
            case stbcrAddress:
                stbcr = value & 0x87;
                if (!(stbcr & standby)) standbyGuard = false;
                return true;
            case stbcr2Address: stbcr2 = uint8_t(value); return true;
            case stbcr3Address: stbcr3 = value & 0x81; return true;
            default: return false;
        }
    }
    if (size != 2) return false;
    switch (address) {
        case frqcrAddress: {
            const uint16_t control = value & 0x03ff;
            const bool pllChanged = ((frqcr ^ control) & 0x30) && (input.mode < 3 || (control & 0x80));
            const bool pllStarted = input.mode >= 3 && !(frqcr & 0xc0) && (control & 0xc0) == 0xc0;
            if ((pllChanged || pllStarted) && !(wtcsr & watchdogEnable)) {
                watchdogPhase = 0;
                pllSettling = true;
            }
            frqcr = control;
            updateRunningClocks();
            return true;
        }
        case wtcntAddress:
            if ((value & 0xff00) == 0x5a00) {
                wtcnt = uint8_t(value);
                watchdogPhase = 0;
            }
            return true;
        case wtcsrAddress:
            if ((value & 0xff00) == 0xa500) {
                const uint8_t flags = watchdogOverflow | intervalOverflow;
                if ((value ^ wtcsr) & (watchdogEnable | 7)) watchdogPhase = 0;
                wtcsr = (value & ~flags) | (wtcsr & value & flags);
            }
            return true;
        default: return false;
    }
}

void Cpg::enterSleep() {
    if (stbcr & standby) {
        if (mode != Power::standby) watchdogPhase = 0;
        mode = Power::standby;
        standbyGuard = false;
    } else {
        mode = Power::sleep;
    }
}

void Cpg::beginWake() {
    if (mode == Power::standby) {
        mode = Power::waking;
        watchdogPhase = 0;
    }
}

void Cpg::finishSleep() {
    if (mode == Power::sleep) mode = Power::running;
    if (wakeAwaitingHandler) {
        wakeAwaitingHandler = false;
        standbyGuard = stbcr & standby;
    }
}

unsigned Cpg::watchdogShift() const {
    return stbcr3 & 1 ? 16 : watchdogShifts[wtcsr & 7];
}

uint64_t Cpg::idlePeripheralLimit() const {
    if (standbyGuard) return 0;
    if (!pllSettling && (wakeAwaitingHandler || !(wtcsr & watchdogEnable))) return UINT64_MAX;
    const unsigned shift = watchdogShift();
    if (watchdogPhase >= (1u << shift)) return 0;
    return (uint64_t(256 - wtcnt) << shift) - watchdogPhase - 1;
}

Cpg::WatchdogReset Cpg::advance(uint64_t peripheralCycles) {
    if (mode == Power::standby || wakeAwaitingHandler ||
        !(pllSettling || mode == Power::waking || standbyGuard || (wtcsr & watchdogEnable)))
        return WatchdogReset::none;

    const unsigned shift = watchdogShift();
    const unsigned mask = (1u << shift) - 1;
    watchdogPhase += peripheralCycles & mask;
    const uint64_t ticks = (peripheralCycles >> shift) + (watchdogPhase >> shift);
    watchdogPhase &= mask;
    const unsigned toOverflow = 256 - wtcnt;
    if (pllSettling) {
        if (ticks >= toOverflow) {
            wtcnt = 0;
            pllSettling = false;
            watchdogPhase = 0;
        } else {
            wtcnt += ticks;
        }
        return WatchdogReset::none;
    }
    if (mode == Power::waking) {
        if (ticks < toOverflow) {
            wtcnt += ticks;
            return WatchdogReset::none;
        }
        wtcnt = 0;
        watchdogPhase = 0;
        mode = Power::running;
        // The CPU must enter the wake handler before the guard counts time spent in it.
        wakeAwaitingHandler = true;
        return WatchdogReset::none;
    }
    if (standbyGuard) {
        if (ticks >= unsigned(128 - wtcnt)) {
            wtcnt = 0x80;
            enterSleep();
        } else {
            wtcnt += ticks;
        }
        return WatchdogReset::none;
    }
    wtcnt = uint8_t(wtcnt + ticks);
    if (ticks < toOverflow) return WatchdogReset::none;
    if (wtcsr & watchdogMode) {
        wtcsr |= watchdogOverflow;
        wtcnt = 0;
        return wtcsr & manualReset ? WatchdogReset::manual : WatchdogReset::powerOn;
    }
    wtcsr |= intervalOverflow;
    return WatchdogReset::none;
}

}  // namespace Sh7707
