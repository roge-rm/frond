#pragma once

#include <cstdint>

namespace Sh7707 {

struct ClockInput {
    uint32_t hz = 15'000'000;  // EXTAL, crystal or CKIO, as selected by MD2–MD0.
    unsigned mode = 0;
    bool rtcOscillator = true;
};

struct ClockRates {
    uint32_t cpu;
    uint32_t bus;
    uint32_t peripheral;
    uint32_t rtc;
    bool quarterBus{};
};

class Cpg {
   public:
    enum class WatchdogReset { none, powerOn, manual };
    enum class Power { running, sleep, standby, waking };

    explicit Cpg(ClockInput input = {}) : input(input) {}

    void reset(bool powerOn, bool watchdog = false);
    bool read(uint32_t address, unsigned size, uint32_t& value) const;
    bool write(uint32_t address, unsigned size, uint32_t value);
    ClockRates clocks() const;
    uint64_t idlePeripheralLimit() const;
    WatchdogReset advance(uint64_t peripheralCycles);
    void enterSleep();
    void beginWake();
    void finishSleep();
    bool settling() const { return pllSettling; }
    bool quarterBus() const;
    bool stopsPeripheralsWhileSettling() const { return pllSettling && input.mode < 3; }
    bool watchdogInterrupt() const { return (wtcsr & 0x48) == 0x08; }
    Power power() const { return mode; }
    uint8_t standbyControl() const { return stbcr; }
    uint8_t moduleControl() const { return stbcr2; }
    bool sleepStopsBusController() const { return stbcr3 & 0x80; }

   private:
    ClockInput input;
    Power mode = Power::running;
    uint16_t frqcr = 0x0102;
    uint8_t stbcr = 0;
    uint8_t stbcr2 = 0;
    uint8_t stbcr3 = 0;
    uint8_t wtcnt = 0;
    uint8_t wtcsr = 0;
    uint32_t watchdogPhase = 0;
    bool pllSettling = false;
    bool standbyGuard = false;
    bool wakeAwaitingHandler = false;

    unsigned multiplier(uint16_t control) const;
    unsigned watchdogDivider() const;
};

}  // namespace Sh7707
