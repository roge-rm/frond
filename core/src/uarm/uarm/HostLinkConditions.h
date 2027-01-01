#pragma once

#include <cstdint>

// Guest-thread only. Delay each received character before it reaches the UART.
// Leave the character in its original queue so disconnects still discard it.
struct HostLinkConditions {
    uint64_t start{};
    bool waiting{};
    unsigned rx{}, tx{};

    bool Ready(uint64_t now, unsigned ms) {
        if (!ms) return true;
        if (!waiting || now < start) {
            start = now;
            waiting = true;
        }
        return now - start >= uint64_t(ms) * 1000000;
    }

    static bool Lose(unsigned& fraction, unsigned percent) {
        if (!percent) return false;
        fraction += percent;
        if (fraction < 100) return false;
        fraction -= 100;
        return true;
    }
};
