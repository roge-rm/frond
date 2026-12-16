#ifndef FROND_CORTEX_A8_JIT_H
#define FROND_CORTEX_A8_JIT_H

#include <cstdint>

struct ArmCpu;
struct FrondJit;

struct CortexA8JitState {
    uint32_t* regs;
    uint32_t* fpRegs;
    uint32_t* fpscr;
    uint32_t cpsr;
};
CortexA8JitState cpuCortexA8JitState(ArmCpu*);
void cpuCortexA8JitSetCpsr(ArmCpu*, uint32_t cpsr);
bool cpuCortexA8JitFpEnabled(const ArmCpu*, bool neon);

constexpr uint32_t cortexA8DelaySubtract = 0xe2500001u;
constexpr uint32_t cortexA8DelayBranch = 0x8afffffdu;
bool cpuCortexA8FoldDelay(ArmCpu*, uint32_t& elapsed, uint32_t budget);

struct CortexA8JitOp {
    uint32_t pc, word, second;
    bool thumb, wide;
};
bool cpuCortexA8JitLine(ArmCpu*, uint32_t pc, uint32_t* words);
bool cpuCortexA8JitMemory(ArmCpu*, uint32_t address, unsigned size, void* value, bool write);
bool cpuCortexA8JitBlockFits(ArmCpu*, const CortexA8JitOp*, unsigned count, uint32_t elapsed, uint32_t budget);
void cpuCortexA8JitCharge(ArmCpu*, const CortexA8JitOp*, unsigned count, uint32_t& elapsed, uint32_t budget);
bool jitCortexA8Run(FrondJit*, uint32_t& elapsed, uint32_t budget);

#endif
