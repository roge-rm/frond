#pragma once

#include <cstdint>
#include <functional>
#include <vector>

namespace frondCF {
// The runner owns the modem. Only the emulation thread touches it.
struct Socket {
    static inline Socket* active{};
    virtual void Pins(bool power, bool reset) = 0;
    virtual std::vector<uint8_t> Snapshot() = 0;
    virtual bool Interrupt() = 0;
    virtual uint16_t Access(uint32_t offset, unsigned bytes, bool swapped, bool write = false,
                            uint16_t value = 0) = 0;

    // Assume the HandEra active-low PD6 wiring on the TRGpro as well.
    // The register bank is initialized before the runner inserts the card.
    static inline std::function<void(bool)> lineChanged;
    static inline std::function<void()> detectChanged;
    void Notify() {
        const bool next = Interrupt();
        if (next == asserted) return;
        asserted = next;
        if (lineChanged) lineChanged(next);
    }
    bool asserted{};
   protected:
    ~Socket() = default;
};
}
