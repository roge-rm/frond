#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace tosa {

enum class AudioOutput { muted, speaker, speakerWithHeadphoneTap, headphones };

struct DacClock {
    static constexpr uint64_t second = 1'000'000'000;
    static uint32_t Rate(bool variable, uint16_t rate) {
        if (!variable) return 48000;
        constexpr std::array<uint32_t, 9> rates{8000, 11025, 12000, 16000, 22050,
                                                24000, 32000, 44100, 48000};
        const auto above = std::lower_bound(rates.begin(), rates.end(), rate);
        if (above == rates.end()) return rates.back();
        if (above == rates.begin()) return rates.front();
        return *above - rate <= rate - *(above - 1) ? *above : *(above - 1);
    }

    unsigned Advance(uint64_t now, uint32_t rate) {
        if (!active || now < clock || !rate) {
            active = rate != 0;
            clock = now;
            phase = 0;
            return 0;
        }
        const auto elapsed = std::min(now - clock, second);
        clock = now;
        phase += elapsed * rate;
        const auto due = phase / second;
        phase %= second;
        // Skip old frames once a scheduling gap exceeds the PXA FIFO depth.
        return std::min<uint64_t>(due, 16);
    }

    template <typename T> void Serialize(T& helper) {
        helper.DoBool(active).Do64(clock).Do64(phase);
    }

    bool active = false;
    uint64_t clock = 0, phase = 0;
};

inline AudioOutput SelectAudioOutput(bool headphonesInserted, bool headphoneUnmuted) {
    if (!headphonesInserted)
        return headphoneUnmuted ? AudioOutput::speakerWithHeadphoneTap : AudioOutput::speaker;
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
    const auto headphonePcm = [&]() -> uint32_t {
        if ((hp | dac) & 0x8000 || (power1 & 0x0010) || (power2 & 0x4000)) return 0;
        const auto l = power1 & 0x0200 ? 0 : apply(left, hp >> 8, dac >> 8);
        const auto r = power1 & 0x0100 ? 0 : apply(right, hp, dac);
        return uint16_t(l) | (uint32_t(uint16_t(r)) << 16);
    };
    if (route == AudioOutput::headphones) return headphonePcm();
    const bool headphoneMix = mixer & 0x0100;
    const bool speakerOff = (out2 & 0x8000) || (power1 & 0x0008) || (power2 & 0x0400) ||
                            (headphoneMix ? (dac & 0x8000) : ((dac & 0x4000) || (power1 & 0x0080)));
    if (speakerOff) {
        // Stock Sharp routes playback to the board's unmuted headphone path with OUT2
        // powered down. Use its mono board output while the jack is empty.
        if (route != AudioOutput::speakerWithHeadphoneTap ||
            !(out2 & 0x8000) || !(power1 & 0x0008) || !(dac & 0x4000))
            return 0;
        const uint32_t stereo = headphonePcm();
        const auto mono = uint16_t((int16_t(stereo) + int16_t(stereo >> 16)) / 2);
        return mono | (uint32_t(mono) << 16);
    }
    const auto l = apply(left, out2 >> 8, dac >> 8);
    const auto r = apply(right, out2, dac);
    const auto mono = int16_t((int(r) + (out2 & 0x0040 ? l : -int(l))) / 2);
    return uint16_t(mono) | (uint32_t(uint16_t(mono)) << 16);
}

}  // namespace tosa
