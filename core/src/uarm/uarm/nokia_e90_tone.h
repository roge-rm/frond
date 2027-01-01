#ifndef FROND_NOKIA_E90_TONE_H
#define FROND_NOKIA_E90_TONE_H

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

struct Omap2420SnapshotCodec;

// The phone side's tone player, resource 0x77. It answers the audio server and says when a tone has ended, it
// makes no sound yet.
class NokiaE90Tone {
public:
    static constexpr uint8_t resource = 0x77;
    using Packet = std::vector<uint8_t>;

    explicit NokiaE90Tone(uint32_t clock) : clock(clock) {}

    uint64_t deadline() const { return end; }

    std::vector<Packet> receive(const Packet& packet, size_t size, uint64_t now) {
        constexpr uint8_t play = 1, played = 2, stop = 7, stopped = 8, volumeRamp = 0x0a, volumeRamped = 0x0b;
        constexpr size_t tones = 0x27, tonesLength = 0x24;
        switch (packet[9]) {
            case play: {
                size_t length = size > tones ? packet[tonesLength] | (size_t(packet[tonesLength + 1]) << 8) : 0;
                if (size > tones && length > size - tones) length = size - tones;
                ended = answer(packet, endedIndication);
                end = now + uint64_t(clock) / 1000 * duration(packet.data() + (size > tones ? tones : 0), length);
                return {answer(packet, played)};
            }
            case stop: {
                std::vector<Packet> out{answer(packet, stopped)};
                // The audio server waits for the end of a tone it stopped too.
                if (end != UINT64_MAX) out.push_back(finish());
                return out;
            }
            case volumeRamp: return {answer(packet, volumeRamped)};
        }
        return {};
    }

    Packet finish() {
        end = UINT64_MAX;
        return std::move(ended);
    }

private:
    friend struct Omap2420SnapshotCodec;
    static constexpr uint8_t endedIndication = 9;

    static Packet answer(const Packet& packet, uint8_t id) {
        return {0, packet[2], packet[1], resource, 6, 0, packet[7], packet[6], packet[8], id, 0, 0};
    }

    // Milliseconds. A note is its number, 0x40 and up, and its length in ticks. 0x11 sets the tick in milliseconds.
    static uint64_t duration(const uint8_t* tones, size_t length) {
        uint64_t total = 0;
        unsigned tick = 10;
        for (size_t at = 0; at < length;) {
            const uint8_t code = tones[at++];
            if (code == 0x0b) break;
            const size_t arguments = code >= 0x40 ? 1 : code == 0x12 ? 4 : code == 0x13 ? 6 : code == 4 ? 2
                                     : code == 0x0a || code == 0x11 ? 1 : 0;
            if (arguments > length - at) break;
            if (code == 0x11) tick = tones[at];
            if (code >= 0x40) total += uint64_t(tick) * tones[at];
            at += arguments;
        }
        return total;
    }

    const uint32_t clock;
    uint64_t end = UINT64_MAX;
    Packet ended;
};

#endif
