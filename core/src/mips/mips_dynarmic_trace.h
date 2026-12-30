// Included inside MipsRunner. Record only whole dispatch blocks from one grant.
#ifdef FROND_MIPS_DYNARMIC_TRACE
bool dynTraceEnabled = [] {
    auto value = std::getenv("FROND_MIPS_DYNARMIC_TRACE");
    return value && !std::strcmp(value, "1");
}();
#endif

public:
uint64_t dynTraceOps{}, dynTraceRuns{}, dynTraceAttempts{}, dynTraceRecordings{};
uint64_t dynTraceCrossings{}, dynTraceMemoryOps{}, dynTraceAdmissions{};
private:

#ifdef FROND_MIPS_DYNARMIC_TRACE
struct DynPath {
    static constexpr unsigned minimum = 20, capacity = Dynarmic::MIPS::MAX_TRACE_STEPS;
    struct Group {
        unsigned pc, physical;
        unsigned offset, span, length, accesses;
    };
    struct Access {
        unsigned index;
        uint8_t bytes;
        bool store;
    };
    std::vector<Group> groups;
    std::vector<unsigned> words, branches, codePages;
    std::vector<Access> data;
    std::vector<Dynarmic::MIPS::TraceStep> steps;
    unsigned next{}, crossings{}, before = ~0u, after{}, clocks{};
    int lastBranch = -1;
    bool writes{};

    void timing(unsigned key) {
        before = key;
        TraceCost::Issue issue(key, steps.front().pc);
        for (auto& s : steps) after = issue.advance(DispatchBlock::decode(s.word), s.pc);
        clocks = issue.clocks;
    }
};

struct DynRecorder {
    // Allow an initial burst of eight admissions and one more per
    // 200,000 retired instructions. A restored guest can move time back.
    static constexpr unsigned interval = 200000;
    uint64_t issuedThrough = 0;
    struct Slot {
        unsigned pc{}, visits{}, wait = 16, misses{}, matches{};
        std::unique_ptr<DynPath> path;

        void backoff() {
            visits = misses = matches = 0;
            wait = std::min(256u, wait * 2);
            path.reset();
        }
    } slots[8192];
    unsigned n{}, va[DispatchBlock::capacity];
    bool reject{};
    Slot* active = nullptr;
    std::unique_ptr<DynPath> sample;

    void finish(MipsRunner& runner) {
        if (!active) return;
        auto& s = *active;
        active = nullptr;
        auto& steps = sample->steps;
        if (steps.size() < DynPath::minimum) {
            s.backoff();
            return;
        }
        ++runner.dynTraceRecordings;
        if (s.path && (s.path->steps.size() != steps.size() ||
                       memcmp(s.path->steps.data(), steps.data(), steps.size() * sizeof(steps[0])))) {
            s.backoff();
            return;
        }
        s.path = std::move(sample);
        if (++s.matches == 3) {
            auto& first = s.path->groups.front();
            // The first block may have been evicted while recording.
            auto block = runner.dispatchTable(first.physical)[(first.pc & 1023) >> 2].block;
            if (block) block->traceReady = true;
            issuedThrough += interval;
            ++runner.dynTraceAdmissions;
        }
    }

    [[gnu::noinline]] void record(DispatchMemory& mem, const DispatchBlock& block, unsigned pc,
                                  unsigned next, unsigned n, bool taken, bool incomplete) {
        auto& t = *sample;
        if (incomplete || reject || n + t.steps.size() > DynPath::capacity ||
            (n != block.length && !DispatchBlock::decode(block.words[n-1]).branch)) {
            finish(mem.runner);
            return;
        }
        for (unsigned i = 0; i < n; ++i) {
            if (block.words[i] >> 26 == 8) {
                finish(mem.runner);
                return;
            }
        }
        unsigned offset = t.words.size();
        // Check the skipped slot too. Editing it can split the branch.
        t.words.insert(t.words.end(), block.words, block.words + block.span);
        if (!t.groups.empty() && (pc ^ t.groups.back().pc) >= 1024) ++t.crossings;
        if (std::find(t.codePages.begin(), t.codePages.end(), mem.physical) == t.codePages.end())
            t.codePages.push_back(mem.physical);
        unsigned address = 0;
        for (unsigned i = 0; i < n; ++i) {
            unsigned op = block.words[i], index = t.steps.size();
            auto a = DispatchBlock::decode(op);
            unsigned expected = 0;
            if (a.bytes) {
                expected = va[address++] & ~1023u;
                t.data.push_back({index, a.bytes, a.store});
                t.writes |= a.store;
            } else if (a.branch) {
                t.branches.push_back(index);
                if (i + 1 < n) t.lastBranch = index;
                expected = next;
            }
            t.steps.push_back({pc + 4*i, op, expected, unsigned(a.branch && taken)});
        }
        t.groups.push_back({pc, mem.physical, offset, block.span, n, unsigned(t.data.size())});
        t.next = next;
        if (t.steps.size() == DynPath::capacity ||
            (active->path && t.steps.size() >= active->path->steps.size()) ||
            (next == active->pc && t.steps.size() >= DynPath::minimum)) finish(mem.runner);
    }
};
std::unique_ptr<DynRecorder> dynRecorder;
unsigned dynSampler{};

// Spread samples across one in 64 eligible grants.
bool dynSample(unsigned room) {
    if (room < DynPath::minimum || (dynSampler += 2654435761u) >= (1u << 26)) return false;
    if (!dynRecorder) dynRecorder = std::make_unique<DynRecorder>();
    return true;
}

// A translation can evict a soft entry used by the next dispatch shortcut.
// Restore those entries on a miss and keep the dispatch map updates on success.
struct DynGuard {
    MipsCpu& c;
    uint64_t present, changed = 0;
    uint8_t saved[64][sizeof(MipsCpu::Cached)];

    explicit DynGuard(MipsCpu& c) : c(c), present(c.softPresent) {}
    void save(unsigned va) {
        unsigned i = va >> 10 & 63;
        if (changed >> i & 1) return;
        memcpy(saved[i], &c.soft[i], sizeof(c.soft[i]));
        changed |= uint64_t(1) << i;
    }
    ~DynGuard() {
        if (!changed) return;
        c.softPresent = present;
        for (; changed; changed &= changed - 1) {
            unsigned i = __builtin_ctzll(changed);
            memcpy(&c.soft[i], saved[i], sizeof(c.soft[i]));
        }
    }
};

[[gnu::noinline]] bool dynExecute(DynPath& path, DispatchMemory& mem, unsigned& clocks,
                                  unsigned& state, unsigned& pairPc, unsigned& last,
                                  uint64_t& fetched, unsigned& pa, unsigned& start) {
    if (UINT64_MAX - dispatchEpoch < path.crossings) return false;
    auto& c = mem.c;
    auto ram = mem.ram;
    DynGuard guard(c);
    uint8_t* pages[DynPath::capacity];
    unsigned addresses[DynPath::capacity];
    DispatchMemory checked = mem;
    unsigned previous = c.pc;
    unsigned i = 0;
    for (auto& g : path.groups) {
        if ((previous ^ g.pc) >= 1024) {
            if (!batchPage(g.pc & ~1023u)) return false;
            unsigned translated;
            if (!(g.pc >> 31)) guard.save(g.pc);
            if (!mappedCode(c, g.pc, translated)) return false;
            checked.physical = translated & ~1023u;
            previous = g.pc;
        }
        if (checked.physical != g.physical || uint64_t(g.physical) + 1024 > ram.size ||
            memcmp(ram.base + g.physical + (g.pc & 1023), path.words.data() + g.offset, 4*g.span))
            return false;
        for (; i < g.accesses; ++i) {
            auto& a = path.data[i];
            unsigned va = path.steps[a.index].expected, frame;
            if (va >> 30 == 2 && mem.kernel) {
                if (mem.uncached || (va & 0x20000000)) return false;
                frame = va & 0x1fffffff;
                if (uint64_t(frame) + 1024 > ram.size) return false;
            } else {
                unsigned page = va >> 10;
                auto& map = checked.maps[(page ^ page >> 3) & 7];
                if (page != map.page) {
                    guard.save(va);
                    if (!checked.resolve(va, map)) return false;
                }
                if (map.port || map.bypass || (a.store && !map.writable)) return false;
                frame = map.frame;
            }
            if (a.store && std::find(path.codePages.begin(), path.codePages.end(), frame) !=
                               path.codePages.end()) return false;
            pages[a.index] = ram.base + frame;
        }
    }
    if (!dynarmic) dynarmic = std::make_unique<Dynarmic::MIPS::Jit>();
    if (!dynarmic->RunTrace(path.steps.data(), path.steps.size(), c.r, pages, addresses)) return false;
    guard.changed = 0;
    memcpy(mem.maps, checked.maps, sizeof(mem.maps));

    unsigned key = pairPc == c.pc && (state & 65536) ? state : state & 0x7ff;
    if (path.before != key) path.timing(key);
    state = path.after;
    clocks += path.clocks;
    last = path.steps.back().pc;
    pairPc = last + 4;
    c.refill = c.uncached = false;
    c.cop = 0;

    // Separate I/D arrays on the VR4131. Revisit I-cache lines after a
    // page change since an intervening page can evict them.
    unsigned shift = c.cp0.reg[16] & 32 ? 5 : 4;
    for (auto& g : path.groups) {
        if ((start ^ g.pc) >= 1024) {
            ++dispatchEpoch;
            fetched = 0;
            start = g.pc;
            mem.physical = g.physical;
            pa = g.physical | (g.pc & 1023);
        }
        unsigned first = (g.pc & 1023) >> shift, end = ((g.pc & 1023) + 4*g.length - 4) >> shift;
        uint64_t lines = (~uint64_t(0) << first) & (~uint64_t(0) >> (63 - end));
        for (auto bits = lines & ~fetched; bits; bits &= bits - 1) {
            unsigned offset = __builtin_ctzll(bits) << shift;
            touch<MipsBus::Fetch>(c, (g.pc & ~1023u) | offset, g.physical | offset, 4);
        }
        fetched |= lines;
        dispatchGroups += g.length > 1;
    }
    for (auto& a : path.data) {
        unsigned va = addresses[a.index];
        if (mem.recent == va >> 4 && (!a.store || mem.dirty)) continue;
        mem.recent = va >> 4;
        mem.dirty = a.store;
        unsigned addr = unsigned(pages[a.index] - ram.base) | (va & 1023);
        if (a.store) touch<MipsBus::Write>(c, va, addr, a.bytes);
        else touch<MipsBus::Read>(c, va, addr, a.bytes);
    }
    if (path.writes) c.linked = false;
    if (!path.data.empty()) c.faultAddress = int32_t(addresses[path.data.back().index]);
    for (auto index : path.branches) {
        auto& b = path.steps[index];
        c.pc = b.pc;
        c.predict(b.taken, b.expected);
    }
    if (path.lastBranch >= 0) {
        auto& b = path.steps[path.lastBranch];
        c.branchPc = b.pc;
        c.target = b.expected;
    }
    c.pc = path.next;
    return true;
}

[[gnu::noinline]] bool dynTrace(bool sample, DispatchBlock& block, DispatchMemory& mem, unsigned room,
                               unsigned& count, unsigned& clocks, unsigned& state, unsigned& pairPc,
                               unsigned& last, uint64_t& fetched, unsigned& pa, unsigned& start) {
    unsigned pc = mem.c.pc;
    auto& recorder = *dynRecorder;
    auto& s = recorder.slots[((pc >> 2) * 2654435761u) >> 19];
    if (!sample && (s.pc != pc || s.matches < 3)) return false;
    auto now = mem.c.retired + count;
    if (recorder.issuedThrough > now + 8 * DynRecorder::interval) recorder.issuedThrough = now;
    bool full = recorder.issuedThrough >= now + 8 * DynRecorder::interval;
    if (s.pc != pc) {
        if (s.path || full) return false;
        s = {};
        s.pc = pc;
    }
    if (s.matches < 3) {
        if (full ||
            (s.path && s.path->steps.size() > room) || ++s.visits < s.wait) return false;
        if (recorder.issuedThrough < now) recorder.issuedThrough = now;
        recorder.sample = std::make_unique<DynPath>();
        recorder.active = &s;
        return false;
    }
    auto& path = *s.path;
    if (path.steps.size() > room) return false;
    ++dynTraceAttempts;
    if (!dynExecute(path, mem, clocks, state, pairPc, last, fetched, pa, start)) {
        if (++s.misses == 4) {
            block.traceReady = false;
            s.backoff();
        }
        return false;
    }
    s.misses = 0;
    count += path.steps.size();
    dynTraceOps += path.steps.size();
    dynTraceMemoryOps += path.data.size();
    dynTraceCrossings += path.crossings;
    ++dynTraceRuns;
    return true;
}
#endif
