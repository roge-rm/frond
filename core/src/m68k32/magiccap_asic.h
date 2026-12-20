#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "m68k32_cpu.h"

namespace MagicCap {

class Asic {
   public:
    static constexpr uint32_t base = 0x21000000;
    static constexpr unsigned bytes = 0x100;

    struct Lcd {
        uint32_t start;
        uint32_t end;
        unsigned stride;
        unsigned rows;
    };

    std::optional<Lcd> lcd() const;

    explicit Asic(bool extended = false, bool envoy = false) : astro(extended), envoy(envoy) {}

    std::optional<M68k32::BusResult> access(const M68k32::Access& request);
    struct AudioEvents {
        uint8_t ringHalf{};
        uint16_t firstSample{}, endSample{};
        bool inputSample{};
    };

    AudioEvents advance(unsigned cycles, uint32_t clockHz, bool capture = false, bool render = false);
    unsigned audioRateHz() const;
    uint32_t audioRingAddress() const { return uint32_t(readWord(0x50)) << 12; }
    bool audioEnabled() const { return readWord(0x4e) & 1; }
    bool speakerEnabled() const {
        return (readWord(0x4e) & 0x1001) == 0x1001 &&
               !(readWord(0x54) & 0x0400) && (readWord(0x56) & 0x00f0) != 0x00f0;
    }
    unsigned idleClocks(unsigned grant, uint32_t clockHz) const;
    void setPowerStatus(uint16_t value) { powerStatus = value; }
    void raiseInterrupt(unsigned group, uint16_t bits);
    bool interruptPending() const;
    bool peripheralInterruptPending() const;
    bool setPowerButton(bool down);
    void setLockSwitch(bool locked);
    bool locked() const { return powerStatus & 4; }

    struct BatteryReadings {
        uint16_t main{0x0340};
        uint16_t backup{0x0340};
    };
    void setBatteryReadings(BatteryReadings readings) { battery = readings; }
    BatteryReadings batteryReadings() const { return battery; }
    void setPen(unsigned x, unsigned y, bool down);

    struct EnvoyDisplay {
        bool backlight{};
        bool backlightDim{};
        bool messageWaitingLed{};
        bool inServiceLed{};
        uint8_t contrastDac{};
    };
    EnvoyDisplay envoyDisplay() const;

    template <class Archive> void envoySession(Archive& archive) {
        archive.Do32(sentryLatch).Do32(sentryShift).Do8(sentryBytes)
            .Require(sentryLatch <= 0xffffff && sentryShift <= 0xffffff && sentryBytes <= 4,
                     "Envoy Sentry phase");
    }

    void magicBusInterrupt(bool asserted);
    void magicBusReceiveComplete();
    uint16_t magicBusDivider() const { return readWord(0xa0); }

    uint16_t infraredPending() const { return readWord(0xb0); }
    void infraredInterrupt(uint16_t bits);

    bool unlocked() const { return unlockPhase == 3; }

    template <class Archive> void session(Archive& archive) {
        archive.DoBuffer(registers.data(), registers.size()).DoBool(penDown).Do32(penX).Do32(penY)
            .Do32(adcDeadline).Do32(delayDeadline).Do32(audioDeadline).Do8(audioHalf)
            .Do16(adcSample).DoEnum(penSample, 3).DoBool(adcRunning).DoBool(delayRunning)
            .DoBool(compareArmed).Do32(unlockPhase).Do16(powerStatus).Do32(ticks)
            .Do32(counterTicks).Do32(counterFraction).Do64(tickFraction).Do32(tickClock)
            .Require(unlockPhase <= 3 && counterFraction < 1000, "ASIC phase");
    }

   private:
    uint16_t readWord(unsigned offset) const;
    uint32_t readLong(unsigned offset) const;
    void updatePeripherals(unsigned offset, unsigned width);
    uint16_t samplePen() const;
    unsigned audioBlockTicks() const;
    bool mapped(unsigned offset) const;
    uint8_t readByte(unsigned offset) const;
    void writeByte(unsigned offset, uint8_t value);

    enum class PenSample { pressure, x, y };

    bool astro;
    bool envoy;
    std::array<uint8_t, bytes> registers{};
    bool penDown{};
    unsigned penX{}, penY{};
    uint32_t adcDeadline{};
    uint32_t delayDeadline{};
    uint32_t audioDeadline{};
    uint8_t audioHalf{4};
    uint16_t adcSample{};
    PenSample penSample{PenSample::pressure};
    bool adcRunning{};
    bool delayRunning{};
    bool compareArmed{};
    BatteryReadings battery{};
    unsigned unlockPhase{};
    uint16_t powerStatus{};
    uint32_t ticks{};
    uint32_t counterTicks{};
    unsigned counterFraction{};
    uint64_t tickFraction{};
    uint32_t tickClock{};
    uint32_t sentryLatch{};
    uint32_t sentryShift{};
    uint8_t sentryBytes{};
};

}  // namespace MagicCap
