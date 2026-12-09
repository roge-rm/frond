#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace hheDspCapture {

class AacEncoder {
   public:
    static constexpr unsigned framesPerBlock = 1024;
    static constexpr unsigned sampleRate = 24000;
    static constexpr size_t maxBlockBytes = 2 * 6144 / 8;

    AacEncoder();
    ~AacEncoder();

    void reset();
    // Encodes one block of PCM to raw AAC-LC. Provide 768 bytes of capacity per channel.
    size_t encodeBlock(const int16_t* pcm, unsigned channels, uint8_t* output, size_t capacity);

   private:
    struct State;
    std::unique_ptr<State> state;
};

}  // namespace hheDspCapture
