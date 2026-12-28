#pragma once

#include <cstdint>

namespace tosa {

enum class AudioOutput { muted, speaker, headphones };

inline AudioOutput SelectAudioOutput(bool headphonesInserted, bool headphoneUnmuted) {
    if (!headphonesInserted) return AudioOutput::speaker;
    return headphoneUnmuted ? AudioOutput::headphones : AudioOutput::muted;
}

// LOUT2/ROUT2 drive the two terminals of one speaker. HPOUTL/R stay separate.
template <typename ApplyGain>
uint32_t Playback(AudioOutput route, uint32_t sample, uint16_t out2, uint16_t hp, uint16_t dac,
                  uint16_t mixer, uint16_t power1, uint16_t power2, ApplyGain gain) {
    if (route == AudioOutput::muted || (power2 & 0x0a00)) return 0;
    const auto apply = [&](int16_t pcm, unsigned volume, unsigned dacGain) {
        return gain(pcm, volume & 0x3f, dacGain & 0x1f);
    };
    const int16_t left = power1 & 0x4000 ? 0 : int16_t(sample);
    const int16_t right = power1 & 0x2000 ? 0 : int16_t(sample >> 16);
    if (route == AudioOutput::headphones) {
        if ((hp | dac) & 0x8000 || (power1 & 0x0010) || (power2 & 0x4000)) return 0;
        const auto l = power1 & 0x0200 ? 0 : apply(left, hp >> 8, dac >> 8);
        const auto r = power1 & 0x0100 ? 0 : apply(right, hp, dac);
        return uint16_t(l) | (uint32_t(uint16_t(r)) << 16);
    }
    const bool headphoneMix = mixer & 0x0100;
    if ((out2 & 0x8000) || (power1 & 0x0008) || (power2 & 0x0400) ||
        (headphoneMix ? (dac & 0x8000) : ((dac & 0x4000) || (power1 & 0x0080))))
        return 0;
    const auto l = apply(left, out2 >> 8, dac >> 8);
    const auto r = apply(right, out2, dac);
    const auto mono = int16_t((int(r) + (out2 & 0x0040 ? l : -int(l))) / 2);
    return uint16_t(mono) | (uint32_t(uint16_t(mono)) << 16);
}

}  // namespace tosa
