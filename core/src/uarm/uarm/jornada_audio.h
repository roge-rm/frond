#ifndef FROND_JORNADA_AUDIO_H
#define FROND_JORNADA_AUDIO_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <utility>

namespace jornadaAudio {
inline int16_t scale(int16_t sample, uint32_t gain) {
    const auto value = int64_t(sample) * gain / 65536;
    return int16_t(std::clamp<int64_t>(value, -32768, 32767));
}

inline uint32_t gainDb(double db) {
    return uint32_t(std::lround(65536.0 * std::pow(10.0, db / 20.0)));
}

inline uint32_t stereo(int16_t left, int16_t right) {
    return uint16_t(left) | (uint32_t(uint16_t(right)) << 16);
}

class Output {
   public:
    using Sink = std::function<void(uint32_t)>;
    static constexpr uint32_t hostRate = 44100;

    void setSink(Sink next) {
        sink = std::move(next);
        reset();
    }

    // Host conversion restarts at a stream boundary or after a state load.
    void reset() {
        numerator = denominator = 0;
        phase = 0;
        left = right = 0;
    }

    void sample(uint32_t frame, uint32_t rateNumerator, uint32_t rateDenominator) {
        if (!sink || !rateNumerator || !rateDenominator) return;
        if (numerator != rateNumerator || denominator != rateDenominator) {
            reset();
            numerator = rateNumerator;
            denominator = rateDenominator;
        }

        const auto l = int16_t(frame), r = int16_t(frame >> 16);
        uint64_t remaining = uint64_t(hostRate) * denominator;
        while (remaining) {
            const uint64_t span = std::min(remaining, numerator - phase);
            left += int64_t(l) * int64_t(span);
            right += int64_t(r) * int64_t(span);
            phase += span;
            remaining -= span;
            if (phase == numerator) {
                sink(stereo(int16_t(left / numerator), int16_t(right / numerator)));
                phase = 0;
                left = right = 0;
            }
        }
    }

   private:
    Sink sink;
    uint32_t numerator = 0, denominator = 0;
    uint64_t phase = 0;
    int64_t left = 0, right = 0;
};
}  // namespace jornadaAudio

#endif
