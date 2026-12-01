#pragma once

#include <array>
#include <cstdint>

namespace Sh7707 {

class Timers {
   public:
    void reset(bool powerOn = true);
    bool read(uint32_t address, unsigned size, uint32_t& value);
    bool write(uint32_t address, unsigned size, uint32_t value);

    // rtcCycles is in 32.768 kHz crystal cycles. The result counts CMT DMA requests.
    uint64_t advance(uint64_t peripheralCycles, uint64_t rtcCycles,
                     bool tmuEnabled = true, bool cmtEnabled = true);

    uint64_t idlePeripheralLimit(bool tmuEnabled) const;
    uint64_t idleRtcLimit() const;
    void stopTmuPeripheralInputs();
    void enterStandby();
    void setTimerClockPin(bool high, bool tmuEnabled = true);

    bool tmuUsesRtc(unsigned channel) const;
    bool tmuInterrupt(unsigned channel) const;
    uint32_t moduleInterrupts(bool tmuClock) const;
    bool interruptsChanged() const { return irqChanged; }
    void clearInterruptChange() { irqChanged = false; }
    bool tmuCaptureInterrupt() const;
    bool rtcOscillatorEnabled() const;
    bool rtcAlarmInterrupt() const;
    bool rtcPeriodicInterrupt() const;
    bool rtcCarryInterrupt() const;

   private:
    struct TmuChannel {
        uint32_t reload{0xffffffff};
        uint32_t counter{0xffffffff};
        uint16_t control{};

        bool count(uint64_t ticks);
    };

    std::array<TmuChannel, 3> tmu{};
    uint8_t timerOutputControl{};
    uint8_t timerStart{};
    unsigned tmuPhase{};
    uint32_t timerCapture{};
    bool timerClockHigh{};
    bool irqChanged{};

    uint16_t cmtStart{};
    uint16_t cmtControl{};
    uint16_t cmtCounter{};
    uint16_t cmtCompare{0xffff};
    unsigned cmtPhase{};
    bool cmtFlagRead{};

    // Hardware leaves the battery-backed calendar undefined at first power-on.
    std::array<uint8_t, 7> calendar{0, 0, 0, 6, 1, 1, 0};
    std::array<uint8_t, 6> alarm{};
    uint16_t rtcPhase{};
    uint8_t rtcControl1{};
    uint8_t rtcControl2{0x09};

    bool readTmu(uint32_t address, unsigned size, uint32_t& value) const;
    bool writeTmu(uint32_t address, unsigned size, uint32_t value);
    bool readRtc(uint32_t address, unsigned size, uint32_t& value) const;
    bool writeRtc(uint32_t address, unsigned size, uint32_t value);
    bool readCmt(uint32_t address, unsigned size, uint32_t& value);
    bool writeCmt(uint32_t address, unsigned size, uint32_t value);
    void writeCmtRegister(unsigned index, uint16_t value);

    unsigned cmtTicksUntilCompare() const;
    uint64_t advanceCmt(uint64_t cycles);
    uint64_t advanceRtc(uint64_t cycles);
    void incrementSecond();
    void incrementMinute();
    void checkAlarm();
};

}  // namespace Sh7707
