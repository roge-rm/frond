#pragma once

#include <cstdint>

#include "CPU.h"

struct Arm926MixedState {
    // A short run can become useful when a branch or cache access changes.
    struct Entry {
        uint32_t pc = 0, word = 0;
        uint8_t skip = 0;
    } entries[1024];

    uint64_t attempts = 0, translated = 0;
};

uint32_t cpuArm926RunMixed(ArmCpu*, Arm926MixedState&, uint32_t budget, ArmExactCheck, void* context,
                           uint32_t& executed, uint32_t delayPc = UINT32_MAX, uint32_t blankCheckPc = UINT32_MAX);
#ifdef FROND_DYNARMIC
uint32_t cpuArm926RunOpenedBlocks(ArmCpu*, uint32_t budget);
#endif
