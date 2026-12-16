//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef FROND_VFPV2_H
#define FROND_VFPV2_H

#include <array>
#include <cstdint>

struct ArmCpu;

struct ArmVfpV2 {
    // S0-S31 alias the low half. Cortex-A8 also exposes D16-D31 to VFP and NEON.
    std::array<uint32_t, 64> singles;
    uint32_t fpscr;
    uint32_t fpexc;
    uint32_t fpinst;
    uint32_t fpinst2;
};

inline void armVfpV2Reset(ArmVfpV2& state) {
    state = {};
    state.fpinst = 0xee000a00;
}

// Runs a condition-passed ARM VFP instruction. False requests an Undefined Instruction exception.
bool armVfpV2Execute(ArmCpu*, ArmVfpV2&, uint32_t instr);
bool armNeonV7Execute(ArmCpu*, ArmVfpV2&, uint32_t instr);

#endif
