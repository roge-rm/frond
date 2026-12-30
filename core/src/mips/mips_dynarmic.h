// Included in MipsRunner. Try a loop only after dispatch has completed its
// taken branch and slot together. The whole block is on the checked page.
bool dynarmicEnabled = [] {
    auto value = std::getenv("FROND_MIPS_DYNARMIC");
    return value && !std::strcmp(value, "1");
}();
std::unique_ptr<Dynarmic::MIPS::Jit> dynarmic;

public:
uint64_t dynarmicOps{}, dynarmicRuns{}, dynarmicIterations{}, dynarmicMemoryOps{};
private:

struct DynLoop {
    struct Access {
        unsigned base, bytes;
        bool store;
        int offset, stride;
    };
    std::vector<Access> accesses;
    bool writes = false;

    // A base may change only by adding a constant to itself. Include the
    // adds before each access in its offset, and all of them in its stride.
    bool prepare(const DispatchBlock& block) {
        int delta[32]{};
        unsigned changed = 0;
        for (unsigned i = 0; i < block.length; ++i) {
            auto& op = block.ops[i];
            unsigned m = block.words[i] >> 26;
            if (i + 2 == block.length) {
                if (!((m == 1 && op.rt <= 1) || (m >= 4 && m <= 7))) return false;
                continue;
            }
            if (m == 8 || m == 34 || m == 38 || m == 42 || m == 46) return false;
            auto& hazard = block.hazards[i];
            if (hazard.bytes) {
                accesses.push_back({op.rs, hazard.bytes, hazard.store, op.imm + delta[op.rs], 0});
                writes |= hazard.store;
            }
            if (!op.dest || hazard.store) continue;
            if ((m == 9 || m == 25) && op.rs == op.dest) delta[op.rs] += op.imm;
            else changed |= 1u << op.dest;
        }
        for (auto& a : accesses) {
            if (changed >> a.base & 1) return false;
            a.stride = delta[a.base];
            if (a.stride & (a.bytes - 1)) return false;
        }
        return true;
    }
};

[[gnu::noinline]] bool dynarmicLoop(DispatchBlock& block, DispatchMemory& mem, unsigned room,
                                    unsigned& count, unsigned& clocks, unsigned state) {
    auto& c = mem.c;
    if (block.backEdges == UINT8_MAX || c.delay || c.config.chip != MipsChip::VR4131) return false;
    if (block.backEdges < 16 && ++block.backEdges < 16) return false;
    unsigned budget = (room - count) / block.length;
    if (budget < 4) return false;
    if (!block.loop) {
        block.loop = std::make_unique<DynLoop>();
        // Dispatch must follow a fall-through across pages within the same grant.
        if ((c.pc & 1023) + 4 * block.length == 1024 || !block.loop->prepare(block)) {
            block.backEdges = UINT8_MAX;
            block.loop.reset();
            return false;
        }
    }
    auto& loop = *block.loop;
    struct Address { unsigned va, pa; };
    Address addresses[DispatchBlock::capacity], pages[DispatchBlock::capacity];
    unsigned n = 0, mappedPages = 0;
    for (auto& a : loop.accesses) {
        unsigned va = c.r[a.base] + a.offset, pa;
        if (!mapped(c, va, pa, a.bytes, a.store) || (a.store && (pa ^ mem.physical) < 1024) ||
            uint64_t(pa & ~1023u) + 1024 > mem.ram.size) return false;
        // Stay in the same VR4131 translation, even if a later iteration
        // would see another page in the same 4 KiB Dynarmic mapping.
        if (a.stride > 0) budget = std::min(budget, 1 + (1023 - (va & 1023)) / a.stride);
        if (a.stride < 0) budget = std::min(budget, 1 + (va & 1023) / -a.stride);
        if (budget < 4 || ((va ^ pa) & 4095)) return false;
        addresses[n++] = {va, pa};
        Address page{va & ~4095u, pa & ~4095u};
        unsigned j = 0;
        while (j < mappedPages && pages[j].va != page.va) ++j;
        if (j == mappedPages) pages[mappedPages++] = page;
        else if (pages[j].pa != page.pa) return false;
    }

    if (!dynarmic) dynarmic = std::make_unique<Dynarmic::MIPS::Jit>();
    for (unsigned i = 0; i < mappedPages; ++i)
        dynarmic->MapPage(pages[i].va, mem.ram.base + pages[i].pa);
    unsigned head = c.pc, next;
    bool taken;
    unsigned trips = dynarmic->Run(head, block.words, block.length, c.r, budget, next, taken);
    if (!trips) {
        block.backEdges = UINT8_MAX;
        return false;
    }

    // The preceding trip fetched all lines. A branch followed by a slot
    // leaves the same issue state on every trip, regardless of its inputs.
    unsigned key = state & 0x7ff;
    if (block.before != key) block.timing(key, head);
    clocks += trips * (block.prefix[block.length - 1] >> 17);
    if (!c.config.branchEntries || (c.cp0.reg[16] & (1u << 16)))
        clocks += (trips - !taken) * (vr4130Timing.taken - 1);
    if (!taken) {
        c.pc = c.branchPc;
        c.predict(false, head);
    }
    c.pc = c.target = next;
    if (n) {
        c.uncached = false;
        if (loop.writes) c.linked = false;
        // Replay data accesses in order, including aliases and evictions.
        for (unsigned j = 0; j < trips; ++j) {
            for (unsigned i = 0; i < n; ++i) {
                auto& a = loop.accesses[i];
                auto& addr = addresses[i];
                if (mem.recent != addr.va >> 4 || (a.store && !mem.dirty)) {
                    mem.recent = addr.va >> 4;
                    mem.dirty = a.store;
                    if (a.store) touch<MipsBus::Write>(c, addr.va, addr.pa, a.bytes);
                    else touch<MipsBus::Read>(c, addr.va, addr.pa, a.bytes);
                }
                addr.va += a.stride;
                addr.pa += a.stride;
            }
        }
        c.faultAddress = int32_t(addresses[n - 1].va - loop.accesses.back().stride);
    }
    count += trips * block.length;
    dynarmicOps += trips * block.length;
    dynarmicMemoryOps += trips * n;
    dynarmicIterations += trips;
    ++dynarmicRuns;
    return true;
}
