#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

#include "GpsPosition.h"
#include "LocationReplay.h"

namespace frondLocation {

enum class Source { Off, Manual, Host, Replay };
enum class Receiver { Springboard, BuiltIn, Serial, Bluetooth };

inline bool accepts(Receiver receiver, Source source) {
    if (source == Source::Off) return receiver != Receiver::Springboard;
    return (receiver == Receiver::Bluetooth) == (source == Source::Replay);
}

inline const char* command(Receiver receiver) {
    switch (receiver) {
        case Receiver::Springboard: return "springboard-location";
        case Receiver::BuiltIn: return "gps-location";
        case Receiver::Serial: return "maemo-location";
        case Receiver::Bluetooth: return "--spp-gps";
    }
    return "";
}

inline bool listen(Source source, bool active, bool permitted) {
    return source == Source::Host && active && permitted;
}

// Use monotonic times from one clock. An old sample gets only its remaining lifetime.
inline int64_t remaining(double latitude, double longitude, int64_t sampleMs, int64_t nowMs,
                         int64_t lifetimeMs) {
    if (!std::isfinite(latitude) || !std::isfinite(longitude) ||
        std::abs(latitude) > 90 || std::abs(longitude) > 180 ||
        sampleMs < 0 || sampleMs > nowMs || lifetimeMs <= nowMs - sampleMs) return 0;
    return lifetimeMs - (nowMs - sampleMs);
}

// For the private control socket only. Never use the result as a status message.
inline std::string argument(Source source, const std::string& position = {}) {
    switch (source) {
        case Source::Off: return "off";
        case Source::Manual: return frondGps::ParsePosition(position) ? "manual " + position : "";
        case Source::Host: return frondGps::ParsePosition(position) ? "fix " + position : "unavailable";
        case Source::Replay: return {};
    }
    return {};
}

}
