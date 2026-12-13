//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The ARM926EJ-S interpreter copy and Exact's quiet-span runner for it.
#include "CPU_exec.inc"

template uint32_t cpuDecodeArm<ARM_MEMORY_SYSTEM_ARM926EJS>(uint32_t instr);
template uint32_t cpuDecodeThumb<ARM_MEMORY_SYSTEM_ARM926EJS>(uint16_t instr, uint32_t &translatedInstr);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_ARM926EJS, true>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_ARM926EJS, false>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM926EJS, true>(struct ArmCpu *cpu);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM926EJS, false>(struct ArmCpu *cpu);

#ifdef FROND_DYNARMIC
bool jitArm926Plain(uint32_t word, bool thumb, uint32_t pc) {
    if (thumb) {
        const uint16_t half = uint16_t(word >> ((pc & 2) * 8));
        return half < 0x4400 || (half & 0xff00) == 0xb000;
    }
    if (word >> 28 == 15 || (word & 0x0c000000) || (!(word & 0x02000000) && (word & 0x10))) return false;
    const unsigned opcode = (word >> 21) & 15;
    const unsigned dest = (word >> 12) & 15;
    if (opcode >= 8 && opcode <= 11) return (word & (1 << 20)) && dest == 0;
    if ((opcode == 13 || opcode == 15) && ((word >> 16) & 15)) return false;
    return dest != 15;
}

#endif

uint32_t cpuArm926RunExact(ArmCpu *cpu, uint32_t budget, uint32_t count, const uint32_t *stops, uint32_t stopCount,
                           uint32_t rangeStart, uint32_t rangeEnd, ArmExactCheck check, void *context,
                           ArmExactRun *run) {
    if (cpu->T)
        return cpuPrvRunExact<true, true>(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check, context,
                                         run);
    return cpuPrvRunExact<true>(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check, context, run);
}

uint32_t cpuArm926RunFast(ArmCpu* cpu, uint32_t budget, uint32_t count, const uint32_t* stops, uint32_t stopCount,
                          uint32_t rangeStart, uint32_t rangeEnd, ArmExactCheck check, void* context,
                          ArmExactRun* run) {
    if (cpu->T)
        return cpuPrvRunExact<true, true, true>(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check,
                                                context, run);
    return cpuPrvRunExact<true, false, true>(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check,
                                             context, run);
}
