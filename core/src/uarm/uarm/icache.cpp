//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "icache_internal.h"
#include "MMU_internal.h"

#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <new>

#include "CPU.h"
#include "CPEndian.h"
#include "arm926_jit_fetch.h"
#include "arm920_state.h"
#include "sa1100_cost.h"
#include "cputil.h"
#include "mem_internal.h"
#include "xscale_cost.h"

void icacheConfigureSa1100(struct icache* ic, ArmCpu* cpu) {
    ic->sa1100Cpu = cpu;
    ic->sa1100HasLines = false;
    ic->sa1100Late = false;
    std::memset(ic->sa1100Victim, 0, sizeof(ic->sa1100Victim));
}

void icacheConfigureArm920(struct icache* ic) {
    ic->arm920 = true;
    ic->arm920Enabled = false;
    ic->arm920RoundRobin = false;
    ic->arm920Random = 1;
    ic->arm920ContinuationCount = 0;
    std::memset(ic->arm920Victim, 0, sizeof(ic->arm920Victim));
}

void icacheConfigureArm926(struct icache* ic) {
    icacheConfigureArm920(ic);
    ic->arm926 = true;
}

void icacheConfigureArm710(struct icache* ic) {
    ic->arm710 = true;
    ic->arm920ContinuationCount = 0;
}

void icacheSetArm710FetchHook(struct icache* ic, void (*hook)(void*, uint32_t, bool), void* ctx) {
    ic->arm710FetchHook = hook;
    ic->arm710FetchHookCtx = ctx;
}

template <bool cacheWithMmuOff>
static FORCE_INLINE bool icachePrvTranslateV4T(struct icache* ic, uint32_t va, bool privileged,
                                               uint_fast8_t* fsr, uint32_t& pa, bool& cacheable) {
    ArmMmu* const mmu = ic->memorySystem.mmu;
    auto& memo = ic->armV4Translation;
    if (memo.valid && memo.page == va >> 12 && memo.privileged == privileged && memo.tlbWrites == mmu->tlbWrites &&
        memo.permGen == ic->permGen && memo.ttp == mmu->transTablPA) {
        pa = (memo.paPage << 12) | (va & 0xfff);
        cacheable = memo.cacheable;
        return true;
    }
    auto& earlier = ic->armV4Translations[(va >> 12) & 15];
    if (earlier.valid && earlier.page == va >> 12 && earlier.privileged == privileged &&
        earlier.tlbWrites == mmu->tlbWrites && earlier.permGen == ic->permGen && earlier.ttp == mmu->transTablPA) {
        memo = {earlier.page, earlier.paPage, earlier.tlbWrites, earlier.permGen, earlier.ttp, earlier.privileged,
                earlier.cacheable, true};
        pa = (memo.paPage << 12) | (va & 0xfff);
        cacheable = memo.cacheable;
        return true;
    }
    const auto r = mmuTranslate(mmu, va, privileged, false);
    if (!MMU_TRANSLATE_RESULT_OK(r)) {
        *fsr = MMU_TRANSLATE_RESULT_FSR(r);
        return false;
    }
    pa = MMU_TRANSLATE_RESULT_PA(r);
    cacheable = mmuIsOn(mmu) ? MMU_TRANSLATE_RESULT_CACHEABLE(r) : cacheWithMmuOff;
    memo.valid = mmu->transTablPA != MMU_DISABLED_TTP && mmu->tlb[va >> 12].gen == mmu->gen;
    if (memo.valid) {
        memo = {va >> 12, pa >> 12, mmu->tlbWrites, ic->permGen, mmu->transTablPA, privileged, cacheable, true};
        earlier = {memo.page, memo.paPage, memo.tlbWrites, memo.permGen, memo.ttp, privileged, cacheable, true};
    }
    return true;
}

// One ARM710T fetch from memory through the MMU. *cacheable is the cost model's view (MMU on and C set).
static bool icachePrvArm710Word(struct icache* ic, uint32_t va, unsigned size, bool privileged, uint_fast8_t* fsr,
                                uint32_t* word, bool* cacheable) {
    uint32_t pa;
    if (!icachePrvTranslateV4T<false>(ic, va, privileged, fsr, pa, *cacheable)) return false;
    if (size == 2) {
        uint16_t halfword;
        if (memInstructionFetch<2>(ic->mem, pa, &halfword)) {
            *word = halfword;
            return true;
        }
    } else if (memInstructionFetch<4>(ic->mem, pa, word)) return true;
    *fsr = 8;  // External abort on an instruction access.
    return false;
}

void icacheArm710PrepareMmuSwitch(struct icache* ic, uint32_t nextPc, bool privileged) {
    uint32_t words[2]{};
    uint8_t faults[2]{};
    unsigned count = 0;
    while (count < 2) {
        uint_fast8_t fsr = 0;
        bool cacheable;
        const bool ok = icachePrvArm710Word(ic, nextPc + count * 4, 4, privileged, &fsr, words + count, &cacheable);
        if (ok && ic->arm710FetchHook) ic->arm710FetchHook(ic->arm710FetchHookCtx, nextPc + count * 4, cacheable);
        faults[count] = ok ? 0 : fsr;
        ++count;
        if (!ok) break;
    }
    ic->arm920ContinuationPc = nextPc;
    std::memcpy(ic->arm920Continuation, words, count * sizeof(uint32_t));
    std::memcpy(ic->arm920ContinuationFault, faults, count);
    ic->arm920ContinuationCount = count;
}

// Drops every line of the decode cache, which only the ARM920T Fast engine fills for this CPU.
static void icachePrvArm920DropDecoded(struct icache* ic) {
    if (++ic->revision == 0) {
        ic->revision = 1;
        for (auto& line : ic->cache) line.revision = 0;
    }
}

void icacheArm920DropDecoded(struct icache* ic) { icachePrvArm920DropDecoded(ic); }

void icacheSetFcsePid(struct icache* ic, const uint32_t* pid) { ic->fcsePid = pid; }

void icacheArm920SetLeanWord(struct icache* ic, bool (*word)(void*, uint32_t, unsigned, bool, uint32_t*), void* ctx) {
    ic->arm920LeanWord = word;
    ic->arm920LeanWordCtx = ctx;
}

void icacheArm920Control(struct icache* ic, bool enabled, bool roundRobin) {
    if (ic->arm920Enabled != enabled) {
        // Fast fills decode lines only while the I-cache is on; with it off, fetches read memory each time.
        icachePrvArm920DropDecoded(ic);
        ic->epoch++;
#ifdef FROND_DYNARMIC
        if (ic->invalHook) ic->invalHook(ic->invalHookCtx, 0, 0, false);
#endif
    }
    ic->arm920Enabled = enabled;
    ic->arm920RoundRobin = roundRobin;
}

template <bool arm926>
static FORCE_INLINE icache::Arm920Line* icachePrvInstallV4Line(struct icache* ic, uint32_t va,
                                                            const uint32_t* words) {
    constexpr unsigned ways = arm926 ? 4 : 64;
    const unsigned set = armCacheSet<arm926>(va), wayBase = armCacheWayBase<arm926>(set);
    auto* tags = ic->arm920Tags[set & 7] + wayBase;
    auto* lines = ic->arm920Lines[set & 7] + wayBase;
    auto& last = ic->arm920Recent[set];
    auto& hint = ic->arm920Hint[(va >> 5) & 2047];
    unsigned victim;
    if (ic->sa1100Cpu) {
        ic->sa1100HasLines = true;
        // Put each pair of StrongARM's 32-way sets in one 64-way ARM920T set.
        const unsigned sa1100Set = (va >> 5) & 15;
        victim = (ic->sa1100Victim[sa1100Set]++ & 31) | ((sa1100Set & 8) << 2);
        cpuSa1100BusCharge(ic->sa1100Cpu, Sa1100Bus::fill);
    } else if (ic->arm920RoundRobin) victim = ic->arm920Victim[set]++ & (ways - 1);
    else {
        // A repeatable pseudo-random victim, without a claim about hardware cycle timing.
        ic->arm920Random = ic->arm920Random * 1664525u + 1013904223u;
        victim = (ic->arm920Random >> 24) & (ways - 1);
    }
    auto& line = lines[victim];
#ifdef FROND_DYNARMIC
    if (line.valid && ic->invalHook) ic->invalHook(ic->invalHookCtx, line.base, 32, true);
#endif
    line.base = maskLine(va);
    std::memcpy(line.words, words, sizeof(line.words));
    line.valid = true;
    tags[victim] = line.base;
    ic->arm920Filled[set & 7] |= uint64_t(1) << (wayBase + victim);
    line.armDecoded = 0;
    line.armNote[0] = line.armNote[1] = line.armNote[2] = 0;
    line.arm926Quiet = 0;
    line.thumbDecoded = 0;
    line.arm926JitSlots = 0;
    last = uint8_t(victim);
    hint = uint8_t(victim);
    ic->epoch++;
    return &line;
}

// *from is the line the word was read from, or null when it came from elsewhere (prefetch with no line,
// continuation, lean word, uncached read).
template <bool arm926 = false>
static FORCE_INLINE bool icachePrvArm920Fetch(struct icache* ic, uint32_t va, unsigned size, bool privileged,
                                              uint_fast8_t* fsr, uint32_t* word, icache::Arm920Line** from) {
    *from = nullptr;
    if ((size != 2 && size != 4) || (va & (size - 1))) {
        *fsr = 3;
        return false;
    }
    if (ic->arm920Prefetched) {
        ic->arm920Prefetched = false;
        if (va == ic->arm920PrefetchVa && size == ic->arm920PrefetchSize && privileged == ic->arm920PrefetchPrivileged) {
            *word = ic->arm920PrefetchWord;
            *from = ic->arm920PrefetchLine;
            return true;
        }
    }
    const auto extract = [=](uint32_t value) {
        return size == 2 ? (value >> ((va & 2) * 8)) & 0xffff : value;
    };
    if (ic->arm920ContinuationCount && (va & ~3u) == ic->arm920ContinuationPc) {
        if (ic->arm920ContinuationFault[0]) {
            *fsr = ic->arm920ContinuationFault[0];
            return false;
        }
        *word = extract(ic->arm920Continuation[0]);
        return true;
    }
    // FCSE: the continuation above holds the VAs that followed an MMU switch; everything below is by MVA.
    if (va < 0x02000000u && ic->fcsePid) va |= *ic->fcsePid;
    if (ic->arm920LeanWord && ic->arm920LeanWord(ic->arm920LeanWordCtx, va, size, privileged, word)) return true;
    uint32_t pa;
    bool cacheable;
    if (!icachePrvTranslateV4T<true>(ic, va, privileged, fsr, pa, cacheable)) return false;
    const bool cached = ic->arm920Enabled && !ic->arm920LeanWord && cacheable;
    if (__builtin_expect(ic->sa1100Late, 0)) cpuSa1100LateStepFetch(ic->sa1100Cpu, va, pa, ic->arm920Enabled && cacheable);
    const auto fetchUncached = [&] {
        if (ic->sa1100Cpu) cpuSa1100BusCharge(ic->sa1100Cpu, Sa1100Bus::read);
        if (size == 2) {
            uint16_t halfword;
            if (memInstructionFetch<2>(ic->mem, pa, &halfword)) {
                *word = halfword;
                return true;
            }
        } else if (memInstructionFetch<4>(ic->mem, pa, word)) return true;
        *fsr = 8;  // External abort on an instruction access.
        return false;
    };
    if (!cached && !ic->sa1100HasLines) return fetchUncached();
    constexpr unsigned ways = arm926 ? 4 : 64;
    const unsigned set = armCacheSet<arm926>(va);
    const unsigned wayBase = armCacheWayBase<arm926>(set);
    auto* tags = ic->arm920Tags[set & 7] + wayBase;
    auto* lines = ic->arm920Lines[set & 7] + wayBase;
    auto& last = ic->arm920Recent[set];
    auto& hint = ic->arm920Hint[(va >> 5) & 2047];
    const uint32_t base = maskLine(va);
    unsigned index = last & (ways - 1);
    const bool recentHit = tags[index] == base;
    if (!recentHit) {
        index = hint & (ways - 1);
        if (tags[index] != base) {
            if constexpr (arm926) index = arm926FindTag(tags, base);
            else index = arm920FindTag(tags, base);
        }
    }
    if (index < ways) {
        auto& line = lines[index];
        if (!recentHit) last = hint = uint8_t(index);
        *word = extract(line.words[(va & 31) / 4]);
        *from = &line;
        return true;
    }
    if (!cached) return fetchUncached();
    uint32_t words[8];
    const uint32_t basePa = maskLine(pa);
    uint64_t burst[4];
    if (ic->sa1100Cpu && memCacheBurst(ic->mem, basePa, sizeof burst, false) &&
        memInstructionFetch<32>(ic->mem, basePa, burst)) {
        for (unsigned i = 0; i < 4; ++i) {
            words[2 * i] = uint32_t(burst[i]);
            words[2 * i + 1] = uint32_t(burst[i] >> 32);
        }
    } else {
        for (unsigned i = 0; i < 8; ++i) {
            if (!memInstructionFetch<4>(ic->mem, basePa + i * 4, words + i)) {
                *fsr = 8;
                return false;
            }
        }
    }
    *from = icachePrvInstallV4Line<arm926>(ic, va, words);
    *word = extract(words[(va & 31) / 4]);
    return true;
}

void icacheArm926PrefetchLine(struct icache* ic, uint32_t mva) {
    if (!ic->arm920Enabled || ic->arm920LeanWord) return;
    mva = maskLine(mva);
    uint_fast8_t fsr = 0;
    uint32_t pa;
    bool cacheable;
    if (!icachePrvTranslateV4T<true>(ic, mva, true, &fsr, pa, cacheable) ||
        !cacheable || !memIsBufferRange(ic->mem, pa, 32, false))
        return;
    const unsigned set = armCacheSet<true>(mva);
    const auto* tags = ic->arm920Tags[set & 7] + armCacheWayBase<true>(set);
    if (arm926FindTag(tags, mva) != 4) return;
    uint32_t words[8];
    for (unsigned i = 0; i < 8; ++i)
        if (!memInstructionFetch<4>(ic->mem, pa + i * 4, words + i)) return;
    icachePrvInstallV4Line<true>(ic, mva, words);
}

// The JIT only refills from a live, cacheable RAM mapping at the instruction it has reached.
const uint32_t* icacheArm926JitFetchLine(struct icache* ic, uint32_t va, bool privileged, bool& filled) {
    filled = false;
    if ((va & 3) || !ic->arm926 || !ic->arm920Enabled || ic->arm920Prefetched ||
        ic->arm920ContinuationCount || ic->arm920LeanWord || ic->sa1100Cpu)
        return nullptr;
    if (va < 0x02000000u && ic->fcsePid) va |= *ic->fcsePid;
    auto* mmu = ic->memorySystem.mmu;
    uint32_t pa = va;
    if (mmu->transTablPA != MMU_DISABLED_TTP) {
        const auto& translation = mmu->tlb[va >> 12];
        if (translation.gen != mmu->gen || !translation.c ||
            !mmuArm926Allows(mmu, translation, privileged, false))
            return nullptr;
        pa = (translation.pa << 12) | (va & 0xfff);
    }
    const unsigned set = armCacheSet<true>(va), base = armCacheWayBase<true>(set);
    const auto* tags = ic->arm920Tags[set & 7] + base;
    const unsigned way = arm926FindTag(tags, maskLine(va));
    if (way != 4) return ic->arm920Lines[set & 7][base + way].words;

    const auto& ram = ic->mem->regions[REGION_RAM];
    const uint32_t paLine = maskLine(pa);
    if (paLine < ram.pa || uint64_t(paLine) + 32 > ram.ub) return nullptr;
    const void* bytes = ramResolveAddress(static_cast<ArmRam*>(ram.uD), paLine, 32);
    if (!bytes) return nullptr;

    uint32_t words[8];
    std::memcpy(words, bytes, sizeof(words));
    for (auto& word : words) word = le32toh(word);
    if (mmu->transTablPA != MMU_DISABLED_TTP) {
        ic->armV4Translation = {va >> 12, pa >> 12, mmu->tlbWrites, ic->permGen, mmu->transTablPA,
                                privileged, true, true};
        ic->armV4Translations[(va >> 12) & 15] =
            {va >> 12, pa >> 12, mmu->tlbWrites, ic->permGen, mmu->transTablPA, privileged, true, true};
    } else {
        ic->armV4Translation.valid = false;
    }
    filled = true;
    return icachePrvInstallV4Line<true>(ic, va, words)->words;
}

bool icacheArm920Fetch(struct icache* ic, uint32_t va, unsigned size, bool privileged,
                       uint_fast8_t* fsr, uint32_t* word) {
    icache::Arm920Line* from;
    if (ic->arm926) return icachePrvArm920Fetch<true>(ic, va, size, privileged, fsr, word, &from);
    return icachePrvArm920Fetch(ic, va, size, privileged, fsr, word, &from);
}

uint_fast8_t icacheArm920FetchFault(struct icache* ic, uint32_t va, unsigned size, bool privileged) {
    if (!ic->arm920LeanWord || ic->arm920Prefetched || ic->arm920ContinuationCount || (size != 2 && size != 4) ||
        (va & (size - 1)))
        return 0;
    if (va < 0x02000000u && ic->fcsePid) va |= *ic->fcsePid;
    // The lean word (cpuPrvLeanStepWord) answers from a decode line held for this mode without a translation.
    const struct icacheline* line = ic->cache + calculateIndex(va);
    if (line->revision == ic->revision && line->tag == calculateTag(va) &&
        line->fetchKey == icacheFetchKey(ic, privileged))
        return 0;
    uint_fast8_t fsr = 0;
    uint32_t pa;
    bool cacheable;
    if (icachePrvTranslateV4T<true>(ic, va, privileged, &fsr, pa, cacheable)) return 0;
    return fsr;
}

bool icacheArm920Prefetch(struct icache* ic, uint32_t va, unsigned size, bool privileged,
                          uint_fast8_t* fsr, uint32_t* word) {
    ic->arm920Prefetched = false;
    if (!icachePrvArm920Fetch(ic, va, size, privileged, fsr, word, &ic->arm920PrefetchLine)) return false;
    ic->arm920Prefetched = true;
    ic->arm920PrefetchDecoded = false;
    ic->arm920PrefetchVa = va;
    ic->arm920PrefetchSize = uint8_t(size);
    ic->arm920PrefetchPrivileged = privileged;
    ic->arm920PrefetchWord = *word;
    return true;
}

void icacheArm920DropPrefetch(struct icache* ic) { ic->arm920Prefetched = false; }

bool icacheArm920Word(struct icache* ic, uint32_t va, bool privileged,
                      uint_fast8_t* fsr, uint32_t* word) {
    return icacheArm920Fetch(ic, va, 4, privileged, fsr, word);
}

void icacheArm920PrepareMmuSwitch(struct icache* ic, uint32_t nextPc, bool privileged) {
    uint32_t words[3]{};
    uint8_t faults[3]{};
    uint_fast8_t fsr = 0;
    unsigned count = 0;
    const unsigned prefetched = ic->sa1100Cpu ? 3 : 2;
    while (count < prefetched) {
        const bool ok = icacheArm920Word(ic, nextPc + count * 4, privileged, &fsr, words + count);
        faults[count] = ok ? 0 : fsr;
        ++count;
        if (!ok) break;
    }
    ic->arm920ContinuationPc = nextPc;
    std::memcpy(ic->arm920Continuation, words, count * sizeof(uint32_t));
    std::memcpy(ic->arm920ContinuationFault, faults, count);
    ic->arm920ContinuationCount = count;
}

bool icacheArm920ContinuationPending(const struct icache* ic) {
    return (ic->arm920 || ic->arm710) && ic->arm920ContinuationCount;
}

void icacheArm920Branch(struct icache* ic) { icacheArm920BranchInline(ic); }

void icacheArm920Capture(const struct icache* ic, Arm920SavedState& s) {
    s.icacheEnabled = ic->arm920Enabled;
    s.icacheRoundRobin = ic->arm920RoundRobin;
    s.continuationPc = ic->arm920ContinuationPc;
    std::memcpy(s.continuation, ic->arm920Continuation, sizeof(s.continuation));
    std::memcpy(s.continuationFault, ic->arm920ContinuationFault, sizeof(s.continuationFault));
    s.continuationCount = ic->arm920ContinuationCount;
    s.icacheRandom = ic->arm920Random;
    std::memcpy(s.icacheVictim, ic->arm920Victim, sizeof(s.icacheVictim));
    for (unsigned segment = 0; segment < 8; ++segment)
        for (unsigned index = 0; index < 64; ++index) {
            const auto& from = ic->arm920Lines[segment][index];
            auto& to = s.instructionLines[segment][index];
            to.base = from.base;
            std::memcpy(to.words, from.words, sizeof(to.words));
            to.valid = from.valid;
        }
}

void icacheArm920Apply(struct icache* ic, const Arm920SavedState& s) {
    ic->arm920Enabled = s.icacheEnabled;
    ic->arm920RoundRobin = s.icacheRoundRobin;
    ic->arm920ContinuationPc = s.continuationPc;
    std::memcpy(ic->arm920Continuation, s.continuation, sizeof(s.continuation));
    std::memcpy(ic->arm920ContinuationFault, s.continuationFault, sizeof(s.continuationFault));
    ic->arm920ContinuationCount = s.continuationCount;
    ic->arm920Random = s.icacheRandom;
    std::memcpy(ic->arm920Victim, s.icacheVictim, sizeof(s.icacheVictim));
    for (unsigned segment = 0; segment < 8; ++segment)
        for (unsigned index = 0; index < 64; ++index) {
            const auto& from = s.instructionLines[segment][index];
            auto& to = ic->arm920Lines[segment][index];
            to.base = from.base;
            std::memcpy(to.words, from.words, sizeof(to.words));
            to.valid = from.valid;
            ic->arm920Tags[segment][index] = to.valid ? to.base : 1;
            if (to.valid) ic->arm920Filled[segment] |= uint64_t(1) << index;
            to.armDecoded = 0;
            to.armNote[0] = to.armNote[1] = to.armNote[2] = 0;
            to.arm926Quiet = 0;
            to.thumbDecoded = 0;
            to.arm926JitSlots = 0;
        }
    ic->arm920Prefetched = false;
    ic->epoch++;
}

void icacheSetXscale(struct icache* ic, bool xscale) { ic->xscale = xscale; }

void icacheGetFetchState(struct icache* ic, uint32_t* state) {
    *state++ = ic->nextFetchBuffer;
    for (const auto& buffer : ic->fetchBuffers) {
        *state++ = buffer.base;
        std::memcpy(state, buffer.words, sizeof(buffer.words));
        state += 8;
    }
}

bool icacheSetFetchState(struct icache* ic, const uint32_t* state) {
    if (state[0] > 1) return false;
    for (unsigned i : {1u, 10u})
        if (state[i] != 0xffffffff && (state[i] & 31)) return false;
    ic->nextFetchBuffer = *state++;
    ic->fetchBuffersUsed = true;
    for (auto& buffer : ic->fetchBuffers) {
        buffer.base = *state++;
        std::memcpy(buffer.words, state, sizeof(buffer.words));
        buffer.fetchKey = 0;
#ifdef FROND_DYNARMIC
        buffer.pa = ~0u;
        buffer.host = nullptr;
#endif
        state += 8;
    }
#ifdef FROND_DYNARMIC
    ic->fetchUnwatched = ic->fetchWatch != nullptr;
#endif
    return true;
}

// pa is the physical line of an uncacheable fill, ~0u for a cacheable one.
static void icacheRememberFetch(struct icache* ic, uint32_t va, uint32_t pa, uint32_t key, const void* data) {
    if (!ic->xscale) return;
    auto& buffer = ic->fetchBuffers[ic->nextFetchBuffer];
    ic->nextFetchBuffer ^= 1;
    ic->fetchBuffersUsed = true;
    buffer.base = maskLine(va);
    buffer.fetchKey = key;
    std::memcpy(buffer.words, data, sizeof(buffer.words));
#ifdef FROND_DYNARMIC
    // Cacheable fills aren't watched: the I-cache line holds the same words anyway.
    buffer.pa = pa;
    buffer.host = ic->fetchWatch && pa != ~0u ? ic->fetchWatch(ic->fetchWatchCtx, pa) : nullptr;
#else
    (void)pa;
#endif
}

// The charge slot (icacheCostSlot) of an instruction: word is the ARM word or the Thumb halfword.
template <int sz>
static uint16_t icachePrvCost(struct icache* ic, uint32_t word) {
    if (!ic->costOn) return ICACHE_COST_ONE;
    const cost::Core core = cost::Core(ic->costCore);
    if constexpr (sz == 2) {
        const uint32_t half = word & 0xffff;
        // Only the conditional B has a condition (14 and 15 are UDF and SWI).
        const uint32_t cond = (half & 0xf000) == 0xd000 && ((half >> 8) & 15) < 14 ? (half >> 8) & 15 : 14;
        return icacheCostSlot(cost::thumbCostTable(core)[half], cond);
    } else {
        // Frond's own words (PACE entry and dispatch, peepholes) cost 1 here: a peephole charges the routine
        // it replaces itself.
        if ((word & 0xffff0000u) == 0xfff90000u) return ICACHE_COST_ONE;
        auto& m = ic->armCostMemo[(word ^ (word >> 10) ^ (word >> 20)) & 1023];
        if (m.word != word) {
            m.word = word;
            m.cost = uint8_t(cost::armCost(word, core));
        }
        const uint32_t cond = word >> 28;
        // The ARM710T has no NV space: a cond 15 word fails its condition and costs 1.
        if (cond == 15 && core == cost::Core::arm710t) return ICACHE_COST_ONE;
        return icacheCostSlot(m.cost, cond >= 14 ? 14 : cond);
    }
}

uint16_t icacheCostOf(struct icache* ic, uint32_t word, bool thumb) {
    return thumb ? icachePrvCost<2>(ic, word) : icachePrvCost<4>(ic, word);
}

void icacheSetCost(struct icache* ic, bool on, uint8_t core) {
    ic->costOn = on;
    ic->costCore = core;
    for (auto& m : ic->armCostMemo) {
        m.word = 0;
        m.cost = uint8_t(on ? cost::armCost(0, cost::Core(core)) : 1);
    }
    ic->lastCost = ICACHE_COST_ONE;
    for (auto& m : ic->arm920DecodedArm) m.valid = false;
    for (auto& m : ic->arm920DecodedThumb) m.valid = false;
    for (auto& segment : ic->arm920Lines)
        for (auto& line : segment) {
            line.armDecoded = line.thumbDecoded = 0;
            line.arm926JitSlots = 0;
            line.armNote[0] = line.armNote[1] = line.armNote[2] = 0;
            line.arm926Quiet = 0;
        }
    icacheInval(ic);  // lines hold slots charged under the old setting
}

template <int msys, int sz>
static void icacheDecodeFetch(struct icache* ic, uint32_t word, uint32_t va, uint32_t& instr, uint32_t& decoded) {
    if constexpr (sz == 4) {
        instr = word;
        decoded = cpuDecodeArm<msys>(instr);
        ic->lastCost = icachePrvCost<4>(ic, word);
    } else {
        const uint32_t half = (word >> ((va & 2) * 8)) & 0xffff;
        decoded = cpuDecodeThumb<msys>(half, instr);
        ic->lastCost = icachePrvCost<2>(ic, half);
    }
}

#ifdef FROND_DYNARMIC
bool icacheBufferedWord(const struct icache* ic, uint32_t va, uint32_t* word) {
    if (!ic->xscale) return false;
    for (const auto& buffer : ic->fetchBuffers)
        if (buffer.base == maskLine(va)) {
            *word = buffer.words[(va & 31) / 4];
            return true;
        }
    return false;
}

void icacheSetInvalHook(struct icache* ic, void (*hook)(void*, uint32_t, uint32_t, bool), void* ctx) {
    ic->invalHook = hook;
    ic->invalHookCtx = ctx;
}

void icacheSetFetchWatch(struct icache* ic, const uint8_t* (*watch)(void*, uint32_t), void* ctx) {
    ic->fetchWatch = watch;
    ic->fetchWatchCtx = ctx;
    ic->fetchUnwatched = watch != nullptr;
}

void icacheDropFetchedHost(struct icache* ic, const uint8_t* host, uint32_t size) {
    for (auto& buffer : ic->fetchBuffers)
        if (buffer.base != 0xffffffff && buffer.host && buffer.host < host + size &&
            host < buffer.host + sizeof(buffer.words)) {
            buffer.base = 0xffffffff;
            std::memset(buffer.words, 0, sizeof(buffer.words));
            buffer.fetchKey = 0;
            buffer.host = nullptr;
        }
}

void icacheWatchFetchBuffers(struct icache* ic) {
    ic->fetchUnwatched = false;
    if (!ic->fetchWatch || !ic->xscale) return;
    for (auto& buffer : ic->fetchBuffers) {
        if (buffer.base == 0xffffffff) continue;
        if (buffer.pa == ~0u) {
            // Loaded from a save: whether the line was uncacheable isn't known, so watch it
            // wherever the current mapping puts it.
            const MMUTranslateResult r = mmuTranslateInspect(ic->memorySystem.mmu, buffer.base, false);
            if (!MMU_TRANSLATE_RESULT_OK(r)) continue;
            buffer.pa = maskLine(MMU_TRANSLATE_RESULT_PA(r));
            buffer.host = ic->fetchWatch(ic->fetchWatchCtx, buffer.pa);
        } else if (buffer.host) {
            ic->fetchWatch(ic->fetchWatchCtx, buffer.pa);
        }
    }
}

bool icacheFetchUnwatched(const struct icache* ic) { return ic->fetchUnwatched; }
#endif

static void icacheInvalWhole(struct icache* ic, bool guest) {
    ic->arm920Prefetched = false;  // a word runStep saved is gone with the cache
    ic->sa1100HasLines = false;
#ifdef FROND_DYNARMIC
    if (ic->invalHook) ic->invalHook(ic->invalHookCtx, 0, 0, guest);
#else
    (void)guest;
#endif
    // Only the lines filled since the last whole invalidate (the guest does this up to 140k times a second).
    for (unsigned segment = 0; segment < 8; ++segment) {
        for (uint64_t filled = ic->arm920Filled[segment]; filled; filled &= filled - 1) {
            const unsigned index = unsigned(__builtin_ctzll(filled));
            ic->arm920Lines[segment][index].valid = false;
            ic->arm920Tags[segment][index] = 1;
        }
        ic->arm920Filled[segment] = 0;
    }
    ic->nextFetchBuffer = 0;
    if (ic->fetchBuffersUsed) {
        for (auto& buffer : ic->fetchBuffers) {
            buffer.base = 0xffffffff;
            std::memset(buffer.words, 0, sizeof(buffer.words));
            buffer.fetchKey = 0;
        }
        ic->fetchBuffersUsed = false;
    }
    ic->revision++;
    ic->epoch++;

    if (ic->revision == 0) {
        ic->revision = 1;
        for (size_t i = 0; i < (1 << CACHE_INDEX_BITS); i++) ic->cache[i].revision = 0;
    }
}

void icacheInval(struct icache* ic) { icacheInvalWhole(ic, false); }

void icacheInvalGuest(struct icache* ic) { icacheInvalWhole(ic, true); }

static icache* icacheInitCommon(struct ArmMem* mem) {
    // Aligned new for the 64-byte alignment of the ARM920T lines (aligned_alloc is missing on
    // Android before API 28 and on mingw); freed with icacheFree.
    struct icache* ic = (struct icache*)::operator new(sizeof(struct icache), std::align_val_t(alignof(struct icache)),
                                                       std::nothrow);

    if (!ic) ERR("cannot alloc icache");

    memset(ic, 0, sizeof(*ic));

    ic->mem = mem;
    ic->permGen = 1;
    // Every line and buffer for the first invalidate.
    for (auto& filled : ic->arm920Filled) filled = ~uint64_t(0);
    ic->fetchBuffersUsed = true;

    icacheInval(ic);

    return ic;
}

void icacheFree(struct icache* ic) {
    if (ic) ::operator delete(ic, std::align_val_t(alignof(struct icache)));
}

static void icachePrvPermChanged(void* ctx) {
    struct icache* ic = (struct icache*)ctx;
    if (++ic->permGen >= 0x7fffffff) {
        // Keys would come round again: forget every line's.
        ic->permGen = 1;
        ic->armV4Translation.valid = false;
        for (auto& earlier : ic->armV4Translations) earlier.valid = false;
        for (auto& line : ic->cache) line.fetchKey = 0;
        for (auto& buffer : ic->fetchBuffers) buffer.fetchKey = 0;
    }
    ic->epoch++;
}

struct icache* icacheInit(struct ArmMem* mem, struct ArmMmu* mmu) {
    struct icache* ic = icacheInitCommon(mem);
    ic->memorySystem.mmu = mmu;
    mmuSetPermHook(mmu, icachePrvPermChanged, ic);

    return ic;
}

struct icache* icacheInit(struct ArmMem* mem, struct ArmMpu* mpu) {
    struct icache* ic = icacheInitCommon(mem);
    ic->memorySystem.mpu = mpu;

    return ic;
}

void icacheArm926InvalSetWay(struct icache* ic, uint32_t operand) {
    const unsigned set = armCacheSet<true>(operand);
    const unsigned index = armCacheWayBase<true>(set) + (operand >> 30);
#ifdef FROND_DYNARMIC
    const auto& line = ic->arm920Lines[set & 7][index];
    if (line.valid && ic->invalHook) ic->invalHook(ic->invalHookCtx, line.base, 32, true);
#endif
    ic->arm920Lines[set & 7][index].valid = false;
    ic->arm920Tags[set & 7][index] = 1;
    icacheArm920DropPrefetch(ic);
    ic->epoch++;
}

void icacheInvalAddr(struct icache* ic, uint32_t va) {
#ifdef FROND_DYNARMIC
    if (ic->invalHook) ic->invalHook(ic->invalHookCtx, maskLine(va), 1u << CACHE_LINE_WIDTH_BITS, true);
#endif
    for (auto& buffer : ic->fetchBuffers)
        if (buffer.base == maskLine(va)) {
            buffer.base = 0xffffffff;
            std::memset(buffer.words, 0, sizeof(buffer.words));
#ifdef FROND_DYNARMIC
            buffer.host = nullptr;
#endif
        }
    if (ic->arm926) {
        const unsigned set = armCacheSet<true>(va);
        const unsigned base = armCacheWayBase<true>(set);
        const unsigned way = arm926FindTag(ic->arm920Tags[set & 7] + base, maskLine(va));
        if (way != 4) icacheArm926InvalSetWay(ic, (va & 0x0fe0u) | (way << 30));
        return;
    }
    if (ic->arm920) {
        const unsigned segment = (va >> 5) & 7;
        if (const unsigned index = icacheArm920Find(ic, segment, maskLine(va)); index < 64) {
            ic->arm920Lines[segment][index].valid = false;
            ic->arm920Tags[segment][index] = 1;
        }
        // The Fast engine's decoded copy of the line.
        struct icacheline* decoded = ic->cache + calculateIndex(va);
        if (decoded->revision == ic->revision && decoded->tag == calculateTag(va)) decoded->revision = ic->revision - 1;
        ic->epoch++;
        return;
    }
    struct icacheline* line = ic->cache + calculateIndex(va);

    if (line->revision != ic->revision || line->tag != calculateTag(va)) return;

    line->revision = ic->revision - 1;
    ic->epoch++;
}

void icacheInvalRange(struct icache* ic, uint32_t addr, uint32_t size) {
    for (uint32_t line = maskLine(addr); line < addr + size; line += (1 << CACHE_LINE_WIDTH_BITS)) {
        icacheInvalAddr(ic, line);
    }
}

// Checks a fetch from a line or buffer that was fetched under another key: the
// translation and permissions for this mode, as a refill would.
// The FCSE MVA for a fetch below 32 MB, on cores that wire in the PID.
static uint32_t icacheXscaleMva(const icache* ic, uint32_t va) {
    return va < 0x02000000u && ic->fcsePid ? va | *ic->fcsePid : va;
}

template <int msys>
static bool icachePrvCheckFetch(struct icache* ic, uint32_t va, bool privileged, uint_fast8_t* fsrP) {
    if constexpr (armMemorySystemOf(msys) == ARM_MEMORY_SYSTEM_MMU) {
        const uint32_t mva = icacheXscaleMva(ic, va);
        const MMUTranslateResult r = armKindIsArm1136(msys)
            ? mmuTranslateFetch(ic->memorySystem.mmu, mva, privileged)
            : mmuTranslate(ic->memorySystem.mmu, mva, privileged, false);
        if (!MMU_TRANSLATE_RESULT_OK(r)) {
            *fsrP = MMU_TRANSLATE_RESULT_FSR(r);
            return false;
        }
    } else {
        if (!MPU_TEST_RESULT_OK(mpuTestAddress(ic->memorySystem.mpu, va, true, false))) {
            *fsrP = 1;
            return false;
        }
    }
    return true;
}

static bool arm926QuietArmWord(uint32_t word) {
    if (word >> 28 == 15 || (word & 0x0c000000) || (!(word & 0x02000000) && (word & 0x10))) return false;
    const unsigned operation = (word >> 21) & 15;
    const unsigned destination = (word >> 12) & 15;
    if (operation >= 8 && operation <= 11) return (word & (1 << 20)) && destination == 0;
    if ((operation == 13 || operation == 15) && ((word >> 16) & 15)) return false;
    return destination != 15;
}

template <int msys, unsigned sz, bool decodeAhead = true>
static void icachePrvDecodeArm920Line(struct icache* ic, icache::Arm920Line* from, uint32_t va, uint32_t word,
                                      uint32_t& instr, uint32_t& decoded) {
    // The line's words are what the fetch read, so its decode is this word's. A slot's first decode
    // takes the by-word decode memo's, which holds the same decode and charge for the word.
    if constexpr (sz == 2) {
        const unsigned slot = (va & 31) / 2;
        if (!(from->thumbDecoded & (1u << slot))) {
            auto& m = ic->arm920DecodedThumb[(word ^ (word >> 11)) & 2047];
            if (!m.valid || m.word != word) {
                m.decoded = cpuDecodeThumb<msys>(word, m.instr);
                m.cost = icachePrvCost<2>(ic, word);
                m.word = word;
                m.valid = true;
            }
            from->thumbExec[slot] = m.decoded;
            from->thumbInstr[slot] = m.instr;
            from->thumbCost[slot] = m.cost;
            from->thumbDecoded |= uint16_t(1u << slot);
        }
        instr = from->thumbInstr[slot];
        decoded = from->thumbExec[slot];
        ic->lastCost = from->thumbCost[slot];
    } else {
        const unsigned slot = (va & 31) / 4;
        if (!(from->armDecoded & (1u << slot))) {
            // The StrongARM line runner can use the next decoded slot without repeating fetch.
            const unsigned end = decodeAhead && ic->sa1100Cpu ? 8 : slot + 1;
            for (unsigned i = slot; i < end; ++i) {
                if (from->armDecoded & (1u << i)) break;
                const uint32_t next = from->words[i];
                auto& m = ic->arm920DecodedArm[(next ^ (next >> 12) ^ (next >> 24)) & 4095];
                if (!m.valid || m.word != next) {
                    m.decoded = cpuDecodeArm<msys>(next);
                    m.cost = icachePrvCost<4>(ic, next);
                    m.word = next;
                    m.valid = true;
                }
                from->armExec[i] = m.decoded;
                from->armCost[i] = m.cost;
                from->armDecoded |= uint8_t(1u << i);
                if constexpr (armKindIsArm926(msys))
                    if (arm926QuietArmWord(next)) from->arm926Quiet |= uint8_t(1u << i);
                const bool branch = (next & 0x0e000000) == 0x0a000000;
                const bool pcResult = (next & 0x0c00f000) == 0x0000f000 ||
                                      (next & 0x0c10f000) == 0x0410f000 ||
                                      (next & 0x0e108000) == 0x08108000;
                if (branch || pcResult) break;
            }
        }
        instr = word;
        decoded = from->armExec[slot];
        ic->lastCost = from->armCost[slot];
    }
}

template <int msys, int sz, int tier>
bool icacheFetch(struct icache* ic, uint32_t va, bool privileged, uint_fast8_t* fsrP,
                 uint32_t& instr, uint32_t& decoded) {
    if (va & (sz - 1)) {  // alignment issue

        *fsrP = 3;
        return false;
    }

    // msys is the interpreter kind: only the ARM920T's has an ARM920T I-cache, and only the others have
    // the XScale fetch buffers.
    if constexpr (armKindIsArm710(msys)) {
        uint32_t word;
        if (ic->arm920ContinuationCount && (va & ~3u) == ic->arm920ContinuationPc) {
            const uint8_t fault = ic->arm920ContinuationFault[0];
            word = ic->arm920Continuation[0];
            if constexpr (sz == 2) word = (word >> ((va & 2) * 8)) & 0xffff;
            if (sz == 4 || (va & 2)) {
                --ic->arm920ContinuationCount;
                if (ic->arm920ContinuationCount) {
                    ic->arm920Continuation[0] = ic->arm920Continuation[1];
                    ic->arm920ContinuationFault[0] = ic->arm920ContinuationFault[1];
                }
                ic->arm920ContinuationPc += 4;
            }
            if (fault) {
                ic->arm920ContinuationCount = 0;
                *fsrP = fault;
                return false;
            }
        } else {
            ic->arm920ContinuationCount = 0;
            bool cacheable;
            if (!icachePrvArm710Word(ic, va, sz, privileged, fsrP, &word, &cacheable)) return false;
            if (ic->arm710FetchHook) ic->arm710FetchHook(ic->arm710FetchHookCtx, va, cacheable);
        }
        if constexpr (sz == 2) {
            auto& m = ic->arm920DecodedThumb[(word ^ (word >> 11)) & 2047];
            if (!m.valid || m.word != word) {
                m.decoded = cpuDecodeThumb<msys>(word, m.instr);
                m.cost = icachePrvCost<2>(ic, word);
                m.word = word;
                m.valid = true;
            }
            instr = m.instr;
            decoded = m.decoded;
            ic->lastCost = m.cost;
        } else {
            auto& m = ic->arm920DecodedArm[(word ^ (word >> 12) ^ (word >> 24)) & 4095];
            if (!m.valid || m.word != word) {
                m.decoded = cpuDecodeArm<msys>(word);
                m.cost = icachePrvCost<4>(ic, word);
                m.word = word;
                m.valid = true;
            }
            instr = word;
            decoded = m.decoded;
            ic->lastCost = m.cost;
        }
        return true;
    } else if constexpr (armKindIsArm920(msys) || armKindIsArm926(msys)) {
        uint32_t word;
        if (ic->arm920ContinuationCount && (va & ~3u) != ic->arm920ContinuationPc)
            icacheArm920Branch(ic);
        icache::Arm920Line* from;
        if (!icachePrvArm920Fetch<armKindIsArm926(msys)>(ic, va, sz, privileged, fsrP, &word, &from)) return false;
        if (ic->arm920ContinuationCount) {
            --ic->arm920ContinuationCount;
            for (unsigned i = 0; i < ic->arm920ContinuationCount; ++i) {
                ic->arm920Continuation[i] = ic->arm920Continuation[i + 1];
                ic->arm920ContinuationFault[i] = ic->arm920ContinuationFault[i + 1];
            }
            ic->arm920ContinuationPc += 4;
        }
        if (from) {
            icachePrvDecodeArm920Line<msys, sz>(ic, from, va, word, instr, decoded);
            return true;
        }
        if constexpr (sz == 2) {
            auto& m = ic->arm920DecodedThumb[(word ^ (word >> 11)) & 2047];
            if (!m.valid || m.word != word) {
                m.decoded = cpuDecodeThumb<msys>(word, m.instr);
                m.cost = icachePrvCost<2>(ic, word);
                m.word = word;
                m.valid = true;
            }
            instr = m.instr;
            decoded = m.decoded;
            ic->lastCost = m.cost;
        } else {
            auto& m = ic->arm920DecodedArm[(word ^ (word >> 12) ^ (word >> 24)) & 4095];
            if (!m.valid || m.word != word) {
                m.decoded = cpuDecodeArm<msys>(word);
                m.cost = icachePrvCost<4>(ic, word);
                m.word = word;
                m.valid = true;
            }
            instr = word;
            decoded = m.decoded;
            ic->lastCost = m.cost;
        }
        return true;
    }
    const uint32_t key = icacheFetchKey(ic, privileged);

    if constexpr (armKindIsArm1136(msys)) {
        if (ic->arm920ContinuationCount) {
            ic->arm920ContinuationCount = 0;
            if (sz == 4 && ic->arm920ContinuationPc == va) {
                icacheDecodeFetch<msys, sz>(ic, ic->arm920Continuation[0], va, instr, decoded);
                return true;
            }
        }
    }

    // A buffer hit precedes translation. Enabling the MMU does not discard
    // instructions already fetched from the physical continuation address, so with
    // another key only domain and permission faults are taken, not translation faults.
    if (ic->xscale) {
        for (auto& buffer : ic->fetchBuffers)
            if (buffer.base == maskLine(va)) {
                if (buffer.fetchKey != key) {
                    uint_fast8_t fsr = 0;
                    if (!icachePrvCheckFetch<msys>(ic, va, privileged, &fsr) &&
                        armMemorySystemOf(msys) == ARM_MEMORY_SYSTEM_MMU && (fsr & 0x09) == 0x09) {
                        *fsrP = fsr;
                        return false;
                    }
                    buffer.fetchKey = key;
                }
                icacheDecodeFetch<msys, sz>(ic, buffer.words[(va & 31) / 4], va, instr, decoded);
                return true;
            }
    }

    struct icacheline* line = ic->cache + calculateIndex(va);
    const CACHE_TAG_TYPE tag = calculateTag(va);

    if (line->revision == ic->revision && line->tag == tag && line->fetchKey != key) {
        if constexpr (armKindIsArm1136(msys)) {
#ifdef FROND_DYNARMIC
            // A permission generation change closes every ARM1136 guard on entry.
            if (ic->invalHook && (line->fetchKey >> 1) == ic->permGen)
                ic->invalHook(ic->invalHookCtx, maskLine(va), 32, true);
#endif
            // A different ASID or table may map the same VA to new instruction bytes.
            line->revision = 0;
        } else {
            if (!icachePrvCheckFetch<msys>(ic, va, privileged, fsrP)) return false;
            line->fetchKey = key;
        }
    }

    if (line->revision != ic->revision || line->tag != tag) {
        uint8_t data[sizeof(line->data)];
        bool cacheable;
        uint32_t pa = va;

        if constexpr (armMemorySystemOf(msys) == ARM_MEMORY_SYSTEM_MMU) {
            const bool mmuEnabled = mmuIsOn(ic->memorySystem.mmu);
            cacheable = mmuEnabled;

            if (mmuEnabled) {
                const uint32_t mva = icacheXscaleMva(ic, va);
                MMUTranslateResult translateResult = armKindIsArm1136(msys)
                    ? mmuTranslateFetch(ic->memorySystem.mmu, mva, privileged)
                    : mmuTranslate(ic->memorySystem.mmu, mva, privileged, false);
                if (!MMU_TRANSLATE_RESULT_OK(translateResult)) {
                    *fsrP = MMU_TRANSLATE_RESULT_FSR(translateResult);
                    return false;
                }

                pa = MMU_TRANSLATE_RESULT_PA(translateResult);
                cacheable = MMU_TRANSLATE_RESULT_CACHEABLE(translateResult);
            }
            if constexpr (armKindIsArm1136(msys))
                cacheable = (cacheable || !mmuEnabled) && (*ic->arm1136Control & 0x1000);
        } else {
            MPUTestResult mpuTestResult = mpuTestAddress(ic->memorySystem.mpu, pa, true, false);

            if (!MPU_TEST_RESULT_OK(mpuTestResult)) {
                *fsrP = 1;
                return false;
            }

            cacheable = MPU_TEST_RESULT_CACHEABLE(mpuTestResult);
        }

        if (!cacheable && ic->xscale) {
            uint32_t words[8];
            if (!memInstructionFetch<sizeof(words)>(ic->mem, maskLine(pa), words)) {
                *fsrP = 0x0d;
                return false;
            }
            icacheRememberFetch(ic, va, maskLine(pa), key, words);
            icacheDecodeFetch<msys, sz>(ic, words[(va & 31) / 4], va, instr, decoded);
            return true;
        }

        if (!cacheable) {
            bool ok = memInstructionFetch<sz>(ic->mem, pa, &instr);

            if (!ok) {
                *fsrP = 0x0d;  // perm error
                return false;
            }

            if (sz == 4) {
                decoded = cpuDecodeArm<msys>(instr);
                ic->lastCost = icachePrvCost<4>(ic, instr);
            } else {
                uint32_t translatedInstr;

                decoded = cpuDecodeThumb<msys>(instr, translatedInstr);
                ic->lastCost = icachePrvCost<2>(ic, instr);
                instr = translatedInstr;
            }

            return true;
        }

        bool ok = memInstructionFetch<sizeof(data)>(
            ic->mem, pa & ((0xffffffff << CACHE_LINE_WIDTH_BITS)), data);
        if (!ok) {
            if (fsrP) *fsrP = 0x0d;  // perm error
            return false;
        };

#ifdef FROND_DYNARMIC
        if constexpr (armKindIsArm1136(msys)) {
            if (ic->invalHook && line->revision == ic->revision && (line->fetchKey >> 1) == ic->permGen) {
                const uint32_t oldBase = (uint32_t(line->tag) << (CACHE_INDEX_BITS + CACHE_LINE_WIDTH_BITS)) |
                                         (calculateIndex(va) << CACHE_LINE_WIDTH_BITS);
                ic->invalHook(ic->invalHookCtx, oldBase, 32, true);
            }
        }
#endif
        icacheRememberFetch(ic, va, ~0u, key, data);
        for (size_t i = 0; i < sizeof(data); i += 8) {
            const uint64_t d = *(uint64_t*)(data + i);
            if ((uint32_t)d != *(uint32_t*)(line->data + i))
                *((uint64_t*)(line->decoded + (i >> 1))) = 0;

            if ((d >> 32) != *(uint32_t*)(line->data + i + 4))
                *((uint64_t*)(line->decoded + (i >> 1) + 2)) = 0;

            *(uint64_t*)(line->data + i) = d;
        }

        line->revision = ic->revision;
        line->tag = tag;
        line->fetchKey = key;
        ic->epoch++;
    }

    switch (sz) {
        case 4: {
            const size_t i = calculateLineIndex(va);
            instr = *(uint32_t*)(line->data + i);

            const size_t iInst = i >> 1;
            if ((line->decoded[iInst] & DECODED_BITS) != DECODED_BITS_ARM) {
                // fprintf(stderr, "decode cache miss ARM\n");
                decoded = cpuDecodeArm<msys>(instr);
                line->decoded[iInst] = (decoded << DECODED_BITS_SHIFT) | DECODED_BITS_ARM;
                line->cost[iInst] = icachePrvCost<4>(ic, instr);
            } else {
                decoded = ((int32_t)line->decoded[iInst]) >> DECODED_BITS_SHIFT;
            }

            break;
        }

        case 2: {
            const size_t i = calculateLineIndex(va);

            const size_t iInst = i >> 1;
            if ((line->decoded[iInst] & DECODED_BITS) != DECODED_BITS_THUMB) {
                // fprintf(stderr, "decode cache miss thumb\n");
                const uint16_t instrThumb = *(uint16_t*)(line->data + i);

                decoded = cpuDecodeThumb<msys>(instrThumb, instr);
                line->decoded[iInst] = (decoded << DECODED_BITS_SHIFT) | DECODED_BITS_THUMB;
                line->translatedThumbInstructions[iInst] = instr;
                line->cost[iInst] = icachePrvCost<2>(ic, instrThumb);
            } else {
                decoded = ((int32_t)line->decoded[iInst]) >> DECODED_BITS_SHIFT;
                instr = line->translatedThumbInstructions[iInst];
            }

            break;
        }

        default:
            __builtin_unreachable();
    }
    ic->lastCost = line->cost[calculateLineIndex(va) >> 1];

    return true;
}

#define DEFINE_FETCH_MSYS_SZ_TIER(msys, sz, tier)                                                  \
    template bool icacheFetch<msys, sz, tier>(struct icache * ic, uint32_t va, bool privileged,   \
                                              uint_fast8_t* fsrP, uint32_t& instr,               \
                                              uint32_t& decoded);

#define DEFINE_FETCH_MSYS_SZ(msys, sz)      \
    DEFINE_FETCH_MSYS_SZ_TIER(msys, sz, 0); \
    DEFINE_FETCH_MSYS_SZ_TIER(msys, sz, 1);

#define DEFINE_FETCH_MSYS(msys)    \
    DEFINE_FETCH_MSYS_SZ(msys, 2); \
    DEFINE_FETCH_MSYS_SZ(msys, 4);

DEFINE_FETCH_MSYS(ARM_MEMORY_SYSTEM_MMU);
DEFINE_FETCH_MSYS(ARM_MEMORY_SYSTEM_MPU);
DEFINE_FETCH_MSYS(ARM_MEMORY_SYSTEM_ARM920T);
DEFINE_FETCH_MSYS(ARM_MEMORY_SYSTEM_ARM710T);
DEFINE_FETCH_MSYS(ARM_MEMORY_SYSTEM_ARM926EJS);
DEFINE_FETCH_MSYS(ARM_MEMORY_SYSTEM_ARM1136JFS);
DEFINE_FETCH_MSYS(ARM_MEMORY_SYSTEM_ARM925T);

template <bool arm926, unsigned size, bool allowFill = false>
static bool icachePrvArmV4FetchHeld(struct icache* ic, uint32_t va, bool privileged, uint32_t* instr, uint32_t* decoded,
                           icache::Arm920Line** line) {
    if ((va & (size - 1)) || ic->arm920Prefetched || ic->arm920ContinuationCount || ic->arm920LeanWord || !ic->arm920Enabled)
        return false;
    if (va < 0x02000000u && ic->fcsePid) va |= *ic->fcsePid;
    ArmMmu* const mmu = ic->memorySystem.mmu;
    auto& memo = ic->armV4Translation;
    if constexpr (allowFill) {
        static_assert(arm926);
        // A live cacheable TLB entry can supply the fetch without a page walk.
        if (mmu->transTablPA == MMU_DISABLED_TTP) return false;
        const auto& entry = mmu->tlb[va >> 12];
        if (entry.gen != mmu->gen || !entry.c || !mmuArm926Allows(mmu, entry, privileged, false)) return false;
        memo = {va >> 12, entry.pa, mmu->tlbWrites, ic->permGen, mmu->transTablPA, privileged, true, true};
    } else {
        if (!(memo.valid && memo.page == va >> 12 && memo.privileged == privileged && memo.tlbWrites == mmu->tlbWrites &&
              memo.permGen == ic->permGen && memo.ttp == mmu->transTablPA)) {
            auto& earlier = ic->armV4Translations[(va >> 12) & 15];
            if (!(earlier.valid && earlier.page == va >> 12 && earlier.privileged == privileged &&
                  earlier.tlbWrites == mmu->tlbWrites && earlier.permGen == ic->permGen && earlier.ttp == mmu->transTablPA))
                return false;
            memo = {earlier.page, earlier.paPage, earlier.tlbWrites, earlier.permGen, earlier.ttp, earlier.privileged,
                    earlier.cacheable, true};
        }
        if (!memo.cacheable) return false;
    }
    const unsigned set = armCacheSet<arm926>(va);
    const unsigned base = armCacheWayBase<arm926>(set);
    constexpr unsigned ways = arm926 ? 4 : 64;
    const uint32_t* tags = ic->arm920Tags[set & 7] + base;
    unsigned way;
    if constexpr (allowFill) {
        way = arm926FindTag(tags, maskLine(va));
        if (way >= ways) {
            // Only read plain memory here. Single step handles device accesses and faults.
            const uint32_t pa = (memo.paPage << 12) | (va & 0xfe0);
            uint32_t words[8];
            const auto& ram = ic->mem->regions[REGION_RAM];
            const auto* bytes = pa >= ram.pa && uint64_t(pa) + 32 <= ram.ub
                ? ramResolveAddress(static_cast<ArmRam*>(ram.uD), pa, 32) : nullptr;
            if (bytes) {
                std::memcpy(words, bytes, sizeof(words));
                for (auto& word : words) word = le32toh(word);
            } else {
                if (!memIsBufferRange(ic->mem, pa, 32, false)) return false;
                for (unsigned i = 0; i < 8; ++i)
                    if (!memInstructionFetch<4>(ic->mem, pa + 4 * i, words + i)) return false;
            }
            icachePrvInstallV4Line<arm926>(ic, va, words);
            way = ic->arm920Recent[set];
        }
        ic->arm920Hint[(va >> 5) & 2047] = uint8_t(way);
        ic->arm920Recent[set] = uint8_t(way);
    } else {
        way = ic->arm920Recent[set] & (ways - 1);
        if (tags[way] != maskLine(va)) {
            uint8_t& hint = ic->arm920Hint[(va >> 5) & 2047];
            way = hint & (ways - 1);
            if (tags[way] != maskLine(va)) {
                if constexpr (arm926) way = arm926FindTag(tags, maskLine(va));
                else way = icacheArm920Find(ic, set & 7, maskLine(va));
                if (way >= ways) return false;
                hint = uint8_t(way);
            }
            ic->arm920Recent[set] = uint8_t(way);
        }
    }
    auto& from = ic->arm920Lines[set & 7][base + way];
    uint32_t word = from.words[(va & 31) / 4];
    if constexpr (size == 2) word = uint16_t(word >> ((va & 2) * 8));
    constexpr int model = arm926 ? ARM_MEMORY_SYSTEM_ARM926EJS : ARM_MEMORY_SYSTEM_ARM920T;
    icachePrvDecodeArm920Line<model, size, false>(ic, &from, va, word, *instr, *decoded);
    *line = &from;
    return true;
}

bool icacheArm920FetchHeld(struct icache* ic, uint32_t va, bool privileged, uint32_t* instr, uint32_t* decoded,
                           icache::Arm920Line** line) {
    return icachePrvArmV4FetchHeld<false, 4>(ic, va, privileged, instr, decoded, line);
}

bool icacheArm926FetchHeld(struct icache* ic, uint32_t va, bool thumb, bool privileged, uint32_t* instr,
                          uint32_t* decoded, icache::Arm920Line** line, bool allowFill) {
    if (allowFill) {
        if (thumb) return icachePrvArmV4FetchHeld<true, 2, true>(ic, va, privileged, instr, decoded, line);
        return icachePrvArmV4FetchHeld<true, 4, true>(ic, va, privileged, instr, decoded, line);
    }
    if (thumb) return icachePrvArmV4FetchHeld<true, 2>(ic, va, privileged, instr, decoded, line);
    return icachePrvArmV4FetchHeld<true, 4>(ic, va, privileged, instr, decoded, line);
}
