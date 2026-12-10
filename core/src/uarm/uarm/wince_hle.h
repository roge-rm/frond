#ifndef _WINCE_HLE_H_
#define _WINCE_HLE_H_

#include <cstdint>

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

struct Range {
    uint32_t va;
    const uint32_t *words;
    uint32_t count;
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
constexpr uint32_t kCurThread = 0xffffc894, kL1 = 0xfffd0000;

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

// The instruction word at pc in ranges, or 0 when it isn't there.
inline uint32_t wordAt(const Range *ranges, uint32_t n, uint32_t pc) {
    for (uint32_t i = 0; i < n; i++)
        if (pc >= ranges[i].va && pc - ranges[i].va < 4 * ranges[i].count) return ranges[i].words[(pc - ranges[i].va) / 4];
    return 0;
}

// Which routine starts at pc with this first word: 1 the clear, 2 the restore, 3 the data abort vector, 0 none.
inline int headAt(uint32_t pc, uint32_t word) {
    if (pc == rx1950::kClearHead && word == rx1950::kClear[0]) return 1;
    if (pc == rx1950::kRestoreHead && word == rx1950::kRestore1[0]) return 2;
    if (pc == rx1950::kAbortHead && word == rx1950::kVector[0]) return 3;
    return 0;
}

inline const Range *rangesOf(int head, uint32_t *n) {
    if (head == 1) {
        *n = sizeof rx1950::kClearRanges / sizeof rx1950::kClearRanges[0];
        return rx1950::kClearRanges;
    }
    if (head == 3) {
        *n = sizeof rx1950::kAbortRanges / sizeof rx1950::kAbortRanges[0];
        return rx1950::kAbortRanges;
    }
    *n = sizeof rx1950::kRestoreRanges / sizeof rx1950::kRestoreRanges[0];
    return rx1950::kRestoreRanges;
}

}  // namespace wincehle

#endif
