#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>

namespace frondRemote {
// VZ90 detect and the 12-bit ladder are independent of the headphone jack.
template <typename Board>
bool Apply(Board& board, std::string_view arg) {
    if (arg == "remote-online=0") return board.SetRemoteSample(false, 0);
    if (arg == "remote-online=1") return board.SetRemoteSample(true, 0);
    constexpr std::string_view prefix = "remote-adc=";
    if (arg.substr(0, prefix.size()) != prefix) return false;
    arg.remove_prefix(prefix.size());
    unsigned sample{};
    const auto parsed = std::from_chars(arg.data(), arg.data()+arg.size(), sample);
    return parsed.ec == std::errc{} && parsed.ptr == arg.data()+arg.size() && sample <= 4095 &&
           board.SetRemoteSample(true, sample);
}

inline uint8_t Detect(bool plugged) { return plugged ? 0 : 8; }

// The receiver observes PWM2 edges in system cycles. A constant level has no carrier.
class Receiver {
   public:
    template <typename Report>
    void Observe(uint64_t cycle, uint32_t clocks, double duty, Report report) {
        if (duty <= 0 || duty >= 1) clocks = 0;
        if (cycle < start) *this = {};
        if (clocks == previous) return;
        if (previous) report(cycle - start, previous);
        start = cycle;
        previous = clocks;
    }
   private:
    uint64_t start{};
    uint32_t previous{};
};
}
