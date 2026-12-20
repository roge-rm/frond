#ifndef FROND_UDA1344_H
#define FROND_UDA1344_H

#include "jornada_audio.h"

class Uda1344 {
   public:
    void l3Write(bool address, uint8_t value) {
        if (address) {
            selected = value == 0x14 || value == 0x16 ? value : 0;
            return;
        }
        if (selected == 0x16 && !(value & 0xc0)) {
            status = value;
            return;
        }
        if (selected != 0x14) return;

        if (!(value & 0xc0)) {
            volume = value;
            updateGain();
        } else if ((value & 0xc0) == 0x40) {
            tone = value & 0x3f;
        } else if ((value & 0xe0) == 0x80) {
            filter = value & 0x1f;
        } else if ((value & 0xfc) == 0xc0) {
            power = value & 3;
        }
    }

    bool dacEnabled() const { return power & 1; }
    bool adcEnabled() const { return power & 2; }

    uint32_t playback(uint32_t frame) const {
        if (!dacEnabled() || (filter & 4)) return 0;
        return jornadaAudio::stereo(jornadaAudio::scale(int16_t(frame), gain),
                                    jornadaAudio::scale(int16_t(frame >> 16), gain));
    }

    int16_t record(int16_t sample, bool gainPin) const {
        if (!adcEnabled()) return 0;
        // MP5 selects either 0 or +6 dB at the ADC in L3 mode.
        constexpr uint32_t boost = 130762;
        return gainPin ? jornadaAudio::scale(sample, boost) : sample;
    }

    template <class A> void state(A& a) {
        a.Do8(selected).Do8(status).Do8(volume).Do8(tone).Do8(filter).Do8(power);
        a.Require((!selected || selected == 0x14 || selected == 0x16) && status <= 0x3f &&
                  volume <= 0x3f && tone <= 0x3f && filter <= 0x1f && power <= 3, "UDA1344 registers");
        if constexpr (A::loading) updateGain();
    }

   private:
    void updateGain() {
        gain = volume >= 62 ? 0 : jornadaAudio::gainDb(-double(std::max(1u, unsigned(volume)) - 1));
    }

    uint8_t selected = 0, status = 0, volume = 0, tone = 0, filter = 0, power = 0;
    uint32_t gain = 65536;
};

#endif
