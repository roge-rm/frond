#ifndef FROND_DEVICE_EMULATOR_AUDIO_H
#define FROND_DEVICE_EMULATOR_AUDIO_H

#include "s3c2442_machine.h"

namespace deviceEmulator {

using PushPcm = void (*)(void*, uint32_t);

// The Device Emulator IIS already supplies stereo signed 16-bit PCM at 44.1 kHz.
inline void attachPcmOutput(S3c2442Machine& machine, PushPcm push, void* context) {
    machine.pcmSink = [push, context](int16_t left, int16_t right, uint32_t) {
        push(context, uint32_t(uint16_t(left)) | (uint32_t(uint16_t(right)) << 16));
    };
}

}  // namespace deviceEmulator

#endif
