#ifndef FROND_ZAURUS_COLLIE_HEADPHONES_H
#define FROND_ZAURUS_COLLIE_HEADPHONES_H

#include <cstdint>

#include "jornada_audio.h"

namespace zaurus {

constexpr uint32_t collieHeadphoneRate(uint16_t clock, uint16_t pcm, bool powered) {
    if (!powered || (clock & 0xc0) != 0xc0 || !(pcm & 1)) return 0;
    switch (clock & 0x27) {
        case 0: return 44100;
        case 2: return 22050;
        case 4: return 11025;
        case 32: return 48000;
        case 33: return 32000;
        case 34: return 24000;
        case 35: return 16000;
        case 37: return 8000;
        default: return 0;
    }
}

class CollieHeadphoneDac {
   public:
    void controlPins(uint16_t previous, uint16_t next) {
        constexpr uint16_t data = 0x0400, clock = 0x0800, select = 0x1000;
        if (!(previous & select) && (next & select)) {
            command = 0;
            bits = 0;
        }
        if ((next & select) && !(previous & clock) && (next & clock) && bits < 16) {
            command = uint16_t((command << 1) | bool(next & data));
            ++bits;
        }
        if ((previous & select) && !(next & select)) {
            if (bits == 16) {
                switch (command >> 8) {
                    case 0x10: leftLevel = command; break;
                    case 0x11: rightLevel = command; break;
                    case 0x12: mute = command & 3; break;
                    default: break;
                }
            }
            command = 0;
            bits = 0;
        }
    }

    bool sample(uint16_t word, uint32_t& frame) {
        if (!leftReady) {
            left = word;
            leftReady = true;
            return false;
        }
        const auto channel = [](uint16_t sample, uint8_t level, bool muted) {
            return muted ? int16_t(0) : int16_t(int32_t(int16_t(sample)) * level / 255);
        };
        frame = jornadaAudio::stereo(channel(left, leftLevel, mute & 1), channel(word, rightLevel, mute & 2));
        stop();
        return true;
    }

    void stop() { left = 0; leftReady = false; }
    bool hasState() const {
        return leftReady || bits || leftLevel != 255 || rightLevel != 255 || mute;
    }

    template <class A> void state(A& a) {
        a.Do16(command).Do8(bits).Do8(leftLevel).Do8(rightLevel).Do8(mute).Do16(left).DoBool(leftReady);
        a.Require(bits <= 16 && mute <= 3 && (leftReady || !left), "Collie headphone DAC");
    }

   private:
    uint16_t command = 0, left = 0;
    uint8_t bits = 0, leftLevel = 255, rightLevel = 255, mute = 0;
    bool leftReady = false;
};

}  // namespace zaurus

#endif
