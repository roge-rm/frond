#include "amr_encoder.h"

#include <algorithm>

#include "amrencode.h"

AmrEncoder::AmrEncoder(bool discontinuous) {
    if (AMREncodeInit(&encoder, &sidSync, discontinuous) == 0) return;
    if (encoder || sidSync) AMREncodeExit(&encoder, &sidSync);
    encoder = sidSync = nullptr;
}

AmrEncoder::~AmrEncoder() {
    if (encoder) AMREncodeExit(&encoder, &sidSync);
}

size_t AmrEncoder::encode(unsigned mode, const int16_t* samples, size_t count,
                          std::array<uint8_t, maxFrameBytes>& output) {
    if (!encoder || mode >= modes) return 0;
    // The encoder writes to its input.
    std::array<Word16, frameSamples> frame{};
    std::copy_n(samples, std::min(count, frameSamples), frame.begin());
    output.fill(0);
    auto type = Frame_Type_3GPP(mode);
    const int size = AMREncode(encoder, sidSync, Mode(mode), frame.data(), output.data(), &type, AMR_TX_IETF);
    if (size <= 0 || size_t(size) > maxFrameBytes) return 0;
    output[0] |= 0x04;  // the frame is good
    return size;
}
