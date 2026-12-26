#ifndef FROND_CLIE_TJ_AUDIO_H
#define FROND_CLIE_TJ_AUDIO_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#include "audio_queue.h"
#include "imx1_boot_probe.h"
#include "imx1_clie_i2c.h"
#include "zodiac_audio.h"

// The codec's digital volume as a 16.16 gain: registers 0x0c and 0x0d in half decibels down, 0xff off. Register 6
// bit 5 mutes, and bit 4 has register 0x0c set both sides. Only the left is used, the ROM writes both alike.
inline uint32_t clieTjCodecGain(const Imx1ClieI2c& codec) {
    const unsigned down = codec.codecRegister(0x0c);
    if (down == 0xff || (codec.codecRegister(6) & 0x20)) return 0;
    return uint32_t(std::lround(65536.0 * std::pow(10.0, -double(down) / 40.0)));
}

// Whether the codec's sound comes out: at the speaker with register 1 bit 3 (its amplifier) set, at the headphones with
// bits 1 and 2 (theirs) set and the jack not muted. The mute is PB15 high on the TJ35, the companion chip's pin 5.15 on
// the TJ37, whose DAL takes it low to play to the headphones and high to stop (0x1a830, 0x1af48). The DAL turns on the
// pair the jack's switch asks for (TJ35 0x18c24, TJ37 0x1a73c).
inline bool clieTjCodecHeard(const Imx1Machine* machine, const Imx1MachineAudio& audio, const Imx1ClieI2c& codec, bool headphones) {
    if (!headphones) return codec.codecRegister(1) & 8;
    if (!(codec.codecRegister(1) & 6)) return false;
    constexpr uint32_t pin = 1u << 15;
    const auto& board = *imx1MachineClieBoard(machine);
    if (board.hasAsic()) return !(board.asicPort(1) & pin);
    return (audio.gpioBDriven & pin) && !(audio.gpioBData & pin);
}

// The PWM output's square wave as samples at the host's rate, each the average over its time.
class ClieTjTone {
   public:
    void set(const Imx1MachineTone& t) {
        // 32 fraction bits of a period. Tones past half the host's rate are left out.
        const auto next = t.period ? (__uint128_t(t.rateNumerator) << 32) /
                                         (__uint128_t(t.rateDenominator) * t.period * ZodiacAudioOutput::hostRate) : 0;
        step = next >> 31 ? 0 : uint64_t(next);
        high = t.period ? (uint64_t(t.high) << 32) / t.period : 0;
        if (!step || !high || high >> 32) step = phase = 0;
    }
    bool playing() const { return step != 0; }
    int32_t next() {
        const uint64_t end = phase + step;
        const int64_t on = int64_t(highUpTo(end) - highUpTo(phase));
        phase = end & 0xffffffff;
        // Centred, so a tone starting or ending shifts nothing.
        return int32_t((on * 65536 / int64_t(step) - int64_t(high >> 16)) * loudest / 65536);
    }

   private:
    // The wave from low to high. The guest's own volume is the width of the pulse.
    static constexpr int64_t loudest = 12288;
    uint64_t highUpTo(uint64_t at) const { return (at >> 32) * high + std::min(at & 0xffffffff, high); }
    uint64_t phase = 0, step = 0, high = 0;
};

// SSI1's words and the PWM's tones from the machine to the host's audio queue. While the codec plays, tones are added to
// its frames; without it they are frames of their own, and silence is none.
struct ClieTjPcmSink {
    const Imx1Machine* machine = nullptr;
    const Imx1ClieI2c* codec = nullptr;
    struct AudioQueue* queue = nullptr;
    bool enabled = false, suspended = false, headphones = false;
    ZodiacAudioOutput sound;
    ClieTjTone tone;
    uint64_t toneTicks = 0;
    bool codecPlayed = false;

    static void word(void* context, uint16_t value, unsigned slot) {
        auto& s = *static_cast<ClieTjPcmSink*>(context);
        if (slot == 0) {
            const auto audio = imx1MachineAudio(s.machine);
            s.tone.set(imx1MachineTone(s.machine));
            s.sound.setRate(audio.rateNumerator, audio.rateDenominator);
            s.sound.setGain(clieTjCodecHeard(s.machine, audio, *s.codec, s.headphones) ? clieTjCodecGain(*s.codec) : 0);
        }
        s.sound.word(value, slot, push, &s);
    }
    static void push(void* context, uint32_t frame) {
        auto& s = *static_cast<ClieTjPcmSink*>(context);
        s.codecPlayed = true;
        if (s.tone.playing()) {
            const int32_t add = s.tone.next();
            const auto mix = [add](uint32_t half) { return uint16_t(std::clamp(int16_t(half) + add, -32768, 32767)); };
            frame = mix(frame & 0xffff) | uint32_t(mix(frame >> 16)) << 16;
        }
        if (s.queue && s.enabled && !s.suspended) audioQueuePush(s.queue, frame);
    }
    static void toneChange(void* context) { static_cast<ClieTjPcmSink*>(context)->catchUp(); }
    // The tone up to the machine's time, as the PWM has been since the last call.
    void catchUp() {
        const uint64_t now = imx1MachineGetStatus(machine).time.ticks, before = std::exchange(toneTicks, now);
        if (std::exchange(codecPlayed, false)) return;
        tone.set(imx1MachineTone(machine));
        if (!tone.playing() || now <= before || imx1MachineSystemStopped(machine)) return;
        constexpr uint64_t hz = 32768, rate = ZodiacAudioOutput::hostRate;
        // A second at most, should the host have been away.
        for (uint64_t n = std::min(now * rate / hz - before * rate / hz, rate); n; --n) {
            const uint32_t half = uint16_t(int16_t(tone.next()));
            if (queue && enabled && !suspended) audioQueuePush(queue, half | half << 16);
        }
    }
    // After a state load or reset: the stream starts again at the new state's next frame.
    void restart() {
        sound.restart();
        codecPlayed = false;
        toneTicks = imx1MachineGetStatus(machine).time.ticks;
        if (queue) audioQueueClear(queue);
    }
};

#endif
