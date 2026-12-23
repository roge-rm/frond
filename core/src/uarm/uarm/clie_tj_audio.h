#ifndef FROND_CLIE_TJ_AUDIO_H
#define FROND_CLIE_TJ_AUDIO_H

#include <cmath>
#include <cstdint>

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

// Whether the speaker amplifier is on: PB15 low on the TJ35, the companion chip's pin 5.15 low on the TJ37.
// ASSUMPTION "CLIÉ TJ37 amplifier": pin 5.15 has PB15's sense.
inline bool clieTjAmplifierOn(const Imx1Machine* machine, const Imx1MachineAudio& audio) {
    constexpr uint32_t pin = 1u << 15;
    const auto& board = *imx1MachineClieBoard(machine);
    if (board.hasAsic()) return !(board.asicPort(1) & pin);
    return (audio.gpioBDriven & pin) && !(audio.gpioBData & pin);
}

// SSI1's words from the machine to the host's audio queue, as ZodiacPcmSink has it for the Zodiac.
struct ClieTjPcmSink {
    const Imx1Machine* machine = nullptr;
    const Imx1ClieI2c* codec = nullptr;
    struct AudioQueue* queue = nullptr;
    bool enabled = false, suspended = false;
    ZodiacAudioOutput sound;

    static void word(void* context, uint16_t value, unsigned slot) {
        auto& s = *static_cast<ClieTjPcmSink*>(context);
        if (slot == 0) {
            const auto audio = imx1MachineAudio(s.machine);
            s.sound.setRate(audio.rateNumerator, audio.rateDenominator);
            s.sound.setGain(clieTjAmplifierOn(s.machine, audio) ? clieTjCodecGain(*s.codec) : 0);
        }
        s.sound.word(value, slot, push, &s);
    }
    static void push(void* context, uint32_t frame) {
        auto& s = *static_cast<ClieTjPcmSink*>(context);
        if (s.queue && s.enabled && !s.suspended) audioQueuePush(s.queue, frame);
    }
    // After a state load or reset: the stream starts again at the new state's next frame.
    void restart() {
        sound.restart();
        if (queue) audioQueueClear(queue);
    }
};

#endif
