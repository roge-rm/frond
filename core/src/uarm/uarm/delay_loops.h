#ifndef _DELAY_LOOPS_H_
#define _DELAY_LOOPS_H_

#include <cstdint>

#include "delay_profile.h"
#include "xscale_cost.h"

// The ROM busy-wait delays the Fast engine skips (cpuPrvDelaySkip in CPU.cpp). Each pass reads OSCR
// and compares it or its elapsed ticks with a target. The TG50's also checks a low bound (r4).
// Matched by these instructions, from the head (the load) to the branch back.

enum class DelayLoopKind : uint8_t { e2, tg50, zire72, zire31, treoIpl, treoTpl, treoDal, h4350Oem, h4350Driver, x51vOem, x51vOal, tungstenC, t3Sync, t3Delay, t3Driver, t3Long, t5Dal, lifeDriveDal, treo680Dal, corgiCountdown };
constexpr uint8_t kNoLow = 0xff;

struct DelayLoop {
    DelayLoopKind kind;
    bool thumb;
    const uint32_t *code;  // ARM words, or Thumb halfwords, head first
    uint32_t count;
    uint8_t value, base, target, low;  // registers: loaded, timer base, target, low bound (kNoLow: none)
    uint8_t failing;                   // the instruction whose condition fails on every pass, kNoLow: none
    uint8_t start = kNoLow;            // subtract this register from OSCR if present
    bool leavesAtEqual = false;
    CpuDelayProfile only = CpuDelayProfile::common;  // matches only with this profile, common: any
    uint8_t offset = 16;               // offset from the base register to OSCR
    uint8_t elapsed = kNoLow;          // separate register for elapsed ticks, if used
    uint32_t immediate = 0;            // target when no target register is used
    uint8_t loadAt = 0;                // the instruction that loads OSCR
    uint8_t literalAt = kNoLow;        // the LDR that loads the base from a literal, matched without its offset
    uint8_t unused = kNoLow;           // an instruction no pass that stays reaches
};

// Tungsten E2 at 2009ed2c (Thumb), the E3 at 2002c638 and the Tungsten C at 200e5440 (the same DAL routine): ldr r1, [r2, #16]; cmp r1, r0; bls head.
constexpr uint32_t kDelayLoopE2[] = {0x6911, 0x4281, 0xd9fc};
// CLIÉ TG50 at 200348fc: ldr r1, [r6, #16]; cmp r1, r0; bhi out; cmp r1, r4; bcs head.
constexpr uint32_t kDelayLoopTg50[] = {0xe5961010, 0xe1510000, 0x8a000001, 0xe1510004, 0x2afffffa};
// Zire 72 at 200a0dec: ldr r0, [r1, #16]; cmp r0, r2; bls head.
constexpr uint32_t kDelayLoopZire72[] = {0xe5910010, 0xe1500002, 0x9afffffc};

// Zire 31 at 2008ec4c: ldr r1, [r2, #16]; cmp r1, r0; bls head.
constexpr uint32_t kDelayLoopZire31[] = {0xe5921010, 0xe1510000, 0x9afffffc};

// Treo 650 IPL at 0x1b8: ldr r3, [lr, #16]; sub r3, r3, r1; cmp r3, r12; blo head.
// TPL at a174101c: ldr r1, [r3, #16]; sub r1, r1, r0; cmp r1, r2; blo head.
// The DAL at 20082f4c (Thumb): ldr r1, [r5, #16]; subs r1, r1, r4; cmp r1, r0; bls head.
constexpr uint32_t kDelayLoopTreoIpl[] = {0xe59e3010, 0xe0433001, 0xe153000c, 0x3afffffb};
constexpr uint32_t kDelayLoopTreoTpl[] = {0xe5931010, 0xe0411000, 0xe1510002, 0x3afffffb};
constexpr uint32_t kDelayLoopTreoDal[] = {0x6929, 0x1b09, 0x4281, 0xd9fb};

// h4350 OEMInit at 0x800428b0 compares elapsed ticks with 0x16800.
// The same register-based delay is in NK, keybddr, battdrvr and touch.
constexpr uint32_t kDelayLoopH4350Oem[] = {0xe5930000, 0xe0401002, 0xe3510b5a, 0x3afffffb};
constexpr uint32_t kDelayLoopH4350Driver[] = {0xe5940000, 0xe0401002, 0xe1510003, 0x3afffffb};

// X51v PlatformInit at 0x8c248c38 and the OAL delays at 0x8c253e38..0x8c253eac.
constexpr uint32_t kDelayLoopX51vOem[] = {0xe5913000, 0xe0433002, 0xe3530b5a, 0x3afffffb};
constexpr uint32_t kDelayLoopX51vOal[] = {0xe5923000, 0xe0433000, 0xe1530001, 0x3afffffb};

// Tungsten T3 DAL: elapsed ticks against a target at 200ac8b4, 200acaf4 and 200b6694 (the SD driver's
// at 20340dfc is the last one's code), and against 0x9000 at 200b7bac.
constexpr uint32_t kDelayLoopT3Sync[] = {0xe5930010, 0xe0400002, 0xe1500001, 0x9afffffb};
constexpr uint32_t kDelayLoopT3Delay[] = {0xe5951010, 0xe0411004, 0xe1510000, 0x9afffffb};
constexpr uint32_t kDelayLoopT3Driver[] = {0xe5932010, 0xe0422001, 0xe1520000, 0x9afffffb};
constexpr uint32_t kDelayLoopT3Long[] = {0xe5921010, 0xe0411000, 0xe3510c90, 0x3afffffb};
// Tungsten T5 DAL at 200a95d0: ldr r1, [r5, #16]; sub r1, r1, r4; cmp r1, r0; bls head.
constexpr uint32_t kDelayLoopT5Dal[] = {0xe5951010, 0xe0411004, 0xe1510000, 0x9afffffb};
// LifeDrive DAL at 200ab3d4: nop; ldr r0, =OSTMR; ldr r6, [r0, #16];
// sub r0, r6, r7; cmp r0, r4; bls 1f; b out; 1: b head. r0 is the base, then the elapsed ticks.
constexpr uint32_t kDelayLoopLifeDriveDal[] = {0xe1a00000, 0xe59f0000, 0xe5906010, 0xe0460007,
                                               0xe1500004, 0x9a000000, 0xea000000, 0xeafffff7};

// Corgi Linux udelay at c01c0cac: subs r0, r0, #1; bhi head.
constexpr uint32_t kDelayLoopCorgiCountdown[] = {0xe2500001, 0x8afffffd};

constexpr DelayLoop kDelayLoops[] = {
    {DelayLoopKind::e2, true, kDelayLoopE2, 3, 1, 2, 0, kNoLow, kNoLow, kNoLow, false, CpuDelayProfile::e2},
    {DelayLoopKind::tg50, false, kDelayLoopTg50, 5, 1, 6, 0, 4, 2},
    {DelayLoopKind::zire72, false, kDelayLoopZire72, 3, 0, 1, 2, kNoLow, kNoLow},
    {DelayLoopKind::zire31, false, kDelayLoopZire31, 3, 1, 2, 0, kNoLow, kNoLow, kNoLow, false, CpuDelayProfile::zire31},
    {DelayLoopKind::treoIpl, false, kDelayLoopTreoIpl, 4, 3, 14, 12, kNoLow, kNoLow, 1, true},
    {DelayLoopKind::treoTpl, false, kDelayLoopTreoTpl, 4, 1, 3, 2, kNoLow, kNoLow, 0, true},
    {DelayLoopKind::treoDal, true, kDelayLoopTreoDal, 4, 1, 5, 0, kNoLow, kNoLow, 4},
    {DelayLoopKind::h4350Oem, false, kDelayLoopH4350Oem, 4, 0, 3, kNoLow, kNoLow, kNoLow, 2, true, CpuDelayProfile::h4350, 0, 1, 0x16800},
    {DelayLoopKind::h4350Driver, false, kDelayLoopH4350Driver, 4, 0, 4, 3, kNoLow, kNoLow, 2, true, CpuDelayProfile::h4350, 0, 1},
    {DelayLoopKind::x51vOem, false, kDelayLoopX51vOem, 4, 3, 1, kNoLow, kNoLow, kNoLow, 2, true, CpuDelayProfile::x51v, 0, kNoLow, 0x16800},
    {DelayLoopKind::x51vOal, false, kDelayLoopX51vOal, 4, 3, 2, 1, kNoLow, kNoLow, 0, true, CpuDelayProfile::x51v, 0},
    {DelayLoopKind::tungstenC, true, kDelayLoopE2, 3, 1, 2, 0, kNoLow, kNoLow, kNoLow, false, CpuDelayProfile::tungstenC},
    {DelayLoopKind::t3Sync, false, kDelayLoopT3Sync, 4, 0, 3, 1, kNoLow, kNoLow, 2, false, CpuDelayProfile::tungstenT3},
    {DelayLoopKind::t3Delay, false, kDelayLoopT3Delay, 4, 1, 5, 0, kNoLow, kNoLow, 4, false, CpuDelayProfile::tungstenT3},
    {DelayLoopKind::t3Driver, false, kDelayLoopT3Driver, 4, 2, 3, 0, kNoLow, kNoLow, 1, false, CpuDelayProfile::tungstenT3},
    {DelayLoopKind::t3Long, false, kDelayLoopT3Long, 4, 1, 2, kNoLow, kNoLow, kNoLow, 0, true, CpuDelayProfile::tungstenT3, 16, kNoLow, 0x9000},
    {DelayLoopKind::t5Dal, false, kDelayLoopT5Dal, 4, 1, 5, 0, kNoLow, kNoLow, 4, false, CpuDelayProfile::t5},
    {DelayLoopKind::treo680Dal, false, kDelayLoopT5Dal, 4, 1, 5, 0, kNoLow, kNoLow, 4, false, CpuDelayProfile::treo680},
    {DelayLoopKind::lifeDriveDal, false, kDelayLoopLifeDriveDal, 8, 6, 0, 4, kNoLow, kNoLow, 7, false, CpuDelayProfile::t5, 16, 0, 0, 2, 1, 6},
    {DelayLoopKind::corgiCountdown, false, kDelayLoopCorgiCountdown, 2, 0, kNoLow, kNoLow, kNoLow, kNoLow,
     kNoLow, false, CpuDelayProfile::zaurus},
};

// What a pass that stays in the loop costs, and in *load what it costs up to the end of its OSCR load. on: the cost model's
// table for core, otherwise 1 an instruction.
inline uint32_t delayPassCost(const DelayLoop &l, bool on, cost::Core core, uint32_t *load) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < l.count; i++) {
        uint32_t c = 1;
        if (on) {
            if (i == l.failing) c = cost::conditionFailedCost(core);
            else c = l.thumb ? cost::thumbCost(l.code[i], core) : cost::armCost(l.code[i], core);
        }
        if (i == l.unused) continue;
        sum += c;
        if (i == l.loadAt) *load = sum;
    }
    return sum;
}

inline uint32_t delayValue(const DelayLoop &l, uint32_t oscr, const uint32_t *r) {
    return l.start == kNoLow ? oscr : oscr - r[l.start];
}

inline uint32_t delayTarget(const DelayLoop &l, const uint32_t* r) {
    return l.target == kNoLow ? l.immediate : r[l.target];
}

// Whether a pass that loads v stays in the loop. r: the registers.
inline bool delayStays(const DelayLoop &l, uint32_t v, const uint32_t *r) {
    v = delayValue(l, v, r);
    const auto target = delayTarget(l, r);
    return (l.leavesAtEqual ? v < target : v <= target) && (l.low == kNoLow || v >= r[l.low]);
}

// The flags after a pass that loaded v and stayed: the last compare's (v against the target, or the
// low bound on the TG50), as N, Z, C and V in bits 31 to 28.
inline uint32_t delayFlags(const DelayLoop &l, uint32_t v, const uint32_t *r) {
    const uint32_t b = l.low == kNoLow ? delayTarget(l, r) : r[l.low], d = v - b;
    return (d & 0x80000000u) | (d ? 0 : 0x40000000u) | (v >= b ? 0x20000000u : 0) |
           ((((v ^ b) & (v ^ d)) >> 31) << 28);
}

#endif
