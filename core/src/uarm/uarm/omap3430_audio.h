#ifndef FROND_OMAP3430_AUDIO_H
#define FROND_OMAP3430_AUDIO_H

#include <array>
#include <cmath>
#include <cstdint>

#include "audio_input.h"
#include "audio_queue.h"
#include "omap2420_audio.h"
#include "omap3430_i2c.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {
class Aic34Block final : public I2cTarget {
public:
    explicit Aic34Block(unsigned address) : busAddress(address) {}

    void setReset(bool asserted) {
        if (asserted && !reset) codec.reset();
        reset = asserted;
    }
    bool select(unsigned address, bool write) override {
        if (reset || address != busAddress) return false;
        if (write) codec.startWrite();
        return true;
    }
    bool send(uint8_t value, uint64_t) override { codec.send(value); return true; }
    uint8_t receive(uint64_t) override { return codec.receive(); }
    uint8_t reg(unsigned index) const { return codec.page0(index); }

    unsigned rate(bool capture) const {
        const unsigned path = reg(7);
        const unsigned reference = path & 0x80 ? 44100 : 48000;
        const unsigned divider = (capture ? reg(2) >> 4 : reg(2) & 15) + 2;
        return reference * (path & (capture ? 0x20 : 0x40) ? 4 : 2) / divider;
    }

    bool clocked() const { return !reset && (reg(3) & 0x80); }
    bool digitalMic() const { return (reg(98) & 0xf0) == 0xa0 && (reg(99) & 0xf0) == 0x50; }
    bool lineMic(unsigned channel) const { return (reg(channel ? 24 : 19) & 0x78) != 0x78; }
    bool adcActive(unsigned channel) const {
        return !(reg(15 + channel) & 0x80) &&
               (digitalMic() || (reg(channel ? 22 : 19) & 4));
    }
    int16_t speaker(unsigned channel, int16_t sample) const {
        return output(channel ? 64 : 47, channel ? 65 : 51, sample);
    }
    int16_t lineOut(unsigned channel, int16_t sample) const {
        return output(channel ? 92 : 82, channel ? 93 : 86, sample);
    }
    int16_t earpiece(unsigned channel, int16_t sample) const {
        return output(channel ? 78 : 75, 79, sample);
    }
    int16_t earAmp(int16_t sample) const { return output(49, 51, sample); }

    int16_t dac(unsigned channel, int16_t sample) const {
        if (!(reg(37) & (0x80 >> channel)) || (reg(43 + channel) & 0x80)) return 0;
        return gain(sample, -int(reg(43 + channel)));
    }

    bool lineFm(unsigned channel) const {
        return !digitalMic() && adcActive(channel) && fmAttenuation(channel) != 15;
    }

    int16_t adc(unsigned channel, int16_t sample, int16_t fmSample = 0) const {
        if (!adcActive(channel)) return 0;
        if (digitalMic()) return sample;
        int mixed = lineMic(channel) ? sample : 0;
        if (fmSample && lineFm(channel)) mixed += gain(fmSample, -3 * int(fmAttenuation(channel)));
        return gain(mixed, reg(15 + channel) & 0x7f);
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    unsigned fmAttenuation(unsigned channel) const { return (reg(channel ? 23 : 20) >> 3) & 15; }

    static int16_t gain(int sample, int halfDb) {
        static const auto scale = [] {
            std::array<unsigned, 255> result{};
            for (int i = -127; i <= 127; ++i)
                result[i + 127] = std::lround(32768 * std::pow(10.0, i / 40.0));
            return result;
        }();
        return std::clamp<int64_t>(int64_t(sample) * scale[halfDb + 127] / 32768, -32768, 32767);
    }

    int16_t output(unsigned mixer, unsigned pin, int16_t sample) const {
        const auto route = reg(mixer), driver = reg(pin);
        const int attenuation = route & 0x7f;
        if (!(route & 0x80) || (driver & 9) != 9 || attenuation >= 118) return 0;
        return gain(sample, 2 * (driver >> 4) - attenuation);
    }

    unsigned busAddress;
    NokiaN810Aic33 codec;
    bool reset = false;
};

class McBsp2 {
public:
    static constexpr uint32_t base = 0x49022000, sidetoneBase = 0x49028000;
    static constexpr unsigned txRequest = 33, rxRequest = 34;
    static constexpr uint32_t txData = base + 8, rxData = base;
    static constexpr unsigned bufferWords = 1024;

    bool access(unsigned offset, bool write, uint32_t& value) {
        if ((offset & 3) || offset >= sizeof(regs)) return false;
        switch (offset) {
            case 0:
                if (!write) value = rx.pop();
                return true;
            case 8:
                if (write) tx.push(value);
                return true;
            case 0x10: case 0x14:
                if (!write) {
                    value = regs[offset / 4];
                    if (offset == 0x10 && tx.room()) value |= 2;
                    if (offset == 0x14 && rx.size()) value |= 2;
                    return true;
                }
                if (!(value & 1)) (offset == 0x10 ? tx : rx).clear();
                break;
            case 0x8c:
                if (write && (value & 2)) {
                    *this = {};
                    return true;
                }
                break;
            case 0xa0:
                if (write) regs[offset / 4] &= ~value;
                else value = regs[offset / 4];
                return true;
            case 0xb4: if (!write) value = tx.room(); return true;
            case 0xb8: if (!write) value = rx.size(); return true;
        }
        if (write) regs[offset / 4] = value;
        else value = regs[offset / 4];
        return true;
    }

    bool sideAccess(unsigned offset, bool write, uint32_t& value) {
        if ((offset & 3) || offset >= sizeof(side)) return false;
        if (offset == 0) {
            if (!write) value = 0x10;
        } else if (write) {
            if (offset == 0x2c && !(value & 2)) coefficients = 0;
            if (offset == 0x28 && (side[0x2c / 4] & 2) && ++coefficients == 128)
                side[0x2c / 4] |= 4;
            side[offset / 4] = value;
        } else value = side[offset / 4];
        return true;
    }

    bool running(bool capture) const {
        return (regs[(capture ? 0x14 : 0x10) / 4] & 1) &&
              !(regs[(capture ? 0xb0 : 0xac) / 4] & 1);
    }
    bool dmaEnabled(bool capture) const {
        return running(capture) && (regs[(capture ? 0xb0 : 0xac) / 4] & 8);
    }
    unsigned available(bool capture) const { return capture ? rx.size() : tx.room(); }
    unsigned threshold(bool capture) const { return (regs[(capture ? 0x94 : 0x90) / 4] & 0x3ff) + 1; }
    void txWord(uint16_t word) { tx.push(word); }
    uint16_t rxWord() { return rx.pop(); }

    unsigned channels(bool capture) const {
        const unsigned format = (capture ? 0x18 : 0x20) / 4;
        return ((regs[format + 1] >> 8 & 0x7f) != 0 || (regs[format] & 0x8000)) ? 2 : 1;
    }

    bool playback(int16_t& left, int16_t& right) {
        const unsigned words = channels(false);
        if (tx.size() < words) return false;
        left = tx.pop();
        right = words == 2 ? int16_t(tx.pop()) : left;
        return true;
    }

    void capture(int16_t left, int16_t right) {
        const unsigned words = channels(true);
        if (rx.room() < words) return;
        rx.push(left);
        if (words == 2) rx.push(right);
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    class Fifo {
    public:
        unsigned size() const { return used; }
        unsigned room() const { return bufferWords - used; }
        void clear() { first = used = 0; }
        void push(uint16_t value) {
            if (room()) words[(first + used++) % bufferWords] = value;
        }
        uint16_t pop() {
            if (!used) return 0;
            const auto value = words[first];
            first = (first + 1) % bufferWords;
            --used;
            return value;
        }

    private:
        friend struct ::Omap3430SnapshotCodec;
        std::array<uint16_t, bufferWords> words{};
        unsigned first = 0, used = 0;
    };

    std::array<uint32_t, 0xc0 / 4> regs{};
    std::array<uint32_t, 0x30 / 4> side{};
    Fifo tx, rx;
    unsigned coefficients = 0;
};

class Rx51Audio {
public:
    Aic34Block first{0x18}, second{0x19};
    Tpa6130a2 headphones;
    McBsp2 serial;
    AudioQueue* queue = nullptr;
    const AudioInputSource* input = nullptr;
    bool inserted = false, fenced = false, mic = false;

    explicit Rx51Audio(uint32_t cpuHz) : hz(cpuHz) {}

    using FmInput = uint32_t (*)(void*, unsigned rate);
    using FmOutput = void (*)(void*, uint64_t clock, unsigned rate, uint32_t sample);

    void setFmInput(void* context, FmInput pull) { fmInputContext = context; fmInput = pull; }
    void setFmOutput(void* context, FmOutput push) { fmOutputContext = context; fmOutput = push; }

    void setReset(bool reset) { first.setReset(reset); second.setReset(reset); }

    AudioInputDemand demand() const {
        const bool external = !first.digitalMic();
        const bool routed = !external || (inserted && mic && (second.reg(25) & 0xc0) &&
                                        (first.lineMic(0) || first.lineMic(1)));
        return {first.clocked() && serial.running(true) && routed &&
                    (first.adcActive(0) || first.adcActive(1)),
                fenced, external ? AudioInputRoute::externalMic : AudioInputRoute::internalMic,
                first.rate(true), 1};
    }

    uint64_t deadline() const { return next; }

    void clock(uint64_t now) {
        const unsigned newRate = first.clocked() && (serial.running(false) || serial.running(true)) ?
                                 first.rate(false) : 0;
        if (newRate == rate) return;
        rate = newRate;
        clockRemainder = outputPhase = 0;
        next = rate ? now : UINT64_MAX;
        if (rate) tickNext();
    }

    void frame(bool speakerAmp, bool captureActive, bool fmRxAudible = false, bool fmTxTransmitting = false) {
        int16_t left, right;
        if (serial.running(false) && serial.playback(left, right)) {
            left = first.dac(0, left);
            right = first.dac(1, right);
            if (fmTxTransmitting && fmOutput) {
                const int16_t lineLeft = first.lineOut(0, left), lineRight = first.lineOut(1, right);
                fmOutput(fmOutputContext, next, rate, uint16_t(lineLeft) | (uint32_t(uint16_t(lineRight)) << 16));
            }
            left = route(0, left, speakerAmp);
            right = route(1, right, speakerAmp);
            if (queue) {
                outputPhase += 44100;
                while (outputPhase >= rate) {
                    audioQueuePush(queue, uint16_t(left) | (uint32_t(uint16_t(right)) << 16));
                    outputPhase -= rate;
                }
                if (next - outputMark >= hz / 200 || outputMark == 0) {
                    audioQueueMark(queue, next / hz * 1000000000 + next % hz * 1000000000 / hz);
                    outputMark = next;
                }
            }
        }
        if (captureActive && serial.running(true)) {
            const auto request = demand();
            const int16_t sample = request.active && !fenced && input && input->pull ?
                input->pull(input->context, request.route, request.rateNumerator, 1) : 0;
            const uint32_t radio = fmRxAudible && fmInput && (first.lineFm(0) || first.lineFm(1)) ?
                                   fmInput(fmInputContext, first.rate(true)) : 0;
            serial.capture(first.adc(0, sample, int16_t(radio)), first.adc(1, sample, int16_t(radio >> 16)));
        }
        tickNext();
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    int16_t route(unsigned channel, int16_t sample, bool speakerAmp) const {
        const int speaker = speakerAmp ? first.speaker(channel, sample) : 0;
        const int jack = inserted ? headphones.output(channel, first.lineOut(channel, sample)) : 0;
        const int ear = second.earAmp(first.earpiece(channel, sample));
        return std::clamp(speaker + jack + ear, -32768, 32767);
    }

    void tickNext() {
        const uint64_t clocks = hz + clockRemainder;
        next += clocks / rate;
        clockRemainder = clocks % rate;
    }

    const uint32_t hz;
    void* fmInputContext = nullptr;
    void* fmOutputContext = nullptr;
    FmInput fmInput = nullptr;
    FmOutput fmOutput = nullptr;
    unsigned rate = 0, clockRemainder = 0, outputPhase = 0;
    uint64_t next = UINT64_MAX, outputMark = 0;
};
}  // namespace omap3430

#endif
