#ifndef FROND_GLES_HLE_INTERP_H
#define FROND_GLES_HLE_INTERP_H

// The GLES HLE's hook in the interpreter's cycle loops (CPU_exec.inc), for contexts on the host from a loaded session
// in Exact or without the JIT. Called with the PC already past the instruction; true when the HLE ran the call at
// that instruction (PC, T and the clocks set), false to run the instruction. A single flag test while no context is on
// the host.
#include "CPU_internal.h"
#include "gles_hle.h"

static FORCE_INLINE bool glesHleInterpret(struct ArmCpu *cpu, uint32_t &acc, uint32_t &shown) {
    if (likely(!gleshle::interpreterArmed) || cpu->T) return false;
    const uint32_t next = cpu->regs[REG_NO_PC], pc = next - 4;
    if (!gleshle::InText(pc)) return false;
    const int index = gleshle::EntryAt(cpu, pc, false);
    if (index < 0) return false;
    uint64_t clocks = 0;
    cpu->regs[REG_NO_PC] = pc;
    if (!gleshle::Call(cpu, index, cpu->regs, cpuPrvMaterializeCPSR(cpu), &clocks)) {
        cpu->regs[REG_NO_PC] = next;
        return false;
    }
    cpu->T = cpu->regs[REG_NO_PC] & 1;
    cpu->regs[REG_NO_PC] &= ~1u;
    if (cpu->T) cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);
    acc += uint32_t(clocks);
    shown = acc;
    return true;
}

#endif
