#pragma once

#include <cstdint>

struct ArmCpu;

bool cpuArm926JitRunExits();
bool cpuArm926JitResume(ArmCpu* cpu, uint32_t pc, uint32_t* regs, uint32_t cpsr);
