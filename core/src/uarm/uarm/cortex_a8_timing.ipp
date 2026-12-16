// DDI 0344K chapter 16, first-order Cortex-A8 issue timing. Core issue and
// register dependencies are separate from unmodelled OMAP bus wait times.
namespace {

struct A8RegisterUse {
    uint16_t read = 0;
    uint16_t write = 0;
};

A8RegisterUse cortexA8SimpleAlu(uint32_t word, uint32_t second, bool thumb, bool wide) {
    const auto bit = [](unsigned reg) { return uint16_t(1u << reg); };
    unsigned d, n, m;
    bool hasN, hasM;
    if (!thumb) {
        if ((word & 0xfc100000) != 0xe0000000) return {};
        const unsigned op = (word >> 21) & 15;
        if (op >= 8 && op <= 11) return {};
        d = (word >> 12) & 15;
        n = (word >> 16) & 15;
        m = word & 15;
        hasN = op != 13 && op != 15;
        hasM = !(word & (1u << 25));
        if (hasM && (word & 0xff0)) return {};
    } else if (wide && (word & 0xfbf0) == 0xf240 && !(second & 0x8000)) {
        d = (second >> 8) & 15;
        n = m = 0;
        hasN = hasM = false;
    } else if (!wide && (word & 0xff00) == 0x4600) {
        d = (word & 7) | ((word >> 4) & 8);
        n = 0;
        m = (word >> 3) & 15;
        hasN = false;
        hasM = true;
    } else return {};
    if (d == 15 || (hasN && n == 15) || (hasM && m == 15)) return {};
    return {uint16_t((hasN ? bit(n) : 0) | (hasM ? bit(m) : 0)), bit(d)};
}

unsigned cortexA8VfpLatency(uint32_t word) {
    const bool wide = word & 0x100;
    switch (((word >> 21) & 4) | ((word >> 20) & 3)) {
        case 0: case 1: return wide ? 19 : 18;
        case 2: return wide ? 11 : 10;
        case 3: return 9;
        case 4: return wide ? 29 : 20;
        case 7:
            if (!(word & 64)) return 4;
            switch ((word >> 16) & 15) {
                case 1: return (word & 128) ? (wide ? 29 : 19) : 4;
                case 7: return wide ? 7 : 5;
                case 8: case 10: case 11: return 9;
                case 12: case 13: return 8;
                case 14: case 15: return wide ? 8 : 6;
                default: return 4;
            }
        default: return 1;
    }
}

uint32_t cortexA8ExtraIssue(ArmCpu* cpu, uint32_t word, uint32_t second, bool thumb,
                           bool wide, bool inIt, uint32_t elapsed, bool retire) {
    auto& timing = cpu->a8Timing;
    const uint64_t now = cpu->costClock + elapsed;
    const uint32_t next = cpu->curInstrPC + (thumb && !wide ? 2 : 4);
    if (!retire) {
        timing.write = 0;
        return 0;
    }
    const A8RegisterUse current = !inIt ? cortexA8SimpleAlu(word, second, thumb, wide) : A8RegisterUse{};
    if (current.write && timing.write && now == timing.issueClock + 1 && cpu->curInstrPC == timing.nextPc &&
        !(timing.write & (current.read | current.write))) {
        timing.write = 0;
        return UINT32_MAX;  // The independent instruction shares the preceding issue cycle.
    }
    timing.write = current.write;
    timing.nextPc = next;
    timing.issueClock = now;

    if (!thumb && (current.write || (word >> 28 != 15 && (word & 0x0c000000) == 0x04000000)))
        return 0;
    uint32_t arm = word;
    if (thumb) {
        if (!wide) {
            if ((word & 0xf000) == 0xc000 || (word & 0xf600) == 0xb400) {
                const unsigned regs = __builtin_popcount(word & 0xff) + ((word >> 8) & 1);
                return std::max(2u, (regs + 1) / 2) - 1;
            }
            return 0;
        }
        if ((word & 0xef00) == 0xef00) arm = 0xf2000000 | ((word & 0x1000) << 12) | (word & 255) << 16 | second;
        else if ((word & 0xff10) == 0xf900) arm = 0xf4000000 | (word & 255) << 16 | second;
        else if ((word & 0xec00) == 0xec00) arm = 0xe0000000 | (word & 0xfff) << 16 | second;
        else if ((word & 0xfe40) == 0xe800) {
            const unsigned regs = __builtin_popcount(second);
            return std::max(2u, (regs + 1) / 2) - 1;
        } else if ((word & 0xfe40) == 0xe840) return 1;
        else if ((word & 0xff00) == 0xfb00) return (word & 0x80) ? 2 : 1;
        else return 0;
    }
    if ((arm & 0x0e000000) == 0x08000000) {
        const unsigned regs = __builtin_popcount(arm & 65535);
        return std::max(2u, (regs + 1) / 2) - 1;
    }
    if ((arm & 0x0f8000f0) == 0x00800090) return 2;  // Long multiply.
    if ((arm & 0x0f8000f0) == 0x00000090) return 1;
    const bool neonData = (arm & 0xfe000000) == 0xf2000000;
    const bool neonMemory = (arm & 0xff000000) == 0xf4000000;
    const bool vfpData = (arm & 0x0f000e10) == 0x0e000a00;
    const bool fromNeon = (arm & 0x0f100e10) == 0x0e100a10;
    if (!neonData && !neonMemory && !vfpData && !fromNeon) return 0;

    while (timing.count && timing.neon[timing.head] <= now) {
        timing.head = (timing.head + 1) & 15;
        --timing.count;
    }
    const unsigned tail = (timing.head + timing.count) & 15;
    const uint64_t ready = timing.count ? timing.neon[(tail - 1) & 15] : now;
    if (fromNeon) return 19 + uint32_t(ready - now);
    unsigned work = neonMemory ? 2 : (arm & 64) ? 2 : 1;
    if (vfpData) work = cortexA8VfpLatency(arm);
    const uint64_t admission = timing.count == 16 ? timing.neon[timing.head] : now;
    timing.neon[tail] = ready + work;
    if (timing.count == 16) timing.head = (timing.head + 1) & 15;
    else ++timing.count;
    return uint32_t(admission - now);
}

}  // namespace
