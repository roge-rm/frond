//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _CP15_MMU_H_
#define _CP15_MMU_H_

#include "arm_diagnostic.h"
#include <cstdint>
#include "arm920_dcache.h"

struct ArmCP15MMU;
struct ArmCpu;
struct ArmMmu;
struct icache;

struct ArmCP15MMU* cp15MMUInit(struct ArmCpu* cpu, struct ArmMmu* mmu, struct icache* ic,
                               uint32_t cpuid, uint32_t cacheId, bool xscale, bool omap);
void cp15MMUSetFaultStatus(struct ArmCP15MMU* cp15, uint32_t addr, uint_fast8_t faultStatus,
                           bool write = false);
// The prefetch abort FSR (c5, op2 1). FAR is left alone.
void cp15MMUSetInstructionFaultStatus(struct ArmCP15MMU* cp15, uint32_t address, uint_fast8_t faultStatus);
void cp15MMUArm920SetIcacheIndexCompatibility(ArmCP15MMU*, bool);
// The registers a loop can read back, for the idle loop skip (spin_skip.h): control, TTB, FSR, FAR, CPAR and ACP.
void cp15MMUSpinState(const ArmCP15MMU*, uint32_t state[6]);
uint32_t cp15MMUArm920Control(const ArmCP15MMU*);
// The control register's storage, fixed for the CP15's lifetime, for readers that look at it on every access.
const uint32_t* cp15MMUControlWord(const ArmCP15MMU*);
Arm920DataCache* cp15MMUArm920DataCache(ArmCP15MMU*);
void cp15MMUCycle(struct ArmCP15MMU* cp15);
bool cp15MMUAlignmentEnabled(const struct ArmCP15MMU* cp15);
uint32_t cp15MMUClockMode(const struct ArmCP15MMU* cp15);
// Bootstrap subset, low vectors and caches/MMU disabled. Unknown operations raise undefined.
void cp15MMUConfigureArm926(struct ArmCP15MMU* cp15);
void cp15MMUConfigureArm1136(ArmCP15MMU*);
uint32_t cp15MMUArm1136CoprocessorAccess(const ArmCP15MMU*);
uint32_t cp15MMUArm1136MainId(const ArmCP15MMU*);
void cp15MMUConfigureArm920Bootstrap(struct ArmCP15MMU* cp15);
void cp15MMUEnableXscaleCparReadAlias(struct ArmCP15MMU* cp15);
// ARM710A and ARM710T: their CP15 registers, low vectors, no FCSE, caches and MMU off. Unknown operations raise undefined.
void cp15MMUConfigureArm710(struct ArmCP15MMU* cp15);
void cp15MMUDropCodeWithTlb(struct ArmCP15MMU* cp15);
void cp15MMUConfigureSa1100(struct ArmCP15MMU* cp15);
bool cp15MmuSa1100ReadBuffer(const ArmCP15MMU*, uint32_t mva, unsigned size, void* out, uint_fast8_t& fsr);
void cp15MMUResetPxa310(struct ArmCP15MMU* cp15);

template <typename T>
void cp15MMUSave(struct ArmCP15MMU* cp15, T& savestate);

template <typename T>
void cp15MMULoad(struct ArmCP15MMU* cp15, T& loader);

void cp15MMUEmitArm920Diagnostic(const ArmCP15MMU*, const ArmDiagnosticSink&);
struct Arm920SavedState;
void cp15MMUArm920Capture(const ArmCP15MMU*, Arm920SavedState&);
void cp15MMUArm920Apply(ArmCP15MMU*, const Arm920SavedState&);
struct Sa1100SavedState;
void cp15MmuSa1100Capture(const ArmCP15MMU*, Sa1100SavedState&);
void cp15MmuSa1100Apply(ArmCP15MMU*, const Sa1100SavedState&);
#endif  // _CP15_MMU_H_
