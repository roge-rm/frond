#ifndef FROND_OMAP3430_IR_H
#define FROND_OMAP3430_IR_H

#include <cstdint>

#include "omap2420_peripherals.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {

class Rx51Infrared {
public:
    static constexpr unsigned timerIndex = 8;
    static constexpr unsigned functionalClockBit = 10;
    using Output = void (*)(void*, uint64_t clock, uint32_t carrierHz, unsigned highPermille);

    void setOutput(void* nextContext, Output next, uint64_t now) {
        if (output && carrierHz) output(context, now, 0, 0);
        context = nextContext;
        output = next;
        if (output && carrierHz) output(context, now, carrierHz, highPermille);
    }

    // Report changes in GPT9's carrier envelope at guest timer writes.
    void update(const omap2420::Timer& timer, uint32_t source, uint64_t now) {
        constexpr uint32_t started = 1u << 0, reload = 1u << 1, compare = 1u << 6;
        constexpr uint32_t defaultHigh = 1u << 7, triggerMask = 3u << 10;
        constexpr uint32_t overflowAndMatch = 2u << 10, toggle = 1u << 12, input = 1u << 14;
        constexpr uint32_t enable = started | reload | compare | overflowAndMatch | toggle;
        constexpr uint32_t mask = enable | triggerMask | input;
        uint32_t nextCarrier = 0;
        unsigned nextHigh = 0;
        if (source && (timer.control & mask) == enable && timer.match >= timer.load) {
            const uint64_t period = (uint64_t{1} << 32) - timer.load;
            uint64_t high = uint64_t(timer.match) - timer.load + 1;
            if (timer.control & defaultHigh) high = period - high;
            nextCarrier = (timer.rate(source) + period / 2) / period;
            if (nextCarrier) nextHigh = (1000 * high + period / 2) / period;
        }
        if (nextCarrier == carrierHz && nextHigh == highPermille) return;
        carrierHz = nextCarrier;
        highPermille = nextHigh;
        if (output) output(context, now, carrierHz, highPermille);
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    void* context = nullptr;
    Output output = nullptr;
    uint32_t carrierHz = 0;
    unsigned highPermille = 0;
};

}  // namespace omap3430

#endif
