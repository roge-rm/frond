#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace hheDspCapture {

constexpr unsigned imaChannels(unsigned format) {
    return (format & 4) ? 2 : 1;
}

constexpr unsigned imaSampleRate(unsigned format) {
    constexpr unsigned rates[] = {44100, 22050, 11025, 8000};
    return rates[format & 3];
}

constexpr unsigned imaMonoBlockBytes(unsigned format) {
    constexpr unsigned sizes[] = {1024, 512, 256, 256};
    return sizes[format & 3];
}

constexpr unsigned imaBytesPerBlock(unsigned format) {
    return imaMonoBlockBytes(format) * imaChannels(format);
}

constexpr unsigned imaSamplesPerBlock(unsigned format) {
    return (imaMonoBlockBytes(format) - 4) * 2 + 1;
}

namespace detail {

constexpr std::array<int, 89> imaSteps = {
    7,    8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,
    25,   28,    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,
    88,   97,    107,   118,   130,   143,   157,   173,   190,   209,   230,   253,   279,
    307,  337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,
    1060, 1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749,  3024,  3327,
    3660, 4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

struct ImaChannel {
    int prediction;
    int index;

    uint8_t encode(int sample) {
        constexpr int indexDelta[] = {-1, -1, -1, -1, 2, 4, 6, 8};
        const int difference = sample - prediction;
        int remaining = difference < 0 ? -difference : difference;
        int step = imaSteps[index];
        int adjustment = step >> 3;
        unsigned magnitude = 0;
        for (unsigned bit = 4; bit != 0; bit >>= 1, step >>= 1) {
            if (remaining >= step) {
                magnitude |= bit;
                remaining -= step;
                adjustment += step;
            }
        }

        prediction = std::clamp(prediction + (difference < 0 ? -adjustment : adjustment),
                                -32768, 32767);
        index = std::clamp(index + indexDelta[magnitude], 0, int(imaSteps.size()) - 1);
        return static_cast<uint8_t>(magnitude | (difference < 0 ? 8 : 0));
    }
};

}  // namespace detail

// Each channel starts with a predictor and step index, then stores eight samples at a time.
inline void encodeImaBlock(const int16_t* interleavedPcm, unsigned format, uint8_t* output) {
    const unsigned channels = imaChannels(format);
    std::array<detail::ImaChannel, 2> state{};
    for (unsigned channel = 0; channel < channels; ++channel) {
        const int prediction = interleavedPcm[channel];
        const int next = interleavedPcm[channels + channel];
        const int delta = next < prediction ? prediction - next : next - prediction;
        const auto step = std::lower_bound(detail::imaSteps.begin(), detail::imaSteps.end(), delta);
        const int index = std::min(int(step - detail::imaSteps.begin()), int(detail::imaSteps.size()) - 1);
        state[channel] = {prediction, index};

        *output++ = static_cast<uint8_t>(prediction);
        *output++ = static_cast<uint8_t>(uint16_t(prediction) >> 8);
        *output++ = static_cast<uint8_t>(index);
        *output++ = 0;
    }

    for (unsigned frame = 1; frame < imaSamplesPerBlock(format); frame += 8) {
        for (unsigned channel = 0; channel < channels; ++channel) {
            for (unsigned pair = 0; pair < 8; pair += 2) {
                const unsigned sample = (frame + pair) * channels + channel;
                const uint8_t low = state[channel].encode(interleavedPcm[sample]);
                const uint8_t high = state[channel].encode(interleavedPcm[sample + channels]);
                *output++ = low | (high << 4);
            }
        }
    }
}

}  // namespace hheDspCapture
