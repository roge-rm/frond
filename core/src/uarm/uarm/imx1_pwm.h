#ifndef FROND_IMX1_PWM_H
#define FROND_IMX1_PWM_H

#include <cstdint>
#include <array>
#include "imx1_reference_time.h"

enum class Imx1PwmAccess { ok, unmapped, width, sideEffect, externalInput };

// MC9328MX1RM chapter 22. Functional timing, without a board output connection.
class Imx1Pwm {
   public:
    // liveChanges lets a write change the clock of a running PWM or shorten its period, which starts the period again.
    Imx1PwmAccess access(uint32_t address, uint32_t size, bool write, uint32_t& value, bool liveChanges = false);
    static const char* registerName(uint32_t address);
    static constexpr uint64_t interruptSource = uint64_t(1) << 34;
    void advance(uint64_t hclkCycles);
    void advancePerclk1(uint64_t cycles);
    bool referenceRatioSupported(uint64_t denominator) const;
    void advanceReference(uint64_t numerator, uint64_t denominator);
    bool resetting() const { return resetRemaining != 0; }
    bool enabled() const { return control & 0x10; }
    // Enabled with a non-zero active sample, so the output isn't held low: the Zodiac's power LED is lit.
    bool driving() const { return enabled() && activeKnown && activeSample != 0; }
    bool usesPerclk1() const { return enabled() && !(control & 0x8000); }
    bool interruptOutput() const { return irq && (control & 0x40); }
    bool usesReference() const { return enabled() && (control & 0x8000); }
    // Source clocks until the current period ends, 0 when disabled.
    uint64_t idleQuietCycles() const {
        if (!enabled()) return 0;
        const uint64_t divisor = uint64_t(2u << (control & 3)) * (((control >> 8) & 127) + 1);
        if (counter >= periodLength() || sourcePhase >= divisor) return 1;
        return uint64_t(periodLength() - counter) * divisor - sourcePhase;
    }
    uint64_t idleQuietReferenceSteps(uint64_t numerator, uint64_t denominator) const {
        return imx1StepsUntil(referencePhase, referenceDenominator, numerator, denominator, idleQuietCycles());
    }
    // On the CLK32 source, the end of the period idleQuietReferenceSteps looks for, as the phase/den and the whole
    // periods to it. False off it.
    bool referenceEvent(uint64_t& phase, uint64_t& den, uint64_t& target) const {
        if (!usesReference()) return false;
        phase = referencePhase; den = referenceDenominator; target = idleQuietCycles();
        return true;
    }
    // The square wave on the output in PERCLK1 clocks, with the newest sample taken as playing already. A period of 0
    // with the PWM off, without a sample or on CLK32.
    struct Tone { uint32_t period = 0, high = 0; };
    Tone tone() const {
        if (!usesPerclk1() || (!count && !activeKnown)) return {};
        const uint32_t divisor = (2u << (control & 3)) * (((control >> 8) & 127) + 1), length = periodLength();
        const uint32_t high = count ? fifo[(head + count - 1) % fifo.size()] : activeSample;
        return {length * divisor, (high < length ? high : length) * divisor};
    }
    // -1 means the active sample has not been supplied.
    int output() const;
    static constexpr uint32_t stateVersion = 1;
    template <class A> void state(A& a) {
        a.Do32(resetRemaining).Do32(control).Do32(period).Do32(counter).Do32(sourcePhase);
        a.Do16(sample).Do16(activeSample).DoBool(sampleKnown).DoBool(activeKnown).DoBool(irq);
        a.DoBuffer16(fifo.data(), fifo.size()).Do32(head).Do32(count).Do32(repeatsRemaining);
        a.Do64(referencePhase).Do64(referenceDenominator);
        a.Require(head < fifo.size() && count <= fifo.size() && referenceDenominator, "pwm fifo");
    }

   private:
    uint32_t resetRemaining = 0;
    uint32_t control = 0, period = 0xfffe, counter = 0, sourcePhase = 0;
    uint16_t sample = 0, activeSample = 0;
    bool sampleKnown = false, activeKnown = false, irq = false;
    std::array<uint16_t, 4> fifo{};
    unsigned head = 0, count = 0, repeatsRemaining = 0;
    uint64_t referencePhase = 0, referenceDenominator = 1;
    uint32_t periodLength() const { return (period == 0xffff ? 0xfffe : period) + 2; }
    void advanceSource(uint64_t cycles);
    void advanceCounter(uint64_t ticks);
    void newPeriod();
    void freeze();
};
#if defined(__GLIBCXX__) && defined(__x86_64__)
static_assert(sizeof(Imx1Pwm) == 64, "update state() and stateVersion");
#endif

#endif
