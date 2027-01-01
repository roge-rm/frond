#ifndef _DELAY_PROFILE_H_
#define _DELAY_PROFILE_H_

#include <cstdint>

// Which ROM's skip loops a CPU may match (cpuSetDelayTimer). A loop made for one ROM's code carries its
// profile and matches only there; common loops match on any PXA device. e2: the Tungsten E2 and the E3
// (palm-e2-franken), which share the E2's DAL. tx: the Tungsten T|X. zaurus: the Sharp Zaurus models.
// tungstenC: the Tungsten C. tungstenT3: the Tungsten T3.
// t5: the Tungsten T5 and the LifeDrive, which share their loaders' and DAL's delay code.
enum class CpuDelayProfile : uint8_t { common, zire31, treo650, e2, tx, zaurus, h4350, x51v, tungstenC, tungstenT3, t5, treo680 };

// The 680 and Centro use the 650's loader waits and the T5's ARM delay in the DAL.
constexpr bool delayProfileIsTreo(CpuDelayProfile profile) {
    return profile == CpuDelayProfile::treo650 || profile == CpuDelayProfile::treo680;
}

constexpr bool delayProfileIsWinCe(CpuDelayProfile profile) {
    return profile == CpuDelayProfile::h4350 || profile == CpuDelayProfile::x51v;
}

#endif
