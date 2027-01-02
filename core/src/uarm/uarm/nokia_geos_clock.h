#pragma once

#include <cstdint>

namespace frond::nokiaGeos::timing {
inline constexpr uint64_t CpuClock = 33000000;
inline constexpr uint64_t PitClock = 1189200;

struct PitTime {
    uint64_t ticks;
    uint64_t phase;
};

constexpr PitTime pitTime(uint64_t cycles, uint64_t cpuClock = CpuClock, uint64_t pitClock = PitClock) {
    // Split out whole CPU seconds before converting the fractional part.
    const auto fraction = (cycles % cpuClock) * pitClock;
    return {(cycles / cpuClock) * pitClock + fraction / cpuClock, fraction % cpuClock};
}

constexpr uint64_t nextPitDeadline(uint64_t cycles, uint64_t phase,
                                   uint64_t cpuClock = CpuClock, uint64_t pitClock = PitClock) {
    const auto delta = (cpuClock - phase + pitClock - 1) / pitClock;
    return delta > UINT64_MAX - cycles ? UINT64_MAX : cycles + delta;
}
}
