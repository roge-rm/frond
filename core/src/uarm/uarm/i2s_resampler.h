#ifndef _I2S_RESAMPLER_H_
#define _I2S_RESAMPLER_H_

#include <algorithm>
#include <cstdint>

#include "audio_queue.h"

// Averages I2S frames at numerator / denominator Hz into the 44.1 kHz host queue.
struct I2sResampler {
    uint32_t numerator{}, denominator{}, phase{};
    int64_t left{}, right{};

    bool Valid() const {
        if (!numerator) return !denominator && !phase && !left && !right;
        return numerator == 576000 && denominator > 0 && denominator <= 127 && phase < numerator &&
            left >= -32768ll * phase && left <= 32767ll * phase &&
            right >= -32768ll * phase && right <= 32767ll * phase;
    }

    bool RateIs(uint32_t newNumerator, uint32_t newDenominator) const {
        return numerator == newNumerator && denominator == newDenominator;
    }

    void SetRate(uint32_t newNumerator, uint32_t newDenominator) {
        *this = {};
        numerator = newNumerator;
        denominator = newDenominator;
    }

    void Push(AudioQueue* queue, int32_t leftSample, int32_t rightSample) {
        // Each wire frame spans 44100 * denominator units at the host rate.
        uint32_t remaining = 44100 * denominator;
        while (remaining) {
            const uint32_t span = std::min(remaining, numerator - phase);
            remaining -= span;
            phase += span;
            left += int64_t(leftSample) * span;
            right += int64_t(rightSample) * span;
            if (phase == numerator) {
                const auto l = uint16_t(left / numerator);
                const auto r = uint16_t(right / numerator);
                audioQueuePush(queue, l | (uint32_t(r) << 16));
                phase = 0;
                left = right = 0;
            }
        }
    }

    template <typename T>
    void Serialize(T& helper) {
        helper.Do32(numerator).Do32(denominator).Do32(phase).Do64(left).Do64(right);
    }
};

#endif
