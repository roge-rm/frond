#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace frondRadio {

// A phone's analogue call path: the radio's 8 kHz voice to and from the host, mixed into the
// board's own output (the piezo) at outputRate. It runs in guest time from the output samples,
// so one radio sample goes each way every outputRate / 8000 output samples.
class CallVoice {
public:
    static constexpr uint32_t voiceRate = 8000;
    explicit CallVoice(uint32_t outputRate) : outputRate(outputRate) {}

    // mic() returns the next uplink sample at 8 kHz; exchange(sample) sends it and returns
    // the next downlink sample.
    template <typename Mic, typename Exchange>
    void Mix(int16_t* samples, size_t count, Mic&& mic, Exchange&& exchange) {
        for (size_t i = 0; i < count; ++i) {
            phase += voiceRate;
            while (phase >= outputRate) {
                phase -= outputRate;
                current = exchange(mic());
            }
            samples[i] = int16_t(std::clamp(int(samples[i]) + current, -32768, 32767));
        }
    }

    // A call ended or a session loaded: the next call starts from silence.
    void Reset() {
        phase = 0;
        current = 0;
    }

private:
    uint32_t outputRate;
    uint32_t phase = 0;
    int current = 0;
};

}
