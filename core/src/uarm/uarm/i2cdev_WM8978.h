#ifndef FROND_I2CDEV_WM8978_H
#define FROND_I2CDEV_WM8978_H

// The Wolfson WM8978 codec (or a close relative) on the iPAQ rx5915's IIC bus at 7-bit 0x1a. It's write only: each
// transfer is the register number with the value's bit 8, then bits 7:0. Writing R0 resets the registers. wavedev.dll
// keeps its own copy of them (at 0x16490f8), which matches the data sheet's reset values.
// ASSUMPTION "rx5915 codec": the part and its register bits are from the WM8978 data sheet as remembered, checked
// against the reset table and what wavedev.dll writes.
// What the model uses:
//   R1 bias and PLL power, R2 headphone drivers, ADCs and input PGAs, R3 DACs, mixers and speaker drivers
//   R4 the DAC and ADC left/right swaps and mono, R6 the clock source and dividers, R36-39 the PLL
//   R10 soft mute, R11/R12 DAC volume and R15/R16 ADC volume (0.5 dB a step down from 0xff, 0 mutes)
//   R43 inverts ROUT2 (the speaker across both outputs), R46 input PGA mute, R49-R51 the mixers
//   R52-R55 headphone and speaker volume (1 dB a step, 0x39 is 0 dB, bit 6 mutes)
// The equalizer (R18-22), 3D (R41), ALC, limiter and notch keep their settings and aren't applied to the sound.
// ASSUMPTION "rx5915 output gain": the output drivers' gain above 0 dB isn't applied, so full scale never clips.
// ASSUMPTION "rx5915 mic level": the host's full scale stands for the ADC's full scale after the PGA and boost,
// so MicSen and the AGC don't change the recorded level.
// ASSUMPTION "rx5915 mic wiring": the built-in microphone is on the right input and a headset's on the left
// (wavedev.dll powers the right ADC alone with GPG8 low). No headset microphone is modelled, so the left is silent.

#include <cstdint>

#include "s3c2442_blocks.h"

class Wm8978 : public S3cAudioCodec {
   public:
    static constexpr uint8_t address = 0x1a;
    static constexpr unsigned registers = 58;
    Wm8978() { reset(); }

    void reset() override {
        static constexpr uint16_t defaults[registers] = {
            0,     0,     0,     0,     0x050, 0,     0x140, 0,     0,     0,     0,     0x0ff, 0x0ff, 0,     0x100,
            0x0ff, 0x0ff, 0,     0x12c, 0x02c, 0x02c, 0x02c, 0x02c, 0,     0x032, 0,     0,     0,     0,     0,
            0,     0,     0x038, 0x00b, 0x032, 0,     0x008, 0x00c, 0x093, 0x0e9, 0,     0,     0,     0,     0x033,
            0x010, 0x010, 0x100, 0x100, 0x002, 0x001, 0x001, 0x039, 0x039, 0x039, 0x039, 0x001, 0x001};
        for (unsigned i = 0; i < registers; ++i) regs[i] = defaults[i];
        phase = idle;
        high = 0;
    }

    void start(uint8_t addressByte) override { phase = addressByte == address << 1 ? registerNext : idle; }
    void write(uint8_t byte) override {
        if (phase == registerNext) {
            high = byte;
            phase = valueNext;
        } else if (phase == valueNext) {
            ++writes;
            set(high >> 1, uint16_t((high & 1) << 8 | byte));
            phase = registerNext;
        }
    }
    uint8_t read() override { return 0xff; }
    void stop() override { phase = idle; }

    void set(unsigned reg, uint16_t value) {
        if (reg == 0) reset();
        else if (reg < registers) regs[reg] = value & 0x1ff;
    }
    uint16_t reg(unsigned r) const { return r < registers ? regs[r] : 0; }

    // The PLL's output over its input, in 2^-24: R = N + K / 2^24, the input halved with PLLPRESCALE, the output
    // divided by four (f2 / 4). Then R6's MCLKDIV. With the PLL off (CLKSEL clear) MCLK is taken as it is.
    uint32_t sysclk(uint32_t mclk) const {
        static constexpr uint8_t halves[8] = {2, 3, 4, 6, 8, 12, 16, 24};
        uint64_t clock = mclk;
        if (regs[6] & 0x100) {
            const uint32_t n = regs[36] & 0xf;
            const uint32_t k = uint32_t(regs[37] & 0x3f) << 18 | uint32_t(regs[38]) << 9 | regs[39];
            const uint64_t r = uint64_t(n) << 24 | k;
            const uint32_t prescale = (regs[36] & 0x10) ? 2 : 1;
            // Rounded, as K is a cut-off fraction.
            clock = (clock * r / prescale + (uint64_t{1} << 25)) >> 26;
        }
        return uint32_t(clock * 2 / halves[(regs[6] >> 5) & 7]);
    }
    // R6 MS: the codec drives the IIS clocks, at SYSCLK / 256 frames a second.
    bool master() const { return regs[6] & 1; }

    bool audible(bool headphones) const override {
        if (!powered() || !(regs[3] & 3) || (regs[10] & 0x40)) return false;
        return headphones ? (regs[2] & 0x180) != 0 : (regs[3] & 0x60) != 0;
    }
    // One IIS frame through the DACs, the output mixers and the headphone or speaker drivers.
    void play(int16_t& left, int16_t& right, bool headphones) const override {
        int32_t in[2] = {left, right};
        if (regs[4] & 4) { in[0] = right; in[1] = left; }
        if (regs[4] & 1) in[1] = in[0];
        const int32_t dac[2] = {(regs[3] & 1) ? volume(in[0], regs[11]) : 0, (regs[3] & 2) ? volume(in[1], regs[12]) : 0};
        int32_t mix[2] = {0, 0};
        if (regs[3] & 4) mix[0] = ((regs[50] & 1) ? dac[0] : 0) + ((regs[49] & 0x20) ? dac[1] : 0);
        if (regs[3] & 8) mix[1] = ((regs[51] & 1) ? dac[1] : 0) + ((regs[49] & 0x40) ? dac[0] : 0);
        int32_t out[2];
        if (headphones) {
            out[0] = (regs[2] & 0x80) ? drive(mix[0], regs[52]) : 0;
            out[1] = (regs[2] & 0x100) ? drive(mix[1], regs[53]) : 0;
        } else {
            out[0] = (regs[3] & 0x40) ? drive(mix[0], regs[54]) : 0;
            out[1] = (regs[3] & 0x20) ? drive(mix[1], regs[55]) : 0;
            // One speaker between LOUT2 and the inverted ROUT2: both channels, at half each.
            if (regs[43] & 0x10) out[0] = out[1] = (out[0] + out[1]) / 2;
        }
        left = clip(out[0]);
        right = clip(out[1]);
    }

    bool adcOn() const override { return powered() && (regs[2] & 3); }
    // A microphone sample through the right ADC and its volume.
    void record(int16_t sample, int16_t out[2]) const override {
        const bool input = (regs[2] & 2) && (regs[2] & 8) && !(regs[46] & 0x40);
        out[0] = 0;
        out[1] = input ? clip(volume(sample, regs[16])) : 0;
        if (regs[4] & 2) { out[0] = out[1]; out[1] = 0; }
    }

    uint64_t writes = 0;
    bool stateValid() const {
        for (const uint16_t r : regs)
            if (r > 0x1ff) return false;
        return phase <= valueNext;
    }
    template <class A> void state(A& a) { a.DoBuffer16(regs, registers).Do8(phase).Do8(high).Do64(writes); }

   private:
    // VMID and the bias up, not asleep, and the PLL running when it's the clock.
    bool powered() const {
        return (regs[1] & 3) && (regs[1] & 8) && !(regs[2] & 0x40) && (!(regs[6] & 0x100) || (regs[1] & 0x20));
    }
    static int16_t clip(int32_t v) { return int16_t(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
    // 0.5 dB a step down, 12 steps a halving, so the gains are the same on every host.
    static int32_t attenuate(int32_t sample, uint32_t steps) {
        static constexpr uint32_t frac[12] = {65536, 61870, 58409, 55142, 52057, 49145,
                                              46396, 43801, 41350, 39037, 36854, 34792};
        const uint32_t shift = steps / 12;
        return shift >= 16 ? 0 : int32_t(int64_t(sample) * (frac[steps % 12] >> shift) / 65536);
    }
    static int32_t volume(int32_t sample, uint16_t r) { return (r & 0xff) ? attenuate(sample, 0xff - (r & 0xff)) : 0; }
    static int32_t drive(int32_t sample, uint16_t r) {
        const unsigned v = r & 0x3f;
        return (r & 0x40) ? 0 : attenuate(sample, v < 0x39 ? (0x39 - v) * 2 : 0);
    }

    enum : uint8_t { idle, registerNext, valueNext };
    uint16_t regs[registers];
    uint8_t phase, high;
};

#endif
