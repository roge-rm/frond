#pragma once

#include "mc68349_registers.h"

namespace Mc68349 {

// The timers are present on the MC68340, the earlier chip detected by the ROM.
class Timer {
   public:
    uint16_t read(unsigned offset) const;
    void write(unsigned offset, uint16_t value, uint16_t mask);
    void advance(unsigned systemClocks);
    void resetRegisters();
    void externalClocks(unsigned clocks);
    void setGate(bool asserted);
    Interrupt interrupt() const;
    uint16_t configuration() const { return module; }

    template <class Archive> void session(Archive& archive) {
        archive.Do16(module).Do16(vector).Do16(control).Do16(events)
            .Do16(counter).Do16(captured).Do16(compareValue).Do16(preload[0]).Do16(preload[1])
            .Do8(prescaler).DoBool(halfClock).DoBool(gate).DoBool(output)
            .DoBool(usingSecondPreload).DoBool(finished).DoBool(reload)
            .DoBool(compareOutput).DoBool(measuring);
    }

   private:
    void advanceSelected(unsigned clocks);
    bool active() const;
    void pulseOutput(bool compare);

    uint16_t module{0x80};
    uint16_t vector{0x000f};
    uint16_t control{};
    uint16_t events{};
    uint16_t counter{};
    uint16_t captured{};
    uint16_t compareValue{};
    uint16_t preload[2]{};
    uint8_t prescaler{0xff};
    bool halfClock{};
    bool gate{};
    bool output{};
    bool usingSecondPreload{};
    bool finished{};
    bool reload{true};
    bool compareOutput{};
    bool measuring{};
};

}  // namespace Mc68349
