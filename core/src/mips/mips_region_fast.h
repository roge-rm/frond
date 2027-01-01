// A region block has up to 32 consecutive instructions on one page. Only
// its final branch can redirect execution and a guard can exit at any prefix.
struct RegionFastCost {
    uint32_t prefix[32], data;
    unsigned branch;

    void prepare(const TraceOp* ops, unsigned n, unsigned state, unsigned pairPc) {
        TraceCost::Issue issue(state, pairPc);
        branch = n;
        data = 0;
        for (unsigned i = 0; i < n; ++i) {
            const auto& op = ops[i];
            auto next = issue.advance(op.a, op.pc);
            prefix[i] = next | (issue.clocks << 17);
            if (op.a.bytes) data |= 1u << i;
            if (op.a.branch) branch = i;
        }
    }

    void apply(MipsCpu& c, const TraceOp* ops, unsigned n, uint32_t pa,
               unsigned& state, unsigned& pairPc, unsigned& clocks) const {
        if (!n) return;
        state = prefix[n - 1] & 0x1ffff;
        pairPc = ops[0].pc + n * 4;
        clocks += prefix[n - 1] >> 17;
        c.uncached = false;

        // Each instruction line maps to a distinct set within this page.
        unsigned size = c.cp0.reg[16] & 32 ? 32 : 16;
        unsigned first = ops[0].pc & ~(size - 1);
        unsigned last = (pairPc - 4) & ~(size - 1);
        for (unsigned pc = first;; pc += size) {
            touch<MipsBus::Fetch>(c, pc, pa | (pc & 1023), 4);
            if (pc == last) break;
        }

        // On zero-wait RAM, consecutive hits to the same line leave the
        // tags unchanged after the first read and the first write.
        unsigned previous = ~0u;
        bool dirty = false;
        auto mask = ~0u >> (32 - n);
        for (auto bits = data & mask; bits; bits &= bits - 1) {
            const auto& op = ops[__builtin_ctz(bits)];
            if (op.uncached) continue;
            unsigned line = op.va >> 4;
            if (line == previous) {
                if (!op.a.store || dirty) continue;
            } else dirty = false;
            previous = line;
            if (op.a.store) {
                touch<MipsBus::Write>(c, op.va, op.addr, op.a.bytes);
                dirty = true;
            } else touch<MipsBus::Read>(c, op.va, op.addr, op.a.bytes);
        }
        if (branch < n) {
            const auto& op = ops[branch];
            c.pc = op.pc;
            c.predict(op.taken, op.destination);
        }
    }
};
