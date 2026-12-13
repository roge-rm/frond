//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The interpreter copies for the MMU cores (XScale and the other ARMv5 ones) and the MPU cores.
#include "CPU_exec.inc"

template uint32_t cpuDecodeArm<ARM_MEMORY_SYSTEM_MMU>(uint32_t instr);
template uint32_t cpuDecodeArm<ARM_MEMORY_SYSTEM_MPU>(uint32_t instr);
template uint32_t cpuDecodeThumb<ARM_MEMORY_SYSTEM_MMU>(uint16_t instr, uint32_t &translatedInstr);
template uint32_t cpuDecodeThumb<ARM_MEMORY_SYSTEM_MPU>(uint16_t instr, uint32_t &translatedInstr);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_MMU, true>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_MPU, true>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_MMU, false>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_MPU, false>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_MMU, true>(struct ArmCpu *cpu);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_MMU, false>(struct ArmCpu *cpu);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_MPU, true>(struct ArmCpu *cpu);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_MPU, false>(struct ArmCpu *cpu);

// The handler pointer anchor (cpuPrvCompressExecFn) for every copy.
template void execFn_noop<ARM_MEMORY_SYSTEM_MMU, true>(struct ArmCpu *cpu, uint32_t instr);

#ifdef FROND_DYNARMIC
bool cpuPrvMmuDecodesInvalid(uint32_t i, bool thumb) {
    return thumb ? cpuPrvDecoderArm<ARM_MEMORY_SYSTEM_MMU, true>(i) ==
                       PREFIX_EXEC_FN(execFn_invalid<ARM_MEMORY_SYSTEM_MMU, true>)
                 : cpuPrvDecoderArm<ARM_MEMORY_SYSTEM_MMU, false>(i) ==
                       PREFIX_EXEC_FN(execFn_invalid<ARM_MEMORY_SYSTEM_MMU, false>);
}
#endif
