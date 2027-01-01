// Included inside MipsRunner. Entry guards fix issue state and the instruction page.
struct TraceCost {
    struct Prefix {
        uint32_t state;
        uint16_t clocks;
    } prefix[64];
    uint64_t fetch[2], data, branches, redundant;

    struct Issue {
        unsigned load, previous, dest, pairPc;
        bool store, pair;
        unsigned clocks = 0;

        Issue(unsigned state, unsigned pc)
            : load(state & 31), previous(state >> 5 & 31), dest(state >> 11 & 31),
              pairPc(pc), store(state & 1024), pair(state & 65536) {}

        unsigned advance(const Lite& a, unsigned pc) {
            bool stall = a.inputs >> load & 1;
            bool delayed = a.inputs >> previous & 1;
            bool paired = pair && pc == pairPc && a.alu && !(a.inputs >> dest & 1)
                          && (!a.dest || a.dest != dest) && !delayed;
            bool reading = a.bytes && !a.store;
            clocks += 1 - paired + (stall ? 2 : delayed || (store && reading));
            previous = paired || stall ? 0 : load;
            load = reading ? a.dest : 0;
            store = a.store;
            pair = !paired && a.alu && !(pc & 4);
            pairPc = pc + 4;
            dest = a.dest;
            return load | previous << 5 | unsigned(store) << 10 | dest << 11 | unsigned(pair) << 16;
        }
    };

    void prepare(const TraceOp* ops, unsigned n, unsigned state, unsigned pairPc, uint64_t fixed = 0) {
        Issue issue(state, pairPc);
        uint64_t seen[2]{};
        unsigned previousLine = ~0u;
        bool written = false;
        redundant = 0;
        fetch[0] = fetch[1] = data = branches = 0;
        for (unsigned i = 0; i < n; ++i) {
            const auto& a = ops[i].a;
            const unsigned pc = ops[i].pc;
            prefix[i].state = issue.advance(a, pc);
            prefix[i].clocks = issue.clocks;

            // Distinct lines within a 1 KiB page use distinct instruction sets.
            uint64_t bit = uint64_t(1) << i;
            for (unsigned j = 0; j < 2; ++j) {
                uint64_t line = uint64_t(1) << ((pc & 1023) >> (4 + j));
                if (!(seen[j] & line)) fetch[j] |= bit;
                seen[j] |= line;
            }
            if (a.bytes) {
                data |= bit;
                // Equal 16-byte lines also coincide with the larger cache line.
                if (!(fixed & bit)) previousLine = ~0u;
                else {
                    unsigned line = ops[i].va >> 4;
                    if (line != previousLine) written = false;
                    else if (!a.store || written) redundant |= bit;
                    written |= a.store;
                    previousLine = line;
                }
            }
            if (a.branch) branches |= bit;
        }
    }

    void apply(MipsCpu& c, const TraceOp* ops, unsigned n, uint32_t pa,
               unsigned& state, unsigned& pairPc, unsigned& clocks, bool repeated = false) const {
        if (!n) return;
        state = prefix[n - 1].state;
        pairPc = ops[n - 1].pc + 4;
        clocks += prefix[n - 1].clocks;
        c.uncached = false;
        const uint64_t mask = ~uint64_t(0) >> (64 - n);
        // Separate I/D arrays, zero wait RAM and no system operations in the trace.
        for (auto bits = repeated ? 0 : fetch[bool(c.cp0.reg[16] & 32)] & mask; bits; bits &= bits - 1) {
            unsigned pc = ops[__builtin_ctzll(bits)].pc;
            touch<MipsBus::Fetch>(c, pc, (pa & ~1023u) | (pc & 1023), 4);
        }
        for (auto bits = data & ~redundant & mask; bits; bits &= bits - 1) {
            const auto& o = ops[__builtin_ctzll(bits)];
            if (o.uncached) continue;
            if (o.a.store) touch<MipsBus::Write>(c, o.va, o.addr, o.a.bytes);
            else touch<MipsBus::Read>(c, o.va, o.addr, o.a.bytes);
        }
        for (auto bits = branches & mask; bits; bits &= bits - 1) {
            const auto& o = ops[__builtin_ctzll(bits)];
            c.pc = o.pc;
            c.predict(o.taken, o.destination);
        }
    }
};
