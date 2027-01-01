// The board supplies immutable ROM at 0x1fc00000 and zero-wait RAM.
// Keep the regular fetch timing and retire each instruction separately.
[[gnu::noinline]] unsigned runRom(MipsCpu& c, unsigned left, uint32_t& last, MipsCpu::Fault& fault) {
    auto ram = c.bus.flatRam();
    const auto& v = c.cp0.reg;
    if (!ram.base || !ram.zeroWait || !c.kernel() || c.extended() || (v[18] & 3)) return 0;
    // A page with a stop can still grant a short sequential span.
    const bool sequential = !batchPage(c.pc & ~1023u);
    // Issue, load stalls and a compact branch take up to eight clocks before any
    // board stall. Leave multiply interlocks to stepSystem.
    const unsigned most = opClocks(c) + 2;
    if (sequential) {
        left = std::min(left, 16u);
        if (!canBatch(c.pc, left * most)) return 0;
    }
    unsigned budget = clockBudget();
    unsigned n = 0;
    uint32_t entry = c.pc;
    auto start = c.cost.cycles;
    const bool uncached = (entry & 0x20000000u) || (v[16] & 7) == 2;
    while (n < left && (c.pc ^ entry) < 1024 && c.cost.cycles - start + most <= budget) {
        uint32_t pc = c.pc, va = pc & ~1u, pa = va & 0x1fffffffu;
        const bool compact = pc & 1;
        if (compact ? !(v[16] & (1u << 20)) : (pc & 3)) break;
        unsigned index = va & 16383u;
        auto ptr = maskRom + index;
        unsigned bits = ptr[0] | ptr[1] << 8;
        unsigned size = compact && !mips16::pair(bits) ? 2 : 4;
        if (size == 4) {
            if (compact && (c.delay || (va & 1023) > 1020)) break;
            bits |= unsigned(ptr[2]) << 16 | unsigned(ptr[3]) << 24;
        }
        auto d = compact ? mips16::decode(bits) : mips16::Decoded{mips16::Normal, bits};
        unsigned op = d.op, m = op >> 26, f = op & 63;
        if (d.kind == mips16::Invalid || !quiet(op) ||
            (!m && ((f >= 16 && f <= 31) || f == 40 || f == 41))) break;
        // Leave MMIO and translated addresses to the single-step path.
        if (m >= 32) {
            unsigned width = m >= 55 ? 8 : 1u << ((m & 3) == 3 ? 2 : m & 3);
            uint32_t base = d.kind == mips16::PcRelative ?
                (c.delay ? c.branchPc : pc) & (m == 55 ? ~7u : ~3u) : c.r[op >> 21 & 31];
            uint32_t a = base + int16_t(op);
            uint32_t p = a & 0x1fffffffu;
            bool store = m >= 40 && m != 55;
            if (a >> 30 != 2 || (a & (width - 1)) ||
                (p + width > ram.size && (store || p - 0x1fc00000u > 16384 - width))) break;
        }
        c.timed = true;
        c.refill = false;
        c.cop = 0;
        ++c.cost.cycles;
        c.uncached = uncached;
        c.faultAddress = int32_t(va);
        c.access(MipsBus::Fetch, va, pa, compact ? 2 : 4);
        if (compact && size == 4) {
            c.faultAddress = int32_t(va + 2);
            c.access(MipsBus::Fetch, va + 2, pa + 2, 2);
        }
        last = pc;
        ++n;
        fault = c.finishSystem(c.decodedStep(bits, size, op, d.kind));
        if (fault || (sequential && c.pc != pc + size)) break;
    }
    return n;
}
