#ifndef _SPIN_SKIP_H_
#define _SPIN_SKIP_H_

#include <cstdint>

struct ArmCpu;
struct SpinSkip;

// Fast only: skips a program's idle loop, one that keeps asking Windows CE for work and gets none (an empty
// PeekMessage loop, for one). It knows no program or ROM. API calls trap at 0xf000xxxx, so a loop is looked for there:
// when the same call comes round with the same registers, one pass goes through the interpreter and every word of
// memory it fetches, reads, writes or walks a page table through is noted. If the pass ends with the CPU and all
// those words as they were, and touched no device, the next pass has to do the same again, until an interrupt or a
// write from outside the CPU. From then on the loop's time passes with nothing run. The interrupt comes at its own
// clock and is taken at the call.
// A few words may change on each pass (a count of idle passes, a random seed) if nothing but such words depends on
// them: their values are followed through the pass, and one that reaches a flag, an address or a branch, or stays in a
// register, refuses the skip. The skip makes the same changes to them for every pass it leaves out.
// With late charges (cpuSetLateCharges) the pass also has to leave the data cache model as it found it, and the lines it
// touches and the write buffer have to be the same again before each skip, so every pass left out has the same charges.
// A proof is kept and used again when the CPU and all its words match. Anything the notes don't cover (coprocessors
// past what armCoprocessor in CPU_spin.cpp allows, device pages, flash on the PXA machines) refuses the skip.

SpinSkip *spinCreate();
void spinDestroy(SpinSkip *spin);
// Drops the proofs and any skip under way: reset and load.
void spinForget(SpinSkip *spin);

enum class SpinNext : uint8_t { run, record, hold };
// At an API call's trap, clock clocks into the CPU's life and with left clocks of the CPU call to go: go on, note a
// pass from here, or skip the rest of the call.
SpinNext spinAtTrap(ArmCpu *cpu, uint64_t clock, uint32_t left);
bool spinRecording(const SpinSkip *spin);
// Before each instruction of a noted pass. record: interpret it. hold: the pass came round, skip. run: given up.
SpinNext spinBeforeInstruction(ArmCpu *cpu, uint64_t clock, uint32_t left);
// And after it.
void spinAfterInstruction(ArmCpu *cpu, uint64_t clock);

#endif
