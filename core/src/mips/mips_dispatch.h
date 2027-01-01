// Included inside MipsRunner. A physical page has one block per entry PC.
// Check the code on each page entry and refuse writes into this page, including
// through another mapping. No guest memory pointers survive a board callback.
#ifdef FROND_DYNARMIC
struct DynLoop;
#endif
unsigned retryPc = 1;
struct DispatchSlot;
struct DispatchBlock {
    static constexpr unsigned capacity = 20;
    struct Operation {
        void* handler;
        uint8_t kind, rs, rt, dest;
        int32_t imm;
    };
    uint64_t checked;
    static constexpr unsigned unset = 0x3ffff;
    unsigned before : 18;  // The hazards the prefixes start from
    unsigned stalls : 11, stallKey : 3;  // Most clocks for the block, with board costs
    uint8_t length, span;
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
    bool firstBranch : 1, quickHandlers : 1, extended : 1, traceHandlers : 1, traceReady : 1;
#else
    bool firstBranch : 1, quickHandlers : 1, extended : 1;
#endif
#ifdef FROND_DYNARMIC
    uint8_t backEdges;
    std::unique_ptr<DynLoop> loop;
#endif
    uint32_t fetchMask, memoryMask;
    DispatchSlot* taken;
    DispatchSlot* owner;
    Operation ops[capacity];
#if FROND_MIPS_COMPACT
    // Keep the first timing entries beside the first instruction words.
    struct Prefix {
        uint32_t values[capacity];
        uint32_t& operator[](unsigned i) { return values[capacity - 1 - i]; }
    } prefix;
    uint32_t words[capacity];
    struct Hazard {
        uint8_t rs : 1, rt : 1, bytes : 3;
        bool alu : 1, store : 1;
    } hazards[capacity];
#else
    uint32_t prefix[capacity], words[capacity];
    struct Hazard {
        uint32_t inputs;
        uint8_t bytes;
        bool alu, store;
    } hazards[capacity];
#endif

    static Lite decode(unsigned op) {
        unsigned m = op >> 26, f = op & 63, rt = op >> 16 & 31;
        bool store = (m >= 40 && m <= 43) || m == 46;
        bool mem = store || (m >= 32 && m <= 38);
        bool branch = (m == 1 && !(rt & 12)) || (m >= 2 && m <= 7) || (m >= 20 && m <= 23) ||
                      (!m && (f == 8 || f == 9));
        bool alu = (m >= 8 && m <= 15) || m == 25 ||
                   (!m && (f == 0 || f == 2 || f == 3 || f == 4 || f == 6 || f == 7 ||
                           f == 33 || (f >= 35 && f <= 39) || f == 42 || f == 43));
        unsigned inputs = m == 15 || m == 2 || m == 3 ? 0 : 1u << (op >> 21 & 31);
        if ((!m && !branch) || store || m == 34 || m == 38 ||
            m == 4 || m == 5 || m == 20 || m == 21) inputs |= 1u << rt;
        unsigned width = mem ? 1u << std::min(2u, m & 3) : 0;
        return {op, inputs & ~1u, uint8_t(m ? rt : op >> 11 & 31), uint8_t(width), alu, branch, store};
    }

    enum : uint8_t { TwoAdd = 48, TwoLoad, TwoStore, CompareBranch, MaskBranch, EqBranch, Skip };
    void fuse() {
        for (unsigned i = 0; i + 1 < length; ++i) {
            auto& a = ops[i];
            auto& b = ops[i + 1];
            if (a.kind == 9 && b.kind == 9 && a.dest) a.kind = TwoAdd;
            else if (a.kind == 35 && b.kind == 35 && a.dest) a.kind = TwoLoad;
            else if (a.kind == 43 && b.kind == 43) a.kind = TwoStore;
            else if ((b.kind == 4 || b.kind == 5) && a.dest &&
                     (a.kind == 106 || a.kind == 107 || a.kind == 12)) {
                a.kind = a.kind == 12 ? MaskBranch : CompareBranch;
                ++i;  // Leave the delay slot as a separate operation.
            } else if (a.kind == 4 || a.kind == 5) a.kind = EqBranch;
            else continue;
            ++i;
        }
    }

    [[gnu::noinline]] void prepare(const uint8_t* code, unsigned pc, DispatchSlot* page,
                                   bool extend) {
        extended = extend;
        length = span = 0;
#ifdef FROND_DYNARMIC
        backEdges = 0;
        loop.reset();
#endif
        before = unset;
        memoryMask = 0;
        taken = nullptr;
        unsigned limit = std::min(capacity, (1024 - (pc & 1023)) / 4);
        // Fast can follow the untaken path of a BEQ or BNE.
        bool slot = false, join = false;
        while (length < limit) {
            unsigned op;
            memcpy(&op, code + 4 * length, 4);
            // Include a rejected word or slot so editing it reopens the block.
            words[span++] = op;
            auto a = decode(op);
            if (!length) firstBranch = a.branch;
            if (!(a.alu || a.bytes || a.branch) || (slot && a.branch)) break;
            unsigned m = op >> 26;
            int32_t imm = m ? int16_t(op) : int32_t(op >> 6 & 31);
            if (m >= 12 && m <= 15) imm = uint16_t(op);
            if (a.branch && m) {
                unsigned here = pc + length * 4;
                if (m == 2 || m == 3) imm = (op & 0x3ffffff) << 2;
                else {
                    imm = 4 + imm * 4;
                    unsigned target = here + imm;
                    // A block with several branches has no single taken edge.
                    if (!extend && (target ^ pc) < 1024)
                        taken = page + ((target & 1023) >> 2);
                }
            }
            if (a.bytes) memoryMask |= 1u << length;
#if FROND_MIPS_COMPACT
            // The register numbers are already in the decoded operation.
            auto rs = op >> 21 & 31, rt = op >> 16 & 31;
            hazards[length] = {bool(a.inputs >> rs & 1), bool(a.inputs >> rt & 1),
                               a.bytes, a.alu, a.store};
#else
            hazards[length] = {a.inputs, a.bytes, a.alu, a.store};
#endif
            unsigned kind = a.alu && !a.dest && m != 8 ? unsigned(Skip) : m ? m : 64 + (op & 63);
            ops[length++] = {nullptr, uint8_t(kind), uint8_t(op >> 21 & 31),
                             uint8_t(op >> 16 & 31), a.dest, imm};
            if (slot && !join) { fuse(); return; }
            slot = a.branch;
            join = extend && ((m == 4 && (op >> 21 & 31) != (op >> 16 & 31)) || m == 5);
        }
        if (slot) --length;  // Let the ordinary runner handle a split branch.
        fuse();
    }

    // The low bits record outgoing dependencies, the high bits cumulative
    // issue clocks. Preserve every prefix for a short grant or memory fault.
    template<bool quick = false, bool costed = false>
    [[gnu::noinline]] void timing(unsigned key, unsigned pc) {
        const bool prepared = before != unset && !((before ^ key) & (1u << 17));
        before = key;
        TraceCost::Issue issue(key, pc);
        for (unsigned i = 0; i < length; ++i) {
            auto& h = hazards[i];
#if FROND_MIPS_COMPACT
            unsigned inputs = (unsigned(h.rs) << ops[i].rs) | (unsigned(h.rt) << ops[i].rt);
#else
            unsigned inputs = h.inputs;
#endif
            Lite a{words[i], inputs, ops[i].dest, h.bytes, bool(h.alu), false, bool(h.store)};
            if constexpr (costed) {
                if (a.bytes && !a.store && a.dest && a.dest == issue.load) a.inputs |= 1u << a.dest;
            }
            const auto load = issue.load;
            auto state = issue.advance(a, pc + i * 4);
            if constexpr (costed) {
                if (a.store && be300ForwardStore(a.op, load)) --issue.clocks;
            }
            auto next = state | issue.clocks << 17;
            if constexpr (quick) {
                // Once the dependencies match, only the cumulative clocks can differ.
                if (prepared && (prefix[i] & 0x1ffff) == state) {
                    if (unsigned diff = next - prefix[i])
                        for (; i < length; ++i) prefix[i] += diff;
                    return;
                }
            }
            prefix[i] = next;
        }
    }
};

// Most clocks a fetch line, a memory operation and a branch can add to the issue clocks.
struct DispatchStalls {
    static constexpr unsigned branch = 4;
    unsigned fetch, memory, shift, key;
    explicit DispatchStalls(const MipsCpu& c) {
        const unsigned config = c.cp0.reg[16];
        shift = config & 32 ? 5 : 4;
        key = 1 | (config & 32) >> 4 | (config >> 31) << 2;
        auto x = c.bus.costs;
        fetch = x ? x->fetchLine + (config >> 31 ? 14 : 0) : 0;
        memory = x ? std::max({x->dataLine + 8 + x->writeback + x->pageLimit(), x->ramRead, x->ramWrite, x->portRead, x->portWrite}) : 0;
    }
    void whole(DispatchBlock& block, unsigned pc) const {
        unsigned sum = 6 * block.length;
        for (unsigned i = 0; i < block.length; ++i) sum += before(block, pc, i) + after(block, i);
        block.stalls = sum;
        block.stallKey = key;
    }
    unsigned before(const DispatchBlock&, unsigned pc, unsigned i) const {
        const unsigned at = pc + 4 * i;
        return !i || !(at & ((1u << shift) - 1)) ? fetch : 0;
    }
    unsigned after(const DispatchBlock& block, unsigned i) const {
        const unsigned m = block.words[i] >> 26;
        return block.memoryMask >> i & 1 ? memory : m < 8 || (m >= 20 && m <= 23) ? branch : 0;
    }
    // Instructions sure to start with no more than spare clocks used. The first always can.
    // A warm block has all its fetch lines in the cache.
    [[gnu::noinline]] unsigned clip(DispatchBlock& block, unsigned pc, unsigned n, unsigned spare, bool warm) const {
        unsigned sum = 0;
        if (warm && (block.prefix[n - 1] >> 17) + __builtin_popcount(block.memoryMask) * memory + n * branch <= spare)
            return n;
        for (unsigned i = 0; i + 1 < n; ++i) {
            sum += (warm ? 0 : before(block, pc, i)) + after(block, i);
            if ((block.prefix[i] >> 17) + sum > spare) return i + 1;
        }
        return n;
    }
};

bool dispatchEnabled = [] {
    auto value = std::getenv("FROND_MIPS_DISPATCH");
    return value && !std::strcmp(value, "1");
}();
// Branch links name stable slots. Only decoded entries use the block pool.
// Keep the pool and the page index within the old 16K dense block budget.
static constexpr unsigned dispatchCapacity = 14000;
struct DispatchSlot { DispatchBlock* block; };
std::unique_ptr<DispatchSlot[]> dispatchPages;
std::unique_ptr<DispatchBlock[]> dispatchStorage;
unsigned dispatchVictim = 0;
[[gnu::noinline]] DispatchBlock* dispatchNew(DispatchSlot* slot) {
    auto block = dispatchStorage.get() + dispatchVictim++;
    if (dispatchVictim == dispatchCapacity) dispatchVictim = 0;
    if (block->owner) block->owner->block = nullptr;
    block->owner = slot;
    block->span = 0;
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
    block->traceReady = false;
#endif
    block->checked = 0;
    return slot->block = block;
}
DispatchBlock* dispatchGet(DispatchSlot* slot) {
    return slot->block ? slot->block : dispatchNew(slot);
}
uint64_t dispatchEpoch{};

struct DispatchMemory {
    MipsRunner& runner;
    MipsCpu& c;
    MipsBus::FlatRam ram;
    unsigned physical;
    bool kernel, uncached;
    unsigned recent = ~0u;
    bool dirty = false;

    using Mapping = MipsCpu::DispatchMap;
#if FROND_MIPS_MAPS && !defined(FROND_MIPS_DYNARMIC_TRACE)
    Mapping* maps = c.dispatchCache.maps;

    void begin() {
        auto& cache = c.dispatchCache;
        unsigned context = uint8_t(c.cp0.reg[10]) | unsigned(kernel) << 8 |
                           (unsigned(c.cp0.reg[12]) & 4) << 7;
        if (!++cache.grant || !runner.fast || cache.changed ||
            cache.context != context || cache.size != ram.size) {
            for (auto& m : cache.maps) m.page = ~0u;
            cache.context = context;
            cache.size = ram.size;
            cache.changed = false;
        }
    }
#else
    // Traces need a private copy to roll back speculative translations.
    Mapping maps[8]{};
#endif

    Mapping& mapping(unsigned va) {
        unsigned page = va >> 10;
        auto& m = maps[Mapping::slot(page)];
#if FROND_MIPS_MAPS && !defined(FROND_MIPS_DYNARMIC_TRACE)
        if (m.page == page) m.grant = c.dispatchCache.grant;
#endif
        return m;
    }

    [[gnu::noinline]] bool resolve(unsigned va, Mapping& map) {
        if (va >> 31 ? va >> 30 != 3 || !kernel : c.cp0.reg[12] & 4) return false;
        unsigned i = va >> 10 & 63;
        auto& entry = c.soft[i];
        if (!(c.softPresent >> i & 1) || entry.page != va >> 10 ||
            entry.asid != uint8_t(c.cp0.reg[10])) {
            if (c.fillTranslation(va) < 0 || !entry.valid) return false;
        }
        if (uint64_t(entry.frame) + 1024 > ram.size) {
            if (!entry.uncached || entry.frame < ram.size) return false;
            map = {va >> 10, entry.frame, entry.dirty, true, true, c.dispatchCache.grant};
        } else {
            map = {va >> 10, entry.frame, entry.dirty, entry.uncached, false, c.dispatchCache.grant};
        }
        return true;
    }

    template<bool tracing>
    [[gnu::noinline]] bool port(unsigned va, unsigned addr, unsigned bytes, uint64_t& data,
                               bool store, bool sign, bool mapped) {
        if (store) {
            if (!runner.quietWrite || !runner.quietWrite(c.bus, addr, bytes, data)) return false;
            if (auto x = c.bus.costs) c.cost.cycles += x->write(addr, bytes);
            c.linked = false;
            ++runner.dispatchWrites;
        } else {
            auto read = mapped ? runner.quietMappedRead : runner.quietRead;
            uint64_t value;
            if (!read || !read(c.bus, addr, bytes, value)) return false;
            data = bytes == 1 ? (sign ? int8_t(value) : uint8_t(value)) :
                   bytes == 2 ? (sign ? int16_t(value) : uint16_t(value)) : int32_t(value);
            if (auto x = c.bus.costs) c.cost.cycles += x->read(addr, bytes);
            ++runner.dispatchReads;
        }
        c.faultAddress = int32_t(va);
        c.uncached = true;
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
        if constexpr (tracing) runner.dynRecorder->reject = true;
#endif
        return true;
    }

    // A cached mapping covers the whole 1 KiB RAM page. Mark each hit for
    // this grant before the next translation can evict its soft TLB entry.
    template<bool tracing, bool quick, bool store>
    [[gnu::always_inline]] inline bool word(unsigned va, uint64_t& data) {
#if FROND_MIPS_MAPS && !defined(FROND_MIPS_DYNARMIC_TRACE)
        if constexpr (quick) {
            unsigned page = va >> 10;
            auto& m = maps[Mapping::slot(page)];
            if (va & 3) return false;
            if (m.page != page) {
                if (va >> 30 == 2) return transfer<tracing, quick, 4, store>(va, data);
                if (!resolve(va, m)) return false;
            }
            if (!m.bypass && (!store || (m.writable && m.frame != physical))) {
                m.grant = c.dispatchCache.grant;
                unsigned addr = m.frame | (va & 1023);
                c.faultAddress = int32_t(va);
                c.uncached = false;
                int32_t value;
                if constexpr (store) {
                    value = int32_t(data);
                    memcpy(ram.base + addr, &value, 4);
                    c.linked = false;
                } else {
                    memcpy(&value, ram.base + addr, 4);
                    data = value;
                }
                if (!tagless) quickTouch<store ? MipsBus::Write : MipsBus::Read>(c, va, addr, 4);
                return true;
            }
        }
#endif
        return transfer<tracing, quick, 4, store>(va, data);
    }

    template<bool tracing, bool quick, unsigned bytes, bool store, bool sign = false, bool partial = false>
    bool transfer(unsigned va, uint64_t& data, bool left = false) {
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
        if constexpr (tracing) {
            auto& log = *runner.dynRecorder;
            log.va[log.n++] = va;
        }
#endif
        unsigned offset = va & (bytes - 1);
        if (offset && !partial) return false;
        unsigned addr;
        bool bypass;
        uint8_t* p;
        if (va >> 30 == 2 && kernel) {
            addr = va & 0x1fffffff;
            bypass = uncached || (va & 0x20000000);
            if (addr + bytes > ram.size) {
                return !partial && bypass && addr >= ram.size &&
                       port<tracing>(va, addr, bytes, data, store, sign, false);
            }
            if (store && (addr ^ physical) < 1024) return false;
            p = ram.base + addr;
        } else {
            unsigned page = va >> 10;
            auto& map = mapping(va);
            if (map.page != page && !resolve(va, map)) return false;
            addr = map.frame | (va & 1023);
            if (store && (!map.writable || map.frame == physical)) return false;
            if (map.port) return !partial && port<tracing>(va, addr, bytes, data, store, sign, true);
            p = ram.base + addr;
            bypass = map.bypass;
        }
        c.faultAddress = int32_t(va);
        c.uncached = bypass;
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
        if constexpr (tracing) runner.dynRecorder->reject |= bypass || partial;
#endif
        unsigned size = bytes;
        if constexpr (partial) {
            // A left or right transfer only uses bytes in this aligned word.
            size = left ? offset + 1 : 4 - offset;
            unsigned shift = left ? (4 - size) * 8 : 0;
            if (left) {
                p -= offset;
                va -= offset;
                addr -= offset;
            }
            if constexpr (store) {
                for (unsigned j = 0; j < size; ++j) p[j] = data >> (shift + 8 * j);
                c.linked = false;
            } else {
                unsigned value = 0;
                for (unsigned j = 0; j < size; ++j) value |= unsigned(p[j]) << (shift + 8 * j);
                unsigned mask = (~0u >> (32 - 8 * size)) << shift;
                data = int32_t((data & ~mask) | value);
            }
        } else if constexpr (store) {
            p[0] = data;
            if (bytes >= 2) p[1] = data >> 8;
            if (bytes == 4) {
                p[2] = data >> 16;
                p[3] = data >> 24;
            }
            c.linked = false;
        } else {
            unsigned value = p[0];
            if (bytes >= 2) value |= p[1] << 8;
            if (bytes == 4) value |= unsigned(p[2]) << 16 | unsigned(p[3]) << 24;
            data = sign && bytes == 1 ? int8_t(value) :
                   sign && bytes == 2 ? int16_t(value) : int32_t(value);
        }

        if (bypass && c.bus.costs)
            c.cost.cycles += store ? c.bus.costs->write(addr, size) : c.bus.costs->read(addr, size);
        // Fast word hits use the per-set tags, so other widths must check
        // the same tags even when the last transfer here used this line.
        if constexpr (quick) {
            if (!tagless && !bypass) quickTouch<store ? MipsBus::Write : MipsBus::Read>(c, va, addr, size);
        } else if (!bypass && (recent != va >> 4 || (store && !dirty))) {
            recent = va >> 4;
            dirty = store;
            touch<store ? MipsBus::Write : MipsBus::Read>(c, va, addr, size);
        }
        return true;
    }
};

#ifdef FROND_DYNARMIC
#include "mips_dynarmic.h"
#include "mips_dynarmic_trace.h"
#endif
#ifdef FROND_MIPS_DISPATCH_LOOP
#include "mips_dispatch_graphics.h"
#include "mips_dispatch_loop.h"
#include "mips_dispatch_stream.h"
#endif

// Keep the current fetch line warm across single instructions.
static void scalarFetch(MipsCpu& c, unsigned pc, unsigned pa) {
    auto& fetch = c.cost.recent.instruction[(pc >> 10) & 7];
    unsigned physical = pa & ~1023u;
    unsigned line = 1u << ((pc >> 5) & 31);
    if (fetch.physical != physical || !(fetch.mask & line))
        updateFetch(c, fetch, pc, physical, pc, line);
}

// The preceding block has committed its issue clocks. Fast can wait for
// HI or LO through the end of the grant and handle stable CP0 registers.
[[gnu::noinline]] bool dispatchSpecial(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa,
                                       uint32_t& last, uint64_t end = 0) {
    if (c.delay || (c.pc & 1023) == 1020 || uint64_t(pa) + 4 > ram.size ||
        c.cp0.reg[1] > 31 ||
        c.cp0.reg[6] > c.cp0.reg[1] || (c.cp0.reg[18] & 3)) return false;
    unsigned op;
    memcpy(&op, ram.base + pa, 4);
    unsigned f = op & 63;
    if (!(op >> 26)) {
        if (!((f >= 16 && f <= 19) || (f >= 24 && f <= 31))) return false;
        // With board costs the caller has checked that this instruction can start.
        if (!(end && c.bus.costs) && c.cost.mdReady > c.cost.cycles + 6 &&
            (!end || c.cost.mdReady > end || !quickDispatch(c)))
            return false;
    } else {
        // Count needs the elapsed board clocks. Compare writes rearm the timer.
        if (op >> 26 != 16 || !end || !quickDispatch(c) || !c.kernel()) return false;
        unsigned rs = op >> 21 & 31, rd = op >> 11 & 31;
        if (rs == 4 && rd == 12) {
            // Only IE and interrupt mask changes that leave no IRQ due.
            unsigned status = c.r[op >> 16 & 31];
            if ((status ^ c.cp0.reg[12]) & ~0xff01u) return false;
            unsigned pending = (c.cp0.reg[13] & 0x300) | (c.cp0.external << 8) | (c.cp0.timer << 15);
            if ((status & 7) == 1 && (status & pending)) return false;
        } else if (rs || (rd != 12 && rd != 11)) return false;
    }
    last = c.pc;
    c.timed = true;
    c.cop = 0;
    c.uncached = c.refill = false;
    c.faultAddress = int32_t(last);
    ++c.cost.cycles;
    if (end && quickDispatch(c)) scalarFetch(c, last, pa);
    else touch<MipsBus::Fetch>(c, last, pa, 4);
    c.finishSystem(c.decodedStep(op, 4, op, mips16::Normal));
    return true;
}

static constexpr unsigned dispatchPageBits = 9;

DispatchSlot* dispatchTable(unsigned physical) {
    // Spread nearby 1 KiB pages across the table, keeping each page together.
    unsigned index = ((physical >> 10) * 2654435761u) >> (32 - dispatchPageBits);
    return dispatchPages.get() + index * 256;
}

// With board costs, each block that starts within budget PClocks runs up to the last
// instruction sure to start within them. Room then only bounds the loop shortcuts.
template<bool tracing = false, bool playback = false, bool quick = false, bool costed = false>
[[gnu::noinline]] unsigned dispatchPage(MipsCpu& c, MipsBus::FlatRam ram, unsigned& pa,
                                       unsigned room, uint32_t& last, bool& fallback, unsigned& start,
                                       unsigned budget = 0) {
    const auto finish = c.cost.cycles + budget;
    // Index by the primary opcode or SPECIAL function + 64. The fused
    // operations occupy unused entries starting at 48.
    static void* const labels[] = {
        nullptr, &&branch, &&branch, &&branch, &&branch, &&branch, &&branch, &&branch,
        &&opAddi, &&opAddiu, &&opSlti, &&opSltiu, &&opAndi, &&opOri, &&opXori, &&opLui,
        nullptr, nullptr, nullptr, nullptr, &&branch, &&branch, &&branch, &&branch,
        nullptr, &&opDaddiu, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        &&opLb, &&opLh, &&opPartialLoad, &&opLw, &&opLbu, &&opLhu, &&opPartialLoad, nullptr,
        &&opSb, &&opSh, &&opPartialStore, &&opSw, nullptr, nullptr, &&opPartialStore, nullptr,
        &&twoAdd, &&twoWord, &&twoWord, &&compareBranch, &&compareBranch, &&eqBranch, &&skip, nullptr,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        &&opSll, nullptr, &&opSrl, &&opSra, &&opSllv, nullptr, &&opSrlv, &&opSrav,
        &&branch, &&branch, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, &&opAddu, nullptr, &&opSubu, &&opAnd, &&opOr, &&opXor, &&opNor,
        nullptr, nullptr, &&opSlt, &&opSltu,
    };
    auto& v = c.cp0.reg;
    unsigned physical = pa & ~1023u;
    if (v[1] > 31 || v[6] > v[1] || (v[18] & 3) ||
        uint64_t(physical) + 1024 > ram.size) return 0;
    if (!dispatchPages || !++dispatchEpoch) {
        dispatchPages.reset(new DispatchSlot[(1u << dispatchPageBits) * 256]{});
        dispatchStorage.reset(new DispatchBlock[dispatchCapacity]{});
        dispatchEpoch = 1;
    }
    auto page = dispatchTable(physical);
    auto code = ram.base + physical;
    auto block = dispatchGet(page + ((pa & 1023) >> 2));
    unsigned count = 0, clocks = 0;
    unsigned shift = v[16] & 32 ? 5 : 4;
    uint64_t fetched = 0;
    auto& r = c.r;
    auto& t = c.cost;
    unsigned state = t.load | t.previousLoad << 5 | unsigned(t.store) << 10 |
                     t.pairDest << 11 | unsigned(t.pair) << 16;
    unsigned pairPc = t.pairPc;
    DispatchMemory mem{*this, c, ram, physical, c.kernel(), (v[16] & 7) == 2};
#if FROND_MIPS_MAPS && !defined(FROND_MIPS_DYNARMIC_TRACE)
    mem.begin();
#endif
    r[0] = 0;
    const unsigned left = room;
    const DispatchStalls stalls(c);
    // Count one worst case for each instruction of a loop shortcut.
    auto reserve = [&]() __attribute__((always_inline)) {
        if constexpr (costed) {
            const auto now = t.cycles + clocks;
            room = now > finish ? count :
                count + std::min(left - count, unsigned(finish - now) / (6 + stalls.fetch + stalls.memory));
        }
    };
    // Spent clocks are checked before the next block.
    auto spent = [&]() __attribute__((always_inline)) { return count == (costed ? left : room); };

    // Replay and ordinary dispatch share page changes and loop shortcuts.
    auto advance = [&](unsigned next, DispatchSlot* linked) __attribute__((always_inline)) {
        if ((next ^ start) >= 1024) {
#ifdef FROND_MIPS_DISPATCH_LOOP
            if constexpr (quick && !tagless) {
                if (r[6] == 2 && next == unsigned(r[31]) && (last & 31) == 28) {
                    reserve();
                    repeatPort(mem, start, room, count, clocks, state, pairPc, last);
                    if (spent()) return false;
                }
            }
#endif
            unsigned translated;
            if (!batchPage(next & ~1023u) || !mappedCode(c, next, translated) ||
                uint64_t(translated & ~1023u) + 1024 > ram.size || dispatchEpoch == UINT64_MAX) return false;
            // A store on the preceding page could have changed this code.
            ++dispatchEpoch;
            pa = translated;
            start = next;
            mem.physical = physical = pa & ~1023u;
            fetched = 0;
            page = dispatchTable(physical);
            code = ram.base + physical;
            block = dispatchGet(page + ((pa & 1023) >> 2));
            return true;
        }
#ifdef FROND_MIPS_DISPATCH_LOOP
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
        // A longer grant can take the shift shortcut even if recording could
        // only fit its 18-op exit. Let dispatch handle a fall-through across pages.
        if constexpr (tracing) {
            if ((last & 1023) == 1020 && !(next & 7) && last - next >= 72)
                dynRecorder->finish(*this);
        }
#endif
        if (int32_t(last - next) >= 72 && (reserve(), true) && dispatchLoop(c, ram, pa, mem, room, count, clocks, last, state, pairPc)) {
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
            if constexpr (tracing) dynRecorder->finish(*this);
#endif
            if constexpr (costed) t.word = {(state & 31) && c.bus.costs->pageChange
                ? MipsCost::mappedPage(c.faultAddress) : 0, 0};
            if (spent() || (c.pc ^ start) >= 1024) return false;
            next = c.pc;
            linked = nullptr;
            mem.recent = ~0u;
        }
#endif
        if (last - next == 20 || last - next == 44) {
            unsigned line;
            reserve();
            if (copyLoop(c, ram, pa, code, room, count, clocks, last, state, pairPc, line)) {
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
                if constexpr (tracing) dynRecorder->finish(*this);
#endif
                if (spent() || (c.pc ^ start) >= 1024) return false;
                next = c.pc;
                linked = nullptr;
                mem.recent = ~0u;
            }
        }
#ifdef FROND_DYNARMIC
        if (linked && linked->block == block && fast && dynarmicEnabled && !c.bus.costs &&
            dynarmicLoop(*block, mem, room, count, clocks, state)) {
#ifdef FROND_MIPS_DYNARMIC_TRACE
            if constexpr (tracing) dynRecorder->finish(*this);
#endif
            if (count == room || (c.pc ^ start) >= 1024) return false;
            next = c.pc;
            linked = nullptr;
        }
#endif
        block = dispatchGet(linked ? linked : page + ((next & 1023) >> 2));
        return true;
    };

    for (;;) {
        unsigned pc = c.pc;
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
        if (playback && (tracing || block->traceReady)) {
            if (!dynRecorder->active && !c.delay && room - count >= DynPath::minimum &&
                c.config.chip == MipsChip::VR4131 &&
                dynTrace(tracing, *block, mem, room - count, count, clocks, state, pairPc,
                         last, fetched, pa, start)) {
                if (count == room || (c.pc & 3)) break;
                if (physical != mem.physical) {
                    physical = mem.physical;
                    page = dispatchTable(physical);
                    code = ram.base + physical;
                }
                if (!advance(c.pc, nullptr)) break;
                continue;
            }
        }
        if constexpr (tracing) {
            dynRecorder->n = 0;
            dynRecorder->reject = false;
        }
        [[maybe_unused]] bool branchTaken = false;
#endif
        if (block->checked != dispatchEpoch) {
            auto p = code + (pc & 1023);
            bool changed = !block->span || memcmp(block->words, p, 4 * block->span);
            bool extend = quick;
#ifdef FROND_DYNARMIC
            extend &= !dynarmicEnabled;
#endif
            changed |= block->quickHandlers != quick || block->extended != extend;
            if (changed) block->prepare(p, pc, page, extend);
            block->quickHandlers = quick;
            if constexpr (quick && !tagless) {
                if (changed && block->length) {
                    unsigned first = (pc & 1023) >> 5;
                    unsigned end = ((pc & 1023) + 4 * (block->length - 1)) >> 5;
                    block->fetchMask = (~0u << first) & (~0u >> (31 - end));
                }
            }
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
            // Labels belong to a particular dispatchPage instantiation.
            if constexpr (playback) {
                changed |= block->traceHandlers != tracing;
                block->traceHandlers = tracing;
            }
#endif
            if (changed) {
                for (unsigned j = 0; j < block->length; ++j)
                    block->ops[j].handler = labels[block->ops[j].kind];
            }
            if constexpr (costed) {
                if (changed || block->stallKey != stalls.key) stalls.whole(*block, pc);
            }
            block->checked = dispatchEpoch;
        }
        unsigned n = std::min<unsigned>((costed ? left : room) - count, block->length);
        if (!n) {
            // Only split branches and CACHE can make more progress in runPage.
            fallback = block->firstBranch || block->words[0] >> 26 == 47;
            break;
        }
        unsigned next = pc + 4 * n;
        if (c.delay) {
            // A previous short grant retired the branch but left its slot.
            if (block->firstBranch) break;
            n = 1;
            if (block->words[0]) state &= ~65536u;
            next = c.target;
        }
        // The prior ALU destination only matters if the first op can pair.
        unsigned key = pc == pairPc && (state & 65536) ? state : state & 0x7ff;
        if constexpr (costed) key |= 1u << 17;
        if constexpr (costed) {
            const auto now = t.cycles + clocks;
            if (now + block->stalls > finish) [[unlikely]] {
                if (now > finish) break;
                if (block->before != key) block->timing<quick, costed>(key, pc);
                if (n > 1) {
                    bool warm = false;
                    if constexpr (quick && !tagless) {
                        auto& fetch = t.recent.instruction[(pc >> 10) & 7];
                        warm = fetch.physical == physical && !(block->fetchMask & ~fetch.mask);
                    }
                    n = stalls.clip(*block, pc, n, finish - now, warm);
                    next = pc + 4 * n;
                }
            }
        }
        DispatchSlot* linked = nullptr;
        bool slot = false;
        unsigned pairedBranches = 0;
        bool pairSlot = false;
        unsigned delay = 0;  // Index of the most recent delay slot, or zero before any branch.
        auto end = block->ops + n;
        auto op = block->ops;
        uint64_t discard;  // Loads into $zero still access memory.
        auto loadWord = [&]() __attribute__((always_inline)) {
            const unsigned va = r[op->rs] + op->imm;
            if (!mem.word<tracing, quick, false>(va, op->dest ? r[op->dest] : discard)) return false;
            if constexpr (costed) {
                const unsigned i = op - block->ops;
                unsigned previous = state & 31;
                if (i) previous = block->words[i-1] >> 26 == 35 ? block->ops[i-1].dest : 0;
                t.wordLoad(va, op->rs, op->dest, previous, r[op->dest],
                           c.bus.costs->pageChange, c.bus.costs->pageReplace);
            }
            return true;
        };
#define MIPS_DISPATCH_NEXT() do { if (++op == end) goto stop; goto *op->handler; } while (0)
        goto *op->handler;
        skip: MIPS_DISPATCH_NEXT();
        opAddi: {
            int64_t sum = int64_t(int32_t(r[op->rs])) + op->imm;
            if (sum != int32_t(sum)) goto stop;
            if (op->dest) r[op->dest] = sum;
            MIPS_DISPATCH_NEXT();
        }
        opAddiu: r[op->dest] = int32_t(r[op->rs] + op->imm); MIPS_DISPATCH_NEXT();
        opSlti: r[op->dest] = int64_t(r[op->rs]) < op->imm; MIPS_DISPATCH_NEXT();
        opSltiu: r[op->dest] = r[op->rs] < uint64_t(op->imm); MIPS_DISPATCH_NEXT();
        opAndi: r[op->dest] = r[op->rs] & op->imm; MIPS_DISPATCH_NEXT();
        opOri: r[op->dest] = r[op->rs] | op->imm; MIPS_DISPATCH_NEXT();
        opXori: r[op->dest] = r[op->rs] ^ op->imm; MIPS_DISPATCH_NEXT();
        opLui: r[op->dest] = int32_t(unsigned(op->imm) << 16); MIPS_DISPATCH_NEXT();
        opDaddiu: r[op->dest] = r[op->rs] + op->imm; MIPS_DISPATCH_NEXT();
        opSll: r[op->dest] = int32_t(r[op->rt] << op->imm); MIPS_DISPATCH_NEXT();
        opSrl: r[op->dest] = int32_t(uint32_t(r[op->rt]) >> op->imm); MIPS_DISPATCH_NEXT();
        opSra: r[op->dest] = int32_t(r[op->rt]) >> op->imm; MIPS_DISPATCH_NEXT();
        opSllv: r[op->dest] = int32_t(r[op->rt] << (r[op->rs] & 31)); MIPS_DISPATCH_NEXT();
        opSrlv: r[op->dest] = int32_t(uint32_t(r[op->rt]) >> (r[op->rs] & 31)); MIPS_DISPATCH_NEXT();
        opSrav: r[op->dest] = int32_t(r[op->rt]) >> (r[op->rs] & 31); MIPS_DISPATCH_NEXT();
        opAddu: r[op->dest] = int32_t(r[op->rs] + r[op->rt]); MIPS_DISPATCH_NEXT();
        opSubu: r[op->dest] = int32_t(r[op->rs] - r[op->rt]); MIPS_DISPATCH_NEXT();
        opAnd: r[op->dest] = r[op->rs] & r[op->rt]; MIPS_DISPATCH_NEXT();
        opOr: r[op->dest] = r[op->rs] | r[op->rt]; MIPS_DISPATCH_NEXT();
        opXor: r[op->dest] = r[op->rs] ^ r[op->rt]; MIPS_DISPATCH_NEXT();
        opNor: r[op->dest] = ~(r[op->rs] | r[op->rt]); MIPS_DISPATCH_NEXT();
        opSlt: r[op->dest] = int64_t(r[op->rs]) < int64_t(r[op->rt]); MIPS_DISPATCH_NEXT();
        opSltu: r[op->dest] = r[op->rs] < r[op->rt]; MIPS_DISPATCH_NEXT();

        opLb:
            if (!mem.transfer<tracing, quick, 1, false, true>(r[op->rs] + op->imm, op->dest ? r[op->dest] : discard)) goto stop;
            MIPS_DISPATCH_NEXT();
        opLh:
            if (!mem.transfer<tracing, quick, 2, false, true>(r[op->rs] + op->imm, op->dest ? r[op->dest] : discard)) goto stop;
            MIPS_DISPATCH_NEXT();
        opPartialLoad:
            discard = 0;
            if (!mem.transfer<tracing, quick, 4, false, false, true>(r[op->rs] + op->imm,
                op->dest ? r[op->dest] : discard, op->kind == 34)) goto stop;
            MIPS_DISPATCH_NEXT();
        opPartialStore:
            if (!mem.transfer<tracing, quick, 4, true, false, true>(r[op->rs] + op->imm,
                r[op->dest], op->kind == 42)) goto stop;
            MIPS_DISPATCH_NEXT();
        opLw:
            if (!loadWord()) goto stop;
            MIPS_DISPATCH_NEXT();
        opLbu:
            if (!mem.transfer<tracing, quick, 1, false>(r[op->rs] + op->imm, op->dest ? r[op->dest] : discard)) goto stop;
            MIPS_DISPATCH_NEXT();
        opLhu:
            if (!mem.transfer<tracing, quick, 2, false>(r[op->rs] + op->imm, op->dest ? r[op->dest] : discard)) goto stop;
            MIPS_DISPATCH_NEXT();
        opSb:
            if (!mem.transfer<tracing, quick, 1, true>(r[op->rs] + op->imm, r[op->dest])) goto stop;
            MIPS_DISPATCH_NEXT();
        opSh:
            if (!mem.transfer<tracing, quick, 2, true>(r[op->rs] + op->imm, r[op->dest])) goto stop;
            MIPS_DISPATCH_NEXT();
        opSw:
            if (!mem.word<tracing, quick, true>(r[op->rs] + op->imm, r[op->dest])) goto stop;
            MIPS_DISPATCH_NEXT();

        twoAdd:
            r[op->dest] = int32_t(r[op->rs] + op->imm);
            if (op + 1 != end) {
                auto b = *++op;
                r[b.dest] = int32_t(r[b.rs] + b.imm);
                ++dispatchFused;
            }
            MIPS_DISPATCH_NEXT();
        twoWord: {
            bool store = op->kind == DispatchBlock::TwoStore;
            if (!(store ? mem.word<tracing, quick, true>(r[op->rs] + op->imm, r[op->dest]) :
                          loadWord())) goto stop;
            if (op + 1 != end) {
                auto b = *++op;
                unsigned va = r[b.rs] + b.imm;
                if (!(store ? mem.word<tracing, quick, true>(va, r[b.dest]) :
                              loadWord())) goto stop;
                ++dispatchFused;
            }
            MIPS_DISPATCH_NEXT();
        }
        compareBranch:
            if (op->kind == DispatchBlock::MaskBranch) r[op->dest] = r[op->rs] & op->imm;
            else r[op->dest] = (block->words[op - block->ops] & 1)
                ? r[op->rs] < r[op->rt] : int64_t(r[op->rs]) < int64_t(r[op->rt]);
            if (op + 1 == end) MIPS_DISPATCH_NEXT();
            ++op;
            ++dispatchFused;
            goto eqBranch;
        eqBranch: {
            unsigned i = op - block->ops;
            auto b = *op;
            unsigned here = pc + i * 4;
            unsigned target = here + b.imm;
            bool taken = (r[b.rs] != r[b.rt]) == bool(block->words[i] >> 26 & 1);
            if (taken) {
                linked = block->taken;
                if constexpr (quick) {
                    if (op + 1 != end) end = op + 2;
                }
            }
            c.pc = c.branchPc = here;
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
            if constexpr (tracing) branchTaken = taken;
#endif
            if constexpr (quick) {
                if (taken) {
                    clocks += vr4130Timing.taken - 1;
                    if constexpr (costed) clocks += c.bus.costs->redirect(here, target);
                }
            } else c.predict(taken, target);
            if constexpr (costed) {
                pairSlot = !taken && be300BranchPair(here, block->words[i]);
                pairedBranches += pairSlot && op + 1 != end && !block->words[i+1];
            }
            delay = i + 1;
            c.target = taken ? target : here + 8;
            slot = op + 1 == end;
            next = slot ? here + 4 : (taken ? target : next);
            if (slot) MIPS_DISPATCH_NEXT();
            auto s = op[1];
            if (s.kind != DispatchBlock::Skip) {
                if (s.kind == 9) r[s.dest] = int32_t(r[s.rs] + s.imm);
                else if (s.kind == 101) r[s.dest] = r[s.rs] | r[s.rt];
                else if (s.kind == 99) r[s.dest] = int32_t(r[s.rs] - r[s.rt]);
                else MIPS_DISPATCH_NEXT();
            }
            ++op;
            ++dispatchFused;
            MIPS_DISPATCH_NEXT();
        }
        branch: {
            unsigned i = op - block->ops;
            unsigned here = pc + i * 4;
            unsigned target = here + op->imm;
            bool taken = true, likely = op->kind >= 20;
            if (op->kind == 1) {
                taken = (int64_t(r[op->rs]) >= 0) == bool(op->rt & 1);
                likely = op->rt & 2;
                if (op->rt & 16) r[31] = int32_t(here + 8);
                if (taken) linked = block->taken;
            } else if (op->kind == 72 || op->kind == 73) {
                target = r[op->rs];
                if (op->kind == 73 && op->dest) r[op->dest] = int32_t(here + 8);
            } else if (op->kind == 2 || op->kind == 3) {
                target = ((here + 4) & 0xf0000000) | op->imm;
                if (op->kind == 3) r[31] = int32_t(here + 8);
            } else {
                taken = (op->kind & 2) ? (int64_t(r[op->rs]) > 0) == bool(op->kind & 1) :
                                  (r[op->rs] != r[op->rt]) == bool(op->kind & 1);
                if (taken) linked = block->taken;
            }
            c.pc = here;
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
            if constexpr (tracing) branchTaken = taken;
#endif
            if constexpr (quick) {
                if (taken) {
                    clocks += vr4130Timing.taken - 1;
                    if constexpr (costed) clocks += c.bus.costs->redirect(here, target);
                }
            } else c.predict(taken, target);
            if constexpr (costed) {
                pairSlot = !taken && be300BranchPair(here, block->words[i]);
                pairedBranches += pairSlot && op + 1 != end && !block->words[i+1];
            }
            if (!taken && likely) {
                next = here + 8;
                end = op + 1;
            } else {
                delay = i + 1;
                c.branchPc = here;
                c.target = taken ? target : here + 8;
                slot = op + 1 == end;
                next = slot ? here + 4 : c.target;
                // Fold a NOP slot into the branch handler.
                if (!slot && !block->words[i + 1]) { ++op; ++dispatchFused; }
            }
            MIPS_DISPATCH_NEXT();
        }
#undef MIPS_DISPATCH_NEXT
    stop:
        n = end - block->ops;
        unsigned i = op - block->ops;
        bool incomplete = i < n;
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
        if constexpr (tracing) {
            if (dynRecorder->active)
                dynRecorder->record(mem, *block, pc, next, n, branchTaken, incomplete || slot);
        }
#endif
        if (incomplete) {
            // A rejected access or ADDI can be handled directly after the callback.
            if constexpr (quick) retryPc = pc + i*4;
            if (!i) break;
            n = i;
            next = pc + n * 4;
            slot = delay == i;
        }

        if (block->before != key) block->timing<quick, costed>(key, pc);
        auto prefix = block->prefix[n - 1];
        state = prefix & 0x1ffff;
        if constexpr (costed) if (block->words[n-1] >> 26 != 35) t.word = {};
        if constexpr (costed) {
            // A split grant leaves the slot for another block or a single step.
            if (slot && pairSlot) state |= 65536;
        }
        clocks += (prefix >> 17) - pairedBranches;
        pairPc = pc + n * 4;
        last = pairPc - 4;
        c.delay = slot;
        c.pc = next;
        c.refill = false;
        c.cop = 0;
        bool bypass;
        if constexpr (quick) bypass = (block->memoryMask >> (n - 1)) & c.uncached;
        else {
            auto kind = block->words[n - 1] >> 26;
            bypass = kind >= 32 && kind <= 46 && c.uncached;
        }
        c.uncached = false;
        // Different lines in a page cannot evict each other in this I-cache.
        if constexpr (quick && !tagless) {
            auto& fetch = t.recent.instruction[(pc >> 10) & 7];
            if (fetch.physical != physical || (block->fetchMask & ~fetch.mask))
                updateFetch(c, fetch, pc, physical, last, block->fetchMask);
        } else if constexpr (!quick) {
            unsigned first = (pc & 1023) >> shift, end = (last & 1023) >> shift;
            uint64_t lines = (~uint64_t(0) << first) & (~uint64_t(0) >> (63 - end));
            for (auto bits = lines & ~fetched; bits; bits &= bits - 1) {
                unsigned offset = __builtin_ctzll(bits) << shift;
                touch<MipsBus::Fetch>(c, (pc & ~1023u) | offset, physical | offset, 4);
            }
            fetched |= lines;
        }
        c.uncached = bypass;
        count += n;
        dispatchGroups += n > 1;
        if (incomplete || slot || (next & 3)) break;
        if (spent()) break;
        if (!advance(next, linked)) break;
    }
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
    if constexpr (tracing) dynRecorder->finish(*this);
#endif
    if (count) {
        t.load = state & 31;
        t.previousLoad = state >> 5 & 31;
        t.store = state >> 10 & 1;
        t.pairDest = state >> 11 & 31;
        t.pair = state >> 16;
        t.pairPc = pairPc;
        t.cycles += clocks;
        v[1] = 31 - (31 - unsigned(v[1]) + count) % (32 - unsigned(v[6]));
        c.retired += count;
        dispatchOps += count;
        ++dispatchRuns;
    }
    return count;
}
