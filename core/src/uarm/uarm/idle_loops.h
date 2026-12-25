#ifndef _IDLE_LOOPS_H_
#define _IDLE_LOOPS_H_

#include <cstdint>

#include "xscale_cost.h"

// The PalmOS 5 kernel wait loops the Fast engine skips (cpuPrvIdleSkip in CPU.cpp). Each pass
// reads OSCR, sets bit 0 of a kernel byte, calls the IRQ window (ICCR = 1, IRQs unmasked for
// one instruction), clears the bit, reads OSCR again, adds the difference to an idle counter
// and loops while the kernel's wake word is 0. Only an IRQ taken in the window ends it.
// Matched by these words at the loop head and at the window, wherever they sit.

enum class IdleLoopKind : uint8_t { zire72, tx, tungstenT5, lifeDrive };

struct IdleLoop {
    IdleLoopKind kind;
    const uint32_t *words;  // from the head to the branch back to it
    uint32_t count;
    int32_t window;          // the IRQ window, from the head
    uint32_t windowReturn;   // the window call's return address, from the head
    uint32_t body;           // the body's first word: a pass runs from there to the end, the window included
};

// The IRQ window, the same in each ROM. Its literal (the ICCR address) is at +0xe8.
constexpr uint32_t kIdleWindowWords[] = {
    0xe14f2000, 0xe92d4004, 0xe59f00d8, 0xe3a01001, 0xe5801000, 0xe10f0000, 0xe3c01080, 0xe121f001,
    0xe24ff004, 0xe121f000, 0xe8bd4004, 0xe161f002, 0xe12fff1e,
};
constexpr uint32_t kIdleWindowCount = sizeof(kIdleWindowWords) / 4;
constexpr uint32_t kIdleWindowLiteral = 0xe8;

// Zire 72 at 20092310, window at 20091da0. r4 the OS timer base, r5 points to the kernel
// globals, r6 -1, r7 the 50 ms threshold, r8 the idle counter, r10 set once past it.
constexpr uint32_t kIdleLoopZire72[] = {
    0xe1570000, 0x9a000001, 0xe1560000, 0x1a000008, 0xe35a0000, 0x1a000006, 0xe3a00012, 0xeb000124,
    0xe5980000, 0xe1560000, 0x03a00000, 0x05880000, 0xe3a0a001, 0xe594b010, 0xe5950000, 0xe2801a02,
    0xe5d101d0, 0xe3800001, 0xe5c101d0, 0xebfffe8f, 0xe5950000, 0xe2801a02, 0xe5d101d0, 0xe20000fe,
    0xe5c101d0, 0xe5941010, 0xe5980000, 0xe5952000, 0xe040000b, 0xe0800001, 0xe5880000, 0xe2821a02,
    0xe59111c0, 0xe3510000, 0x0affffdc,
};

// T|X at 200a5a94 (RAM copy of NAND), window at 200ac154. r5 the idle counter, r7 the OS
// timer base, r8 + 20 points to the kernel globals, r4 set once past the threshold.
constexpr uint32_t kIdleLoopTx[] = {
    0xe5950000, 0xe250cb9e, 0x225ccfb1, 0x23540000, 0x1a000005, 0xe3a0000c, 0xeb0016a5, 0xe5950000,
    0xe3a04001, 0xe3700001, 0x0585a000, 0xe5976010, 0xe5980014, 0xe2800d80, 0xe2800f74, 0xe5d01000,
    0xe3811001, 0xe5c01000, 0xeb00199c, 0xe5980014, 0xe2800d80, 0xe2800f74, 0xe5d01000, 0xe3c11001,
    0xe5c01000, 0xe5970010, 0xe5951000, 0xe0400006, 0xe0800001, 0xe5850000, 0xe5980014, 0xe2800d80,
    0xe59001c0, 0xe3500000, 0x0affffdc,
};

// Tungsten T5 at 2009b98c (RAM copy of the DiskOnChip), window at 200c97c8. The T|X loop with its calls to other places.
constexpr uint32_t kIdleLoopTungstenT5[] = {
    0xe5950000, 0xe250cb9e, 0x225ccfb1, 0x23540000, 0x1a000005, 0xe3a0000c, 0xeb00b060, 0xe5950000,
    0xe3a04001, 0xe3700001, 0x0585a000, 0xe5976010, 0xe5980014, 0xe2800d80, 0xe2800f74, 0xe5d01000,
    0xe3811001, 0xe5c01000, 0xeb00b77b, 0xe5980014, 0xe2800d80, 0xe2800f74, 0xe5d01000, 0xe3c11001,
    0xe5c01000, 0xe5970010, 0xe5951000, 0xe0400006, 0xe0800001, 0xe5850000, 0xe5980014, 0xe2800d80,
    0xe59001c0, 0xe3500000, 0x0affffdc,
};

// LifeDrive at 200b209c (RAM copy of the ROM on the drive), window at 200b99c4. The same loop built to
// reload everything: the globals' offset, the counter's offset (both from r9) and the timer base are
// literals at +0x344. r5 set once past the threshold.
constexpr uint32_t kIdleLoopLifeDrive[] = {
    0xe59f033c, 0xe0800009, 0xe5900014, 0xe2800d80, 0xe59001c0, 0xe3500000, 0x1a000034, 0xe59f0324,
    0xe0800009, 0xe5900000, 0xe250cb9e, 0x225ccfb1, 0x2a000004, 0xe59f030c, 0xe0800009, 0xe5900000,
    0xe3700001, 0x1a00000b, 0xe3550000, 0x1a000009, 0xe59f02f0, 0xe0800009, 0xe5900000, 0xe3700001,
    0x1a000003, 0xe3a00000, 0xe59f12d8, 0xe0811009, 0xe5810000, 0xe3a05001, 0xe59f02cc, 0xe5906010,
    0xe59f12bc, 0xe0811009, 0xe5911014, 0xe2810d80, 0xe2800f74, 0xe5d01000, 0xe3811001, 0xe5c01000,
    0xeb001e20, 0xe59f1298, 0xe0811009, 0xe5911014, 0xe2810d80, 0xe2800f74, 0xe5d01000, 0xe3c11001,
    0xe5c01000, 0xe59f0280, 0xe5907010, 0xe0470006, 0xe59f1270, 0xe0811009, 0xe5911000, 0xe0800001,
    0xe59f1260, 0xe0811009, 0xe5810000, 0xeaffffc3,
};
constexpr uint32_t kIdleLifeDriveLiterals = 0x344;

constexpr IdleLoop kIdleLoops[] = {
    {IdleLoopKind::zire72, kIdleLoopZire72, sizeof(kIdleLoopZire72) / 4, -0x570, 0x50, 13},
    {IdleLoopKind::tx, kIdleLoopTx, sizeof(kIdleLoopTx) / 4, 0x66c0, 0x4c, 11},
    {IdleLoopKind::tungstenT5, kIdleLoopTungstenT5, sizeof(kIdleLoopTungstenT5) / 4, 0x2de3c, 0x4c, 11},
    {IdleLoopKind::lifeDrive, kIdleLoopLifeDrive, sizeof(kIdleLoopLifeDrive) / 4, 0x7928, 0xa4, 30},
};

// A pass that goes straight to the body runs its head instructions (each with whether its condition
// passes), then every word from body to the end and the window's, all passing. The head depends on
// registers a skipped pass doesn't change. Zire 72: r7 (the threshold) and r6 against the counter c,
// then r10. T|X and T5: c against 0x27800 and 162500, then r4. LifeDrive: the same with r5. Each loop's head
// has three such forms; this gives which one (0 to 2) the registers and counter take, or -1 for a head that
// doesn't go to the body.
constexpr unsigned kIdleHeadVariants = 3;

inline int idleHeadVariant(const IdleLoop &l, uint32_t c, const uint32_t *r) {
    if (l.kind == IdleLoopKind::zire72) {
        // cmp r7, r0; bls 4; cmp r6, r0; bne body; 4: cmp r10, #0; bne body
        if (r[7] <= c) return r[10] ? 0 : -1;
        if (r[6] != c) return 1;
        return r[10] ? 2 : -1;
    }
    // ldr r0, [r5]; subs r12, r0, #0x27800; subscs r12, r12, #0x2c4; cmpcs r4, #0; bne body
    const bool cs = c >= 0x27800, past = c >= 162500;
    if (past) return r[l.kind == IdleLoopKind::lifeDrive ? 5 : 4] ? 2 : -1;
    return cs ? 1 : 0;
}

// What a pass in head form v (idleHeadVariant) costs. on: the cost model's table for core,
// otherwise 1 an instruction.
inline uint32_t idleVariantCost(const IdleLoop &l, int v, bool on, cost::Core core) {
    struct Step {
        uint8_t word;
        bool passes;
    };
    static constexpr Step kZire[3][6] = {
        {{0, true}, {1, true}, {4, true}, {5, true}},
        {{0, true}, {1, false}, {2, true}, {3, true}},
        {{0, true}, {1, false}, {2, true}, {3, false}, {4, true}, {5, true}},
    };
    static constexpr unsigned kZireCount[3] = {4, 4, 6};
    static constexpr Step kTx[3][5] = {
        {{0, true}, {1, true}, {2, false}, {3, false}, {4, true}},
        {{0, true}, {1, true}, {2, true}, {3, false}, {4, true}},
        {{0, true}, {1, true}, {2, true}, {3, true}, {4, true}},
    };
    // ldr r0, [pc]; add; ldr; add; ldr; cmp; bne; ldr; add; ldr; subs; subshs; bhs 18; 13: ldr; add; ldr;
    // cmn r0, #1; bne body; 18: cmp r5, #0; bne body
    static constexpr Step kLifeDrive[3][18] = {
        {{0, true}, {1, true}, {2, true}, {3, true}, {4, true}, {5, true}, {6, false}, {7, true}, {8, true},
         {9, true}, {10, true}, {11, false}, {12, false}, {13, true}, {14, true}, {15, true}, {16, true}, {17, true}},
        {{0, true}, {1, true}, {2, true}, {3, true}, {4, true}, {5, true}, {6, false}, {7, true}, {8, true},
         {9, true}, {10, true}, {11, true}, {12, false}, {13, true}, {14, true}, {15, true}, {16, true}, {17, true}},
        {{0, true}, {1, true}, {2, true}, {3, true}, {4, true}, {5, true}, {6, false}, {7, true}, {8, true},
         {9, true}, {10, true}, {11, true}, {12, true}, {18, true}, {19, true}},
    };
    static constexpr unsigned kLifeDriveCount[3] = {18, 18, 15};
    const Step *head = kTx[v];
    unsigned n = 5;
    if (l.kind == IdleLoopKind::zire72) {
        head = kZire[v];
        n = kZireCount[v];
    } else if (l.kind == IdleLoopKind::lifeDrive) {
        head = kLifeDrive[v];
        n = kLifeDriveCount[v];
    }
    auto charge = [&](uint32_t w, bool passes) -> uint32_t {
        if (!on) return 1;
        return passes ? cost::armCost(w, core) : cost::conditionFailedCost(core);
    };
    uint32_t sum = 0;
    for (unsigned i = 0; i < n; i++) sum += charge(l.words[head[i].word], head[i].passes);
    for (uint32_t i = l.body; i < l.count; i++) sum += charge(l.words[i], true);
    for (uint32_t i = 0; i < kIdleWindowCount; i++) sum += charge(kIdleWindowWords[i], true);
    return sum;
}

// What a pass that goes straight to the body costs, 0 for a head that doesn't go to the body.
inline uint32_t idlePassCost(const IdleLoop &l, uint32_t c, const uint32_t *r, bool on, cost::Core core) {
    const int v = idleHeadVariant(l, c, r);
    return v < 0 ? 0 : idleVariantCost(l, v, on, core);
}

// The kernel globals' wake word and window byte, from the globals pointer.
constexpr uint32_t kIdleWakeWord = 0x21c0, kIdleWindowByte = 0x21d0;

#endif
