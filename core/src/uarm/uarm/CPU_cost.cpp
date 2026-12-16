//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The cost model's non-inline parts: data cache and write buffer charges, the JIT's cost hints, the
// SA-1100 bus charges and the cost setters.
#include "CPU_internal.h"

// The hint's empty entries: each one holds a block of the next index, which no address of its own index
// matches.
static void cpuPrvJoinClear(struct ArmCpu *cpu) {
    for (uint32_t i = 0; i < 2048; i++) cpu->jitHint.join[i] = ((i + 1) & 2047) << 4;
}

// Empties the store thunk's pages (an entry holds the next index's page).
static void cpuPrvHintPagesClear(struct ArmCpu *cpu) {
    for (uint32_t i = 0; i < 1024; i++) cpu->jitHint.page[i] = cpu->jitHint.loadPage[i] = ((i + 1) & 1023) << 12;
}

// Empties every page's noted policies (hintPolicies) by moving to the next epoch.
static void cpuPrvHintPoliciesClear(struct ArmCpu *cpu) {
    if (!cpu->hintPolicies) {
        cpu->hintPolicies = static_cast<uint16_t *>(calloc(size_t(1) << 20, sizeof(uint16_t)));
        if (!cpu->hintPolicies) ERR("cannot alloc hint policies");
        cpu->hintEpoch = 0;
    }
    // 11 bits of epoch; 0 is what calloc and a wrap leave, so it never counts as current.
    if (++cpu->hintEpoch >= 2048) {
        std::memset(cpu->hintPolicies, 0, (size_t(1) << 20) * sizeof(uint16_t));
        cpu->hintEpoch = 1;
    }
    cpu->costLastPage = ~0u;
}

static void cpuPrvHintClear(struct ArmCpu *cpu) {
    if (!cpu->hintClean) {
        cpuPrvHintPoliciesClear(cpu);
        for (uint32_t i = 0; i < 1024; i++) cpu->jitHint.load[i] = ((i + 1) & 1023) << 5;
        cpuPrvHintPagesClear(cpu);
        for (uint32_t i = 0; i < 2048; i++) cpu->jitHint.store[i] = ((i + 1) & 2047) << 4;
        cpuPrvJoinClear(cpu);
        cpu->hintClean = true;
    }
    cpu->costLastPage = ~0u;
    cpu->jitHint.pad = 0;
    cpu->jitHint.halted = 0;
    cpu->jitHint.runBase = INT64_MAX / 2;
    cpu->jitHint.budget = 0;
}

// Drops a 16-byte block (its address) from the join table.
static FORCE_INLINE void cpuPrvJoinDrop(struct ArmCpu *cpu, uint32_t block) {
    const uint32_t i = (block >> 4) & 2047;
    if (cpu->jitHint.join[i] == block) cpu->jitHint.join[i] = ((i + 1) & 2047) << 4;
}

// After a store to block went to the write buffer: sets block's join entry. A store that took an entry
// (queued) has it in the slot written last, whose drain start is the latest (starts never go down);
// one that joined left the slots as they were, so an entry already there is still right.
static void cpuPrvJoinNote(struct ArmCpu *cpu, cost::Core core, uint32_t block, bool queued) {
    const uint32_t i = (block >> 4) & 2047;
    const unsigned depth = cost::writeBufferDepth(core);
    cpu->hintClean = false;
    if (queued) {
        cpu->jitHint.join[i] = block;
        cpu->jitHint.joinStart[i] = cpu->dcache.bufferStart[(cpu->dcache.bufferNext + depth - 1) & (depth - 1)];
        return;
    }
    if (cpu->jitHint.join[i] == block) return;
    const uint32_t tag = ((block >> 4) & 0x0fffffffu) | (1u << 31);
    bool found = false;
    uint64_t start = 0;
    for (unsigned k = 0; k < depth; k++) {
        if (cpu->dcache.bufferBlock[k] != tag) continue;
        if (!found || cpu->dcache.bufferStart[k] > start) start = cpu->dcache.bufferStart[k];
        found = true;
    }
    if (!found) return;
    cpu->jitHint.join[i] = block;
    cpu->jitHint.joinStart[i] = start;
}

// cacheStall, dropping the join entry of a block whose slot it reuses when that slot was the block's
// latest (the slots go round in order, so its older ones went before).
static uint32_t cpuPrvCacheStall(struct ArmCpu *cpu, cost::Core core, const cost::CacheEvents &e,
                                 const cost::CacheCosts &k, uint64_t now) {
    if (cpu->costJitHint && (e.writebacks | e.buffered)) {
        const unsigned depth = cost::writeBufferDepth(core);
        const unsigned n = std::min<unsigned>(e.writebacks + e.buffered, depth);
        for (unsigned q = 0; q < n; q++) {
            const unsigned slot = (cpu->dcache.bufferNext + q) & (depth - 1);
            const uint32_t b = cpu->dcache.bufferBlock[slot];
            if (!b) continue;
            const uint32_t block = b << 4, i = (block >> 4) & 2047;
            if (cpu->jitHint.join[i] == block && cpu->jitHint.joinStart[i] == cpu->dcache.bufferStart[slot])
                cpuPrvJoinDrop(cpu, block);
        }
    }
    return cost::cacheStall(cpu->dcache, core, e, k, now);
}

// Drops a line (its address, va & ~31) from the hint: its loads, or only its two store halves.
static FORCE_INLINE void cpuPrvHintDrop(struct ArmCpu *cpu, uint32_t line, bool loads) {
    CostJitHint &h = cpu->jitHint;
    if (loads) {
        const uint32_t i = (line >> 5) & 1023;
        if (h.load[i] == line) h.load[i] = ((i + 1) & 1023) << 5;
    }
    for (uint32_t offset = 0; offset < 32; offset += 16) {
        const uint32_t half = line + offset;
        const uint32_t i = (half >> 4) & 2047;
        if (h.store[i] == half) h.store[i] = ((i + 1) & 2047) << 4;
    }
}

static FORCE_INLINE uint32_t &cpuPrvHintedLine(struct ArmCpu *cpu, cost::Core core, uint32_t va) {
    const cost::CacheGeometry &g = cost::cacheGeometry(core);
    const unsigned set = (va >> 5) & ((1u << g.setBits) - 1);
    return cpu->dcache.line[set * g.ways + (cpu->dcacheHint[set] & (g.ways - 1))];
}

static FORCE_INLINE bool cpuPrvLineMatches(uint32_t line, uint32_t va) {
    return (line & (cost::kLineValid | cost::kLineAddressMask)) == ((va >> 5) | cost::kLineValid);
}

// Notes a resident line and, on a write-back page, its dirty halves in the JIT hints.
static FORCE_INLINE void cpuPrvHintNote(struct ArmCpu *cpu, uint32_t va, cost::Policy p, uint32_t l) {
    const uint32_t line = va & ~31u;
    cpu->hintClean = false;
    cpu->jitHint.load[(line >> 5) & 1023] = line;
    if (p < cost::Policy::writeBack) return;
    if (l & cost::kLineDirtyLow) cpu->jitHint.store[(line >> 4) & 2047] = line;
    if (l & cost::kLineDirtyHigh) cpu->jitHint.store[((line + 16) >> 4) & 2047] = line + 16;
}

// Notes that the hint may take entries for va's page under policy p (cpuJitCostHintDropPage): before any line,
// store half, join or page entry of the page goes in, from C++ or from the thunks behind a page entry.
static FORCE_INLINE void cpuPrvHintPolicy(struct ArmCpu *cpu, uint32_t va, cost::Policy p) {
    cpu->hintClean = false;
    uint16_t &e = cpu->hintPolicies[va >> 12];
    const uint16_t now = uint16_t(cpu->hintEpoch << 5);
    e = uint16_t(((e & ~31u) == now ? e : now) | (1u << unsigned(p)));
}

// A charged access under policy p: everything the hint notes for it is for va's page, under p.
static FORCE_INLINE void cpuPrvNoteAccessPolicy(struct ArmCpu *cpu, uint32_t va, cost::Policy p) {
    cpuPrvHintPolicy(cpu, va, p);
    cpu->costLastPage = va >> 12;
    cpu->costLastPolicy = uint8_t(p);
}

// The XScale's lookups go through the way index (the same ways as the full search, so the same results).
static FORCE_INLINE auto cpuPrvCacheIndex(struct ArmCpu* cpu) {
#ifdef FROND_CACHE_WAY_INDEX
    const cost::Core core = cost::Core(cpu->costCore);
    return core == cost::Core::pxa25x || core == cost::Core::pxa27x ? &cpu->dcacheIndex : nullptr;
#else
    return static_cast<cost::CacheWayIndex*>(nullptr);
#endif
}

static FORCE_INLINE uint32_t cpuPrvEvictedLine(uint32_t l) { return (l & cost::kLineAddressMask) << 5; }

uint64_t cpuJitStoreThunkHits(const struct ArmCpu *cpu) { return cpu->jitHint.thunkHits; }

uint64_t cpuJitLoadThunkHits(const struct ArmCpu *cpu) { return cpu->jitHint.loadThunkHits; }

void cpuCostHintClear(struct ArmCpu *cpu) {
    if (cpu->costJitHint) cpuPrvHintClear(cpu);
}

// FROND_JIT_HINT_DROP_WALK=1 walks the line entries at every drop, for measuring.
static bool cpuPrvHintDropWalkAlways() {
    static const bool on = [] {
        const char *v = getenv("FROND_JIT_HINT_DROP_WALK");
        return v && *v && strcmp(v, "0");
    }();
    return on;
}

// The line, store half and join entries the hint holds for a page were all noted under the policies in its
// hintPolicies entry, the generated code's too (the thunks only note behind a page entry C++ wrote under its
// policy). The data cache model is kept by MVA, so entries noted under the new mapping's policy stay right; only
// another policy's need the walk. The page entries hold charges as well, so they always go.
bool cpuJitCostHintDropPage(struct ArmCpu *cpu, uint32_t page, int policy) {
    if (!cpu->costJitHint) return false;
    CostJitHint &h = cpu->jitHint;
    page &= ~0xfffu;
    uint16_t &e = cpu->hintPolicies[page >> 12];
    const uint32_t noted = (e & ~31u) == uint32_t(cpu->hintEpoch << 5) ? e & 31u : 0;
    e = 0;
    const bool walk = cpuPrvHintDropWalkAlways() || (noted && (policy < 0 || noted != 1u << policy));
    if (walk) {
        for (uint32_t line = page; line < page + 0x1000; line += 32) {
            const uint32_t i = (line >> 5) & 1023;
            if (h.load[i] == line) h.load[i] = ((i + 1) & 1023) << 5;
        }
        for (uint32_t block = page; block < page + 0x1000; block += 16) {
            const uint32_t i = (block >> 4) & 2047;
            if (h.store[i] == block) h.store[i] = ((i + 1) & 2047) << 4;
            if (h.join[i] == block) h.join[i] = ((i + 1) & 2047) << 4;
        }
    } else if (noted) {
        // The entries kept were noted under this policy: the page goes on with it.
        e = uint16_t(noted | cpu->hintEpoch << 5);
    }
    const uint32_t i = (page >> 12) & 1023;
    if (!((h.page[i] ^ page) >> 12)) h.page[i] = ((i + 1) & 1023) << 12;
    if (!((h.loadPage[i] ^ page) >> 12)) h.loadPage[i] = ((i + 1) & 1023) << 12;
    return walk;
}

int cpuJitCostPagePolicy(struct ArmCpu *cpu, uint32_t mva, bool afterAccess) {
    if (!cpu->costJitHint) return -1;
    if (afterAccess && cpu->costLastPage == mva >> 12) return cpu->costLastPolicy;
    const struct ArmMmu *mmu = cpu->memorySystem.mmu;
    if (!mmu) return -1;
    const MMUTranslateResult r =
        mmuTranslateInspectAccess(cpu->memorySystem.mmu, mva & ~0xfffu, cpu->privileged, false);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return -1;
    const cost::Region region = cost::pxaRegion(MMU_TRANSLATE_RESULT_PA(r));
    if (!cost::regionCached(region)) return -1;
    return int(cost::policyOf(cost::Core(cpu->costCore), mmu->transTablPA != MMU_DISABLED_TTP, mmu->dcOn,
                              MMU_TRANSLATE_RESULT_CACHEABLE(r), MMU_TRANSLATE_RESULT_BUFFERABLE(r),
                              MMU_TRANSLATE_RESULT_XSCALE_X(r)));
}

const uint32_t *cpuJitCostHint(struct ArmCpu *cpu) { return cpu->jitHint.load; }

bool cpuJitEveryBoundary(const ArmCpu *cpu) { return cpu->delayProfile == CpuDelayProfile::treo650; }

void cpuJitCostRunStart(struct ArmCpu *cpu, uint32_t budget, bool joins) {
    cpu->jitHint.halted = 0;
    // Without a batch the callbacks leave the model alone, and outside cpuPrvCycleJit their clock leaves
    // out jitRanNow; an impossible base sends every such store to them, as does a run counting in
    // fractions of a clock (!joins).
    cpu->jitHint.runBase = joins && cpu->cyclesInProgress && cpu->costInJitRun
                               ? int64_t(cpu->costClock + *cpu->cyclesInProgress + budget)
                               : INT64_MAX / 2;
    cpu->jitHint.budget = budget;
}

void cpuJitCostHalted(struct ArmCpu *cpu) { cpu->jitHint.halted = 1; }

// The data cache model's core clock for an access now, as cacheStall takes it.
static FORCE_INLINE uint64_t cpuPrvCostNow(struct ArmCpu *cpu) {
    uint64_t now = cpu->costClock + *cpu->cyclesInProgress + cpu->jitHint.pending;
#ifdef FROND_DYNARMIC
    if (cpu->costInJitRun) now += jitRanThroughNow(cpu->jit);
#endif
    return now;
}

// A store that goes to the write buffer: on a buffered or write-through page, or on a write-back page
// whose line isn't in the cache (the hinted way already missed there). dataCacheAccess, cpuPrvCacheStall and
// cpuPrvJoinNote in one, with the same state, charge and hint as those: a write-back store that finds its
// line in another way is a hit, a write-through one notes a line it finds and still goes to the buffer, where
// the store joins an entry or takes one. Returns the charge.
static FORCE_INLINE uint32_t cpuPrvBufferedStore(struct ArmCpu *cpu, cost::Core core, uint32_t va, cost::Policy p,
                                                 uint32_t drain) {
    cost::DataCacheState &s = cpu->dcache;
    // The store thunk's page entry (CostJitHint::page), XScale only (its write buffer is 8 deep).
    if (cpu->costJitHint && (core == cost::Core::pxa25x || core == cost::Core::pxa27x) && drain < 1024) {
        const uint32_t entry = (va & ~0xfffu) | drain << 2 | uint32_t(p);
        uint32_t &slot = cpu->jitHint.page[(va >> 12) & 1023];
        if (slot != entry) {
            cpu->hintClean = false;
            slot = entry;
            cpu->jitHint.state = &s;
            cpu->jitHint.index = cpuPrvCacheIndex(cpu);
        }
    }
    if (p != cost::Policy::buffered) {
        const cost::CacheGeometry &g = cost::cacheGeometry(core);
        const unsigned set = (va >> 5) & ((1u << g.setBits) - 1);
        const unsigned hinted = cpu->dcacheHint[set] & (g.ways - 1);
        const int way = p == cost::Policy::writeThrough && cpuPrvLineMatches(s.line[set * g.ways + hinted], va)
                            ? int(hinted) : cost::detail::findWay(s, g, va, cpuPrvCacheIndex(cpu));
        if (way >= 0) {
            cpu->dcacheHint[set] = uint8_t(way);
            uint32_t &line = s.line[set * g.ways + unsigned(way)];
            if (p == cost::Policy::writeBack) {
                line |= (va & 16) ? cost::kLineDirtyHigh : cost::kLineDirtyLow;
                if (cpu->costJitHint) cpuPrvHintNote(cpu, va, p, line);
                return 0;
            }
            if (cpu->costJitHint) cpuPrvHintNote(cpu, va, p, line);
        }
    }
    const cost::BufferedStore r = cost::writeBufferStore(s, core, va, cpuPrvCostNow(cpu), drain);
    if (!cpu->costJitHint) return r.stall;
    const uint32_t block = va & ~15u, j = (block >> 4) & 2047;
    CostJitHint &h = cpu->jitHint;
    if (r.joined) {
        // cpuPrvJoinNote(false): the latest start of the block's slots.
        if (h.join[j] == block) return r.stall;
        uint64_t latest = 0;
        for (unsigned m = r.held; m; m &= m - 1) latest = std::max(latest, s.bufferStart[__builtin_ctz(m)]);
        h.join[j] = block;
        h.joinStart[j] = latest;
        return r.stall;
    }
    // cpuPrvCacheStall's drop of the join entry for the block the slot held, then cpuPrvJoinNote(true).
    if (r.oldBlock) {
        const uint32_t old = r.oldBlock << 4, i = (old >> 4) & 2047;
        if (h.join[i] == old && h.joinStart[i] == r.oldStart) cpuPrvJoinDrop(cpu, old);
    }
    h.join[j] = block;
    h.joinStart[j] = s.bufferStart[r.slot];
    return r.stall;
}

// A load on a cached page whose hinted way missed: dataCacheAccess and cpuPrvCacheStall as the general path
// runs them, without its branches. A line in another way is a hit; otherwise the set's victim is written back
// if dirty and the line filled. Returns the charge.
static FORCE_INLINE uint32_t cpuPrvCachedLoad(struct ArmCpu *cpu, cost::Core core, uint32_t va, cost::Policy p,
                                              const cost::CacheCosts &k) {
    cost::DataCacheState &s = cpu->dcache;
    const cost::CacheGeometry &g = cost::cacheGeometry(core);
    const unsigned set = (va >> 5) & ((1u << g.setBits) - 1);
    uint32_t *base = s.line + set * g.ways;
    auto *index = cpuPrvCacheIndex(cpu);
    const int way = cost::detail::findWay(s, g, va, index);
    if (way >= 0) {
        cpu->dcacheHint[set] = uint8_t(way);
        if (cpu->costJitHint) cpuPrvHintNote(cpu, va, p, base[way]);
        return 0;
    }
    cost::CacheEvents e;
    uint32_t &line = cost::detail::allocate(s, g, va, true, e, index);
    cpu->dcacheHint[set] = uint8_t(&line - base);
    e.fills = 1;
    if (cpu->costJitHint) {
        if (e.evicted) cpuPrvHintDrop(cpu, cpuPrvEvictedLine(e.evicted), true);
        cpuPrvHintNote(cpu, va, p, line);
        // A filled line turns its blocks' stores into hits.
        cpuPrvJoinDrop(cpu, va & ~31u);
        cpuPrvJoinDrop(cpu, (va & ~31u) + 16);
    }
    return cpuPrvCacheStall(cpu, core, e, k, cpuPrvCostNow(cpu));
}

// Notes a page for the JIT's lite thunks: its policy (write-allocate as write-back, which only loads use) and
// the access's fixed charge.
static FORCE_INLINE void cpuPrvLitePage(struct ArmCpu *cpu, uint32_t va, cost::Policy p, uint32_t charge, bool write) {
    if (!cpu->costJitHint || charge >= 1024) return;
    const uint32_t policy = p > cost::Policy::writeBack ? uint32_t(cost::Policy::writeBack) : uint32_t(p);
    uint32_t &slot = (write ? cpu->jitHint.page : cpu->jitHint.loadPage)[(va >> 12) & 1023];
    cpu->hintClean = false;
    slot = (va & ~0xfffu) | charge << 2 | policy;
}

// The lite model's charge for a load or store on an SDRAM, SRAM or flash page (cpuSetCostLite). Uncached and
// buffered pages take the access's fixed charge, an uncached flash load with a fixed bus wait on top. Cached
// loads look the line up: a hit costs nothing, a miss takes the next victim and charges the fill and the
// victim's dirty halves written back. Stores on cached pages cost nothing and mark a line they find dirty
// (write-through ones change nothing); only a write-allocate store fills. No write buffer or bus timing.
static void cpuPrvLiteAccess(struct ArmCpu *cpu, uint32_t va, uint8_t info, bool write, cost::Region region) {
    const cost::Core core = cost::Core(cpu->costCore);
    const struct ArmMmu *mmu = cpu->memorySystem.mmu;
    const cost::Policy p = cost::policyOf(core, mmu->transTablPA != MMU_DISABLED_TTP, mmu->dcOn, info & 1, info & 2,
                                          info & 4);
    if (cpu->costJitHint) cpuPrvNoteAccessPolicy(cpu, va, p);
    const cost::CacheCosts &k = cpu->cacheCosts[region == cost::sram ? 1 : region == cost::flash ? 2 : 0];
    uint32_t charge = 0;
    if (!cost::policyCached(p)) {
        charge = write ? (p == cost::Policy::buffered ? 0 : k.uncachedStore)
                       : region == cost::flash ? cpu->liteFlashLoad : k.uncachedLoad;
        cpuPrvLitePage(cpu, va, p, charge, write);
    } else if (write && p == cost::Policy::writeThrough) {
        cpuPrvLitePage(cpu, va, p, 0, true);
    } else {
        cost::DataCacheState &s = cpu->dcache;
        const cost::CacheGeometry &g = cost::cacheGeometry(core);
        const unsigned set = (va >> 5) & ((1u << g.setBits) - 1);
        uint32_t *base = s.line + set * g.ways, *line = &base[cpu->dcacheHint[set] & (g.ways - 1)];
        if (!cpuPrvLineMatches(*line, va)) {
            auto *index = cpuPrvCacheIndex(cpu);
            const int way = cost::detail::findWay(s, g, va, index);
            if (way >= 0) {
                cpu->dcacheHint[set] = uint8_t(way);
                line = &base[way];
            } else if (write && p != cost::Policy::writeBackAllocate) {
                line = nullptr;
            } else {
                cost::CacheEvents e;
                line = &cost::detail::allocate(s, g, va, true, e, index);
                cpu->dcacheHint[set] = uint8_t(line - base);
                charge = k.fill + e.writebacks * k.writeback;
                if (cpu->costJitHint && e.evicted) cpuPrvHintDrop(cpu, cpuPrvEvictedLine(e.evicted), true);
            }
        }
        if (line) {
            if (write) *line |= (va & 16) ? cost::kLineDirtyHigh : cost::kLineDirtyLow;
            if (cpu->costJitHint) cpuPrvHintNote(cpu, va, p, *line);
        }
        if (!write || p != cost::Policy::writeBackAllocate) cpuPrvLitePage(cpu, va, p, 0, write);
    }
    if (!cpu->modePace) cpu->jitHint.pending += charge;
}

// One load or store's charge: the data cache model's for SDRAM, SRAM and flash, the region charge for the
// rest. info is the page's (cpuPrvCostInfo). Only inside a batch: accesses from outside one (host reads,
// injected call setup) neither change the model nor charge. PACE's accesses change it without a charge,
// as its op cost covers them.
__attribute__((noinline)) void cpuPrvCostAccess(struct ArmCpu *cpu, uint32_t va, uint8_t info, bool write) {
    if (!cpu->cyclesInProgress) {
        cpu->costLastPage = ~0u;
        return;
    }
    const cost::Region region = cost::Region(info >> 4);
    const cost::Core core = cost::Core(cpu->costCore);
    uint32_t charge;
    if (!cost::regionCached(region)) {
        charge = cpu->regionCharge[region][write];
        cpu->costLastPage = ~0u;
    } else if (cpu->costLite) {
        cpuPrvLiteAccess(cpu, va, info, write, region);
        return;
    } else {
        const struct ArmMmu *mmu = cpu->memorySystem.mmu;
        const cost::Policy p = cost::policyOf(core, mmu->transTablPA != MMU_DISABLED_TTP, mmu->dcOn, info & 1,
                                              info & 2, info & 4);
        if (cpu->costJitHint) cpuPrvNoteAccessPolicy(cpu, va, p);
        // A load hit or write-back store hit leaves the bus and write buffer alone.
        if (cost::policyCached(p) && (!write || p >= cost::Policy::writeBack)) {
            uint32_t &line = cpuPrvHintedLine(cpu, core, va);
            if (cpuPrvLineMatches(line, va)) {
                if (write) line |= (va & 16) ? cost::kLineDirtyHigh : cost::kLineDirtyLow;
                if (cpu->costJitHint) cpuPrvHintNote(cpu, va, p, line);
                return;
            }
        }
        // Everything but a write-allocate store miss takes a shorter path that gives the same results.
        const cost::CacheCosts &k = cpu->cacheCosts[region == cost::sram ? 1 : region == cost::flash ? 2 : 0];
        if (!cost::policyCached(p)) {
            if (write && p == cost::Policy::buffered) charge = cpuPrvBufferedStore(cpu, core, va, p, k.buffered);
            else
                charge = cost::fillStall(cpu->dcache.busFreeAt, cpuPrvCostNow(cpu),
                                         write ? k.uncachedStore : k.uncachedLoad);
            if (!cpu->modePace) cpu->jitHint.pending += charge;
            return;
        }
        if (!write || p != cost::Policy::writeBackAllocate) {
            charge = write ? cpuPrvBufferedStore(cpu, core, va, p, k.buffered) : cpuPrvCachedLoad(cpu, core, va, p, k);
            if (!cpu->modePace) cpu->jitHint.pending += charge;
            return;
        }
        const uint64_t now = cpuPrvCostNow(cpu);
        const cost::CacheEvents e = cost::dataCacheAccessHinted(cpu->dcache, core, va, p, write, now, cpu->dcacheHint,
                                                                 true, cpuPrvCacheIndex(cpu));
        if (cpu->costJitHint) {
            if (e.evicted) cpuPrvHintDrop(cpu, cpuPrvEvictedLine(e.evicted), true);
            if (cost::policyCached(p)) {
                const uint32_t line = cpuPrvHintedLine(cpu, core, va);
                if (cpuPrvLineMatches(line, va)) cpuPrvHintNote(cpu, va, p, line);
            }
            // A filled line turns its blocks' stores into hits.
            if (e.fills) {
                cpuPrvJoinDrop(cpu, va & ~31u);
                cpuPrvJoinDrop(cpu, (va & ~31u) + 16);
            }
        }
        // Stores that go to the write buffer: buffered and write-through pages, and write-back ones that
        // missed without allocating.
        const bool buffer = cpu->costJitHint && write &&
                            (p == cost::Policy::buffered || p == cost::Policy::writeThrough ||
                             (p == cost::Policy::writeBack && !e.hits));
        if (!(e.fills | e.writebacks | e.buffered | e.uncachedLoads | e.uncachedStores)) {
            if (buffer) cpuPrvJoinNote(cpu, core, va & ~15u, false);
            return;
        }
        charge = cpuPrvCacheStall(cpu, core, e, k, now);
        if (buffer) cpuPrvJoinNote(cpu, core, va & ~15u, e.buffered);
    }
    if (!cpu->modePace) cpu->jitHint.pending += charge;
}

// The ARM710T's charge for a fetch, load or store at va: cacheable with the page's C (info bit 0) and the
// control register's C, bufferable with B (bit 1) and W. Only inside a batch, as cpuPrvCostAccess.
__attribute__((noinline)) void cpuPrvArm710CostAccess(struct ArmCpu *cpu, uint32_t va, uint8_t info, bool write) {
    if (!cpu->cyclesInProgress) return;
    const uint32_t ctl = *cpu->cp15ControlWord;
    const uint64_t now = cpu->costClock + *cpu->cyclesInProgress + cpu->jitHint.pending;
    cpu->jitHint.pending += write ? cpu->arm710Cache.write((ctl & 8) && (info & 2), now, cost::kArm710Charges)
                                  : cpu->arm710Cache.read(va, (ctl & 4) && (info & 1), now, cost::kArm710Charges);
}

void cpuSa1100BusCharge(ArmCpu* cpu, Sa1100Bus op) {
    if (!cpu->ic->costOn || !cpu->costMemoryAsked || !cpu->cyclesInProgress) return;
    const uint64_t now = cpu->costClock + *cpu->cyclesInProgress + cpu->jitHint.pending;
    cpu->jitHint.pending += cpu->sa1100WriteBuffer.charge(op, now);
    if (op == Sa1100Bus::read || op == Sa1100Bus::fill) cpu->sa1100FullClock = cpu->sa1100ClockSwitch;
}

uint32_t cpuSa1100FetchClocks(const ArmCpu* cpu) {
    return cpu->model == ArmCpuModel::sa1100 && cpu->ic->costOn && cpu->costMemoryAsked
        ? Sa1100WriteBuffer::firstWord : 0;
}

uint32_t cpuSa1100JitIssueScale(const ArmCpu* cpu) {
    if (cpu->model != ArmCpuModel::sa1100 || !cpu->ic->costOn) return 1;
    return (cpu->costMemoryAsked ? cpu->sa1100ClockSwitch : cpu->sa1100FullClock) ? 1 : 2;
}

void cpuSa1100SetClockSwitch(ArmCpu* cpu, bool enabled) {
#ifdef FROND_DYNARMIC
    if (cpu->jit && cpu->sa1100ClockSwitch != enabled) jitClear(cpu->jit);
#endif
    cpu->sa1100ClockSwitch = enabled;
    if (enabled) cpu->sa1100FullClock = true;
}

void cpuSa1100EnableZeroBankBurst(ArmCpu* cpu) {
    if (cpu->model == ArmCpuModel::sa1100) cpu->arm920DataCache->sa1100BurstZeroBank = true;
}

void cpuSa1100SetReadBufferActive(ArmCpu* cpu, bool active) {
    cpu->sa1100ReadBufferActive = active;
}

void cpuSa1100SetCfRead(ArmCpu* cpu, Sa1100ReadCf read, void* context) {
    cpu->sa1100ReadCf = read;
    cpu->sa1100CfContext = context;
}

bool cpuSa1100ChargeReadOnlyPoll(ArmCpu* cpu, uint64_t clocks) {
    if (cpu->model != ArmCpuModel::sa1100 || !cpuArm920StepSkipAllowed(cpu) || cpu->T ||
        (cpu->waitingIrqs && !cpu->I) || (cpu->waitingFiqs && !cpu->F) ||
        patchDispatchTailpatchPending(cpu->patchDispatch) || cpu->sa1100ReadBufferActive ||
        cpu->sa1100FullClock != cpu->sa1100ClockSwitch ||
        cpu->sa1100WriteBuffer.drainedAt(cpu->costClock) != cpu->costClock)
        return false;
    cpu->costClock += clocks;
    return true;
}

static void cpuPrvArm710Fetched(void *ctx, uint32_t va, bool cacheable) {
    cpuPrvArm710CostAccess((struct ArmCpu *)ctx, va, cacheable ? 1 : 0, false);
}

// The most one interpreted instruction can charge, memory included.
static uint32_t cpuPrvMaxInstructionCharge(const struct ArmCpu *cpu) {
    if (!cpu || !cpu->ic->costOn) return 1;
    const cost::Core core = cost::Core(cpu->costCore);
    uint32_t most = cost::maxInstructionCost(core);
    if (cpu->costMemory) {
        // One access books at most a fill behind two dirty halves and a buffered store, or one uncached
        // access, or one region charge; the first can also wait for a full write buffer. An LDM or STM
        // makes at most 16 accesses. A peephole charges its whole routine, which this doesn't bound: the
        // memcpy peephole's charge grows with its size.
        uint32_t access = 0, drain = 0;
        for (const cost::CacheCosts &k : cpu->cacheCosts) {
            const uint32_t cached = k.fill + 2 * k.writeback + k.buffered;
            const uint32_t uncached = k.uncachedLoad > k.uncachedStore ? k.uncachedLoad : k.uncachedStore;
            access = std::max({access, cached, uncached});
            drain = std::max({drain, k.writeback, k.buffered});
        }
        for (const auto &r : cpu->regionCharge) access = std::max({access, r[0], r[1]});
        most += cost::writeBufferDepth(core) * drain + 16 * access;
    }
    if (cpu->arm710Cost) {
        // The fetch and up to 16 data accesses, each behind a full write buffer.
        const cost::Arm710Charges &k = cost::kArm710Charges;
        const uint32_t access = std::max({k.fill, k.uncachedLoad, k.store});
        most += 17 * (access + cost::Arm710Cache::kBuffer * k.store);
    }
    return most;
}

// A batch stops once its count reaches the budget, so it passes it by at most the largest single charge
// - 1: an interpreted instruction or a PACE op.
uint32_t cpuMaxOvershootCycles(const struct ArmCpu *cpu) {
    if (cpu && cpu->model == ArmCpuModel::cortexA8) return 0;
    const uint32_t instruction = cpuPrvMaxInstructionCharge(cpu);
    const uint32_t pace = cpu ? cpu->paceCost : 20;
    const uint32_t interpreter = std::max(instruction, pace) - 1;
#ifdef FROND_DYNARMIC
    if (cpu && cpu->jit) {
        // cpuPrvCycleJit: a run passes its budget by at most L x the largest cost - 1 (every link
        // checks, no block is longer than L instructions, a Thumb pair counting one and costing
        // less than the largest), then a run that stopped for the interpreter runs one more
        // instruction before the budget check. With memory charges (Fast at Original) a block's
        // accesses are charged as they happen and end the run at the next link once they pass what
        // was left, so the largest cost takes the memory charge too.
        const uint32_t l = jitMaxUnchecked(cpu->jit);
        if (!l) return UINT32_MAX;
        const uint32_t most = cpu->costMemory ? instruction
                              : cpu->ic->costOn ? cost::maxInstructionCost(cost::Core(cpu->costCore)) : 1;
        return std::max(l * most - 1 + instruction, interpreter);
    }
#endif
    return interpreter;
}

bool cpuJitCostCore(const struct ArmCpu *cpu, uint8_t *core) {
    *core = cpu->costCore;
    return cpu->ic->costOn;
}

void cpuSetCostClocks(struct ArmCpu *cpu, uint32_t coreKHz, uint32_t busKHz, uint32_t memoryKHz) {
    const cost::Clocks c = {coreKHz, busKHz, memoryKHz};
    const cost::Core core = cost::Core(cpu->costCore);
    cpu->costClocks = c;
    for (unsigned r = 0; r < cost::regionCount; r++)
        for (unsigned w = 0; w < 2; w++) cpu->regionCharge[r][w] = cost::regionCost(core, cost::Region(r), w, c);
    cpu->cacheCosts[0] = cost::cacheCosts(core, cost::sdram, c, cpu->costSdram16);
    cpu->cacheCosts[1] = cost::cacheCosts(core, cost::sram, c);
    cpu->cacheCosts[2] = cost::cacheCosts(core, cost::flash, c);
    cpu->liteFlashLoad = cpu->cacheCosts[2].uncachedLoad + cost::liteFlashLoadWait(c);
    // The store thunk's pages hold the drains.
    if (cpu->costJitHint) cpuPrvHintPagesClear(cpu);
}

void cpuSetCostSdramWidth(struct ArmCpu *cpu, bool sdram16) {
    if (cpu->costSdram16 == sdram16) return;
    cpu->costSdram16 = sdram16;
    cpuSetCostClocks(cpu, cpu->costClocks.core, cpu->costClocks.bus, cpu->costClocks.memory);
}

// Exact always charges the data cache and region model. Fast charges it only at Original
// (cpuSetJitMemoryCost), from its memory callbacks and in the instructions it interprets alike;
// Uncapped Fast charges the table only.
static bool cpuPrvCostMemory(const struct ArmCpu *cpu) {
    bool fast = false;
#ifdef FROND_DYNARMIC
    fast = cpu->jit && !cpu->jitLoopOnly;
#endif
    return cpu->ic->costOn && cpu->costMemoryAsked && (!fast || cpu->costJitMemory) &&
           cpu->memorySystemKind == ARM_MEMORY_SYSTEM_MMU && !cpuModelHasSplitCache(cpu->model) &&
           !cpuModelIsArm710(cpu->model);
}

// Works out costMemory and costJitHint; the hint starts empty whenever it starts being kept.
static void cpuPrvSetCostMemory(struct ArmCpu *cpu) {
    cpu->costMemory = cpuPrvCostMemory(cpu);
    // The ARM710T's cache charges are Exact's (the cost model on); its Fast engine counts instructions.
    const bool arm710 = cpuModelIsArm710(cpu->model) && cpu->ic->costOn && cpu->costMemoryAsked;
    if (arm710 && !cpu->arm710Cost) cpu->arm710Cache.reset();
    cpu->arm710Cost = arm710;
    icacheSetArm710FetchHook(cpu->ic, arm710 ? cpuPrvArm710Fetched : nullptr, cpu);
    bool fast = false;
#ifdef FROND_DYNARMIC
    fast = cpu->jit && !cpu->jitLoopOnly;
#endif
    // Not on the PXA310: its generated code has no hint check, so every access goes to the callbacks.
    const bool hint = cpu->costMemory && fast && cpu->model != ArmCpuModel::pxa310;
    const cost::Core core = cost::Core(cpu->costCore);
    const bool lite = cpu->costMemory && cpu->costLiteAsked && (fast || cpu->costLiteExact) &&
                      (core == cost::Core::pxa25x || core == cost::Core::pxa27x);
    // The hint's entries mean the same in both models, but the full model's store pages and joins don't.
    if (hint && (!cpu->costJitHint || lite != cpu->costLite)) cpuPrvHintClear(cpu);
    cpu->costJitHint = hint;
    cpu->costLite = lite;
    cpu->jitHint.lite = lite && hint;
    if (lite) {
        cpu->jitHint.state = &cpu->dcache;
        cpu->jitHint.index = cpuPrvCacheIndex(cpu);
    }
}

void cpuSetCostLite(struct ArmCpu *cpu, bool on, bool exactToo) {
    cpu->costLiteAsked = on;
    cpu->costLiteExact = on && exactToo;
    cpuPrvSetCostMemory(cpu);
}

bool cpuJitCostLite(const struct ArmCpu *cpu) { return cpu->costLite; }

bool cpuCostLiteAllowed() {
    static const bool allowed = [] {
        const char *v = getenv("FROND_PXA_LITE");
        return !(v && !strcmp(v, "0"));
    }();
    return allowed;
}

static void cpuPrvResetDataCache(struct ArmCpu* cpu) {
    cost::dataCacheReset(cpu->dcache, cost::Core(cpu->costCore), cpuPrvCacheIndex(cpu));
    cpu->arm710Cache.reset();
    cpu->sa1100WriteBuffer = {};
    std::memset(cpu->dcacheHint, 0, sizeof(cpu->dcacheHint));
}

void cpuSetJitMemoryCost(struct ArmCpu *cpu, bool on) {
    cpu->costJitMemory = on;
    const bool was = cpu->costMemory;
    cpuPrvSetCostMemory(cpu);
    if (cpu->costMemory && !was) {
        // The model wasn't kept while off: it starts empty.
        cpuPrvResetDataCache(cpu);
        cpuCostHintClear(cpu);
    }
}

bool cpuJitMemoryCost(const struct ArmCpu *cpu) { return cpu->costMemory; }

uint32_t cpuJitTakePendingCharge(struct ArmCpu *cpu) { return std::exchange(cpu->jitHint.pending, 0); }

uint32_t *cpuJitPendingChargeSlot(struct ArmCpu *cpu) { return &cpu->jitHint.pending; }

void cpuSetCostModel(struct ArmCpu *cpu, bool on, uint8_t core, bool memory) {
    cpu->costCore = core;
    cpu->costMemoryAsked = memory;
    cpu->paceCost = on ? cost::paceOpCost(cost::Core(core)) : 20;
    icacheSetCost(cpu->ic, on, core);
    cpuPrvSetCostMemory(cpu);
    cpuPrvResetDataCache(cpu);
    cpuCostHintClear(cpu);
    cpu->costClock = 0;
    cpu->jitHint.pending = 0;
    cpuSetCostClocks(cpu, cpu->costClocks.core, cpu->costClocks.bus, cpu->costClocks.memory);
}

void cpuArm710CacheInvalidate(struct ArmCpu *cpu) {
    if (cpu->arm710Cost) cpu->arm710Cache.invalidate();
}

void cpuCostCacheOp(struct ArmCpu *cpu, uint32_t crm, uint32_t op2, uint32_t va) {
    if (!cpu->costMemory) return;
    const cost::Core core = cost::Core(cpu->costCore);
    auto index = cpuPrvCacheIndex(cpu);
    cost::CacheEvents e;
    if ((crm == 7 || crm == 6) && op2 == 0) cost::dataCacheInvalidateAll(cpu->dcache, index);
    else if (crm == 6 && op2 == 1) e = cost::dataCacheLineOp(cpu->dcache, core, va, false, true, index);
    else if (crm == 10 && op2 == 1) e = cost::dataCacheLineOp(cpu->dcache, core, va, true, false, index);
    else if (crm == 14 && op2 == 1) e = cost::dataCacheLineOp(cpu->dcache, core, va, true, true, index);
    else if (crm == 2 && op2 == 5) e = cost::dataCacheAllocateLine(cpu->dcache, core, va, index);
    else if (crm == 10 && op2 == 4) cost::dataCacheDrain(cpu->dcache);
    else return;
    // The hint drops what the model lost: every line, the line, its dirty halves or the replaced line.
    // Join entries go with a drain (every slot emptied) and with the line an allocate takes.
    if (cpu->costJitHint) {
        if (op2 == 0) cpuPrvHintClear(cpu);
        else if (crm == 6 || crm == 14) cpuPrvHintDrop(cpu, va & ~31u, true);
        else if (crm == 10 && op2 == 1) cpuPrvHintDrop(cpu, va & ~31u, false);
        else if (crm == 10 && op2 == 4) cpuPrvJoinClear(cpu);
        else if (crm == 2 && op2 == 5) {
            if (e.evicted) cpuPrvHintDrop(cpu, cpuPrvEvictedLine(e.evicted), true);
            cpuPrvJoinDrop(cpu, va & ~31u);
            cpuPrvJoinDrop(cpu, (va & ~31u) + 16);
        }
    }
    // A clean's write-backs go on the bus and are charged to the MCR, inside a batch. The lite model charges
    // each half's write-back time.
    if (e.writebacks && cpu->cyclesInProgress && cpu->costLite) {
        cpu->jitHint.pending += e.writebacks * cpu->cacheCosts[0].writeback;
    } else if (e.writebacks && cpu->cyclesInProgress) {
        const uint64_t now = cpu->costClock + cpuCyclesInProgress(cpu);
        cpu->jitHint.pending += cpuPrvCacheStall(cpu, core, e, cpu->cacheCosts[0], now);
    }
}

template <typename T>
void cpuCostSave(const struct ArmCpu *cpu, T &savestate) {
    if (!cpu->costMemory) return;
    // Version 2 adds the write buffer slots.
    auto chunk = savestate.GetChunk(ChunkType::costDataCache, 2);
    if (!chunk) ERR("unable to allocate chunk");
    uint8_t bytes[cost::kDataCacheSaveBytes];
    cost::dataCacheSaveBytes(cpu->dcache, bytes);
    SaveChunkHelper helper(*chunk);
    helper.Do64(cpu->costClock).DoBuffer(bytes, sizeof(bytes));
}

// A session without the section starts with an empty cache: the first accesses miss.
template <typename T>
void cpuCostLoad(struct ArmCpu *cpu, T &loader) {
    cpuPrvResetDataCache(cpu);
    cpuCostHintClear(cpu);  // refilled from the loaded model by the accesses that follow
    cpu->costClock = 0;
    cpu->jitHint.pending = 0;
    if (!cpu->costMemory || !loader.HasChunk(ChunkType::costDataCache)) return;
    uint32_t version = 0;
    auto chunk = loader.GetChunkOrFail(ChunkType::costDataCache, 2, "data cache cost model", version);
    if (!chunk) return;
    uint8_t bytes[cost::kDataCacheSaveBytes];
    uint64_t clock = 0;
    LoadChunkHelper helper(*chunk);
    helper.Do64(clock).DoBuffer(bytes, version >= 2 ? cost::kDataCacheSaveBytes : cost::kDataCacheSaveBytesV1);
    if (chunk->HasError()) {
        loader.NotifyError();
        return;
    }
    cost::dataCacheLoadBytes(cpu->dcache, bytes, version);
    if (auto* index = cpuPrvCacheIndex(cpu)) index->rebuild(cpu->dcache, cost::Core(cpu->costCore));
    cpu->costClock = clock;
}

template void cpuCostSave<Savestate<ChunkType>>(const struct ArmCpu *cpu, Savestate<ChunkType> &savestate);
template void cpuCostSave<SavestateProbe<ChunkType>>(const struct ArmCpu *cpu,
                                                     SavestateProbe<ChunkType> &savestate);
template void cpuCostLoad<SavestateLoader<ChunkType>>(struct ArmCpu *cpu, SavestateLoader<ChunkType> &loader);
