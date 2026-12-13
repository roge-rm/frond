#ifndef FROND_MP3_DECODER_H
#define FROND_MP3_DECODER_H

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "../../../../../vendor/minimp3/minimp3.h"

namespace frondMp3 {

inline unsigned FrameBytes(const uint8_t* header) {
    if (header[0] != 0xff || (header[1] & 0xe0) != 0xe0 ||
        (header[1] & 0x18) == 0x08 || (header[1] & 0x06) != 0x02 ||
        !(header[2] & 0xf0) || (header[2] & 0xf0) == 0xf0 || (header[2] & 0x0c) == 0x0c)
        return 0;

    constexpr unsigned rates[] = {44100, 48000, 32000};
    constexpr unsigned mpeg1[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    constexpr unsigned mpeg2[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    const unsigned version = (header[1] >> 3) & 3;
    const unsigned bitRate = (version == 3 ? mpeg1 : mpeg2)[header[2] >> 4];
    const unsigned rate = rates[(header[2] >> 2) & 3] / (version == 3 ? 1 : version == 2 ? 2 : 4);
    return (version == 3 ? 144000 : 72000) * bitRate / rate + ((header[2] >> 1) & 1);
}

class Decoder {
   public:
    using Samples = std::array<int16_t, MINIMP3_MAX_SAMPLES_PER_FRAME>;

    void Reset() { state = {}; }

    // Decode one complete frame, returning mono PCM for the runner mixer.
    unsigned Decode(const uint8_t* frame, unsigned bytes, Samples& pcm, unsigned& rate) {
        mp3dec_frame_info_t info{};
        const int count = mp3dec_decode_frame(&state, frame, bytes, pcm.data(), &info);
        if (count <= 0 || info.hz <= 0) return 0;
        if (info.channels == 2) {
            for (int index = 0; index < count; ++index)
                pcm[index] = (int(pcm[2 * index]) + pcm[2 * index + 1]) / 2;
        }
        rate = info.hz;
        return count;
    }

    template <typename Helper>
    bool SaveLoad(Helper& helper) {
        bool finite = true;
        auto sample = [&](float& value) {
            static_assert(sizeof(float) == sizeof(uint32_t));
            uint32_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            helper.Do32(bits);
            std::memcpy(&value, &bits, sizeof(bits));
            finite = finite && std::isfinite(value);
        };

        for (auto& channel : state.mdct_overlap)
            for (auto& value : channel) sample(value);
        for (auto& value : state.qmf_state) sample(value);

        helper.Do32(state.reserv).Do32(state.free_format_bytes)
            .DoBuffer(state.header, sizeof(state.header))
            .DoBuffer(state.reserv_buf, sizeof(state.reserv_buf));
        return finite && state.reserv >= 0 && state.reserv <= int(sizeof(state.reserv_buf)) &&
               state.free_format_bytes >= 0 && state.free_format_bytes <= MINIMP3_MAX_SAMPLES_PER_FRAME;
    }

   private:
    mp3dec_t state{};
};

}  // namespace frondMp3

#endif
