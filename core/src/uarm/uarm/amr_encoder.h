#ifndef FROND_AMR_ENCODER_H
#define FROND_AMR_ENCODER_H

#include <array>
#include <cstddef>
#include <cstdint>

// Encodes speech to AMR narrowband with opencore-amr. The same samples always give the same bytes.
class AmrEncoder {
   public:
    // One frame is 20 ms of 8000 Hz mono.
    static constexpr size_t frameSamples = 160;
    static constexpr size_t maxFrameBytes = 32;
    // Modes 0 to 7 are 4.75, 5.15, 5.9, 6.7, 7.4, 7.95, 10.2 and 12.2 kbit/s.
    static constexpr unsigned modes = 8;

    // With discontinuous set, silence is sent as comfort noise and empty frames.
    explicit AmrEncoder(bool discontinuous = false);
    ~AmrEncoder();
    AmrEncoder(const AmrEncoder&) = delete;
    AmrEncoder& operator=(const AmrEncoder&) = delete;

    // Encodes one frame as an .amr file stores it, a header byte and then the bits, and returns its
    // length. A frame with fewer samples is filled up with silence. Returns 0 if it can't encode.
    size_t encode(unsigned mode, const int16_t* samples, size_t count, std::array<uint8_t, maxFrameBytes>& output);

   private:
    void* encoder = nullptr;
    void* sidSync = nullptr;
};

#endif
