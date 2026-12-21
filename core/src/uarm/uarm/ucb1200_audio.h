#ifndef FROND_UCB1200_AUDIO_H
#define FROND_UCB1200_AUDIO_H

#include <array>

#include "jornada_audio.h"

namespace ucb1200Audio {
constexpr uint16_t divisorMask = 0x7f, gainMask = 0xf80, attenuationMask = 0x1f;
constexpr uint16_t clip = 1u << 6, loop = 1u << 8, mute = 1u << 13, input = 1u << 14, output = 1u << 15;
constexpr uint16_t controlAMask = divisorMask | gainMask;
constexpr uint16_t controlBMask = attenuationMask | loop | mute | input | output;

inline uint32_t inputGain(uint16_t controlA) {
    static const auto gains = [] {
        std::array<uint32_t, 16> values{};
        for (unsigned step = 0; step < values.size(); ++step) values[step] = jornadaAudio::gainDb(step * 1.5);
        return values;
    }();
    return gains[std::min<unsigned>((controlA & gainMask) >> 7, 15)];
}

inline uint32_t outputGain(uint16_t controlB) {
    static const auto gains = [] {
        std::array<uint32_t, 24> values{};
        for (unsigned step = 0; step < values.size(); ++step) values[step] = jornadaAudio::gainDb(-3.0 * step);
        return values;
    }();
    const unsigned code = controlB & attenuationMask;
    const unsigned attenuation = (code & 7) + ((code & 16) ? 16 : (code & 8));
    return gains[attenuation];
}

inline int16_t playback(uint16_t sample, uint16_t controlB) {
    if (!(controlB & output) || (controlB & mute)) return 0;
    return jornadaAudio::scale(int16_t(sample & 0xfff0), outputGain(controlB));
}

inline uint16_t record(int16_t sample, uint16_t controlA, uint16_t& controlB) {
    if (!(controlB & input)) return 0;
    const auto value = int64_t(sample) * inputGain(controlA) / 65536;
    if (value < -32768 || value > 32767) controlB |= clip;
    return uint16_t(int16_t(std::clamp<int64_t>(value, -32768, 32767))) & 0xfff0;
}

inline uint16_t writeControlB(uint16_t previous, uint16_t value) {
    return (value & controlBMask) | (previous & ~value & clip);
}
}  // namespace ucb1200Audio

#endif
