#pragma once

#include <cstdint>

struct ArmCpu;
struct FrondJit;

// The data cache supplies the old modified virtual address before reusing a line.
void cpuArm926ForgetDataLine(ArmCpu* cpu, uint32_t mva);
void cpuArm926ForgetDataLines(ArmCpu* cpu);
void jitArm926ForgetDataLine(FrondJit* jit, uint32_t mva);
void jitArm926ForgetDataLines(FrondJit* jit);
