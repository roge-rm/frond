#ifndef _BLIT_HLE_H_
#define _BLIT_HLE_H_

#include <cstdint>

struct ArmCpu;
struct BlitHle;

// Fast only: the pixel loop of Windows CE's software blit (GPE's EmulatedBlt, in the iPAQ 210's display driver) run as
// host code. The loop is known by the hash of its code wherever it's loaded, and any other build runs as it is.
// A row starts at the loop's test for an empty row and goes on until its last pixel; the guest does the set-up between
// rows. The work goes a pixel at a time and stops at the first one past the CPU call's clocks, with the registers,
// flags, stack frame and memory as the guest's loop has them at the head of the next pixel. So interrupts, saves and
// the board's events come in between as they do in the guest, and either side can go on from there.
// Every access of a pixel is checked before any of its stores. One that can't be done here (a fault, a device, a page
// with translated code, an unaligned word) leaves that pixel and the rest of its row to the guest's code.
// Clocks are the sum of the cost model's charges for the instructions the guest would run, and the data cache model's
// for its accesses. The stack frame's cache lines are charged as a call starts, and again after a pixel that may have
// pushed one out of the cache.

BlitHle *blitCreate();
void blitDestroy(BlitHle *blit);
// Forgets the loop's address: reset and load.
void blitForget(ArmCpu *cpu);
// Whether the instruction at pc is the row's start. Notes the loop's address when it is.
bool blitRowAt(ArmCpu *cpu, uint32_t pc, uint32_t word);
// At a row's start or a pixel's head, with the clocks of the CPU call so far in acc and its limit in cycles: runs pixels
// and adds their clocks. False if the guest's code has to go on from here; true with no pixel run when the frame's cache
// lines took the clocks.
bool blitRun(ArmCpu *cpu, uint32_t &acc, uint32_t cycles);

#endif
