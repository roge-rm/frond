#ifndef _WINCE_HLE_H_
#define _WINCE_HLE_H_

#include <cstdint>
#include <cstdlib>
#include <cstring>

// Fast only: the WinCE kernel's slot clear and slot restore, run natively (Env::Hle in jit_dynarmic.cpp).
// On each switch away from a process the kernel clears the L1 entries of every slot the new thread can't
// reach (memset of 32 words a slot) and flushes the TLBs; the data abort handler puts a 4 MB block's four
// coarse entries back when the process touches the slot again. The abort itself is still taken by the
// interpreter; the vector at ffff0010 then runs natively up to the handler's return (vector, branch,
// handler, restore and ldm^) for a section fault above 32 MB from a non-Thumb mode other than abort.
// The native code makes the same stores and
// flushes, leaves the registers, flags and stack words the real code leaves, and charges the ticks of the
// instructions the real path runs. Only the paths nearly every call takes; anything else runs the real code.
// Matched by the routines' instruction words at their addresses, so an unknown kernel runs the real code.

namespace wincehle {

// count words from va (at most 128, in one 4 KB page): as words has them, or with words null, hashing to hash
// (FNV-1a 64 over the bytes).
struct Range {
    uint32_t va;
    const uint32_t *words;
    uint32_t count;
    uint64_t hash = 0;
};

// count instructions from pc; bit i of failed: the i-th one's condition fails on this path.
struct Seg {
    uint32_t pc;
    uint8_t count;
    uint32_t failed;
};

// HP iPAQ rx1950, Windows Mobile 5 kernel.
namespace rx1950 {

// SlotClear at 800128e0: for each process bit in the mapped-slot mask (lit a14) the current thread's
// access key (KData ffffc894 -> thread +20) lacks, memset the slot's 32 L1 words (process array lit a10,
// 240 bytes a process, VM base at +12), then mask &= key and, if anything went, the TLB flush below.
// Lit a0c points at a flag for the shared slots above 64 MB; the native code needs it zero.
constexpr uint32_t kClear[] = {
    0xe92d47f0, 0xe3a06014, 0xe2466dde, 0xe5963000, 0xe59f811c, 0xe59f9114, 0xe5933014, 0xe5982000, 0xe3a01000,
    0xe1d27003, 0x0a000017, 0xe3a04001, 0xe28950f0, 0xe3a0a001, 0xe1a0e41a, 0xe11e0007, 0x0a000008, 0xe595300c,
    0xe3a02080, 0xe3a01000, 0xe1a03a23, 0xe2430903, 0xe1a00100, 0xe1c7700e, 0xeb011bd8, 0xe5982000, 0xe2844001,
    0xe28550f0, 0xe3570000, 0x1affffef, 0xe5963000, 0xe3a01001, 0xe5933014, 0xe0033002, 0xe5883000, 0xe59f7098,
    0xe5973000, 0xe3530000, 0x0a00001b, 0xe5963000, 0xe5992104, 0xe5933014, 0xe1130002, 0x1a000016, 0xe59f3070,
    0xe3a05000, 0xe5933000, 0xe1b04003, 0x0a00000e, 0xe3a06442, 0xe3a08001, 0xe1a0e518, 0xe11e0004, 0x11a03a26,
    0x12430903, 0x11a00100, 0x13a02080, 0x13a01000, 0x11c4400e, 0x1b011bb5, 0xe2855001, 0xe2866402, 0xe3540000,
    0x1afffff2, 0xe3a03000, 0xe5873000, 0xe3a01001, 0xe3510000, 0x13a02018, 0x13a01000, 0x13a00000, 0x1b00d76e,
    0xe8bd47f0, 0xe12fff1e};
// memset at 800598a8, the word-aligned path with 128 bytes.
constexpr uint32_t kMemset[] = {0xe2522004, 0xe1a03000, 0xba000010, 0xe20110ff, 0xe1811401, 0xe213c003,
                                0x1a000013, 0xe1811801, 0xe252200c, 0xe1a0c001, 0xba000003, 0xe8a31002,
                                0xe2522010, 0xe8a31002, 0xaafffffb, 0xe2922008, 0xa8a31002, 0xa2422008,
                                0xe2922004, 0xa4831004, 0xb2922004, 0x0a000003};
constexpr uint32_t kMemsetRet[] = {0xe12fff1e};
// The cache and TLB routine at 800487bc, called with r0 0, r1 0 and r2 0x18: interrupts off (8000f5d8),
// invalidate the I TLB (8004e640) and D TLB (8004e62c), interrupts back.
constexpr uint32_t kFlush1[] = {0xe92d40f0, 0xe1a06002, 0xe1a04001, 0xe1a05000, 0xe3a00000,
                                0xebff1b80, 0xe1a07000, 0xe3160001, 0x0a000012};
constexpr uint32_t kFlush2[] = {0xe3160004, 0x0a000010};
constexpr uint32_t kFlush3[] = {
    0xe3160002, 0x0a00000c, 0xe3540000, 0x1a000003, 0xe3550000, 0x1a000008, 0xeb0014ca, 0xea000006, 0xe3540a01,
    0x8afffffb, 0xe3c5001f, 0xe0453000, 0xe0831004, 0xe3a02020, 0xeb001767, 0xe3160008, 0x0a000005, 0xe3540a01,
    0x1a000002, 0xe1a00005, 0xeb00175f, 0xea000000, 0xeb00175a, 0xe3160010, 0x0a000005, 0xe3540a01, 0x1a000002,
    0xe1a00005, 0xeb001752, 0xea000000, 0xeb00174d, 0xe3160018, 0x0a000007, 0xe2453402, 0xe3e024fe, 0xe1530002,
    0x93a03020, 0x93a0201a, 0x93a01007, 0x93a0003f, 0x9b001759, 0xe1a00007, 0xebff1b2c, 0xe8bd40f0, 0xe12fff1e};
constexpr uint32_t kIrq[] = {0xe10f1000, 0xe3500000, 0x03812080, 0x13c12080, 0xe129f002,
                             0xe2111080, 0x03a00001, 0x13a00000, 0xe12fff1e};
constexpr uint32_t kTlbD[] = {0xe3a00000, 0xee080f16, 0xe12fff1e};
constexpr uint32_t kTlbI[] = {0xe3a00000, 0xee080f15, 0xe12fff1e};
// The abort handler's slot restore at 800132b8 (r0 the fault address, returns 1 when it mapped the block):
// for a slot 2 to 32 address whose process the current key reaches, set the process's bit in the mask
// (lit 80013454), take the block's coarse table page from the process (+204, 8 pointers), and if the
// block's first L1 word is a fault, store four coarse entries from the page's physical address (read from
// the L1 entry of its kernel VA) and the attribute word at lit 80013440.
constexpr uint32_t kRestore1[] = {0xe92d4070, 0xe1a04000, 0xe3a05000, 0xe3140102, 0x0a000002};
constexpr uint32_t kRestore2[] = {0xe1a0eca4, 0xe3a06014, 0xe35e0020, 0xe2466dde, 0x8a000006, 0xe5963000, 0xe24e2001,
                                  0xe3a01001, 0xe5933014, 0xe1a05211, 0xe1130005, 0x0a00004a, 0xe35e0001, 0x0a000023,
                                  0xe35e0061, 0x0a00001e, 0xe35e0020, 0x8a000009, 0xe59f012c, 0xe59f311c, 0xe06e220e,
                                  0xe5901000, 0xe28330cc, 0xe0832202, 0xe1813005, 0xe5803000, 0xe24200f0, 0xea000016};
constexpr uint32_t kRestore3[] = {0xe1a03384, 0xe1a03ea3, 0xe7903103, 0xe1b01003, 0x0a00001e, 0xe3a03eff, 0xe383300c,
                                  0xe0033a24, 0xe1a04103, 0xe2443803, 0xe5933000, 0xe3530000, 0x1a000016, 0xe1a03a21,
                                  0xe1a03103, 0xe2433803, 0xe593e000, 0xe59f3050, 0xe3a02001, 0xe2422601, 0xe5930000,
                                  0xe00e3002, 0xe2011aff, 0xe1833001, 0xe1833000, 0xe3832001, 0xe3a01004, 0xe2443803,
                                  0xe5832000, 0xe2822b01, 0xe2844004, 0xe2511001, 0x1afffff9, 0xe3a00001, 0xe8bd4070,
                                  0xe12fff1e};

// The data abort entry: the high vector at ffff0010 loads pc from ffff03f0 (8004787c), which branches to the handler
// at 8000f2a0. The handler pushes r0-r3, r12 and the aborted pc on the abort stack, reads FAR, FSR and the PID, and
// for a translation fault (status 4, 5 or 7) calls the slot restore through lit 800101a4. When that maps the block it
// returns to the aborted instruction with LDM^ (8000f2ec), which puts r0-r3 and r12 back and CPSR = SPSR.
constexpr uint32_t kVector[] = {0xe59ff3d8};
constexpr uint32_t kVectorLit[] = {0x8004787c};
constexpr uint32_t kAbortBranch[] = {0xeaff1e87};
constexpr uint32_t kAbort[] = {0xe24ee008, 0xe92d500f, 0xe28e0dd2, 0xe3500080, 0x3b00004b, 0xee160f10, 0xee151f10,
                               0xee1d2f10, 0xe31004fe, 0x01800002, 0xe201300f, 0xe3530004, 0x13530005, 0x13530007,
                               0x13a00000, 0x059fcec0, 0x01a0e00f, 0x012fff1c, 0xe1100000, 0x18fd900f};
constexpr uint32_t kAbortLit[] = {0x800132b8};

constexpr uint32_t kClearHead = 0x800128e0, kRestoreHead = 0x800132b8, kAbortHead = 0xffff0010;
constexpr uint32_t kAbortReturn = 0x8000f2e8;  // the handler's lr while it calls the restore
constexpr uint32_t kLitFlag = 0x80012a0c, kLitProcs = 0x80012a10, kLitMask = 0x80012a14;
constexpr uint32_t kLitAttr = 0x80013440, kLitProcs2 = 0x80013448, kLitMask2 = 0x80013454;
constexpr uint32_t kCurThread = 0xffffc894, kCurProc = 0xffffc890, kL1 = 0xfffd0000;

constexpr Range kClearRanges[] = {
    {kClearHead, kClear, sizeof kClear / 4},     {0x800598a8, kMemset, sizeof kMemset / 4},
    {0x80059910, kMemsetRet, 1},                 {0x800487bc, kFlush1, sizeof kFlush1 / 4},
    {0x8004882c, kFlush2, sizeof kFlush2 / 4},   {0x80048878, kFlush3, sizeof kFlush3 / 4},
    {0x8000f5d8, kIrq, sizeof kIrq / 4},         {0x8004e62c, kTlbD, sizeof kTlbD / 4},
    {0x8004e640, kTlbI, sizeof kTlbI / 4},
};
constexpr Range kRestoreRanges[] = {
    {kRestoreHead, kRestore1, sizeof kRestore1 / 4},
    {0x800132d8, kRestore2, sizeof kRestore2 / 4},
    {0x800133a4, kRestore3, sizeof kRestore3 / 4},
};

constexpr Range kAbortRanges[] = {
    {kAbortHead, kVector, 1},          {0xffff03f0, kVectorLit, 1}, {0x8004787c, kAbortBranch, 1},
    {0x8000f2a0, kAbort, sizeof kAbort / 4}, {0x800101a4, kAbortLit, 1},
};

// The paths, piece by piece.
enum SegId : uint8_t {
    clearA, clearA0, clearB, clearTestClear, clearTestSet, clearSet, clearAfter, clearTailMore, clearTailLast,
    clearD, clearE, clearF1, clearF0, clearG,
    memset1, memsetLoopMore, memsetLoopLast, memset2, memset3,
    flush1, irqOffWasOn, irqOffWasOff, irqBackOn, irqStaysOff, flush2, flush3, flush4, flush5, flush6, tlbI, flush7,
    flush8, tlbD, flush9, flush10, flush11,
    restore1, restore2, restore3, restore4, restore5, restore6, restore7, restoreLoopMore, restoreLoopLast, restore8,
    abortVector, abortBranch, abort1, abort2,
    // The Device Emulator OAL's cache and TLB routine, called with r0 0, r1 0 and r2 0x18 (wince_hle.h, deviceEmulator).
    // A and B: the CeLog zone's bit 20 clear, or set with bit 15 clear (no log call either way).
    deFlush1A, deFlush1B, deFlush2, deFlush3, deFlush4, deFlush5, deFlush6, deTlbI, deFlush7, deFlush8, deTlbD,
    deFlush9A, deFlush9B,
    // CE 5.2: the clear's test of a second flag before its flush: clear (ldr, ldr, cmp, beq taken), or set with the
    // current process's byte 3 at 2 (beq fails, then mov, sub, ldr, ldrb, cmp, beq taken).
    clearH, clearH2,
    // CE 4.2 (Device Emulator PPC 2003 SE): the abort handler before and after its LoadPageTable call, and
    // LoadPageTable's path for a slot 2 to 32 block (kernelSegs42).
    ce42Abort1, ce42Abort2, ce42Load1, ce42Load2, ce42Load3, ce42LoopMore, ce42LoopLast, ce42Load5,
    // CE 4.2's clear (as clearA to clearG, with its slot helper) and its OAL flush with r2 0x18 (F1 to F7).
    ce42ClearA, ce42ClearA0, ce42ClearB, ce42TestClear, ce42TestSet, ce42Set, ce42Helper, ce42After, ce42TailMore,
    ce42TailLast, ce42ClearE, ce42ClearD, ce42ClearG0, ce42ClearG1,
    ce42Flush1, ce42Flush2, ce42Flush3, ce42Flush4, ce42Flush5, ce42TlbI, ce42Flush6, ce42TlbD, ce42Flush7,
    // The WM 6.5.3 Device Emulator OAL's cache routine with r2 0x18 (wince_hle.h, deWm653): its frame, the tests of
    // r2's bits 0, 2 and 1 (beq taken), bit 3 (length 0 against the KData word, bne taken, bl to the I TLB), bit 4
    // (the same, D TLB), the frame back.
    dbgFlush1, dbgFlush2, dbgFlush3, dbgFlush4, dbgFlush5, dbgTlbI, dbgFlush6, dbgFlush7, dbgTlbD, dbgFlush8,
    // The rx5915 OAL's cache routine with r2 0x18 (wince_hle.h, rx5915): the tests of r2's bits 0, 2 and 1 (beq taken),
    // bit 3 (length 0 against the KData word, bne taken) and bit 4 (the same), each with its TLB routine, the return.
    hpFlush1, hpFlush2, hpFlush3, hpFlush4, hpFlush5, hpTlbI, hpFlush6, hpFlush7, hpTlbD, hpFlush8,
    segCount
};
constexpr Seg kSegs[segCount] = {
    {0x800128e0, 11, 1u << 10}, {0x800128e0, 11, 0}, {0x8001290c, 3, 0}, {0x80012918, 3, 0},
    {0x80012918, 3, 1u << 2}, {0x80012924, 8, 0}, {0x80012944, 1, 0}, {0x80012948, 4, 0}, {0x80012948, 4, 1u << 3},
    {0x80012958, 5, 0}, {0x8001296c, 4, 0}, {0x800129ec, 5, 0}, {0x800129ec, 5, 0x1e}, {0x80012a00, 2, 0},
    {0x800598a8, 11, (1u << 2) | (1u << 6) | (1u << 10)}, {0x800598d4, 4, 0}, {0x800598d4, 4, 1u << 3},
    {0x800598e4, 7, (1u << 1) | (1u << 2) | (1u << 4)}, {0x80059910, 1, 0},
    {0x800487bc, 6, 0},
    {0x8000f5d8, 9, (1u << 3) | (1u << 7)},  // r0 0, interrupts were on: orreq, moveq
    {0x8000f5d8, 9, (1u << 3) | (1u << 6)},  // r0 0, interrupts were off: orreq, movne
    {0x8000f5d8, 9, (1u << 2) | (1u << 6)},  // r0 1: bicne, movne
    {0x8000f5d8, 9, (1u << 3) | (1u << 6)},  // r0 0 with interrupts off: orreq, movne
    {0x800487d4, 3, 0}, {0x8004882c, 2, 0}, {0x80048878, 2, 0}, {0x800488b4, 4, 1u << 1}, {0x800488d0, 1, 0},
    {0x8004e640, 3, 0}, {0x800488d4, 4, 1u << 1}, {0x800488f0, 1, 0}, {0x8004e62c, 3, 0},
    {0x800488f4, 10, (1u << 1) | (0x1fu << 5)}, {0x8004891c, 2, 0}, {0x80048924, 2, 0},
    {0x800132b8, 5, 0}, {0x800132d8, 5, 1u << 4}, {0x800132ec, 7, 1u << 6},
    {0x80013308, 6, (1u << 1) | (1u << 3) | (1u << 5)}, {0x80013320, 10, 0},
    {0x800133a4, 13, (1u << 4) | (1u << 12)}, {0x800133d8, 14, 0}, {0x80013410, 6, 0}, {0x80013410, 6, 1u << 5},
    {0x80013428, 3, 0},
    // A translation fault above slot 1: blcc, orreq, the cmpne after status 5 and movne fail.
    {kAbortHead, 1, 0}, {0x8004787c, 1, 0}, {0x8000f2a0, 18, (1u << 4) | (1u << 9) | (1u << 13) | (1u << 14)},
    {0x8000f2e8, 2, 0},
};

}  // namespace rx1950

// The segment names and the KData, L1 and vector addresses are the same in every CE 5 build.
constexpr unsigned kSegCount = rx1950::segCount;

// The cache and TLB flush the slot clear ends with: the rx1950 OAL's (interrupts off, I and D TLB, interrupts back)
// or the Device Emulator OAL's (a CeLog zone test, the I and D TLB, the zone test again).
// deDebug: the WM 6.5.3 Device Emulator OAL's, built without optimisation (no CeLog test; the I and D TLB).
// rx5915: the rx5915 OAL's (no interrupts off, no CeLog test; the I and D TLB).
enum class Flush : uint8_t { rx1950, deviceEmulator, deDebug, rx5915 };

// One kernel build's slot routines. The clear, memset, restore and abort handler are the same code in every CE 5.0
// build, at other addresses (the rx1950's segments moved, kernelSegs); the flush is the OAL's.
struct Kernel {
    const char *name;
    uint32_t clearHead, restoreHead;
    uint32_t abortReturn;  // the handler's lr while it calls the restore
    uint32_t flushReturn;  // the clear's lr while it calls the flush
    uint32_t litFlag, litProcs, litMask, litAttr, litProcs2, litMask2;
    uint32_t litFlag2;  // CE 5.2: the literal holding the second flag's address (clearH), 0 for none
    Flush flush;
    uint32_t litZone;  // deviceEmulator: the flush's literal holding the CeLog zone mask's address
    uint32_t tlbSize;  // deviceEmulator, deDebug and rx5915: the KData word the flush compares the length with
    const Range *clear;
    uint32_t clearCount;
    const Range *restore;
    uint32_t restoreCount;
    const Range *abort;
    uint32_t abortCount;
    const Seg *segs;  // kSegCount of them
    // The restore's process array: bytes a process, and where its section pointers are in it.
    uint32_t procStride, procSect;
    bool ce42;  // CE 4.2's abort handler and LoadPageTable (dePpc)
};

struct KernelSegs {
    Seg segs[kSegCount];
};
// The rx1950's segments with the clear, memset, restore and abort handler moved to another build's addresses, and
// that build's abort branch; the rx1950 flush pieces left as they are (unused by a deviceEmulator flush).
// clearTail: how much further the clear's last pieces (F and G) are; restoreTail the same for the restore's third range.
constexpr KernelSegs kernelSegs(uint32_t clear, uint32_t memset, uint32_t restore, uint32_t handler, uint32_t branch,
                                uint32_t flush, uint32_t tlbI, uint32_t tlbD, uint32_t clearTail = 0,
                                uint32_t restoreTail = 0) {
    using namespace rx1950;
    KernelSegs k{};
    for (unsigned i = 0; i < segCount; i++) {
        Seg g = kSegs[i];
        if (i <= clearG) g.pc = g.pc - kClearHead + clear + (i >= clearF1 ? clearTail : 0);
        else if (i <= memset3) g.pc = g.pc - 0x800598a8u + memset;
        else if (i >= restore1 && i <= restore8) g.pc = g.pc - kRestoreHead + restore + (i >= restore6 ? restoreTail : 0);
        else if (i == abortBranch) g.pc = branch;
        else if (i == abort1 || i == abort2) g.pc = g.pc - 0x8000f2a0u + handler;
        k.segs[i] = g;
    }
    // The rx1950 OAL's flush, interrupt and TLB pieces are not in these builds (HleModel fetches every segment).
    for (unsigned i = flush1; i <= flush11; i++) k.segs[i] = {};
    // Device Emulator flush, from its head: push, the three movs, the zone load and test (tstne and the log call fail
    // in A), then the tests of r2's bits 0, 2 and 1 (branches taken), bit 3 (I TLB: length 0 against the KData
    // word, bne taken, bl), bit 4 (D TLB the same), the zone test again, pop and return.
    k.segs[deFlush1A] = {flush, 13, 0x1f80};
    k.segs[deFlush1B] = {flush, 13, 0x1f00};
    k.segs[deFlush2] = {flush + 0x34, 3, 0};
    k.segs[deFlush3] = {flush + 0x8c, 2, 0};
    k.segs[deFlush4] = {flush + 0xd4, 2, 0};
    k.segs[deFlush5] = {flush + 0x11c, 7, 1u << 3};
    k.segs[deFlush6] = {flush + 0x144, 1, 0};
    k.segs[deTlbI] = {tlbI, 3, 0};
    k.segs[deFlush7] = {flush + 0x148, 5, 1u << 1};
    k.segs[deFlush8] = {flush + 0x168, 1, 0};
    k.segs[deTlbD] = {tlbD, 3, 0};
    k.segs[deFlush9A] = {flush + 0x16c, 7, 0x1c};
    k.segs[deFlush9B] = {flush + 0x16c, 7, 0x18};
    if (clearTail) {
        k.segs[clearH] = {clear + 0x10c, 4, 0};
        k.segs[clearH2] = {clear + 0x10c, 10, 1u << 3};
    }
    return k;
}

// Device Emulator, Windows Mobile 5 Pocket PC (CE 5.0), nk.exe at 80070000.
namespace deWm5 {
constexpr uint32_t kClearHead = 0x8007ad00, kMemset = 0x800b35d8, kRestoreHead = 0x8007b6d8, kHandler = 0x800776c0;
constexpr uint32_t kBranch = 0x800b02f0, kFlush = 0x800b02f4, kTlbI = 0x800b07c8, kTlbD = 0x800b07b4;
constexpr Range kClearRanges[] = {
    {kClearHead, nullptr, 74, 0xeb05a768b515b921ull}, {kMemset, nullptr, 27, 0x40402161e4337d88ull},
    {kFlush, nullptr, 98, 0xbee51e29dcc52edfull},     {kTlbD, nullptr, 3, 0xf509e05b79f0f482ull},
    {kTlbI, nullptr, 3, 0x6b641e1ef8a8547dull},
};
constexpr Range kRestoreRanges[] = {{kRestoreHead, nullptr, 95, 0x85044ac63f1ac4c8ull}};
// The vector, its literal (the OAL's branch to the handler), the branch, the handler and its literal (the restore).
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0x383a443ad8ff039cull},
    {kBranch, nullptr, 1, 0x2497004b56ebc082ull},    {kHandler, nullptr, 20, 0xf74a327da17de0f2ull},
    {0x800785c4, nullptr, 1, 0x355b71857b37ffc4ull},
};
constexpr KernelSegs kSegs = kernelSegs(kClearHead, kMemset, kRestoreHead, kHandler, kBranch, kFlush, kTlbI, kTlbD);
}  // namespace deWm5

constexpr Kernel kRx1950 = {
    "rx1950", rx1950::kClearHead, rx1950::kRestoreHead, rx1950::kAbortReturn, 0x80012a00,
    rx1950::kLitFlag, rx1950::kLitProcs, rx1950::kLitMask, rx1950::kLitAttr, rx1950::kLitProcs2, rx1950::kLitMask2, 0,
    Flush::rx1950, 0, 0,
    rx1950::kClearRanges, sizeof rx1950::kClearRanges / sizeof(Range),
    rx1950::kRestoreRanges, sizeof rx1950::kRestoreRanges / sizeof(Range),
    rx1950::kAbortRanges, sizeof rx1950::kAbortRanges / sizeof(Range),
    rx1950::kSegs,
    240, 204, false,
};
// Literals sit where the rx1950's do from each routine's head.
constexpr Kernel kDeWm5 = {
    "Device Emulator WM5", deWm5::kClearHead, deWm5::kRestoreHead, deWm5::kHandler + 0x48, deWm5::kClearHead + 0x120,
    deWm5::kClearHead + 0x12c, deWm5::kClearHead + 0x130, deWm5::kClearHead + 0x134,
    deWm5::kRestoreHead + 0x188, deWm5::kRestoreHead + 0x190, deWm5::kRestoreHead + 0x19c, 0,
    Flush::deviceEmulator, deWm5::kFlush + 0x194, 0xffffcb04,
    deWm5::kClearRanges, sizeof deWm5::kClearRanges / sizeof(Range),
    deWm5::kRestoreRanges, sizeof deWm5::kRestoreRanges / sizeof(Range),
    deWm5::kAbortRanges, sizeof deWm5::kAbortRanges / sizeof(Range),
    deWm5::kSegs.segs,
    240, 204, false,
};

// Device Emulator, Windows Mobile 6.1.4 Professional (CE 5.2), nk.exe at 88030000. The clear tests a second flag
// before its flush (its tail 0x48 further on), and the restore's third range is 0x14 further on.
namespace deWm614 {
constexpr uint32_t kClearHead = 0x8803b578, kMemset = 0x8807591c, kRestoreHead = 0x8803bff4, kHandler = 0x88037bcc;
constexpr uint32_t kBranch = 0x88072544, kFlush = 0x88072548, kTlbI = 0x88072a1c, kTlbD = 0x88072a08;
constexpr Range kClearRanges[] = {
    {kClearHead, nullptr, 92, 0x96cefdac47f5703bull}, {kMemset, nullptr, 27, 0x40402161e4337d88ull}, {kFlush, nullptr, 98, 0x5a82a4ddc6d78f67ull},
    {kTlbD, nullptr, 3, 0xf509e05b79f0f482ull},       {kTlbI, nullptr, 3, 0x6b641e1ef8a8547dull},
};
// The restore crosses a page.
constexpr Range kRestoreRanges[] = {{kRestoreHead, nullptr, 3, 0x8b011e926ded7b21ull},
                                    {kRestoreHead + 12, nullptr, 97, 0xc9c30aad592d3358ull}};
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0xfb1c43747e278cb5ull},
    {kBranch, nullptr, 1, 0x946efa9f8a3bbfdbull}, {kHandler, nullptr, 20, 0xf74a327da17de0f2ull}, {0x88038ad0, nullptr, 1, 0xe1b6e91bdb99b4c7ull},
};
constexpr KernelSegs kSegs =
    kernelSegs(kClearHead, kMemset, kRestoreHead, kHandler, kBranch, kFlush, kTlbI, kTlbD, 0x48, 0x14);
}  // namespace deWm614

constexpr Kernel kDeWm614 = {
    "Device Emulator WM 6.1.4", deWm614::kClearHead, deWm614::kRestoreHead, deWm614::kHandler + 0x48,
    deWm614::kClearHead + 0x168,
    deWm614::kClearHead + 0x178, deWm614::kClearHead + 0x17c, deWm614::kClearHead + 0x180,
    deWm614::kRestoreHead + 0x19c, deWm614::kRestoreHead + 0x1a4, deWm614::kRestoreHead + 0x1b4,
    deWm614::kClearHead + 0x170,
    Flush::deviceEmulator, deWm614::kFlush + 0x194, 0xffffcb04,
    deWm614::kClearRanges, sizeof deWm614::kClearRanges / sizeof(Range),
    deWm614::kRestoreRanges, sizeof deWm614::kRestoreRanges / sizeof(Range),
    deWm614::kAbortRanges, sizeof deWm614::kAbortRanges / sizeof(Range),
    deWm614::kSegs.segs,
    240, 204, false,
};

// Device Emulator, Pocket PC 2003 SE (CE 4.2), nk.exe at 80040000. The data abort vector's literal points straight
// at the handler (8004471c): it pushes r0-r3, r12 and the aborted pc, and for a translation fault (FSR & 0xd is 5)
// above slot 1 calls LoadPageTable (80048380), then returns with LDM^ when that mapped the block. LoadPageTable
// for a slot 2 to 32 address the current key reaches: sets the process's bit in the mask (lit 80048514), takes the
// block's section pointer from the process (216 bytes a process, pointers at +184) and, if the block's first L1
// word is a fault, stores four coarse entries as the CE 5 restore does.
// The clear (8004794c) is CE 5's with its memset call in a helper (80047a58): for each process bit in the mask
// (lit 80047a50) the current key lacks, memset the slot's 32 L1 words (process array lit 80047a4c, VM base at +12),
// then mask &= key; then, when the flag at lit 80047a48 is 0 (the native code needs it 0) and anything went, the
// OAL's cache routine (8007c0a8) with r2 0x18 invalidates the I and D TLBs.
namespace dePpc {
constexpr uint32_t kHandler = 0x8004471c, kLoad = 0x80048380, kClear = 0x8004794c, kFlush = 0x8007c0a8;
constexpr uint32_t kMemset = 0x8007c1e0, kTlb = 0x8007c7c8;
constexpr Range kRestoreRanges[] = {{kLoad, nullptr, 103, 0x143d2ddd043df42bull}};
// The clear with its literals and helper, the flush with the memset after it, the TLB routines.
constexpr Range kClearRanges[] = {
    {kClear, nullptr, 73, 0x45d50d66207f3df3ull}, {kFlush, nullptr, 105, 0x4cc85a571e6524c4ull},
    {kTlb, nullptr, 8, 0x1f0f9107b679c102ull},
};
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0xaaf88a2524de7010ull},
    {kHandler, nullptr, 16, 0xb19114bb21bc832aull},
};
constexpr KernelSegs kernelSegs42() {
    using namespace rx1950;
    KernelSegs k{};
    k.segs[abortVector] = {kAbortHead, 1, 0};
    // sub, push, add, cmp, bllo fails, three mrc, tst, orreq fails, and, cmp, movne fails, bleq.
    k.segs[ce42Abort1] = {kHandler, 14, (1u << 4) | (1u << 9) | (1u << 12)};
    k.segs[ce42Abort2] = {kHandler + 0x38, 2, 0};  // tst r0, ldmne^
    k.segs[ce42Load1] = {kLoad, 6, 0};
    k.segs[ce42Load2] = {kLoad + 0x24, 27, (1u << 4) | (1u << 10) | (1u << 12) | (1u << 14) | (1u << 16)};
    k.segs[ce42Load3] = {kLoad + 0xe4, 26, (1u << 4) | (1u << 12)};
    k.segs[ce42LoopMore] = {kLoad + 0x14c, 7, 0};
    k.segs[ce42LoopLast] = {kLoad + 0x14c, 7, 1u << 6};
    k.segs[ce42Load5] = {kLoad + 0x168, 2, 0};
    k.segs[ce42ClearA] = {kClear, 12, 1u << 11};  // bics leaves something to clear: beq fails
    k.segs[ce42ClearA0] = {kClear, 12, 0};
    k.segs[ce42ClearB] = {kClear + 0x30, 2, 0};
    k.segs[ce42TestClear] = {kClear + 0x38, 3, 0};
    k.segs[ce42TestSet] = {kClear + 0x38, 3, 1u << 2};
    k.segs[ce42Set] = {kClear + 0x44, 3, 0};
    k.segs[ce42Helper] = {kClear + 0x10c, 6, 0};
    k.segs[ce42After] = {kClear + 0x50, 1, 0};
    k.segs[ce42TailMore] = {kClear + 0x54, 4, 0};
    k.segs[ce42TailLast] = {kClear + 0x54, 4, 1u << 3};
    k.segs[ce42ClearE] = {kClear + 0x64, 5, 0};
    k.segs[ce42ClearD] = {kClear + 0x78, 4, 0};                // flag 0: beq taken
    k.segs[ce42ClearG0] = {kClear + 0xe0, 6, 0x1eu};           // r3 0: the movne and blne fail
    k.segs[ce42ClearG1] = {kClear + 0xe0, 6, 0};
    // The memset's 128-byte word-aligned path, as CE 5's (rx1950 memset1 to memset3).
    k.segs[memset1] = {kMemset, 11, (1u << 2) | (1u << 6) | (1u << 10)};
    k.segs[memsetLoopMore] = {kMemset + 0x2c, 4, 0};
    k.segs[memsetLoopLast] = {kMemset + 0x2c, 4, 1u << 3};
    k.segs[memset2] = {kMemset + 0x3c, 7, (1u << 1) | (1u << 2) | (1u << 4)};
    k.segs[memset3] = {kMemset + 0x68, 1, 0};
    // r2 0x18: bits 0, 2 and 1 clear (beq taken), bit 3 (r1 0 is not 0x1000: bne to the whole I TLB), bit 4 (the
    // moveq, popeq and beq fail: the whole D TLB), pop.
    k.segs[ce42Flush1] = {kFlush, 6, 0};
    k.segs[ce42Flush2] = {kFlush + 0x68, 2, 0};
    k.segs[ce42Flush3] = {kFlush + 0xb8, 2, 0};
    k.segs[ce42Flush4] = {kFlush + 0xf8, 4, 1u << 1};
    k.segs[ce42Flush5] = {kFlush + 0x114, 1, 0};
    k.segs[ce42TlbI] = {kTlb + 0x14, 3, 0};
    k.segs[ce42Flush6] = {kFlush + 0x118, 7, (1u << 1) | (1u << 3) | (1u << 4) | (1u << 5)};
    k.segs[ce42TlbD] = {kTlb, 3, 0};
    k.segs[ce42Flush7] = {kFlush + 0x134, 1, 0};
    return k;
}
constexpr KernelSegs kSegs = kernelSegs42();
}  // namespace dePpc

constexpr Kernel kDePpc = {
    "Device Emulator PPC 2003 SE", dePpc::kClear, dePpc::kLoad, dePpc::kHandler + 0x38, dePpc::kClear + 0xf4,
    dePpc::kClear + 0xfc, dePpc::kClear + 0x100, dePpc::kClear + 0x104, 0x800484fc, 0x80048508, 0x80048514, 0,
    Flush::deviceEmulator, 0, 0,
    dePpc::kClearRanges, sizeof dePpc::kClearRanges / sizeof(Range),
    dePpc::kRestoreRanges, sizeof dePpc::kRestoreRanges / sizeof(Range),
    dePpc::kAbortRanges, sizeof dePpc::kAbortRanges / sizeof(Range),
    dePpc::kSegs.segs,
    216, 184, true,
};

// Device Emulator, Windows Mobile 6 Professional (CE 5.2), nk.exe at 88030000: WM5's routines word for word at
// other addresses (no second flag before the flush).
namespace deWm6 {
constexpr uint32_t kClearHead = 0x8803ae44, kMemset = 0x88073a54, kRestoreHead = 0x8803b850, kHandler = 0x88037804;
constexpr uint32_t kBranch = 0x8807067c, kFlush = 0x88070680, kTlbI = 0x88070b54, kTlbD = 0x88070b40;
constexpr Range kClearRanges[] = {
    {kClearHead, nullptr, 74, 0xe1521cadad9ebbaaull}, {kMemset, nullptr, 27, 0x40402161e4337d88ull}, {kFlush, nullptr, 98, 0x61addb416f86638dull}, {kTlbD, nullptr, 3, 0xf509e05b79f0f482ull}, {kTlbI, nullptr, 3, 0x6b641e1ef8a8547dull},
};
constexpr Range kRestoreRanges[] = {{kRestoreHead, nullptr, 95, 0x85044ac63f1ac4c8ull}};
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0xdd4b1c312a735cb8ull},
    {kBranch, nullptr, 1, 0x5a1d5789db4abb88ull}, {kHandler, nullptr, 20, 0xf74a327da17de0f2ull}, {0x88038708, nullptr, 1, 0x513bdf18dedb8dbeull},
};
constexpr KernelSegs kSegs = kernelSegs(kClearHead, kMemset, kRestoreHead, kHandler, kBranch, kFlush, kTlbI, kTlbD);
}  // namespace deWm6
constexpr Kernel kDeWm6 = {
    "Device Emulator WM6", deWm6::kClearHead, deWm6::kRestoreHead, deWm6::kHandler + 0x48, deWm6::kClearHead + 0x120,
    deWm6::kClearHead + 0x12c, deWm6::kClearHead + 0x130, deWm6::kClearHead + 0x134,
    deWm6::kRestoreHead + 0x188, deWm6::kRestoreHead + 0x190, deWm6::kRestoreHead + 0x19c, 0,
    Flush::deviceEmulator, deWm6::kFlush + 0x194, 0xffffcb04,
    deWm6::kClearRanges, sizeof deWm6::kClearRanges / sizeof(Range),
    deWm6::kRestoreRanges, sizeof deWm6::kRestoreRanges / sizeof(Range),
    deWm6::kAbortRanges, sizeof deWm6::kAbortRanges / sizeof(Range),
    deWm6::kSegs.segs,
    240, 204, false,
};

// Device Emulator, Windows Mobile 6 Standard (CE 5.2), nk.exe at 88030000: as WM6 Professional.
namespace deWm6Std {
constexpr uint32_t kClearHead = 0x8803ae34, kMemset = 0x88073a44, kRestoreHead = 0x8803b840, kHandler = 0x880377f4;
constexpr uint32_t kBranch = 0x8807066c, kFlush = 0x88070670, kTlbI = 0x88070b44, kTlbD = 0x88070b30;
constexpr Range kClearRanges[] = {
    {kClearHead, nullptr, 74, 0xe1521cadad9ebbaaull}, {kMemset, nullptr, 27, 0x40402161e4337d88ull}, {kFlush, nullptr, 98, 0x61addb416f86638dull}, {kTlbD, nullptr, 3, 0xf509e05b79f0f482ull}, {kTlbI, nullptr, 3, 0x6b641e1ef8a8547dull},
};
constexpr Range kRestoreRanges[] = {{kRestoreHead, nullptr, 95, 0x85044ac63f1ac4c8ull}};
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0xdda15babc71946a8ull},
    {kBranch, nullptr, 1, 0x5a1d5789db4abb88ull}, {kHandler, nullptr, 20, 0xf74a327da17de0f2ull}, {0x880386f8, nullptr, 1, 0x3c61be92de7fef4eull},
};
constexpr KernelSegs kSegs = kernelSegs(kClearHead, kMemset, kRestoreHead, kHandler, kBranch, kFlush, kTlbI, kTlbD);
}  // namespace deWm6Std
constexpr Kernel kDeWm6Std = {
    "Device Emulator WM6 Standard", deWm6Std::kClearHead, deWm6Std::kRestoreHead, deWm6Std::kHandler + 0x48, deWm6Std::kClearHead + 0x120,
    deWm6Std::kClearHead + 0x12c, deWm6Std::kClearHead + 0x130, deWm6Std::kClearHead + 0x134,
    deWm6Std::kRestoreHead + 0x188, deWm6Std::kRestoreHead + 0x190, deWm6Std::kRestoreHead + 0x19c, 0,
    Flush::deviceEmulator, deWm6Std::kFlush + 0x194, 0xffffcb04,
    deWm6Std::kClearRanges, sizeof deWm6Std::kClearRanges / sizeof(Range),
    deWm6Std::kRestoreRanges, sizeof deWm6Std::kRestoreRanges / sizeof(Range),
    deWm6Std::kAbortRanges, sizeof deWm6Std::kAbortRanges / sizeof(Range),
    deWm6Std::kSegs.segs,
    240, 204, false,
};

// Device Emulator, Windows Mobile 6.1 Professional QVGA, VGA and WVGA (CE 5.2), nk.exe at 88030000: WM 6.1.4's
// routines; the clear computes its memset address in r0 where 6.1.4 goes through r3 (the memset overwrites r3).
namespace deWm61 {
constexpr uint32_t kClearHead = 0x8803b054, kMemset = 0x88074c6c, kRestoreHead = 0x8803babc, kHandler = 0x88037a14;
constexpr uint32_t kBranch = 0x88071894, kFlush = 0x88071898, kTlbI = 0x88071d6c, kTlbD = 0x88071d58;
constexpr Range kClearRanges[] = {
    {kClearHead, nullptr, 92, 0xde0c51f21d06981bull}, {kMemset, nullptr, 27, 0x40402161e4337d88ull}, {kFlush, nullptr, 98, 0x72ca3a42d568e6a5ull}, {kTlbD, nullptr, 3, 0xf509e05b79f0f482ull}, {kTlbI, nullptr, 3, 0x6b641e1ef8a8547dull},
};
constexpr Range kRestoreRanges[] = {{kRestoreHead, nullptr, 100, 0x875d41ea09dc12b4ull}};
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0x9a2f990f38feb72eull},
    {kBranch, nullptr, 1, 0xdb5db94d09b5e212ull}, {kHandler, nullptr, 20, 0xf74a327da17de0f2ull}, {0x88038918, nullptr, 1, 0x7f8e62431d90bb08ull},
};
constexpr KernelSegs kSegs = kernelSegs(kClearHead, kMemset, kRestoreHead, kHandler, kBranch, kFlush, kTlbI, kTlbD, 0x48, 0x14);
}  // namespace deWm61
constexpr Kernel kDeWm61 = {
    "Device Emulator WM 6.1", deWm61::kClearHead, deWm61::kRestoreHead, deWm61::kHandler + 0x48, deWm61::kClearHead + 0x168,
    deWm61::kClearHead + 0x178, deWm61::kClearHead + 0x17c, deWm61::kClearHead + 0x180,
    deWm61::kRestoreHead + 0x19c, deWm61::kRestoreHead + 0x1a4, deWm61::kRestoreHead + 0x1b4, deWm61::kClearHead + 0x170,
    Flush::deviceEmulator, deWm61::kFlush + 0x194, 0xffffcb04,
    deWm61::kClearRanges, sizeof deWm61::kClearRanges / sizeof(Range),
    deWm61::kRestoreRanges, sizeof deWm61::kRestoreRanges / sizeof(Range),
    deWm61::kAbortRanges, sizeof deWm61::kAbortRanges / sizeof(Range),
    deWm61::kSegs.segs,
    240, 204, false,
};

// Device Emulator, Windows Mobile 6.5 Professional (CE 5.2), nk.exe at 88030000: WM 6.1.4's routines, the OAL's
// at other addresses.
namespace deWm65 {
constexpr uint32_t kClearHead = 0x8803b578, kMemset = 0x880759a0, kRestoreHead = 0x8803bff4, kHandler = 0x88037bcc;
constexpr uint32_t kBranch = 0x880725c8, kFlush = 0x880725cc, kTlbI = 0x88072aa0, kTlbD = 0x88072a8c;
constexpr Range kClearRanges[] = {
    {kClearHead, nullptr, 92, 0x5685f3188f2aa6f7ull}, {kMemset, nullptr, 27, 0x40402161e4337d88ull}, {kFlush, nullptr, 98, 0x5a82a4ddc6d78f67ull}, {kTlbD, nullptr, 3, 0xf509e05b79f0f482ull}, {kTlbI, nullptr, 3, 0x6b641e1ef8a8547dull},
};
constexpr Range kRestoreRanges[] = {{kRestoreHead, nullptr, 3, 0x8b011e926ded7b21ull}, {kRestoreHead + 12, nullptr, 97, 0xc9c30aad592d3358ull}};
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0x086ba00242325ad1ull},
    {kBranch, nullptr, 1, 0xdc9cf739b6aeced0ull}, {kHandler, nullptr, 20, 0xf74a327da17de0f2ull}, {0x88038ad0, nullptr, 1, 0xe1b6e91bdb99b4c7ull},
};
constexpr KernelSegs kSegs = kernelSegs(kClearHead, kMemset, kRestoreHead, kHandler, kBranch, kFlush, kTlbI, kTlbD, 0x48, 0x14);
}  // namespace deWm65
constexpr Kernel kDeWm65 = {
    "Device Emulator WM 6.5", deWm65::kClearHead, deWm65::kRestoreHead, deWm65::kHandler + 0x48, deWm65::kClearHead + 0x168,
    deWm65::kClearHead + 0x178, deWm65::kClearHead + 0x17c, deWm65::kClearHead + 0x180,
    deWm65::kRestoreHead + 0x19c, deWm65::kRestoreHead + 0x1a4, deWm65::kRestoreHead + 0x1b4, deWm65::kClearHead + 0x170,
    Flush::deviceEmulator, deWm65::kFlush + 0x194, 0xffffcb04,
    deWm65::kClearRanges, sizeof deWm65::kClearRanges / sizeof(Range),
    deWm65::kRestoreRanges, sizeof deWm65::kRestoreRanges / sizeof(Range),
    deWm65::kAbortRanges, sizeof deWm65::kAbortRanges / sizeof(Range),
    deWm65::kSegs.segs,
    240, 204, false,
};

// Device Emulator, Windows Mobile 6.5.3 Professional and FWVGA (CE 5.2), nk.exe at 88030000: WM 6.1.4's clear,
// memset, restore and handler; the OAL's cache routine (88070430) is another build of the same source, without
// optimisation: it saves r0-r2, sp and lr and keeps r2 on the stack, then for r2 0x18 calls the whole I TLB (88070a30)
// and D TLB (88070a1c) routines when the length it was given (0) isn't the KData word at ffffcb04.
namespace deWm653 {
constexpr uint32_t kClearHead = 0x88038a18, kMemset = 0x88075424, kRestoreHead = 0x88039494, kHandler = 0x8803506c;
constexpr uint32_t kBranch = 0x8807042c, kFlush = 0x88070430, kTlbI = 0x88070a30, kTlbD = 0x88070a1c;
constexpr Range kClearRanges[] = {
    {kClearHead, nullptr, 92, 0xbd51f448ff78d96eull}, {kMemset, nullptr, 27, 0x40402161e4337d88ull},
    {kFlush, nullptr, 128, 0x2054a803362a1644ull},    {kFlush + 0x200, nullptr, 14, 0xefe3d5632c8895f1ull},
    {kTlbD, nullptr, 10, 0x402003e02fd15549ull},
};
constexpr Range kRestoreRanges[] = {{kRestoreHead, nullptr, 100, 0x875d41ea09dc12b4ull}};
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0xf055d7964383de32ull},
    {kBranch, nullptr, 1, 0x8bc3b1b15a0a46e3ull}, {kHandler, nullptr, 20, 0xf74a327da17de0f2ull},
    {0x88035f70, nullptr, 1, 0x22be950cb153da5eull},
};
constexpr KernelSegs kernelSegs653() {
    using namespace rx1950;
    KernelSegs k = kernelSegs(kClearHead, kMemset, kRestoreHead, kHandler, kBranch, kFlush, kTlbI, kTlbD, 0x48, 0x14);
    for (unsigned i = deFlush1A; i <= deFlush9B; i++) k.segs[i] = {};
    k.segs[dbgFlush1] = {kFlush, 7, 0};              // mov, push, push, sub, ldr, tst, beq
    k.segs[dbgFlush2] = {kFlush + 0xa4, 3, 0};       // bit 2
    k.segs[dbgFlush3] = {kFlush + 0x134, 3, 0};      // bit 1
    k.segs[dbgFlush4] = {kFlush + 0x1c4, 9, 1u << 2};  // bit 3 set: ldr, tst, beq fails, the length test, bne
    k.segs[dbgFlush5] = {kFlush + 0x1f4, 1, 0};      // bl
    k.segs[dbgTlbI] = {kTlbI, 3, 0};
    k.segs[dbgFlush6] = {kFlush + 0x1f8, 9, 1u << 2};  // bit 4 the same
    k.segs[dbgFlush7] = {kFlush + 0x228, 1, 0};
    k.segs[dbgTlbD] = {kTlbD, 3, 0};
    k.segs[dbgFlush8] = {kFlush + 0x22c, 3, 0};      // add sp, ldm sp, bx lr
    return k;
}
constexpr KernelSegs kSegs = kernelSegs653();
}  // namespace deWm653
constexpr Kernel kDeWm653 = {
    "Device Emulator WM 6.5.3", deWm653::kClearHead, deWm653::kRestoreHead, deWm653::kHandler + 0x48,
    deWm653::kClearHead + 0x168,
    deWm653::kClearHead + 0x178, deWm653::kClearHead + 0x17c, deWm653::kClearHead + 0x180,
    deWm653::kRestoreHead + 0x19c, deWm653::kRestoreHead + 0x1a4, deWm653::kRestoreHead + 0x1b4,
    deWm653::kClearHead + 0x170,
    Flush::deDebug, 0, 0xffffcb04,
    deWm653::kClearRanges, sizeof deWm653::kClearRanges / sizeof(Range),
    deWm653::kRestoreRanges, sizeof deWm653::kRestoreRanges / sizeof(Range),
    deWm653::kAbortRanges, sizeof deWm653::kAbortRanges / sizeof(Range),
    deWm653::kSegs.segs,
    240, 204, false,
};

// HP iPAQ rx5915, Windows Mobile 5 (CE 5.0): the rx1950's routines at other addresses with another OAL cache routine
// (8023d7e0), which the TLB routines follow. It leaves the interrupts alone and, for r2 0x18 and length 0, calls the
// whole I TLB (8023d954) and D TLB (8023d940) routines when the KData word at ffffcb04 isn't 0.
namespace rx5915 {
constexpr uint32_t kClearHead = 0x80208cf8, kMemset = 0x80240fec, kRestoreHead = 0x802096d0, kHandler = 0x802056b8;
constexpr uint32_t kBranch = 0x8023d750, kFlush = 0x8023d7e0, kTlbI = 0x8023d954, kTlbD = 0x8023d940;
constexpr Range kClearRanges[] = {
    {kClearHead, nullptr, 74, 0xb6ff8b1468c3e52aull}, {kMemset, nullptr, 5, 0x03b64107e518c20full},
    {kMemset + 20, nullptr, 22, 0x3e0ea51c6105681aull}, {kFlush, nullptr, 96, 0x7fbad381390877daull},
};
constexpr Range kRestoreRanges[] = {{kRestoreHead, nullptr, 95, 0x85044ac63f1ac4c8ull}};
constexpr Range kAbortRanges[] = {
    {rx1950::kAbortHead, nullptr, 1, 0x22eee9844e3598d4ull}, {0xffff03f0, nullptr, 1, 0x1acbbe170d27dd23ull},
    {kBranch, nullptr, 1, 0xdc876c88af14a6cdull}, {kHandler, nullptr, 20, 0xf74a327da17de0f2ull},
    {0x802065bc, nullptr, 1, 0xf3c14b484e2b0653ull},
};
constexpr KernelSegs kernelSegs5915() {
    using namespace rx1950;
    KernelSegs k = kernelSegs(kClearHead, kMemset, kRestoreHead, kHandler, kBranch, kFlush, kTlbI, kTlbD);
    for (unsigned i = deFlush1A; i <= deFlush9B; i++) k.segs[i] = {};
    k.segs[hpFlush1] = {kFlush, 7, 0};                 // push, three movs, ldr, tst, beq
    k.segs[hpFlush2] = {kFlush + 0x68, 2, 0};          // bit 2
    k.segs[hpFlush3] = {kFlush + 0xb0, 2, 0};          // bit 1
    k.segs[hpFlush4] = {kFlush + 0xf8, 7, 1u << 3};    // bit 3 set: beq fails, the length test, bne
    k.segs[hpFlush5] = {kFlush + 0x120, 1, 0};         // bl
    k.segs[hpTlbI] = {kTlbI, 3, 0};
    k.segs[hpFlush6] = {kFlush + 0x124, 5, 1u << 1};   // bit 4 the same
    k.segs[hpFlush7] = {kFlush + 0x148, 1, 0};
    k.segs[hpTlbD] = {kTlbD, 3, 0};
    k.segs[hpFlush8] = {kFlush + 0x14c, 2, 0};         // pop, bx lr
    return k;
}
constexpr KernelSegs kSegs = kernelSegs5915();
}  // namespace rx5915
constexpr Kernel kRx5915 = {
    "rx5915", rx5915::kClearHead, rx5915::kRestoreHead, rx5915::kHandler + 0x48, rx5915::kClearHead + 0x120,
    rx5915::kClearHead + 0x12c, rx5915::kClearHead + 0x130, rx5915::kClearHead + 0x134,
    rx5915::kRestoreHead + 0x188, rx5915::kRestoreHead + 0x190, rx5915::kRestoreHead + 0x19c, 0,
    Flush::rx5915, 0, 0xffffcb04,
    rx5915::kClearRanges, sizeof rx5915::kClearRanges / sizeof(Range),
    rx5915::kRestoreRanges, sizeof rx5915::kRestoreRanges / sizeof(Range),
    rx5915::kAbortRanges, sizeof rx5915::kAbortRanges / sizeof(Range),
    rx5915::kSegs.segs,
    240, 204, false,
};

constexpr const Kernel *kKernels[] = {&kRx1950, &kDeWm5, &kDeWm614, &kDePpc, &kDeWm6, &kDeWm6Std, &kDeWm61, &kDeWm65,
                                      &kDeWm653, &kRx5915};

// FROND_KERNEL_HLE=0 leaves only the rx1950's table on, for measuring the other kernels against Fast without them.
inline bool kernelOn(const Kernel &k) {
    static const bool on = [] {
        const char *v = getenv("FROND_KERNEL_HLE");
        return !(v && *v && !strcmp(v, "0"));
    }();
    return on || &k == &kRx1950;
}

}  // namespace wincehle

namespace wincehle {

// The instruction word at pc in ranges, or 0 when it isn't there.
inline uint32_t wordAt(const Range *ranges, uint32_t n, uint32_t pc) {
    for (uint32_t i = 0; i < n; i++)
        if (pc >= ranges[i].va && pc - ranges[i].va < 4 * ranges[i].count) return ranges[i].words[(pc - ranges[i].va) / 4];
    return 0;
}

// Which of k's routines starts at pc: 1 the clear, 2 the restore, 3 the data abort vector, 0 none.
inline int headAt(const Kernel &k, uint32_t pc) {
    if (pc == k.clearHead) return 1;
    if (pc == k.restoreHead) return 2;
    if (pc == rx1950::kAbortHead) return 3;
    return 0;
}

// Whether pc is a routine head of some kernel build.
inline bool anyHeadAt(uint32_t pc) {
    for (const Kernel *k : kKernels)
        if (headAt(*k, pc)) return true;
    return false;
}

inline const Range *rangesOf(const Kernel &k, int head, uint32_t *n) {
    if (head == 1) {
        *n = k.clearCount;
        return k.clear;
    }
    if (head == 3) {
        *n = k.abortCount;
        return k.abort;
    }
    *n = k.restoreCount;
    return k.restore;
}

// The kernel build with a routine head at pc whose ranges all match (matches(range) says whether the guest has a
// range's words), nullptr for none. At a restore or abort head, a build whose clear matches too comes first, as
// builds share those routines (WM 6.1.4 and WM 6.5 have the same restore) and the clear tells them apart; failing
// that (the clear changed), the first build whose head matches.
template <class Matches>
inline const Kernel *pickKernel(uint32_t pc, Matches matches) {
    const Kernel *headOnly = nullptr;
    for (const Kernel *k : kKernels) {
        const int head = headAt(*k, pc);
        if (!head || !kernelOn(*k)) continue;
        uint32_t n;
        const Range *ranges = rangesOf(*k, head, &n);
        bool all = true;
        for (uint32_t i = 0; i < n && all; i++) all = matches(ranges[i]);
        if (!all) continue;
        if (head == 1) return k;
        bool clear = true;
        for (uint32_t i = 0; i < k->clearCount && clear; i++) clear = matches(k->clear[i]);
        if (clear) return k;
        if (!headOnly) headOnly = k;
    }
    return headOnly;
}

// FNV-1a 64 of count words as little-endian bytes.
inline uint64_t hashWords(const uint32_t *w, uint32_t count) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < count; i++)
        for (unsigned b = 0; b < 4; b++) h = (h ^ ((w[i] >> (8 * b)) & 0xff)) * 0x100000001b3ull;
    return h;
}

// FNV-1a 64 of n bytes.
inline uint64_t hashBytes(const uint8_t *p, uint32_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

// Whether count words read from the guest are the range's.
inline bool rangeMatches(const Range &g, const uint32_t *w) {
    if (g.words) {
        for (uint32_t i = 0; i < g.count; i++)
            if (w[i] != g.words[i]) return false;
        return true;
    }
    return hashWords(w, g.count) == g.hash;
}

}  // namespace wincehle

#endif
