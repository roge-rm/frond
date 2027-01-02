#pragma once

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace frondNet {
// Each core process runs one machine. Reset before startup, then use only on the guest thread.
// These test conditions belong to the host. Delays use guest time in nanoseconds.
struct WifiLab {
    static WifiLab& Current() {
        static WifiLab settings;
        return settings;
    }
    std::string mode{"open"};
    inline static constexpr std::array<uint8_t, 5> wepKey{'F','r','o','n','d'};
    uint64_t generation{}, rekeyRevision{};
    int signal{-40};
    uint8_t ap{}, channel{6};
    bool online{true}, sleep{}, trace{};
    unsigned loss{}, fraction{}, rekeySeconds{3600}, latencyMs{}, kbps{};

    static bool ValidMode(std::string_view value) {
        return value == "open" || value == "wep" || value == "wpa" || value == "wpa2" || value == "mixed";
    }
    void Reset() { *this = WifiLab{}; }
    void Mode(std::string_view next) {
        if (mode == next) return;
        mode = next;
        ++generation;
    }
    bool Drop() {
        if (!online || sleep) return true;
        fraction += loss;
        if (fraction < 100) return false;
        fraction -= 100;
        return true;
    }
    void Trace(const char* event, unsigned code) const {
        if (trace) std::fprintf(stderr, "Wi-Fi %s %u\n", event, code);
    }
    bool Set(std::string_view option) {
        const auto split = option.find('=');
        if (split == std::string_view::npos) return false;
        auto key = option.substr(0, split), text = option.substr(split + 1);
        int value{};
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return false;
        if (key == "signal" && value >= -100 && value <= -1) signal = value;
        else if (value < 0) return false;
        else if (key == "loss" && value <= 100) { loss = value; fraction = 0; }
        else if (key == "sleep" && value <= 1) sleep = value;
        else if (key == "trace" && value <= 1) trace = value;
        else if (key == "online" && value <= 1) {
            if (online != bool(value)) ++generation;
            online = value;
        } else if (key == "ap" && value <= 1) {
            if (ap != value) ++generation;
            ap = value;
            channel = ap ? 11 : 6;
        } else if (key == "rekey" && value <= 86400) {
            rekeySeconds = value;
            ++rekeyRevision;
        } else if (key == "latency" && value <= 60000) latencyMs = value;
        else if (key == "kbps" && value <= 1000000) kbps = value;
        else return false;
        return true;
    }
};
}  // namespace frondNet
