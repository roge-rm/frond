//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The ARM925T interpreter copy (OMAP1510).
#include "CPU_exec.inc"

template uint32_t cpuDecodeArm<ARM_MEMORY_SYSTEM_ARM925T>(uint32_t instr);
template uint32_t cpuDecodeThumb<ARM_MEMORY_SYSTEM_ARM925T>(uint16_t instr, uint32_t &translatedInstr);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_ARM925T, false>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM925T, true>(struct ArmCpu *cpu);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM925T, false>(struct ArmCpu *cpu);
