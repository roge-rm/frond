#pragma once

#include "MipsCpu.h"
#include <cstring>

// One aligned line of CACHE index invalidate, NOP, BNE back, ADDU stride.
// The caller checked the page, event budget and watchpoints for the batch.
template<class Step>
unsigned mipsCacheLoop(MipsCpu& c, const uint8_t* instructions, unsigned limit,
                       uint32_t& last, Step step) {
    uint32_t start = c.pc;
    if (limit < 4 || (start & 15) || c.delay) return 0;
    uint32_t op[4];
    std::memcpy(op, instructions, sizeof(op));
    unsigned base = op[0] >> 21 & 31, bound = op[2] >> 16 & 31, stride = op[3] >> 16 & 31;
    if (!base || (op[0] & 0xfc1effff) != 0xbc000000 || op[1] ||
        op[2] != (0x1400fffdu | base << 21 | bound << 16) ||
        op[3] != (0x21u | base << 21 | stride << 16 | base << 11)) return 0;

    unsigned count = 0;
    auto& t = c.cost;
    while (count + 4 <= limit) {
        auto va = c.r[base];
        bool taken = va != c.r[bound];
        if (!step(uint32_t(va), bool(op[0] & 65536), taken)) break;
        if (!count) t.cycles += t.load == base ? 2 : t.previousLoad == base;
        c.r[base] = int32_t(va + c.r[stride]);
        count += 4;
        if (!taken) break;
    }
    if (count) {
        last = start + 12;
        t.cycles += count;
        t.word = {};
        t.load = t.previousLoad = 0;
        t.store = t.pair = false;
        t.pairPc = start + 16;
        t.pairDest = base;
        c.retired += count;
        auto& v = c.cp0.reg;
        v[1] = 31 - (31 - unsigned(v[1]) + count) % (32 - unsigned(v[6]));
    }
    return count;
}
