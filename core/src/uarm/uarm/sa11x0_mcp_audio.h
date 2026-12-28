#ifndef FROND_SA11X0_MCP_AUDIO_H
#define FROND_SA11X0_MCP_AUDIO_H

#include <array>
#include <cstdint>

class Sa11x0McpAudio {
   public:
    static constexpr uint32_t transmitRequest = 1, receiveRequest = 2;
    static constexpr uint32_t underrun = 1u << 4, overrun = 1u << 5;
    static constexpr uint32_t txRoom = 1u << 8, rxReady = 1u << 9;
    static constexpr uint32_t enabledBit = 1u << 16, slowClockBit = 1u << 20;
    static constexpr uint32_t transmitIrq = 1u << 21, receiveIrq = 1u << 22;

    uint32_t rateNumerator() const { return clock; }
    uint32_t rateDenominator() const { return divisor; }
    bool recording() const { return record && divisor; }

    static constexpr uint32_t serialClock(uint32_t control, uint32_t clockControl, uint32_t externalClock) {
        if (externalClock && (control & (1u << 17)))
            return externalClock / (((control >> 24) & 3) + 1);
        return (clockControl & slowClockBit) ? slowClock : fastClock;
    }

    void updateClock(uint32_t control, uint32_t clockControl, uint32_t externalClock = 0) {
        if (!(control & enabledBit)) {
            transmit = {};
            receive = {};
            errors = lastSample = 0;
            clock = divisor = 0;
            phase = 0;
            // MCE clears the MCP FIFOs. The external codec keeps its power settings.
            return;
        }
        const uint32_t nextClock = serialClock(control, clockControl, externalClock);
        const uint32_t samples = control & 127;
        const uint32_t nextDivisor = samples >= 6 ? samples * 32 : 0;
        if (clock == nextClock && divisor == nextDivisor) return;
        clock = nextClock;
        divisor = nextDivisor;
        phase = 0;
    }

    void directions(bool output, bool input) {
        if ((!play && !record) || (!output && !input)) phase = 0;
        if (!output) lastSample = 0;
        play = output;
        record = input;
    }

    uint32_t status(bool enabled) const {
        return errors | (transmit.size < depth ? txRoom : 0) | (receive.size ? rxReady : 0) |
               (enabled && transmit.size <= depth / 2 ? transmitRequest : 0) |
               (enabled && receive.size >= depth / 2 ? receiveRequest : 0);
    }

    bool interrupt(uint32_t control) const {
        const uint32_t bits = status(control & enabledBit);
        return (bits & (underrun | overrun)) ||
               ((control & transmitIrq) && (bits & transmitRequest)) ||
               ((control & receiveIrq) && (bits & receiveRequest));
    }

    void clearErrors(uint32_t value) { errors &= ~value; }
    void write(uint32_t value) { transmit.push(uint16_t(value & 0xfff0)); }
    uint16_t read() { return receive.pop(); }

    uint64_t nsToEvent() const {
        if ((!play && !record) || !divisor) return UINT64_MAX;
        return (unitsPerSample() - phase + clock - 1) / clock;
    }

    template <class Transfer> bool advance(uint64_t ns, const Transfer& transfer) {
        if ((!play && !record) || !divisor) return false;
        // The clock stays rational so repeated rounding does not change the sample rate.
        const uint64_t whole = unitsPerSample();
        const __uint128_t total = phase + __uint128_t(ns) * clock;
        uint64_t samples = uint64_t(total / whole);
        phase = uint64_t(total % whole);
        if (!samples) return false;
        do {
            if (play) {
                if (transmit.size) lastSample = transmit.pop();
                else errors |= underrun;
            }
            const uint16_t value = transfer(lastSample, play, record, clock, divisor);
            if (record && !receive.push(value & 0xfff0)) errors |= overrun;
        } while (--samples);
        return true;
    }

    template <class A> void state(A& a, uint32_t externalClock = 0) {
        transmit.state(a);
        receive.state(a);
        a.Do32(errors).Do16(lastSample).Do32(clock).Do32(divisor).Do64(phase).DoBool(play).DoBool(record);
        a.Require((errors & ~(underrun | overrun)) == 0 && (lastSample & 15) == 0 &&
                  (clock == 0 || clock == slowClock || clock == fastClock ||
                   (externalClock && externalClock % clock == 0 && externalClock / clock <= 4)) &&
                  (!divisor || (clock && divisor % 32 == 0 && divisor >= 6 * 32 && divisor <= 127 * 32)) &&
                  (divisor && (play || record) ? phase < unitsPerSample() : phase == 0), "SA-1100 MCP audio");
    }

   private:
    static constexpr uint32_t slowClock = 9'584'640, fastClock = 11'980'800;
    static constexpr unsigned depth = 8;

    uint64_t unitsPerSample() const { return uint64_t(divisor) * 1'000'000'000; }

    struct Fifo {
        std::array<uint16_t, depth> samples{};
        uint8_t head = 0, size = 0;

        bool push(uint16_t value) {
            if (size == depth) return false;
            samples[(head + size) % depth] = value;
            ++size;
            return true;
        }

        uint16_t pop() {
            if (!size) return 0;
            const uint16_t value = samples[head];
            samples[head] = 0;
            head = (head + 1) % depth;
            --size;
            return value;
        }

        template <class A> void state(A& a) {
            a.DoBuffer16(samples.data(), samples.size()).Do8(head).Do8(size);
            a.Require(head < depth && size <= depth, "SA-1100 MCP audio FIFO");
        }
    };

    Fifo transmit, receive;
    uint32_t errors = 0;
    uint16_t lastSample = 0;
    uint32_t clock = 0, divisor = 0;
    uint64_t phase = 0;
    bool play = false, record = false;
};

#endif
