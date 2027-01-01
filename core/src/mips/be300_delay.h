#pragma once
#include "be300_board.h"

// Observe consecutive taken branches so the instruction tags and predictor are warm.
// Call after advancing the board, before returning to the runner.
struct Be300Delay {
    uint64_t last{}, cycles{}, decoded{};
    unsigned period{}, warm{};
    uint32_t pc{};

    unsigned skip(Be300Board& b, MipsCpu& c, unsigned limit) {
        bool rom = c.pc == 0x9fc00510;
        if (!rom && c.pc != 0x80f027d4) return 0;
        unsigned length = rom ? 7 : 8;
        auto& v = c.cp0.reg;
        if (c.config.chip != MipsChip::VR4131 || c.trace || b.down ||
            (v[12] & 7) == 1 || c.delay || v[6] || c.cp0.power != MipsCpu::Running ||
            c.branchPc != c.pc + 4 * (length - 2)) return 0;
        static constexpr uint32_t countLoop[] = {
            0x24021697,0x40064800,0,0x00c53022,0x00461022,0x0441fffa,0};
        static constexpr uint32_t rtcLoop[] = {
            0x24020021,0x3c06af00,0x8cc60100,0,0x00c53022,0x00461022,0x0441fff9,0};
        auto bytes = rom ? b.rom + 0x510 : b.ram.data() + 0xf027d4;
        for (unsigned i = 0; i < length; ++i)
            if (b.load(bytes + i * 4, 4) != (rom ? countLoop : rtcLoop)[i]) return 0;
        auto elapsed = c.cost.cycles - cycles;
        auto hits = c.jitInstructions - decoded;
        warm = pc == c.pc && c.retired == last + length && elapsed == period ? warm + 1 : 0;
        last = c.retired;
        cycles = c.cost.cycles;
        decoded = c.jitInstructions;
        period = elapsed;
        pc = c.pc;
        if (warm < 2 || !period || period > 16 || hits > length) return 0;
        unsigned loops = std::min(limit / length, b.units.beforeRtcTick() / period);
        if (!loops) return 0;
        if (rom) {
            // MFC0 samples Count after the first ADDIU in the last iteration.
            uint32_t ticks = b.units.masterTicks((loops - 1) * period + 1);
            uint32_t delta = v[9] + ticks - c.r[5];
            if (delta > 0x1697 || c.r[5] > 0x7fffffff || v[9] + ticks > 0x7fffffff) return 0;
            c.r[6] = delta;
            c.r[2] = 0x1697 - delta;
        } else if (uint32_t(b.units.elapsed() - c.r[5]) != c.r[6]) return 0;
        unsigned steps = loops * length;
        c.retired += steps;
        c.jitInstructions += hits * loops;
        v[1] = (v[1] - steps) & 31;
        c.cost.cycles += period * loops;
        b.advance(c, period * loops);
        return steps;
    }
};
