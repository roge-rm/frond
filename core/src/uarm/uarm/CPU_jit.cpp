//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The Fast engine's glue (Dynarmic): its memory, fetch and code callbacks, the idle, delay and poll loop
// skips, WinCE HLE and the JIT batch loop. Stubs without FROND_DYNARMIC.
#include "CPU_internal.h"
#include "sa1110_fast.h"
#include "arm926_jit_fetch.h"
#include "arm926_jit_lines.h"
#include "arm926_jit_resume.h"
#include "spin_skip.h"
#include "blit_hle.h"

thread_local bool (*arm1136ReadBuffer)(ArmCpu*, uint32_t, unsigned, void*) = nullptr;
thread_local const uint8_t* (*arm1136ReadBusPage)(ArmCpu*, uint32_t) = nullptr;

bool cpuArm1136BusPages() {
#if defined(FROND_DYNARMIC) && defined(__x86_64__) && defined(__linux__)
    return true;
#else
    return false;
#endif
}

void cpuArm1136BusRemap(ArmCpu* cpu) { hostTlbFlush(&cpu->mem->hostTlb); }


#ifdef FROND_DYNARMIC
#include "jit_kernel_stats.h"
#include "dynarmic/interface/A32/frond_cache.h"
#include "dynarmic/interface/A32/frond_arm1136_icache.h"
#include "arm1136_crc.h"
#include "arm1136_tlb.h"

static_assert(Dynarmic::A32::FrondArm1136InstructionCache::count == (1u << CACHE_INDEX_BITS));
static_assert(Dynarmic::A32::FrondArm1136InstructionCache::lineBits == CACHE_LINE_WIDTH_BITS);

#include "gles_hle.h"
#include "wince_lzx_hle.h"
#include "zodiac_twgfx_hle.h"
static bool cpuPrvFastEngine;
bool cpuSetFastEngine(bool fast) {
    cpuPrvFastEngine = fast;
    return true;
}
void cpuSetJitSync(bool sync) { jitSetSync(sync); }
bool cpuJitOn(const ArmCpu *cpu) { return cpu->jit != nullptr; }
bool cpuJitExecutionCounts(const ArmCpu *cpu, uint64_t *blocks, uint64_t *instructions) {
    // The ARM920T Fast blocks JIT is the lean path's, outside the saved engine (stateFlagFast).
    if (!cpu || !cpu->jit || (cpu->jitLoopOnly && cpu->model != ArmCpuModel::arm926ejs)) return false;
    jitExecutionCounts(cpu->jit, blocks, instructions);
    return true;
}
bool cpuJitCompileCounts(const struct ArmCpu *cpu, uint64_t *stale, uint64_t *aheadCompiled, uint64_t *aheadUsed) {
    if (!cpu || !cpu->jit) return false;
    jitCompileCounts(cpu->jit, stale, aheadCompiled, aheadUsed);
    return true;
}
void cpuSetJitCodeCacheSize(size_t bytes) { jitSetCodeCacheSize(bytes); }
bool cpuJitCacheClears(const struct ArmCpu *cpu, uint64_t *clears) {
    if (!cpu || !cpu->jit) return false;
    *clears = jitCacheClears(cpu->jit);
    return true;
}
#else
bool cpuSetFastEngine(bool fast) { return !fast; }
void cpuSetJitSync(bool) {}
bool cpuJitOn(const ArmCpu *) { return false; }
bool cpuJitExecutionCounts(const ArmCpu *, uint64_t *, uint64_t *) { return false; }
bool cpuJitCompileCounts(const struct ArmCpu *, uint64_t *, uint64_t *, uint64_t *) { return false; }
void cpuSetJitCodeCacheSize(size_t) {}
bool cpuJitCacheClears(const struct ArmCpu *, uint64_t *) { return false; }
#endif

#ifdef FROND_DYNARMIC
// JIT glue. The JIT runs only outside injected calls, the debugger and native PC breaks,
// with the MMU, and only while no slow path reason is set.

// The JIT's accesses, for the XScale's Fast engine and the ARM920T's Fast blocks.
template <int size, bool write>
static FORCE_INLINE bool cpuPrvJitMemOp(ArmCpu *cpu, void *buf, uint32_t va, uint_fast8_t *fsr) {
    if (cpu->model == ArmCpuModel::arm920t || cpu->saLate)
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM920T, size, write>(cpu, buf, va, cpu->privileged, fsr);
    if (cpu->model == ArmCpuModel::arm710t)
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM710T, size, write>(cpu, buf, va, cpu->privileged, fsr);
    if (cpu->model == ArmCpuModel::arm925t)
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM925T, size, write, true>(cpu, buf, va, cpu->privileged, fsr);
    return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_MMU, size, write, true>(cpu, buf, va, cpu->privileged, fsr);
}

// A device page from cpuPrvJitFill: the access goes straight to its region's handler, with the
// handler's result in *ok. 0 if it didn't (anything else, for cpuJitRead or cpuJitWrite), 1 if it
// did, 2 if it did and the page generation (cpuJitPageGen) is no longer gen.
static inline uint64_t cpuPrvJitPageGen(const ArmCpu *cpu) {
    const struct HostTlb &t = cpu->mem->hostTlb;
    return (uint64_t(t.epoch) << 32) | uint32_t(t.gen + t.gains);
}

// The I/O table keys, like the host TLB's, are raw VAs invalidated on a PID change.
template <bool write>
static FORCE_INLINE int cpuPrvJitIo(ArmCpu *cpu, uint32_t va, unsigned size, void *buf, bool *ok, uint64_t gen) {
    if ((va & (size - 1)) || cpu->nativeCallDepth || cpuPrvFastBlocksModel(cpu)) return 0;
    const struct HostTlb &t = cpu->mem->hostTlb;
    const struct HostTlbIoEntry &e = (write ? t.ioWrite : t.ioRead)[hostTlbIoIndex(va)];
    if (e.key != hostTlbKey(t.gen, va, cpu->privileged)) return 0;
    const uint32_t pa = va + e.delta;
    if (pa < e.pa || uint64_t(pa) + size > e.ub) return 0;
    if (cpu->costMemory) {
        // Fast at Original: the charge, before the access as in cpuPrvMemOpExModel. The entry has the page's C, B
        // and X bits, which a device in a cached region needs (a flash chip's or DiskOnChip's registers).
        const uint8_t info = cpuPrvCostInfo(e.info & 1, e.info & 2, e.info & 4, cpuPrvPxaRegion(cpu, pa));
        const uint32_t mva = cpuPrvXscaleMva(cpu, va);
        cpuPrvCostAccess(cpu, mva, info, write);
        if (size == 8) cpuPrvCostAccess(cpu, mva + 4, info, write);
    }
    {
        FROND_COST_CALL(kCostDevice, kCountDevice);
        *ok = e.aF(e.uD, pa, size, write, buf);
    }
    return cpuPrvJitPageGen(cpu) == gen ? 1 : 2;
}

void cpuSetDelayCounter(ArmCpu *cpu, uint32_t pa, uint64_t (*clocks)(void *, uint32_t), void *context) {
    cpu->delayCounter = pa;
    cpu->delayClocks = clocks;
    cpu->delayContext = context;
}

static const struct HostTlbIoEntry *cpuPrvDelayEntry(ArmCpu *cpu, uint32_t va) {
    const struct HostTlb &t = cpu->mem->hostTlb;
    const struct HostTlbIoEntry &e = t.ioRead[hostTlbIoIndex(va)];
    return cpu->delayCounter && e.key == hostTlbKey(t.gen, va, cpu->privileged) && va + e.delta == cpu->delayCounter
               ? &e : nullptr;
}

uint64_t cpuJitDelayClocks(ArmCpu *cpu, uint32_t va, uint32_t ticks) {
    return cpuPrvDelayEntry(cpu, va) ? cpu->delayClocks(cpu->delayContext, ticks) : 0;
}

bool cpuJitDelayRead(ArmCpu *cpu, uint32_t va, uint32_t *value) {
    const struct HostTlbIoEntry *const e = cpuPrvDelayEntry(cpu, va);
    return e && e->aF(e->uD, cpu->delayCounter, 4, false, value);
}

int cpuJitIoRead(ArmCpu *cpu, uint32_t va, unsigned size, void *buf, bool *ok, uint64_t gen) {
    return cpuPrvJitIo<false>(cpu, va, size, buf, ok, gen);
}

int cpuJitIoWrite(ArmCpu *cpu, uint32_t va, unsigned size, const void *buf, bool *ok, uint64_t gen) {
    return cpuPrvJitIo<true>(cpu, va, size, const_cast<void *>(buf), ok, gen);
}

uint8_t *cpuJitSramPage(ArmCpu *cpu, uint32_t va, bool write) {
    if (cpu->nativeCallDepth) return nullptr;
    const struct HostTlb &t = cpu->mem->hostTlb;
    const struct HostTlbIoEntry &e = (write ? t.ioWrite : t.ioRead)[hostTlbIoIndex(va)];
    if (e.aF != static_cast<ArmMemAccessF>(ramAccessF) || e.key != hostTlbKey(t.gen, va, cpu->privileged)) return nullptr;
    const uint32_t page = (va + e.delta) & ~0xfffu;
    if (page < e.pa || uint64_t(page) + 0x1000 > e.ub) return nullptr;
    auto *ram = static_cast<struct ArmRam *>(e.uD);
    return write ? ramDirectWritePage(ram, page) : static_cast<uint8_t *>(ramResolveAddress(ram, page, 0x1000));
}

bool cpuJitRead(ArmCpu *cpu, uint32_t va, unsigned size, void *buf, uint_fast8_t *fsr) {
    if (va & (size - 1)) {
        *fsr = 0;
        return false;
    }
    switch (size) {
        case 1: return cpuPrvJitMemOp<1, false>(cpu, buf, va, fsr);
        case 2: return cpuPrvJitMemOp<2, false>(cpu, buf, va, fsr);
        case 4: return cpuPrvJitMemOp<4, false>(cpu, buf, va, fsr);
        case 8: return cpuPrvJitMemOp<8, false>(cpu, buf, va, fsr);
    }
    return false;
}

// An ARM920T Fast blocks store to a page an earlier store sent to leanWrite: the same call, without the translation
// and the page lookups. 1 if leanWrite took it, -1 if it refused (an exit, as cpuJitWrite's refusal with fsr 0), 0 for
// cpuJitWrite. A refusal drops the page, so the next store looks it up again.
int cpuJitLeanDeviceWrite(ArmCpu *cpu, uint32_t va, unsigned size, uint32_t value, uint32_t ranNow) {
    if (!cpu->leanRun || !cpu->leanJit || cpu->nativeCallDepth || size > 4 || (va & (size - 1))) return 0;
    auto &e = cpu->mem->hostTlb.leanDeviceWrite[(va >> 12) & 15];
    if (!(e.pa & 1) || e.key != hostTlbKey(cpu->mem->hostTlb.gen, va, cpu->privileged)) return 0;
    const uint32_t ran = ranNow > cpu->jitCharged ? ranNow - cpu->jitCharged : 0;
    const uint32_t left = ran + 1 < cpu->leanBudget ? cpu->leanBudget - ran - 1 : 0;
    uint32_t cost = 0;
    if (cpu->leanWrite(cpu->leanContext, (e.pa & ~0xfffu) | (va & 0xfffu), size, value, ran, left, &cost)) {
        cpu->leanBudget -= cost;
        ++cpu->leanBus;
        return 1;
    }
    e = {};
    cpu->leanExit = true;
    return -1;
}

bool twgfxhle::WriteRing(ArmCpu *cpu, uint32_t pa, const Write *words, unsigned count, uint32_t ranNow) {
    if (!cpu->leanRun || !cpu->leanJit || cpu->nativeCallDepth || !hook.ring) return false;
    const uint32_t ran = ranNow > cpu->jitCharged ? ranNow - cpu->jitCharged : 0;
    const uint32_t left = ran + 1 < cpu->leanBudget ? cpu->leanBudget - ran - 1 : 0;
    uint32_t cost = 0;
    if (!hook.ring(cpu->leanContext, pa, words, count, ran, left, &cost)) return false;
    cpu->leanBudget -= cost;
    cpu->leanBus += count;
    cpu->jitAccessPc = 0;
    return true;
}

bool cpuJitHleDeviceWrite(ArmCpu *cpu, uint32_t pa, uint32_t value, uint32_t pc, uint32_t ranNow, Arm920HleWrite write) {
    if (!cpu->leanRun || !cpu->leanJit || cpu->nativeCallDepth || !write) return false;
    for (const bool full : {false, true}) {
        const uint32_t ran = ranNow > cpu->jitCharged ? ranNow - cpu->jitCharged : 0;
        const uint32_t left = ran + 1 < cpu->leanBudget ? cpu->leanBudget - ran - 1 : 0;
        uint32_t cost = 0;
        cpu->jitAccessPc = pc;
        const bool ok = write(cpu->leanContext, pa, value, pc, ran, left, &cost, full);
        cpu->jitAccessPc = 0;
        if (ok) {
            cpu->leanBudget -= cost;
            ++cpu->leanBus;
            return true;
        }
    }
    return false;
}

// An ARM920T Fast blocks store to a RAM page holding code that an earlier store took through the lean slow path:
// when it meets no translated or decoded code it is written straight to the page, as that path would, and true is
// returned. False leaves it to cpuJitWrite. The entry holds while the host TLB generation and privilege do.

bool cpuJitCodePageWrite(ArmCpu *cpu, uint32_t va, unsigned size, uint32_t value) {
    if (!cpu->leanRun || !cpu->leanJit || cpu->nativeCallDepth || size > 4 || (va & (size - 1))) return false;
    auto &e = cpu->jitCodeWrite[(va >> 12) & 15];
    const struct HostTlb &t = cpu->mem->hostTlb;
    if (e.key != hostTlbKey(t.gen, va, cpu->privileged) || e.epoch != t.epoch || !e.host) return false;
    const uint32_t pa = cpuPrvArm920FoldPa(cpu, e.pa | (va & 0xfffu));
    const bool jitPage = cpu->jitCode && cpu->jitCode->page(pa), leanPage = cpu->leanCode && cpu->leanCode->page(pa);
    if (!jitPage && !leanPage) {
        // No code left: the slow path fills a host TLB write entry instead.
        e = {};
        return false;
    }
    // Aligned and at most 4 bytes, so the store is inside one word and one line. A store to code or a walked
    // table word drops or notes it as the slow path would, before the store.
    if ((jitPage && cpu->jitCode->hitWord(pa)) || (leanPage && cpu->leanCode->hitLine(pa)))
        cpuPrvArm920Stored(cpu, pa, size, &value);
    memcpy(e.host + (va & 0xfffu), &value, size);
    cpu->leanBus += e.counted;
    if (unlikely(cpu->saLate)) cpuSa1100LateAccess(cpu, cpuPrvMva(cpu, va), true, e.info & 1, e.info & 2,
                                                   cpuSa1100LateNow(cpu));
    return true;
}

const uint64_t *cpuJitStoreWords(ArmCpu *cpu, uint32_t va, const uint8_t *host) {
    if (!cpu->jitCode || !host) return nullptr;
    const auto &e = cpu->jitCodeWrite[(va >> 12) & 15];
    const struct HostTlb &t = cpu->mem->hostTlb;
    const uint64_t key = hostTlbKey(t.gen, va, cpu->privileged);
    if (e.key != key || e.epoch != t.epoch || e.host != host) {
        const auto &s = cpu->jitSubpageWrite[(va >> 12) & 15];
        if (s.key != key || s.epoch != t.epoch || s.host != host || !s.allowed) return nullptr;
        const uint32_t pa = cpuPrvArm920FoldPa(cpu, s.pa);
        auto &list = cpu->jitCode->subpaged;
        for (auto &m : list)
            if (m->pa == pa && m->allowed == s.allowed) return m->mask;
        // A handful in practice; past this the pages go through the callback as before.
        if (list.size() >= 64) return nullptr;
        list.push_back(std::make_unique<Arm920CodeMap::Subpaged>());
        list.back()->pa = pa;
        list.back()->allowed = s.allowed;
        cpuPrvSubpagedSync(cpu, *list.back());
        return list.back()->mask;
    }
    const uint32_t pa = cpuPrvArm920FoldPa(cpu, e.pa);
    uint64_t *&m = cpu->jitCode->store[pa >> 18];
    if (!m) {
        m = new uint64_t[64 * 16]();
        for (uint32_t p = 0; p < 64; p++) cpuPrvStoreWordsSync(cpu, (pa & ~0x3ffffu) | (p << 12));
    }
    return m + ((pa >> 12) & 63) * 16;
}

bool cpuJitWrite(ArmCpu *cpu, uint32_t va, unsigned size, const void *buf, uint_fast8_t *fsr) {
    if (va & (size - 1)) {
        *fsr = 0;
        return false;
    }
    void *b = const_cast<void *>(buf);
    switch (size) {
        case 1: return cpuPrvJitMemOp<1, true>(cpu, b, va, fsr);
        case 2: return cpuPrvJitMemOp<2, true>(cpu, b, va, fsr);
        case 4: return cpuPrvJitMemOp<4, true>(cpu, b, va, fsr);
        case 8: return cpuPrvJitMemOp<8, true>(cpu, b, va, fsr);
    }
    return false;
}

// ARM920T Fast blocks: the lean TLB's page for va, live only for plain pages the MMU allows now in this mode.
// Its write entries are dropped whenever a page gets translated code (cpuPrvJitNoteArm920Code), and the slow
// path that fills one again only does so once the page holds no code (cpuPrvArm920Stored), so a writable
// page holds no code.
static uint8_t *cpuPrvJitArm920Page(ArmCpu *cpu, uint32_t va, bool write) {
    if (!cpu->jitBlocks || cpu->model == ArmCpuModel::arm7100) return nullptr;
    const struct HostTlb &t = cpu->mem->hostTlb;
    const struct HostTlbEntry &e = (write ? t.write : t.read)[(va >> 12) & (HOST_TLB_SIZE - 1)];
    if (e.key != hostTlbKey(t.gen, va, cpu->privileged)) return nullptr;
    return (uint8_t *)((e.addend & ~uintptr_t(1)) + (va & ~0xfffu));
}

uint8_t *cpuJitReadPage(ArmCpu *cpu, uint32_t va) {
    if (cpuPrvFastBlocksModel(cpu)) return cpuPrvJitArm920Page(cpu, va, false);
    const struct HostTlb &t = cpu->mem->hostTlb;
    const struct HostTlbEntry &e = t.read[(va >> 12) & (HOST_TLB_SIZE - 1)];
    if (e.key != hostTlbKey(t.gen, va, cpu->privileged)) return nullptr;
    return (uint8_t *)(e.addend + (va & ~0xfffu));
}

// Host address of the RAM page holding va if a store there would take the host TLB's
// fast path for the current privilege (so the MMU allows it in this mode with the current
// domains), marked dirty as ramDirectWritePage does. Null for anything else.
uint8_t *cpuJitWritePage(ArmCpu *cpu, uint32_t va) {
    if (cpuPrvFastBlocksModel(cpu)) return cpuPrvJitArm920Page(cpu, va, true);
    if (cpu->nativeCallDepth) return nullptr;
    const struct HostTlb &t = cpu->mem->hostTlb;
    const struct HostTlbEntry &e = t.write[(va >> 12) & (HOST_TLB_SIZE - 1)];
    if (!t.ram || e.key != hostTlbKey(t.gen, va, cpu->privileged)) return nullptr;
    return ramDirectWritePage(t.ram, va + uint32_t(e.addend));
}

void cpuJitNoteSaDataPage(ArmCpu *cpu, uint32_t va, bool write) {
    const uint32_t pa = cpu->saHostTlbPa[write][(va >> 12) & (HOST_TLB_SIZE - 1)];
    cpuSa1100LateJitDataMap(cpu, cpuPrvMva(cpu, va), pa, cpu->privileged);
}

uint8_t *cpuJitSubpagedPage(ArmCpu *cpu, uint32_t va, bool write) {
    if (!cpu->xscale || cpu->nativeCallDepth) return nullptr;
    ArmMmu *mmu = cpu->memorySystem.mmu;
    if (mmuGetTTP(mmu) == MMU_DISABLED_TTP) return nullptr;
    const uint32_t mva = cpuPrvXscaleMva(cpu, va) & ~0xfffu;
    uint32_t access, tlbPa;
    if (mmuTlbEntryAccess(mmu, mva, &access, &tlbPa) || !mmuPageWhollyAllowed(mmu, mva, cpu->privileged, write))
        return nullptr;
    const MMUTranslateResult r = mmuTranslateInspectAccess(mmu, mva, cpu->privileged, write);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return nullptr;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r);
    const struct ArmMemRegion &region = cpu->mem->regions[REGION_RAM];
    if (pa & 0xfffu || !region.ub || !region.uD || region.pa > pa || uint64_t(pa) + 0x1000 > region.ub) return nullptr;
    struct ArmRam *ram = (struct ArmRam *)region.uD;
    if (pa < ram->adr || uint64_t(pa - ram->adr) + 0x1000 > ram->sz) return nullptr;
    if (write) return ramDirectWritePage(ram, pa);
    return (uint8_t *)ram->buf.buffer + (pa - ram->adr);
}

// Store word masks for wholly writable pages with flagged lines (FROND_JIT_FLAGGED_MASKS=0 turns them off and sends
// table lines whole), and by word on table lines (1 forces that on). With word hide (jitTableWordsWritten gets the
// stored word) a store to a clean line's unwatched word changes nothing, so it goes inline; a store to any word of a
// dirty line ends the run, so those lines go whole. Without word hide every store to a line with walked words ends
// the run, and with late charges where runs end moves the settles and so the guest, so with late charges and no
// word hide table lines go whole.
static int cpuPrvFlaggedMasksMode() {
    static const int mode = [] {
        const char *v = getenv("FROND_JIT_FLAGGED_MASKS");
        return v && *v ? atoi(v) : -1;
    }();
    return mode;
}

bool cpuJitSubpagedStoreWords(ArmCpu *cpu, uint32_t va, const uint8_t *host, uint64_t *mask, uint32_t *allowed) {
    if (!cpu->xscale || cpu->nativeCallDepth || !host) return false;
    ArmMmu *mmu = cpu->memorySystem.mmu;
    if (mmuGetTTP(mmu) == MMU_DISABLED_TTP) return false;
    const uint32_t mva = cpuPrvXscaleMva(cpu, va);
    const MMUTranslateResult r = mmuTranslateInspectAccess(mmu, mva, cpu->privileged, true);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu;
    const struct ArmMemRegion &region = cpu->mem->regions[REGION_RAM];
    if (!region.ub || !region.uD || region.pa > pa || uint64_t(pa) + 0x1000 > region.ub) return false;
    struct ArmRam *ram = (struct ArmRam *)region.uD;
    if (pa < ram->adr || uint64_t(pa - ram->adr) + 0x1000 > ram->sz) return false;
    if ((const uint8_t *)ram->buf.buffer + (pa - ram->adr) != host) return false;
    const uint32_t ok = mmuPageWriteSubpages(mmu, mva & ~0xfffu, cpu->privileged, pa);
    *allowed = ok;  // 15 on a refusal: every subpage takes stores
    const uint8_t *lines = ram->codeLines ? ram->codeLines + ((pa - ram->adr) >> 6) : nullptr;
    bool flagged = false;
    if (lines)
        for (unsigned line = 0; line < 64; line++) flagged |= lines[line] != 0;
    // A wholly writable page only comes here with flagged lines (the vector page, the first-level table page).
    const int mode = cpuPrvFlaggedMasksMode();
    const bool fine = mode < 0 ? cpuJitWordHide(cpu) || !cpu->lateOn : mode == 1;
    if (!ok || (ok == 15 && (!flagged || !mode))) return false;
    if (!ramMaskedWritePage(ram, pa)) return false;
    for (unsigned i = 0; i < 16; i++) mask[i] = (ok >> (i >> 2)) & 1 ? 0 : ~uint64_t(0);
    if (flagged) {
        // Code lines go to the callbacks whole, and table lines too when not fine; otherwise a line flagged only for
        // table words sends just the words the JIT watches there (walks, kept entries, HLE marks), or the whole line
        // while it's dirty. Words watched and lines dirtied later are added (jitHintWordWatched, HintLineWhole); a
        // cleaned line drops the page's masks.
        uint64_t watched[16] = {};
        bool haveWatched = false;
        for (unsigned line = 0; line < 64; line++) {
            const uint64_t lineBits = uint64_t(0xffff) << ((line & 3) * 16);
            if ((lines[line] & ~RAM_LINE_TABLE) || (lines[line] && !fine)) {
                mask[line >> 2] |= lineBits;
            } else if (lines[line]) {
                if (!haveWatched) {
                    jitTableWatchedWords(cpu->jit, pa, watched);
                    haveWatched = true;
                }
                mask[line >> 2] |= watched[line >> 2] & lineBits;
            }
        }
    }
    *allowed = ok;
    return true;
}

// Code is read like icacheFetch reads it: ROM from its peephole copy, which holds the PACE
// entry and peephole patches the data side doesn't see. This is the host TLB's page for va,
// moved to the peephole copy for ROM.
static uint8_t *cpuPrvJitHostCodePage(ArmCpu *cpu, uint32_t va) {
    uint8_t *page = cpuJitReadPage(cpu, va);
    const struct ArmMemRegion &region = cpu->mem->regions[REGION_ROM];
    if (!page || !region.uD) return page;
    struct ArmRom *rom = (struct ArmRom *)region.uD;
    uint8_t *data = (uint8_t *)romGetData(rom);
    if (page < data || page >= data + romGetSize(rom)) return page;
    return (uint8_t *)romGetPeepholeBuffer(rom) + (page - data);
}

// ARM920T Fast blocks: plain pages only, straight from memory: Fast keeps no I-cache contents.
static bool cpuPrvJitFetchMva(ArmCpu *cpu, uint32_t mva, uint32_t *word) {
    ArmMmu* mmu = cpu->memorySystem.mmu;
    const bool liveOnly = cpu->model == ArmCpuModel::arm7100 ||
                          (cpu->model == ArmCpuModel::sa1100 && cpu->ic->arm920Enabled && !cpu->saLate);
    // An interpreted fetch installs each new mapping on cache-backed CPUs.
    if (liveOnly && mmuIsOn(mmu) && !mmuTlbLive(mmu, mva)) return false;
    // StrongARM late charges: an install's code check and an ahead snapshot come at times the host picks
    // (background compiles), so they walk without filling the TLB, which the guest would see after a table edit.
    const MMUTranslateResult r = liveOnly ? mmuTranslateInspectAccess(mmu, mva, cpu->privileged, false)
                               : cpu->jitFetchNoFill && cpu->saLate ? mmuTranslateWithoutFill(mmu, mva, cpu->privileged, false)
                                                     : mmuTranslate(mmu, mva, cpu->privileged, false);
    if (!MMU_TRANSLATE_RESULT_OK(r) || !cpu->leanPage) return false;
    // StrongARM late charges: generated code logs a fetch per line, so it runs only cached code.
    if (cpu->saLate && (!cpu->ic->arm920Enabled || (mmuIsOn(mmu) && !MMU_TRANSLATE_RESULT_CACHEABLE(r)))) return false;
    bool counted;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r);
    const uint8_t *page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &counted);
    if (!page) return false;
    memcpy(word, page + (pa & 0xfffu), 4);
    return true;
}

bool cpuJitFetchMva(ArmCpu *cpu, uint32_t mva, uint32_t *word) {
    if (cpu->xscale) {
        const MMUTranslateResult r = mmuTranslateCached<false>(cpu->memorySystem.mmu, mva & ~3u, cpu->privileged);
        if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
        const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r);
        return memIsMemory(cpu->mem, pa, 4) && memInstructionFetch<4>(cpu->mem, pa, word);
    }
    if (!cpuPrvFastBlocksModel(cpu) || !cpu->jitBlocks) return false;
    return cpuPrvJitFetchMva(cpu, mva & ~3u, word);
}

bool cpuJitFetchPa(ArmCpu *cpu, uint32_t pa, uint32_t *word) {
    if (cpu->xscale)
        return memIsMemory(cpu->mem, pa & ~3u, 4) && memInstructionFetch<4>(cpu->mem, pa & ~3u, word);
    if (!cpuPrvFastBlocksModel(cpu) || !cpu->jitBlocks || !cpu->leanPage) return false;
    bool counted;
    const uint8_t *page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &counted);
    if (!page) return false;
    memcpy(word, page + (pa & 0xffcu), 4);
    return true;
}

bool cpuJitFetch(ArmCpu *cpu, uint32_t va, uint32_t *word) {
    va &= ~3u;
    if (cpu->model == ArmCpuModel::arm1136jfs) {
        uint32_t words[8];
        if (!cpuArm1136JitLine(cpu, va, words)) return false;
        *word = words[(va & 31) / 4];
        return true;
    }
    if (cpuModelIsArm710(cpu->model) && cpu->jitBlocks) return cpuPrvJitFetchMva(cpu, va, word);
    if (cpuModelHasSplitCache(cpu->model)) {
        if (cpu->jitBlocks) return cpuPrvJitFetchMva(cpu, cpuPrvMva(cpu, va), word);  // the MMU sees the MVA
        uint_fast8_t fsr;
        return icacheArm920Word(cpu->ic, va, cpu->privileged, &fsr, word);
    }
    if (const uint8_t *page = cpuPrvJitHostCodePage(cpu, va)) {
        memcpy(word, page + (va & 0xfffu), 4);
        return true;
    }
    const MMUTranslateResult r = mmuTranslateCached<false>(cpu->memorySystem.mmu, cpuPrvXscaleMva(cpu, va), cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    if (cpu->jitMemoryOnly && !memIsMemory(cpu->mem, MMU_TRANSLATE_RESULT_PA(r), 4)) {
        cpu->jitRefused = true;
        return false;
    }
    return memInstructionFetch<4>(cpu->mem, MMU_TRANSLATE_RESULT_PA(r), word);
}

void cpuJitMemoryOnly(ArmCpu *cpu, bool on) {
    cpu->jitMemoryOnly = on;
    if (on) cpu->jitRefused = false;
}

bool cpuJitRefused(const ArmCpu *cpu) { return cpu->jitRefused; }

void cpuJitFetchNoFill(ArmCpu *cpu, bool on) { cpu->jitFetchNoFill = on; }

bool cpuJitCodePa(ArmCpu *cpu, uint32_t va, uint32_t *pa, uint32_t *access) {
    ArmMmu* mmu = cpu->memorySystem.mmu;
    if (cpu->model == ArmCpuModel::arm7100 && mmuIsOn(mmu) && !mmuTlbLive(mmu, va)) {
        *access = 0;
        return false;
    }
    const MMUTranslateResult r = mmuTranslateCodeAccess(mmu, va, access);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    *pa = cpuPrvArm920FoldPa(cpu, MMU_TRANSLATE_RESULT_PA(r));
    return true;
}

// A page table word's host address for mmuTranslateCodeAccessMemo: RAM through the lean path's pages.
static const uint8_t *cpuPrvTableWord(void *ctx, uint32_t pa) {
    ArmCpu *cpu = (ArmCpu *)ctx;
    bool counted;
    if (cpu->xscale || cpuJitKeepsTables(cpu)) {
        const auto *ram = (const ArmRam *)cpu->mem->regions[REGION_RAM].uD;
        if (!ram || pa < ram->adr || uint64_t(pa) + 4 > uint64_t(ram->adr) + ram->sz) return nullptr;
        return ram->buf.buffer + (pa - ram->adr);
    }
    const uint8_t *page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &counted);
    return page ? page + (pa & 0xffcu) : nullptr;
}

bool cpuJitKeepsTables(const ArmCpu *cpu) { return cpu->epocKernel && cpu->model == ArmCpuModel::arm925t; }

uint32_t cpuJitTtb(ArmCpu *cpu) { return mmuGetTTP(cpu->memorySystem.mmu); }

uint32_t cpuJitTlbOtherPages(ArmCpu *cpu, const MmuPageMapping *pages, uint32_t n, uint32_t *other) {
    return mmuTlbOtherPages(cpu->memorySystem.mmu, pages, n, other);
}
bool cpuJitTlbLive(ArmCpu *cpu, uint32_t va) { return mmuTlbLive(cpu->memorySystem.mmu, va); }

void cpuJitSetFillWatch(ArmCpu *cpu, const uint8_t *pages) { mmuSetFillWatch(cpu->memorySystem.mmu, pages); }

uint32_t cpuJitWatchedFills(ArmCpu *cpu, const uint32_t **pages) {
    return mmuWatchedFills(cpu->memorySystem.mmu, pages);
}

bool cpuJitCodePaMemo(ArmCpu *cpu, uint32_t va, uint32_t *pa, uint32_t *access, MmuCodeWalkMemo *memo) {
    // The ARM710A checks live mappings and does not keep a page table walk memo.
    if (!cpu->xscale && !cpuJitKeepsTables(cpu) &&
        (cpu->model == ArmCpuModel::arm7100 || !cpuPrvFastBlocksModel(cpu) || !cpu->jitBlocks || !cpu->leanPage))
        return cpuJitCodePa(cpu, va, pa, access);
    const MMUTranslateResult r =
        mmuTranslateCodeAccessMemo(cpu->memorySystem.mmu, va, access, memo, cpuPrvTableWord, cpu);
    // The table words by their first copy too, as stores report them (cpuPrvArm920Stored).
    if (memo->n != 0xff)
        for (uint8_t i = 0; i < memo->n; i++) memo->pa[i] = cpuPrvArm920FoldPa(cpu, memo->pa[i]);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    *pa = cpuPrvArm920FoldPa(cpu, MMU_TRANSLATE_RESULT_PA(r));
    return true;
}

void cpuJitWalkMemo(ArmCpu *cpu, uint32_t va, MmuCodeWalkMemo *memo) {
    memo->result = mmuWalkPageMemo(cpu->memorySystem.mmu, va, &memo->access, memo, cpuPrvTableWord, cpu);
    if (memo->n == 0xff) memo->n = 0;
    for (uint8_t i = 0; i < memo->n; i++) memo->pa[i] = cpuPrvArm920FoldPa(cpu, memo->pa[i]);
}

uint32_t cpuJitMemoPage(ArmCpu *cpu, const MmuCodeWalkMemo *memo) {
    if (!MMU_TRANSLATE_RESULT_OK(memo->result)) return ~0u;
    return cpuPrvArm920FoldPa(cpu, MMU_TRANSLATE_RESULT_PA(memo->result)) >> 12;
}

// The host page of RAM outside primary RAM (cpuJitSramPage). Null for anything else.
static const uint8_t *cpuPrvOtherRamPage(ArmCpu *cpu, uint32_t pa) {
    for (const struct ArmMemRegion &r : cpu->mem->regions)
        if (r.aF == static_cast<ArmMemAccessF>(ramAccessF) && r.uD && pa >= r.pa && uint64_t(pa) + 0x1000 <= r.ub)
            return static_cast<const uint8_t *>(ramResolveAddress(static_cast<struct ArmRam *>(r.uD), pa, 0x1000));
    return nullptr;
}

int cpuJitPageWords(ArmCpu *cpu, uint32_t va, const uint8_t *hostPage, bool write, const uint8_t **words,
                    uint32_t *pas) {
    const bool keeps = cpuJitKeepsTables(cpu);
    if (!cpu->xscale && !keeps && (!cpuPrvFastBlocksModel(cpu) || !cpu->jitBlocks || !cpu->leanPage)) return -1;
    ArmMmu *mmu = cpu->memorySystem.mmu;
    if (mmuGetTTP(mmu) == MMU_DISABLED_TTP) return 0;
    MmuCodeWalkMemo memo;
    uint32_t access;
    const uint32_t mva = cpuPrvMva(cpu, va);
    const MMUTranslateResult r = mmuWalkPageMemo(mmu, mva, &access, &memo, cpuPrvTableWord, cpu);
    if (!MMU_TRANSLATE_RESULT_OK(r) || memo.n == 0xff || !mmuAccessWhollyAllows(mmu, access, cpu->privileged, write))
        return -1;
    // The entry is listed by the TLB entry's domain and AP (cpuJitPageClientAccess), so those have to be the walk's.
    uint32_t tlbAccess, tlbPa;
    if (mmuTlbEntryAccess(mmu, mva, &tlbAccess, &tlbPa) &&
        (tlbAccess != access || tlbPa != (MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu)))
        return -1;
    bool counted;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu;
    const uint8_t *page = cpu->xscale || keeps ? cpuPrvTableWord(cpu, pa)
                                               : cpu->leanPage(cpu->leanContext, pa, false, &counted);
    if (!page && keeps) page = cpuPrvOtherRamPage(cpu, pa);
    if (page != hostPage) return -1;
    int n = 0;
    for (uint8_t i = 0; i < memo.n; i++) {
        bool seen = false;
        for (int k = 0; k < n; k++) seen |= words[k] == memo.word[i];
        if (seen) continue;
        if (n == kJitPageWords) return -1;
        pas[n] = cpuPrvArm920FoldPa(cpu, memo.pa[i]);
        words[n++] = memo.word[i];
    }
    return n;
}

bool cpuJitAccessReadable(ArmCpu *cpu, uint32_t access) {
    return mmuAccessReadable(cpu->memorySystem.mmu, access, cpu->privileged);
}

uint64_t cpuJitPermContext(ArmCpu *cpu) {
    ArmMmu *mmu = cpu->memorySystem.mmu;
    return uint64_t(mmuGetDomainCfg(mmu)) | (uint64_t(mmuGetS(mmu)) << 32) | (uint64_t(mmuGetR(mmu)) << 33);
}

// A store to a flagged RAM line of the page: drop the JIT's blocks it overlaps, any fetch buffer it hit
// and the idle, delay and poll matches on the page. With JIT code on the page the flags stay until
// jitRun sets them from the code left (cpuJitSetCodeLines); otherwise they're cleared now and the fetch
// buffers left are watched again. data: the bytes being stored, with the old ones still in the page (null for
// host writes and DMA); table and keep words use it for aligned word stores.
static void cpuPrvJitCodeWritten(void *ctx, uint8_t *page, uint8_t *flags, uint32_t offset, uint32_t size,
                                 const void *data) {
    ArmCpu *cpu = (ArmCpu *)ctx;
    if (cpu->jit && cpu->xscale) {
        // Lines flagged only for table words hold no code, fetch buffer or match, and a word stored over itself
        // moves no mapping.
        uint8_t code = 0;
        for (uint32_t line = offset >> 6; line <= (offset + size - 1) >> 6; line++) code |= flags[line];
        const auto *ram = (const ArmRam *)cpu->mem->regions[REGION_RAM].uD;
        if (!(code & ~RAM_LINE_TABLE) && ram && uintptr_t(page) - uintptr_t(ram->buf.buffer) < ram->sz) {
            if (data && size == 4 && !(offset & 3) && !std::memcmp(page + offset, data, 4)) return;
            jitTableWordsWritten(cpu->jit, ram->adr + uint32_t(page - ram->buf.buffer) + offset, size, data);
            return;
        }
    }
    cpuPrvIdleForget(cpu, page);
    icacheDropFetchedHost(cpu->ic, page + offset, size);
    if (cpu->jit && cpu->xscale) {
        const auto *ram = (const ArmRam *)cpu->mem->regions[REGION_RAM].uD;
        if (ram && uintptr_t(page) - uintptr_t(ram->buf.buffer) < ram->sz) {
            const uint32_t pa = ram->adr + uint32_t(page - ram->buf.buffer) + offset;
            jitTableWordsWritten(cpu->jit, pa, size, data);
        }
    }
    if (cpu->jit && jitCodeWritten(cpu->jit, page, offset, size)) return;
    for (unsigned i = 0; i < (0x1000 >> 6); i++) flags[i] &= RAM_LINE_TABLE;
    icacheWatchFetchBuffers(cpu->ic);
}

void cpuJitSetCodeLines(ArmCpu *cpu, uint8_t *hostPage, uint8_t *flags, uint64_t lines) {
    bool protectedPage = false;
    for (unsigned i = 0; i < (0x1000 >> 6); i++) {
        flags[i] = (flags[i] & RAM_LINE_TABLE) | ((lines >> i) & 1);
        protectedPage |= flags[i] != 0;
    }
    // A flag set here may be on a line no compile flagged since the page was last made writable.
    if (protectedPage) jitWriteProtectPage(cpu->jit, hostPage);
    cpuPrvIdleForget(cpu, hostPage);
    icacheWatchFetchBuffers(cpu->ic);
}

void cpuJitSetArm920CodeWords(ArmCpu *cpu, uint32_t pa, const uint64_t *words) {
    pa = cpuPrvArm920FoldPa(cpu, pa);
    if (!cpu->jitCode || !cpu->jitCode->page(pa)) return;
    uint64_t any = 0;
    for (unsigned i = 0; i < 16; i++) any |= words[i];
    if (any) cpu->jitCode->setWords(pa, words);
    else cpu->jitCode->clearPage(pa);
    cpuPrvStoreWordsSync(cpu, pa);
}

// Fast only. The fetch buffers keep a line's old words until the guest invalidates, as an
// XScale does, and Exact runs them. Fast drops a buffer when a store hits its line instead:
// the JIT runs code past a buffered line without moving the buffers on, so the old words
// would otherwise run long after Exact had refetched. Flags the line's code flag, which
// every store to RAM checks (interpreter, the JIT's callbacks, DMA, ramMarkDirty), and sends
// the JIT's direct stores to the page back through the callbacks.
const uint8_t *cpuPrvJitWatchFetch(void *ctx, uint32_t pa) {
    ArmCpu *cpu = (ArmCpu *)ctx;
    uint8_t *lines;
    uint8_t *page = memWatchRamCode(cpu->mem, pa, cpuPrvJitCodeWritten, cpu, &lines);
    if (!page) return nullptr;
    uint8_t &flag = lines[(pa & 0xfffu) >> 6];
    if (!(flag & 1)) {
        // Set on a table line too, so its store word masks (cpuJitSubpagedStoreWords) take the whole line.
        flag |= 1;
        jitWriteProtectPage(cpu->jit, page);
    }
    return page + (pa & 0xfffu);
}

uint8_t *cpuJitWatchCode(ArmCpu *cpu, uint32_t pa, uint8_t **lines, bool &rom) {
    *lines = nullptr;
    rom = false;
    if (cpuPrvFastBlocksModel(cpu) && cpu->jitBlocks) {
        // ARM920T Fast blocks: a RAM page gets its jitCode bit, and a newly marked one loses its lean TLB
        // entries (so the JIT's page table empties too), so every later store to it is checked against the
        // lines translation read (cpuJitNoteArm920Code).
        // The single-step JIT (no blocks) watches RAM lines like the other cores.
        if (!cpu->leanPage) return nullptr;
        bool ram = false;
        uint8_t *page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &ram);
        rom = page && !ram;
        if (page && ram && cpu->jitCode->note(cpuPrvArm920FoldPa(cpu, pa), false)) hostTlbFlush(&cpu->mem->hostTlb);
        return page;
    }
    if (uint8_t *page = memWatchRamCode(cpu->mem, pa, cpuPrvJitCodeWritten, cpu, lines)) return page;
    const struct ArmMemRegion &region = cpu->mem->regions[REGION_ROM];
    if (!region.ub || !region.uD || pa < region.pa || pa >= region.ub) return nullptr;
    struct ArmRom *image = (struct ArmRom *)region.uD;
    uint8_t *data = (uint8_t *)romResolveAddress(image, pa & ~0xfffu, 0x1000);
    if (!data) return nullptr;
    return (uint8_t *)romGetPeepholeBuffer(image) + (data - (uint8_t *)romGetData(image));
}

bool cpuJitWatchTableWord(ArmCpu *cpu, uint32_t pa) {
    if (cpu->xscale) {
        if (!cpuPrvTableWord(cpu, pa)) return false;
        uint8_t *lines;
        uint8_t *page = memWatchRamCode(cpu->mem, pa, cpuPrvJitCodeWritten, cpu, &lines);
        if (!page) return false;
        uint8_t &flag = lines[(pa & 0xfffu) >> 6];
        if (!flag) jitWriteProtectPage(cpu->jit, page);
        else jitHintWordWatched(cpu->jit, page, pa & 0xffcu);
        flag |= RAM_LINE_TABLE;
        return true;
    }
    if (!cpu->jitCode) return false;
    pa = cpuPrvArm920FoldPa(cpu, pa);
    // A newly marked page loses its host TLB entries, so its stores come through cpuPrvArm920Stored.
    if (cpu->jitCode->note(pa, false)) hostTlbFlush(&cpu->mem->hostTlb);
    cpu->jitCode->noteWord(pa);
    cpuPrvStoreWordsNote(cpu, pa);
    return true;
}

void cpuJitNoteArm920Code(ArmCpu *cpu, uint32_t pa) {
    pa = cpuPrvArm920FoldPa(cpu, pa);
    if (cpu->jitCode && cpu->jitCode->page(pa)) {
        cpu->jitCode->noteWord(pa);
        cpuPrvStoreWordsNote(cpu, pa);
    }
}

void cpuJitForgetCode(ArmCpu *cpu) {
    // The code lines' flags go, so stores to an idle loop's lines would no longer be seen.
    cpuPrvIdleForget(cpu);
    if (cpu->jitCode) cpuPrvCodeMapClear(cpu, cpu->jitCode);
    memForgetRamCode(cpu->mem, false);
    icacheWatchFetchBuffers(cpu->ic);
}

void cpuJitForgetTableLines(ArmCpu *cpu) {
    if (cpu->xscale) memForgetRamCode(cpu->mem, true);
}

bool cpuJitXscale(const ArmCpu *cpu) { return cpu->xscale; }

uint32_t cpuJitMapGen(ArmCpu *cpu) { return mmuFlushCount(cpu->memorySystem.mmu); }

// The host TLB's keys hold the privilege, so its generation alone covers both levels. A
// domain change that only adds rights keeps the host TLB, so gains are counted in too.
uint64_t cpuJitPageGen(ArmCpu *cpu) { return cpuPrvJitPageGen(cpu); }

void cpuJitSoftFlushes(ArmCpu *cpu, uint32_t *epoch, uint32_t *pid, uint32_t *tlb) {
    const struct HostTlb &t = cpu->mem->hostTlb;
    *epoch = t.epoch;
    *pid = t.pidFlushes;
    *tlb = t.tlbFlushes;
}

int cpuJitPageClientAccess(ArmCpu *cpu, uint32_t va, bool privileged) {
    if (cpuPrvHasFcse(cpu)) va = cpuPrvMva(cpu, va);
    return mmuPageClientAccess(cpu->memorySystem.mmu, va, privileged);
}

bool cpuJitSlowPath(ArmCpu *cpu) { return cpu->slowPath != 0; }

const uint32_t *cpuJitSlowPathSlot(ArmCpu *cpu) { return &cpu->slowPath; }

uint32_t *cpuJitSpsr(ArmCpu *cpu) { return &cpu->SPSR; }

// Generated code loads and stores these as whole little-endian words.
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);
static_assert(offsetof(ArmCpu, waitingIrqs) % 4 == 0 && offsetof(ArmCpu, waitingFiqs) == offsetof(ArmCpu, waitingIrqs) + 2);
static_assert(offsetof(ArmCpu, Q) % 4 == 0 && offsetof(ArmCpu, I) == offsetof(ArmCpu, Q) + 2 &&
              offsetof(ArmCpu, F) == offsetof(ArmCpu, Q) + 3 && sizeof(bool) == 1);
uint32_t *cpuJitWaitingWord(ArmCpu *cpu) { return reinterpret_cast<uint32_t *>(&cpu->waitingIrqs); }
uint32_t *cpuJitInterruptMaskWord(ArmCpu *cpu) { return reinterpret_cast<uint32_t *>(&cpu->Q); }

uint32_t *cpuJitAccessPcSlot(ArmCpu *cpu) { return &cpu->jitAccessPc; }

bool cpuJitAccessPcMarked(const ArmCpu *cpu, uint32_t pc) {
    for (uint32_t i = 0; i < cpu->jitAccessPcCount; ++i)
        if (cpu->jitAccessPcs[i] == pc) return true;
    return false;
}

bool cpuJitSwiHalts(const ArmCpu *cpu, uint32_t returnPc) { return cpu->jitSwiHalt && cpu->jitSwiHalt == returnPc; }

bool cpuJitAccessPcsStartBlocks(const ArmCpu *cpu) { return cpu->jitAccessPcsStartBlocks; }

bool cpuJitPrivileged(ArmCpu *cpu) { return cpu->privileged; }
bool cpuJitAtBlit(const ArmCpu *cpu, uint32_t pc) { return cpu->blitHead && pc == cpu->blitHead; }

Pxa270wmmx *cpuJitWmmx(ArmCpu *cpu) { return cpu->wmmx; }

bool cpuJitWmmxCompiles(ArmCpu *cpu, uint32_t word) { return cpu->jit && jitWmmxCompiles(cpu->jit, word); }

void cpuJitIcacheInvalLine(ArmCpu *cpu, uint32_t va) { icacheInvalAddr(cpu->ic, va); }

// MRC and MCR p15, 0, Rd, c3: what cp15prvCoprocRegXferFunc does for CRn 3, any CRm and op2.
uint64_t cpuJitDomainCalls() { return jitDomainCalls(); }
uint64_t cpuJitCpsrInterprets() { return jitPsrInterprets(); }
uint32_t cpuJitGetDomain(ArmCpu *cpu) { return mmuGetDomainCfg(cpu->memorySystem.mmu); }
void cpuJitSetDomain(ArmCpu *cpu, uint32_t value) { mmuSetDomainCfg(cpu->memorySystem.mmu, value); }

// Rd goes through cpu->regs as execFn_cp_dp passes it, and is put back after.
bool cpuJitCp15Xfer(ArmCpu *cpu, uint32_t word, uint32_t *value) {
    const struct ArmCoprocessor &cp = cpu->coproc[15];
    const uint8_t rd = (word >> 12) & 15;
    const uint32_t saved = cpu->regs[rd];
    cpu->regs[rd] = *value;
    const bool ok = cp.regXfer && cp.regXfer(cpu, cp.userData, false, !!(word & (1u << 20)), (word >> 21) & 7, rd,
                                             (word >> 16) & 15, word & 15, (word >> 5) & 7);
    *value = cpu->regs[rd];
    cpu->regs[rd] = saved;
    return ok;
}

bool cpuJitCp7Xfer(ArmCpu *cpu, uint32_t word, uint32_t *value) {
    const struct ArmCoprocessor &cp = cpu->coproc[7];
    if (!(cpu->CPAR & (1u << 7)) || !cp.regXfer) return false;
    const uint8_t rd = (word >> 12) & 15;
    const uint32_t saved = cpu->regs[rd];
    cpu->regs[rd] = *value;
    const bool ok = cp.regXfer(cpu, cp.userData, false, !!(word & (1u << 20)), (word >> 21) & 7, rd,
                               (word >> 16) & 15, word & 15, (word >> 5) & 7);
    *value = cpu->regs[rd];
    cpu->regs[rd] = saved;
    return ok;
}

uint32_t cpuJitSwi(ArmCpu *cpu, uint32_t *regs, uint32_t cpsr) {
    cpu->flags = cpsr & 0xf0000000UL;
    cpu->Q = !!(cpsr & ARM_SR_Q);
    cpu->T = !!(cpsr & ARM_SR_T);
    memcpy(cpu->regs + 8, regs + 8, 7 * sizeof(uint32_t));
    cpu->curInstrPC = regs[REG_NO_PC] - (cpu->T ? 2 : 4);
    cpuPrvException(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_SWI, regs[REG_NO_PC], ARM_SR_MODE_SVC | ARM_SR_I);
    memcpy(regs + 8, cpu->regs + 8, 8 * sizeof(uint32_t));
    return cpuPrvMaterializeCPSR(cpu);
}

static uint64_t jitCpsrWrites;
uint64_t cpuJitCpsrWrites() { return jitCpsrWrites; }

uint32_t cpuJitSetCpsr(ArmCpu *cpu, uint32_t *regs, uint32_t cpsr, uint32_t mask, uint32_t value) {
    ++jitCpsrWrites;
    cpu->flags = cpsr & 0xf0000000UL;
    cpu->Q = !!(cpsr & ARM_SR_Q);
    cpu->T = !!(cpsr & ARM_SR_T);
    memcpy(cpu->regs + 8, regs + 8, 7 * sizeof(uint32_t));
    cpuPrvSetPSR<false>(cpu, mask, value);
    memcpy(regs + 8, cpu->regs + 8, 7 * sizeof(uint32_t));
    return cpuPrvMaterializeCPSR(cpu);
}

static uint64_t jitExceptionReturns;
uint64_t cpuJitExceptionReturns() { return jitExceptionReturns; }
uint64_t cpuJitKeepStoreDrops() { return jitKeepStoreDrops(); }
uint64_t cpuJitMapDrops() { return jitMapDrops(); }
uint64_t cpuJitTtbEvicts() { return jitTtbEvicts(); }
uint64_t cpuJitPageResumes() { return jitPageResumes(); }

uint32_t cpuJitExceptionReturn(ArmCpu *cpu, uint32_t *regs, uint32_t cpsr, uint32_t target) {
    ++jitExceptionReturns;
    cpu->flags = cpsr & 0xf0000000UL;
    cpu->Q = !!(cpsr & ARM_SR_Q);
    cpu->T = !!(cpsr & ARM_SR_T);
    memcpy(cpu->regs + 8, regs + 8, 7 * sizeof(uint32_t));
    const uint32_t sr = cpu->SPSR;
    cpuPrvSetPSRlo8(cpu, sr);
    cpuPrvSetPSRhi8(cpu, sr);
    memcpy(regs + 8, cpu->regs + 8, 7 * sizeof(uint32_t));
    regs[REG_NO_PC] = target;
    return cpuPrvMaterializeCPSR(cpu);
}

// ARM encodings (or Thumb ones Frond translates to ARM) that dynarmic would get wrong
// for a privileged XScale, or that Frond gives special meaning.
// palmDispatch: Palm OS's syscall dispatch loads stay with the interpreter.
static bool cpuPrvJitPlainArm(uint32_t i, bool thumb, bool palmDispatch = true) {
    const uint32_t cond = i >> 28;
    if (cond == 0xf) {
        const uint32_t op = (i >> 24) & 0xf;
        if (op == 10 || op == 11) return true;                                  // BLX imm
        if ((op == 5 || op == 7) && (i & 0x0D70F000UL) == 0x0550F000UL) return true;  // PLD
        return false;  // coprocessor 2 forms, PACE, peepholes, undefined
    }
    if (cpuPrvMmuDecodesInvalid(i, thumb)) return false;
    // MRS and MSR: the JIT's psr_coprocessor runs the SPSR and CPSR control forms.
    if ((i & 0x0fb000f0) == 0x01000000) return (i & 0x000f0fff) == 0x000f0000 && ((i >> 12) & 15) != 15;
    if ((i & 0x0fb0f0f0) == 0x0120f000) return !(i & 0xf00) && (i & 15) != 15 && (i & 0x000f0000);
    if ((i & 0x0fb0f000) == 0x0320f000) return (i & 0x000f0000) != 0;
    if ((i & 0x0ff000f0) == 0x01200070) return false;                           // BKPT
    // The JIT's p15 slot (jitCp15SlotWord), Rd not PC.
    if (jitCp15SlotWord(i)) return !thumb && ((i >> 12) & 15) != 15;
    // iWMMXt CDP, MCR, MRC, MCRR, MRRC, LDC and STC: the JIT's cp0 and cp1 slots, on a CPU
    // that has iWMMXt with the coprocessor's CPAR bit set (checked in cpuJitPlain, outside
    // the memo).
    if ((i & 0x0c000000) == 0x0c000000 && (i & 0x0f000000) != 0x0f000000 && ((i >> 8) & 14) == 0 && !thumb)
        return pxa270wmmxJitValid(i);
    // SWI, but not the semihosting ones execFn_swi answers itself. Only unconditional ones,
    // so each ends the run as a step through the interpreter did, even where the condition
    // would fail.
    if ((i & 0x0f000000) == 0x0f000000) return (i >> 28) == 0xe && (i & 0x00ffffff) != (thumb ? 0xabu : 0x123456u);
    if ((i & 0x0c000000) == 0x0c000000) return false;                           // coprocessor
    if ((i & 0x0e000000) == 0x08000000 && (i & (1 << 22))) return false;        // LDM^, STM^
    if ((i & 0x0d200000) == 0x04200000 && !(i & (1 << 24))) return false;       // LDRT, STRT...
    if (palmDispatch && (i & 0x0c100000) == 0x04100000 && !(i & (1 << 22))) {   // LDR word
        const uint32_t rn = (i >> 16) & 15, rd = (i >> 12) & 15;
        if ((rn == 9 && rd == 12) || (rn == 12 && rd == 15)) return false;      // syscall dispatch
    }
    if ((i & 0x0c000000) == 0 && ((i >> 12) & 15) == 15 && (i & (1 << 20))) {
        const uint32_t op = (i >> 21) & 15;
        const bool extra = !(i & (1 << 25)) && (i & 0x90) == 0x90;
        if (!extra && (op < 8 || op > 11)) {                                    // S with PC
            // MOVS PC, Rm and SUBS PC, Rn, #imm run through the psr_coprocessor.
            if ((i & 0x0ffffff0) == 0x01b0f000) return (i & 15) != 15;
            if ((i & 0x0ff0f000) == 0x0250f000) return ((i >> 16) & 15) != 15;
            return false;
        }
    }
    return true;
}

bool cpuArm926JitPlain(uint32_t word) {
    if (word >> 28 == 15) return false;
    if (jitArm926Plain(word, false, 0)) return true;
    if ((word & 0x0e000000u) == 0x0a000000u) return true;  // B, BL
    if ((word & 0x0ffffff0u) == 0x012fff10u) return (word & 15) != 15;  // BX
    if ((word & 0x0e000090u) == 0x00000010u) {
        // A register-controlled shift involving PC has interpreter-specific PC timing.
        constexpr uint32_t noRegisterShift = 1u << 4;
        return (word & 15) != 15 && ((word >> 8) & 15) != 15 &&
               ((word >> 16) & 15) != 15 && jitArm926Plain(word & ~noRegisterShift, false, 0);
    }
    const bool singleTransfer = (word & 0x0c000000u) == 0x04000000u;
    const unsigned extraTransfer = (word >> 5) & 3;
    const bool load = word & (1u << 20);
    const bool halfTransfer = (word & 0x0e000090u) == 0x00000090u && extraTransfer &&
                              (extraTransfer == 1 || load);
    if (!singleTransfer && !halfTransfer) return false;
    const unsigned base = (word >> 16) & 15, dest = (word >> 12) & 15;
    const bool pre = word & (1u << 24), writeback = !pre || (word & (1u << 21));
    if (dest == 15 || (writeback && (base == 15 || base == dest)) || (!pre && (word & (1u << 21)))) return false;
    if (halfTransfer) return (word & (1u << 22)) || (!(word & 0xf00u) && (word & 15) != 15);
    return !(word & (1u << 25)) || (!(word & (1u << 4)) && (word & 15) != 15);
}

bool cpuArm926JitCacheRuns() {
    static const bool on = [] {
        const char* value = std::getenv("FROND_NOKIA770_JIT_CACHE_RUNS");
        return value && std::strcmp(value, "1") == 0;
    }();
    return on;
}

bool cpuArm926JitRunExits() {
    static const bool on = [] {
        const char* value = std::getenv("FROND_NOKIA770_JIT_RUN_EXITS");
        return value && std::strcmp(value, "1") == 0;
    }();
    return on;
}

bool cpuArm926JitBlockWord(uint32_t word, bool cacheRuns) {
    if (cpuArm926JitPlain(word)) return true;
    // The interpreter treats ARM926 PLD as a no-op.
    if ((word & 0xfd70f000u) == 0xf550f000u &&
        (!(word & (1u << 25)) || !(word & (1u << 4))) && cpuArm926JitRunExits()) return true;
    if (!cacheRuns || word >> 28 == 15 || (word & 0x0e400000u) != 0x08000000u) return false;
    // Keep PC transfers and base overlap in the interpreter.
    const unsigned base = (word >> 16) & 15;
    const unsigned list = word & 0xffffu;
    return base != 15 && !(list & (0x8000u | (1u << base))) && list;
}

uint8_t* cpuArm1136DataPage(ArmCpu* cpu, uint32_t va, bool write, unsigned& slot) {

    auto* mmu = cpu->memorySystem.mmu;
    if (!mmuIsOn(mmu)) return nullptr;
    const auto mva = cpuPrvMva(cpu, va);
    const auto& state = mmu->arm1136;
    slot = state.recent[0];
    const auto& entry = state.tlb[slot];
    if (entry.offsetMask < 4095 || entry.subpageShift || !arm1136TlbMatches(entry, mva, state.asid))
        return nullptr;
    const auto hit = arm1136Result(mmu, entry, mva, cpu->privileged, write, false, true);
    if (!MMU_TRANSLATE_RESULT_OK(hit)) return nullptr;
    const auto pa = MMU_TRANSLATE_RESULT_PA(hit) & ~4095u;
    if (write && cpu->armv6ExclusiveSize && (cpu->armv6ExclusiveAddress & ~4095u) == pa) return nullptr;
    const auto& region = cpu->mem->regions[REGION_RAM];
    if (pa < region.pa || uint64_t(pa) + 4096 > region.ub) {
        if (!write && arm1136ReadBusPage) {
            if (const auto* host = arm1136ReadBusPage(cpu, pa))
                return reinterpret_cast<uint8_t*>(uintptr_t(host) | 2);
        }
        return nullptr;
    }
    auto* ram = static_cast<ArmRam*>(region.uD);
    if (ram->codeLines || ram->framebufferEnd || (ram->adr & 4095)) return nullptr;
    return write ? ramDirectWritePage(ram, pa) : ram->buf.buffer + (pa - ram->adr);
}

// Refill only at the live instruction. Follow the same TLB priority as
// mmuTranslateFetch and let the interpreter handle a fault or a device page.
const uint8_t* cpuArm1136RefreshLine(ArmCpu* cpu, uint32_t pc, bool thumb) {
    auto* ic = cpu->ic;
    auto& line = ic->cache[calculateIndex(pc)];
    __builtin_prefetch(&line);
    const auto key = icacheFetchKey(ic, cpu->privileged);
    if (line.revision == ic->revision && line.tag == calculateTag(pc) && line.fetchKey == key)
        return line.data;
    if (!(*cpu->cp15ControlWord & 0x1000)) return nullptr;

    auto* mmu = cpu->memorySystem.mmu;
    uint32_t pa = pc & ~31u;
    if (mmuIsOn(mmu)) {
        const auto mva = ic->fcsePid && pc < 0x02000000u ? pc | *ic->fcsePid : pc;
        auto& state = mmu->arm1136;
        auto slot = state.recent[1];
        if (!arm1136TlbMatches(state.tlb[slot], mva, state.asid))
            slot = state.pageHint[(mva >> 12) & 1023];
        const auto& entry = state.tlb[slot];
        MMUTranslateResult hit;
        if (arm1136TlbMatches(entry, mva, state.asid)) {
            hit = arm1136Result(mmu, entry, mva, cpu->privileged, false, true, true);
            if (!MMU_TRANSLATE_RESULT_OK(hit) || !MMU_TRANSLATE_RESULT_CACHEABLE(hit)) return nullptr;
            state.recent[1] = slot;
        } else {
            const auto probe = mmuTranslateInspectAccess(mmu, mva, cpu->privileged, false);
            if (!MMU_TRANSLATE_RESULT_OK(probe) || !MMU_TRANSLATE_RESULT_CACHEABLE(probe) ||
                !memIsBufferRange(cpu->mem, MMU_TRANSLATE_RESULT_PA(probe) & ~31u, 32, false)) return nullptr;
            hit = mmuTranslateFetch(mmu, mva, cpu->privileged);
            if (!MMU_TRANSLATE_RESULT_OK(hit) || !MMU_TRANSLATE_RESULT_CACHEABLE(hit)) return nullptr;
        }
        pa = MMU_TRANSLATE_RESULT_PA(hit) & ~31u;
    }
    const auto& region = cpu->mem->regions[REGION_RAM];
    if (pa < region.pa || uint64_t(pa) + 32 > region.ub) {
        if (!memIsBufferRange(cpu->mem, pa, 32, false)) return nullptr;
        uint32_t instr, decoded;
        uint_fast8_t fsr;
        const bool ok = thumb ? icacheFetch<ARM_MEMORY_SYSTEM_ARM1136JFS, 2>(ic, pc, cpu->privileged, &fsr, instr, decoded)
                              : icacheFetch<ARM_MEMORY_SYSTEM_ARM1136JFS, 4>(ic, pc, cpu->privileged, &fsr, instr, decoded);
        return ok && line.revision == ic->revision && line.tag == calculateTag(pc) && line.fetchKey == key
            ? line.data : nullptr;
    }
    const auto* ram = static_cast<ArmRam*>(region.uD);
    const auto* bytes = ram->buf.buffer + (pa - ram->adr);
    if (ic->invalHook && line.revision == ic->revision && (line.fetchKey >> 1) == ic->permGen) {
        const uint32_t old = (uint32_t(line.tag) << (CACHE_INDEX_BITS + CACHE_LINE_WIDTH_BITS)) |
                             (calculateIndex(pc) << CACHE_LINE_WIDTH_BITS);
        ic->invalHook(ic->invalHookCtx, old, 32, true);
    }
    if (std::memcmp(line.data, bytes, sizeof(line.data))) {
        std::memcpy(line.data, bytes, sizeof(line.data));
        std::memset(line.decoded, 0, sizeof(line.decoded));
    }
    line.tag = calculateTag(pc);
    line.revision = ic->revision;
    line.fetchKey = key;
    ++ic->epoch;
    return line.data;
}

const uint8_t* cpuArm1136JitLineBytes(ArmCpu* cpu, uint32_t va) {
    const auto* ic = cpu->ic;
    const auto& line = ic->cache[calculateIndex(va)];
    if (line.revision != ic->revision || line.tag != calculateTag(va) ||
        line.fetchKey != icacheFetchKey(ic, cpu->privileged)) return nullptr;
    return line.data;
}

bool cpuArm1136FetchLine(ArmCpu* cpu, uint32_t pc, bool thumb) {
    return !cpuArm1136JitLineBytes(cpu, pc) && cpuArm1136RefreshLine(cpu, pc, thumb);
}

bool cpuArm1136JitWord(ArmCpu* cpu, uint32_t pc, uint32_t& word) {
    const auto* line = cpuArm1136JitLineBytes(cpu, pc);
    if (!line) return false;
    std::memcpy(&word, line + (pc & 28), sizeof(word));
    return true;
}

bool cpuArm1136JitLine(ArmCpu* cpu, uint32_t va, uint32_t* words) {
    const auto* line = cpuArm1136JitLineBytes(cpu, va);
    if (!line) return false;
    std::memcpy(words, line, 32);
    return true;
}

template <unsigned size, bool write>
static bool cpuPrvArm1136JitAccess(ArmCpu* cpu, uint32_t va, void* data) {
    if (va & (size - 1)) return false;
    auto* mmu = cpu->memorySystem.mmu;
    const bool enabled = mmu->transTablPA != MMU_DISABLED_TTP;
    const auto mva = enabled ? cpuPrvMva(cpu, va) : va;
    // Consecutive words usually hit the last data entry. Check its current
    // permissions once and leave exclusive stores to the monitor-aware path.
    auto& state = mmu->arm1136;
    auto slot = state.recent[0];
    if (enabled && !arm1136TlbMatches(state.tlb[slot], mva, state.asid))
        slot = state.pageHint[(mva >> 12) & 1023];
    const auto& entry = state.tlb[slot];
    if ((!write || !cpu->armv6ExclusiveSize) && !(cpu->armv6Status & ARM_SR_E) &&
        (!enabled || arm1136TlbMatches(entry, mva, state.asid))) {
        state.recent[0] = slot;
        const auto hit = enabled ? arm1136Result(mmu, entry, mva, cpu->privileged, write, false, true) : mva;
        if (!MMU_TRANSLATE_RESULT_OK(hit)) return false;
        const auto pa = MMU_TRANSLATE_RESULT_PA(hit);
        const auto& ram = cpu->mem->regions[REGION_RAM];
        if (ram.pa <= pa && uint64_t(pa) + size <= ram.ub)
            return ramAccessInline<size, write>(ram.uD, pa, data);
        if constexpr (!write) {
            if (arm1136ReadBuffer && arm1136ReadBuffer(cpu, pa, size, data)) return true;
        }
    }
    // Probing must not perform device reads while walking an unsupported table.
    const auto translation = mmuTranslateInspectAccess(mmu, mva, cpu->privileged, write);
    if (!MMU_TRANSLATE_RESULT_OK(translation)) return false;
    const auto pa = MMU_TRANSLATE_RESULT_PA(translation);
    if (!memIsBufferRange(cpu->mem, pa, size, write)) {
        if constexpr (!write) {
            if (arm1136ReadBuffer && arm1136ReadBuffer(cpu, pa, size, data)) {
                const auto actual = mmuTranslate(mmu, mva, cpu->privileged, false);
                return MMU_TRANSLATE_RESULT_OK(actual) && MMU_TRANSLATE_RESULT_PA(actual) == pa;
            }
        }
        return false;
    }
    return cpuPrvArm1136MemOp<size, write, false>(cpu, data, va, cpu->privileged, nullptr);
}

bool cpuArm1136JitMemory(ArmCpu* cpu, uint32_t va, unsigned size, void* data, bool write) {
    // Device accesses, alignment and faults are retried by the exact instruction.
    switch (size) {
        case 1: return write ? cpuPrvArm1136JitAccess<1, true>(cpu, va, data) : cpuPrvArm1136JitAccess<1, false>(cpu, va, data);
        case 2: return write ? cpuPrvArm1136JitAccess<2, true>(cpu, va, data) : cpuPrvArm1136JitAccess<2, false>(cpu, va, data);
        case 4: return write ? cpuPrvArm1136JitAccess<4, true>(cpu, va, data) : cpuPrvArm1136JitAccess<4, false>(cpu, va, data);
        default: return false;
    }
}

const uint32_t* cpuArm926JitLine(ArmCpu* cpu, uint32_t va) {
    auto* ic = cpu->ic;
    auto* mmu = ic->memorySystem.mmu;
    const uint32_t mva = cpuPrvMva(cpu, va);
    if (mmuIsOn(mmu)) {
        MMUTranslateResult translation;
        if (!mmuTlbLive(mmu, mva) || !mmuInspectReadWithoutFill(mmu, mva, cpu->privileged, translation) ||
            !MMU_TRANSLATE_RESULT_CACHEABLE(translation)) return nullptr;
    }
    const auto set = armCacheSet<true>(mva);
    const auto base = armCacheWayBase<true>(set);
    const uint32_t tag = mva & ~31u;
    const auto* tags = ic->arm920Tags[set & 7] + base;
    for (unsigned way = 0; way < 4; ++way) {
        if (tags[way] != tag) continue;
        return ic->arm920Lines[set & 7][base + way].words;
    }
    return nullptr;
}

bool cpuArm926JitWord(ArmCpu* cpu, uint32_t va, uint32_t* word) {
    const auto* line = cpuArm926JitLine(cpu, va);
    if (!line) return false;
    *word = line[(va & 31) / 4];
    return true;
}

// Preflight an LDM return against one resident cache line. On refusal the
// interpreter still sees the original registers and cache state.
static bool cpuArm926ResumeLoad(ArmCpu* cpu, uint32_t word, uint32_t* regs) {
    const unsigned baseReg = (word >> 16) & 15;
    const uint32_t list = word & 0xffffu;
    if (baseReg == 15 || (list & (1u << baseReg))) return false;

    const unsigned count = __builtin_popcount(list);
    const bool up = word & (1u << 23), pre = word & (1u << 24);
    const uint32_t base = regs[baseReg], end = up ? base + count * 4 : base - count * 4;
    const uint32_t addr = (up ? base : end) + (pre == up ? 4 : 0);
    if ((addr & 3) || (addr & 31) + count * 4 > 32) return false;

    auto* mmu = cpu->memorySystem.mmu;
    auto& cache = *cpu->arm920DataCache;
    if (!mmuIsOn(mmu) || !(*cpu->cp15ControlWord & 4) || !cache.usesLines() || cache.guard.active) return false;
    const uint32_t mva = cpuPrvMva(cpu, addr);
    const auto& tlb = mmu->tlb[mva >> 12];
    if (tlb.gen != mmu->gen || !tlb.c || !mmuArm926Allows(mmu, tlb, cpu->privileged, false))
        return false;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(mmuTlbResult(tlb, mva));
    const auto& ram = cpu->mem->regions[REGION_RAM];
    if (pa < ram.pa || uint64_t(pa) + count * 4 > ram.ub) return false;

    const unsigned set = armCacheSet<true>(mva), firstWay = armCacheWayBase<true>(set);
    const auto* tags = cache.tags[set & 7] + firstWay;
    const unsigned way = arm926FindTag(tags, mva & ~31u);
    if (way == 4) return false;
    const auto& line = cache.lines[set & 7][firstWay + way];
    if (line.bufferable != bool(tlb.b)) return false;

    const auto* values = line.words + ((addr & 31) >> 2);
    // Aligned ARM targets work with either value of CP15 L4.
    if (values[count - 1] & 3) return false;
    cache.recent[set][0] = uint8_t(way);
    for (uint32_t remaining = list; remaining; remaining &= remaining - 1)
        regs[__builtin_ctz(remaining)] = *values++;
    if (word & (1u << 21)) regs[baseReg] = end;
    return true;
}

bool cpuArm926JitResume(ArmCpu* cpu, uint32_t pc, uint32_t* regs, uint32_t cpsr) {
    uint32_t word;
    if (!cpuArm926JitWord(cpu, pc, &word)) return false;
    const bool add = (word & 0x0ffff070u) == 0x008ff000u && (word & 15) != 15;
    const bool mov = (word & 0x0fffffffu) == 0x01a0f00eu;
    const bool load = (word & 0x0e508000u) == 0x08108000u;
    const unsigned cond = word >> 28;
    if (cond == 15 || !(add || mov || load)) return false;
    if (table_conditions[((cpsr >> 24) & 0xf0) | cond]) {
        regs[15] = pc + 4;
        return true;
    }

    if (load) {
        if (!cpuArm926ResumeLoad(cpu, word, regs)) return false;
    } else {
        const uint32_t target = mov ? regs[14] : pc + 8 + (regs[word & 15] << ((word >> 7) & 31));
        if (target & 3) return false;
        regs[15] = target;
    }
    icacheArm920BranchInline(cpu->ic);
    return true;
}

const uint32_t* cpuArm926JitFetchLine(ArmCpu* cpu, uint32_t va, bool& filled) {
    return icacheArm926JitFetchLine(cpu->ic, va, cpu->privileged, filled);
}

// The guard has reached this instruction. Use the ordinary fetch only for a known RAM line.
bool cpuArm926JitPrimeLine(ArmCpu* cpu, uint32_t pc) {
    auto* ic = cpu->ic;
    auto* mmu = ic->memorySystem.mmu;
    if ((pc & 3) || !ic->arm920Enabled || ic->arm920Prefetched || icacheArm920ContinuationPending(ic)) return false;
    const uint32_t mva = cpuPrvMva(cpu, pc);
    uint32_t pa = mva;
    if (mmuIsOn(mmu)) {
        MMUTranslateResult translation;
        if (!mmuTlbLive(mmu, mva) || !mmuInspectReadWithoutFill(mmu, mva, cpu->privileged, translation) ||
            !MMU_TRANSLATE_RESULT_CACHEABLE(translation)) return false;
        pa = MMU_TRANSLATE_RESULT_PA(translation);
    }
    const uint32_t base = pa & ~31u;
    const auto& ram = cpu->mem->regions[REGION_RAM];
    if (base < ram.pa || uint64_t(base) + 32 > ram.ub) return false;
    uint_fast8_t fsr = 0;
    uint32_t instruction;
    return icacheArm920Word(ic, pc, cpu->privileged, &fsr, &instruction);
}

template <bool write>
static bool cpuArm926JitMem(ArmCpu* cpu, uint32_t va, unsigned size, void* data) {
    if (va & (size - 1)) return false;
    uint_fast8_t fsr = 0;
    switch (size) {
        case 1: return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM926EJS, 1, write, true>(cpu, data, va, cpu->privileged, &fsr);
        case 2: return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM926EJS, 2, write, true>(cpu, data, va, cpu->privileged, &fsr);
        case 4: return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM926EJS, 4, write, true>(cpu, data, va, cpu->privileged, &fsr);
        default: return false;
    }
}

bool cpuArm926JitMemory(ArmCpu* cpu, uint32_t va, unsigned size, void* data, bool write) {
    return write ? cpuArm926JitMem<true>(cpu, va, size, data) : cpuArm926JitMem<false>(cpu, va, size, data);
}

void cpuArm926ForgetDataLine(ArmCpu* cpu, uint32_t mva) {
    if (cpu && cpu->jitArm926Blocks && cpu->jit) jitArm926ForgetDataLine(cpu->jit, mva);
}

void cpuArm926ForgetDataLines(ArmCpu* cpu) {
    if (cpu && cpu->jitArm926Blocks && cpu->jit) jitArm926ForgetDataLines(cpu->jit);
}

// Called after a load has used the normal path. Keep only reads that need no cache or bus update.
static void cpuArm926RememberRead(ArmCpu* cpu, uint32_t va, FrondArm926ReadLine& entry) {
    const uint32_t mva = cpuPrvMva(cpu, va);
    const auto translation = mmuTranslateCached<false, true>(cpu->memorySystem.mmu, mva, cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(translation)) return;
    const uint32_t key = va >> 5;
    if ((*cpu->cp15ControlWord & 4) && MMU_TRANSLATE_RESULT_CACHEABLE(translation)) {
        auto& cache = *cpu->arm920DataCache;
        if (!cache.usesLines()) return;
        const unsigned set = armCacheSet<true>(mva);
        const uint8_t way = cache.recent[set][0] & 3;
        const unsigned index = armCacheWayBase<true>(set) + way;
        const auto& line = cache.lines[set & 7][index];
        if (!line.valid || line.va != (mva & ~31u) ||
            line.bufferable != bool(MMU_TRANSLATE_RESULT_BUFFERABLE(translation))) return;
        entry = {key, reinterpret_cast<const uint8_t*>(line.words)};
    } else {
        const auto& ram = cpu->mem->regions[REGION_RAM];
        const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation) & ~31u;
        if (pa < ram.pa || uint64_t(pa) + 32 > ram.ub) return;
        const auto* bytes = static_cast<const uint8_t*>(ramResolveAddress(static_cast<ArmRam*>(ram.uD), pa, 32));
        if (bytes) entry = {key, bytes};
    }
}

bool cpuArm926JitRead(ArmCpu* cpu, uint32_t va, unsigned size, void* data, FrondArm926ReadLine* entries, uint64_t* hits) {
    if (va & (size - 1)) return false;
    auto& entry = entries[FrondArm926ReadLine::index(va)];
    if (entry.key == (va >> 5)) {
        if (hits) ++*hits;
        const auto* source = entry.bytes + (va & 31);
        switch (size) {
            case 1: std::memcpy(data, source, 1); return true;
            case 2: std::memcpy(data, source, 2); return true;
            case 4: std::memcpy(data, source, 4); return true;
            default: return false;
        }
    }
    if (!cpuArm926JitMem<false>(cpu, va, size, data)) return false;
    cpuArm926RememberRead(cpu, va, entry);
    return true;
}

bool cpuArm926JitWrite(ArmCpu* cpu, uint32_t va, unsigned size, void* data, FrondArm926ReadLine* entries) {
    if (!cpuArm926JitMem<true>(cpu, va, size, data)) return false;
    auto& entry = entries[FrondArm926ReadLine::index(va)];
    entry = {};
    auto& cache = *cpu->arm920DataCache;
    if (!cache.ramSupported || !cache.usesLines() || !(*cpu->cp15ControlWord & 4)) return true;
    const uint32_t mva = cpuPrvMva(cpu, va);
    const auto translation = mmuTranslateCached<true, true>(cpu->memorySystem.mmu, mva, cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(translation) || !MMU_TRANSLATE_RESULT_CACHEABLE(translation) ||
        !MMU_TRANSLATE_RESULT_BUFFERABLE(translation)) return true;
    const unsigned set = armCacheSet<true>(mva);
    const uint8_t way = cache.recent[set][0] & 3;
    const unsigned index = armCacheWayBase<true>(set) + way;
    const auto& line = cache.lines[set & 7][index];
    const auto& ram = cpu->mem->regions[REGION_RAM];
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation) & ~31u;
    if (!line.valid || line.va != (mva & ~31u) || !line.bufferable ||
        pa < ram.pa || uint64_t(pa) + 32 > ram.ub || line.pa < ram.pa || uint64_t(line.pa) + 32 > ram.ub)
        return true;
    using Line = Arm920DataCache::Line;
    static_assert(offsetof(Line, dirty) - offsetof(Line, words) == FrondArm926ReadLine::dirtyOffset);
    entry = {va >> 5, reinterpret_cast<const uint8_t*>(line.words)};
    return true;
}

// cpuPrvJitPlainArm depends only on the word and the Thumb flag, so its answers are kept
// in a small direct-mapped table shared by every CPU. An entry holds the word in its top
// half and, in its low bits, whether the ARM (bits 0-1) and Thumb (bits 2-3) answers are
// known and plain. Entries are single 64-bit words, so threads racing on one only lose an
// answer, never mix two words.
static std::atomic<uint64_t> cpuPrvJitPlainMemo[1024];

static bool cpuPrvJitPlainArmMemo(uint32_t i, bool thumb) {
    std::atomic<uint64_t> &slot = cpuPrvJitPlainMemo[(i * 0x9e3779b1u) >> 22];
    uint64_t e = slot.load(std::memory_order_relaxed);
    const unsigned shift = thumb ? 2 : 0;
    if (uint32_t(e >> 32) != i) e = uint64_t(i) << 32;
    else if (e & (1u << shift)) return e & (2u << shift);
    const bool plain = cpuPrvJitPlainArm(i, thumb);
    slot.store(e | (1u << shift) | (plain ? 2u << shift : 0), std::memory_order_relaxed);
    return plain;
}

static bool cpuPrvJitLdrWord(uint32_t i, uint32_t rn, uint32_t rd) {
    return (i & 0x0c500000) == 0x04100000 && ((i >> 16) & 15) == rn && ((i >> 12) & 15) == rd;
}

// The syscall dispatch pair LDR R12, [R9, #-table] then LDR PC, [R12, #offset], which the
// interpreter reports to the patch dispatch. The JIT may run the pair when the syscall has
// no patch (patchDispatchAddPatch drops translated code). Other forms of the two loads
// stay with the interpreter. Returns -1 for any other instruction.
static int cpuPrvJitSyscallPlain(ArmCpu *cpu, uint32_t pc, uint32_t i) {
    const bool load = cpuPrvJitLdrWord(i, 9, 12), jump = cpuPrvJitLdrWord(i, 12, 15);
    if (!load && !jump) return -1;
    const bool exactLoad = (i & 0x0ffff000) == 0x0519c000, exactJump = (i & 0x0ffff000) == 0x059cf000;
    if (!exactLoad && !exactJump) return 0;
    uint32_t other;
    if (!cpuJitFetch(cpu, load ? pc + 4 : pc - 4, &other)) return 0;
    if (load) {
        if ((other & 0x0ffff000) == 0x059cf000) return !patchDispatchHasPatch(cpu->patchDispatch, i & 0xfff, other & 0xfff);
        return !cpuPrvJitLdrWord(other, 12, 15);
    }
    if ((other & 0x0ffff000) == 0x0519c000) return !patchDispatchHasPatch(cpu->patchDispatch, other & 0xfff, i & 0xfff);
    return !cpuPrvJitLdrWord(other, 9, 12);
}

// Fast idle skip (idle_loops.h). FROND_IDLE_SKIP=0 turns it off, for measuring.
static bool cpuPrvIdleSkipOn = [] {
    const char *v = getenv("FROND_IDLE_SKIP");
    return !(v && *v && !strcmp(v, "0"));
}();
static uint64_t cpuPrvIdleSkips = 0, cpuPrvIdleSkipCycles = 0;

void cpuSetIdleSkip(bool on) { cpuPrvIdleSkipOn = on; }
void cpuJitIdleSkips(uint64_t *skips, uint64_t *cycles) {
    *skips = cpuPrvIdleSkips;
    *cycles = cpuPrvIdleSkipCycles;
}

static bool cpuPrvIdleWordsAt(ArmCpu *cpu, uint32_t va, const uint32_t *words, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t w;
        if (!cpuJitFetch(cpu, va + 4 * i, &w) || w != words[i]) return false;
    }
    return true;
}

// Linux flushes the XScale cache by allocating four lines per pass.
static constexpr uint32_t kSpitzAllocatePc = 0xc002e218;
static constexpr uint32_t spitzAllocate[] = {
    0xee070fb2, 0xe2800020, 0xee070fb2, 0xe2800020, 0xee070fb2, 0xe2800020, 0xee070fb2, 0xe2800020,
    0xe1300001, 0x1afffff5
};

static bool cpuPrvSpitzAllocateAt(ArmCpu *cpu, uint32_t pc) {
    return cpu->delayProfile == CpuDelayProfile::zaurus && cpu->privileged && !cpu->lateOn &&
           !cpu->nativePc[0] && pc == kSpitzAllocatePc && !cpu->nativeCallDepth && !cpu->modePace &&
           cpuPrvIdleWordsAt(cpu, pc, spitzAllocate, 10);
}

static void cpuPrvSpitzAllocate(ArmCpu *cpu, uint32_t &acc, uint32_t limit) {
    auto *r = cpu->regs;
    const uint32_t pc = r[REG_NO_PC];
    if (cpu->T || !cpuPrvSpitzAllocateAt(cpu, pc)) return;
    const cost::Core core = cost::Core(cpu->costCore);
    const auto ticks = [&](unsigned i) { return cpu->ic->costOn ? cost::armCost(spitzAllocate[i], core) : 1u; };
    const uint32_t alloc = ticks(0), add = ticks(1), test = ticks(8), branch = ticks(9);
    // Leave the last pass and the end of a slice to the usual instruction path.
    const uint32_t pass = 4 * (alloc + add) + test + branch;
    if (limit - acc <= pass || r[0] + 128 == r[1]) return;
    do {
        for (unsigned i = 0; i < 4; i++) {
            acc += alloc;
            cpuCostCacheOp(cpu, 2, 5, r[0]);
            acc += cpu->jitHint.pending;
            cpu->jitHint.pending = 0;
            if (limit <= acc || limit - acc <= (3 - i) * (alloc + add) + add + test + branch) {
                r[REG_NO_PC] += 8 * i + 4;
                return;
            }
            acc += add;
            r[0] += 32;
        }
        cpu->flags = (cpu->flags & ~(ARM_SR_Z | ARM_SR_N)) | ((r[0] ^ r[1]) & ARM_SR_N);
        acc += test + branch;
    } while (limit - acc > pass && r[0] + 128 != r[1]);
}

// Flags the code lines of [va, va + size) on RAM pages, so a store to them drops m (cpuPrvJitCodeWritten
// drops the page's matches). ROM needs nothing: it changes only through patches, which invalidate. False
// for anything else.
static bool cpuPrvIdleWatch(ArmCpu *cpu, ArmCpu::IdleMatch &m, uint32_t va, uint32_t size) {
    const struct ArmMemRegion &rom = cpu->mem->regions[REGION_ROM];
    for (uint32_t at = va, end = va + size; at < end;) {
        const uint32_t next = std::min(end, (at & ~0xfffu) + 0x1000);
        const MMUTranslateResult r = mmuTranslateCached<false>(cpu->memorySystem.mmu, cpuPrvXscaleMva(cpu, at), cpu->privileged);
        if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
        const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r);
        if (rom.ub && rom.uD && pa >= rom.pa && pa - rom.pa + (next - at) <= rom.ub - rom.pa) {
            at = next;
            continue;
        }
        uint8_t *lines;
        uint8_t *page = memWatchRamCode(cpu->mem, pa, cpuPrvJitCodeWritten, cpu, &lines);
        if (!page) return false;
        bool flagged = false;
        for (uint32_t line = (pa & 0xfffu) >> 6; line <= ((pa + (next - at) - 1) & 0xfffu) >> 6; line++)
            if (!(lines[line] & 1)) {
                lines[line] |= 1;
                flagged = true;
            }
        if (flagged) jitWriteProtectPage(cpu->jit, page);
        if (std::find(m.pages, m.pages + m.pageCount, page) == m.pages + m.pageCount) {
            if (m.pageCount == 4) return false;
            m.pages[m.pageCount++] = page;
        }
        at = next;
    }
    return true;
}

// The idle loop whose head is at pc (word is its first instruction), or null. PXA Fast only. A match is
// kept per head (cpu->idleMatch) until its code lines are written, code is invalidated or dropped, the
// mappings change (a TLB flush, domains, S or R) or the privilege changes; *match is it, or null when
// the loop's pages can't be watched.
static const IdleLoop *cpuPrvIdleLoopAt(ArmCpu *cpu, uint32_t pc, uint32_t word, ArmCpu::IdleMatch **match = nullptr) {
    if (match) *match = nullptr;
    if (!cpuPrvIdleSkipOn || cpuPrvFastBlocksModel(cpu) || !cpu->jit || (pc & 3)) return nullptr;
    const uint32_t mapGen = mmuFlushCount(cpu->memorySystem.mmu);
    const uint64_t perm = cpuJitPermContext(cpu);
    for (auto &m : cpu->idleMatch)
        if (m.pc == pc && word == m.loop->words[0] && m.mapGen == mapGen && m.permContext == perm &&
            m.privileged == cpu->privileged) {
            if (match) *match = &m;
            return m.loop;
        }
    for (const IdleLoop &l : kIdleLoops) {
        if (word != l.words[0]) continue;
        if (!cpuPrvIdleWordsAt(cpu, pc, l.words, l.count) ||
            !cpuPrvIdleWordsAt(cpu, pc + uint32_t(l.window), kIdleWindowWords, kIdleWindowCount))
            continue;
        // Kept in the slot already at pc, else an empty one, else one not at a current head.
        ArmCpu::IdleMatch *slot = &cpu->idleMatch[0];
        for (auto &m : cpu->idleMatch)
            if (m.pc == pc) slot = &m;
        if (slot->pc != pc) {
            if (cpu->idleMatch[0].pc && (!cpu->idleMatch[1].pc || cpu->idleMatch[0].pc == cpu->idleHeads[0] ||
                                         cpu->idleMatch[0].pc == cpu->idleHeads[1]))
                slot = &cpu->idleMatch[1];
        }
        *slot = ArmCpu::IdleMatch{};
        slot->loop = &l;
        if (cpuPrvIdleWatch(cpu, *slot, pc, 4 * l.count) &&
            cpuPrvIdleWatch(cpu, *slot, pc + uint32_t(l.window), 4 * kIdleWindowCount)) {
            slot->pc = pc;
            slot->mapGen = mapGen;
            slot->permContext = perm;
            slot->privileged = cpu->privileged;
            if (match) *match = slot;
        }
        return &l;
    }
    return nullptr;
}

// At an idle loop's head (cpuJitPlain leaves it to the interpreter, so a run stops there),
// after a pass (LR is the window's return) and with no IRQ to take in the window and no
// unmasked FIQ, all but the last of the passes that fit in left pass at once. In a Fast run
// OSCR stands still (cyclesInProgress moves only between runs), so both reads of a pass give
// the same value and every pass leaves the same state: the counter as it is, the window's
// stores done again and the registers set below. The last pass runs as usual and the run ends
// partway through it, as it would without the skip, and cpuPrvCycleJit shows peripherals the
// time at the start of the run that reached the head until then, so the passes read the OSCR
// that one run without the skip would. When the end falls between a pass's two OSCR reads the
// counter takes the whole run's time, which is how it reaches the 50 ms threshold.
// A pass past the threshold calls the clock routine, so those aren't skipped. Returns the
// cycles passed, 0 if none.
static uint32_t cpuPrvIdleSkip(ArmCpu *cpu, uint32_t left) {
    uint32_t *r = cpu->regs;
    const uint32_t pc = r[REG_NO_PC];
    if ((pc != cpu->idleHeads[0] && pc != cpu->idleHeads[1]) || !pc || !cpuPrvIdleSkipOn || cpu->T || !left ||
        cpu->waitingIrqs || (cpu->waitingFiqs && !cpu->F) || cpu->nativeCallDepth || cpu->modePace)
        return 0;
    uint32_t word;
    if (!cpuJitFetch(cpu, pc, &word)) return 0;
    ArmCpu::IdleMatch *match;
    const IdleLoop *l = cpuPrvIdleLoopAt(cpu, pc, word, &match);
    if (!l || r[REG_NO_LR] != pc + l->windowReturn) return 0;
    uint_fast8_t fsr;
    auto read = [&](uint32_t va, uint32_t &v) { return cpuJitRead(cpu, va, 4, &v, &fsr); };
    const bool zire = l->kind == IdleLoopKind::zire72, lifeDrive = l->kind == IdleLoopKind::lifeDrive;
    // Globals pointer, idle counter address and value, timer base.
    uint32_t globals, counterVa, counter, timer;
    if (zire) {
        counterVa = r[8];
        timer = r[4];
        if (!read(r[5], globals)) return 0;
    } else if (lifeDrive) {
        uint32_t block;
        const uint32_t literals = pc + kIdleLifeDriveLiterals;
        if (!read(literals, block) || !read(literals + 4, counterVa) || !read(literals + 8, timer) ||
            !read(r[9] + block + 20, globals))
            return 0;
        counterVa += r[9];
    } else {
        counterVa = r[5];
        timer = r[7];
        if (!read(r[8] + 20, globals)) return 0;
    }
    uint32_t wake, oscr, iccr;
    uint8_t byte;
    const uint32_t byteVa = globals + kIdleWindowByte;
    if (!read(counterVa, counter) || !read(globals + kIdleWakeWord, wake) || wake ||
        !cpuJitRead(cpu, byteVa, 1, &byte, &fsr) || !read(pc + uint32_t(l->window) + kIdleWindowLiteral, iccr))
        return 0;
    // A pass that goes straight to the body, as every pass will, and what it costs (the table's cost of
    // each instruction it runs, as Fast charges them).
    if (zire && r[0] != counter) return 0;
    const int variant = idleHeadVariant(*l, counter, r);
    if (variant < 0) return 0;
    const bool on = cpu->ic->costOn;
    uint32_t p;
    if (match) {
        const uint32_t key = ((uint32_t(on) << 8) | cpu->costCore) + 1;
        if (match->costKey != key) {
            match->costKey = key;
            std::fill(std::begin(match->cost), std::end(match->cost), 0u);
        }
        uint32_t &cached = match->cost[variant];
        if (!cached) cached = idleVariantCost(*l, variant, on, cost::Core(cpu->costCore));
        p = cached;
    } else {
        p = idleVariantCost(*l, variant, on, cost::Core(cpu->costCore));
    }
    const uint32_t passes = (left - 1) / p;
    if (!passes) return 0;
    // Both OSCR reads of each pass.
    if (!read(timer + 16, oscr)) return 0;
    // The window's stores: ICCR, then SPSR and LR pushed below SP; the byte with bit 0 clear.
    const uint32_t one = 1, sp = r[REG_NO_SP], ret = pc + l->windowReturn, spsr = cpu->SPSR;
    const uint8_t cleared = byte & ~1u;
    if (!cpuJitWrite(cpu, iccr, 4, &one, &fsr) || cpu->waitingIrqs || (cpu->waitingFiqs && !cpu->F) ||
        !cpuJitWrite(cpu, sp - 8, 4, &spsr, &fsr) || !cpuJitWrite(cpu, sp - 4, 4, &ret, &fsr) ||
        !cpuJitWrite(cpu, byteVa, 1, &cleared, &fsr))
        return 0;
    if (zire) {
        r[0] = counter;
        r[1] = wake;
        r[2] = globals;
        r[11] = oscr;
    } else if (lifeDrive) {
        r[0] = counter;
        r[1] = counterVa;
        r[2] = spsr;
        r[6] = r[7] = oscr;
        r[12] = counter - 0x27800 - (counter >= 0x27800 ? 0x2c4 : 0);
    } else {
        r[0] = wake;
        r[1] = counter;
        r[2] = spsr;
        r[6] = oscr;
        r[12] = counter - 0x27800 - (counter >= 0x27800 ? 0x2c4 : 0);
    }
    // The pass ends with a compare with 0: Z and C set. On the LifeDrive the last compare is the head's,
    // the counter with -1 or r5 with 0.
    if (!lifeDrive) cpu->flags = ARM_SR_Z | ARM_SR_C;
    else cpu->flags = variant == 2 ? ARM_SR_C | (r[5] & ARM_SR_N) : 0;
    cpuPrvIdleSkips++;
    cpuPrvIdleSkipCycles += uint64_t(passes) * p;
    return passes * p;
}

// Fast OSCR delay skip (delay_loops.h). FROND_DELAY_SKIP=0 turns it off, for measuring.
static bool cpuPrvDelaySkipOn = [] {
    const char *v = getenv("FROND_DELAY_SKIP");
    return !(v && *v && !strcmp(v, "0"));
}();
static uint64_t cpuPrvDelaySkips = 0, cpuPrvDelaySkipCycles = 0;

void cpuSetDelaySkip(bool on) { cpuPrvDelaySkipOn = on; }
void cpuJitDelaySkips(uint64_t *skips, uint64_t *cycles) {
    *skips = cpuPrvDelaySkips;
    *cycles = cpuPrvDelaySkipCycles;
}

void cpuSetDelayTimer(ArmCpu *cpu, uint32_t oscrPa, bool (*peek)(void *, uint32_t, uint32_t *),
                      void *context, CpuDelayProfile profile) {
    cpu->delayOscrPa = oscrPa;
    cpu->delayProfile = profile;
    cpu->delayPeek = peek;
    cpu->delayPeekContext = context;
    cpuPrvIdleForget(cpu);
}

static bool cpuPrvDelayCodeAt(ArmCpu *cpu, uint32_t va, const DelayLoop &l) {
    const bool winCe = delayProfileIsWinCe(cpu->delayProfile);
    for (uint32_t i = 0; i < l.count; ++i) {
        const uint32_t at = va + (l.thumb ? 2 : 4) * i;
        uint32_t w;
        // WinCE may remap a previously matched loop to MMIO.
        const bool fetched = winCe ? cpuJitFetchMva(cpu, cpuPrvXscaleMva(cpu, at), &w)
                                   : cpuJitFetch(cpu, at, &w);
        if (!fetched) return false;
        if (l.thumb) w = (at & 2) ? w >> 16 : w & 0xffff;
        if (i == l.literalAt) w &= ~0xfffu;
        if (w != l.code[i]) return false;
    }
    return true;
}

// Whether the instruction at pc (in word, as cpuJitPlain has it) is a delay loop's first.
static FORCE_INLINE bool cpuPrvDelayFirst(const ArmCpu *cpu, uint32_t pc, uint32_t word, bool thumb) {
    const bool treo = delayProfileIsTreo(cpu->delayProfile);
    const bool t5 = cpu->delayProfile == CpuDelayProfile::t5;
    if (thumb) {
        const uint32_t first = (pc & 2) ? word >> 16 : word & 0xffff;
        return (first == kDelayLoopE2[0] && (cpu->delayProfile == CpuDelayProfile::e2 ||
                                            cpu->delayProfile == CpuDelayProfile::tungstenC)) ||
               (treo && first == kDelayLoopTreoDal[0]);
    }
    return word == kDelayLoopTg50[0] || word == kDelayLoopZire72[0] ||
           (cpu->delayProfile == CpuDelayProfile::zaurus && cpu->costCore == uint8_t(cost::Core::pxa25x) &&
            cpu->privileged && word == kDelayLoopCorgiCountdown[0]) ||
           (word == kDelayLoopZire31[0] && cpu->delayProfile == CpuDelayProfile::zire31) ||
           (cpu->delayProfile == CpuDelayProfile::h4350 &&
            (word == kDelayLoopH4350Oem[0] || word == kDelayLoopH4350Driver[0])) ||
           (cpu->delayProfile == CpuDelayProfile::x51v &&
            (word == kDelayLoopX51vOem[0] || word == kDelayLoopX51vOal[0])) ||
           (cpu->delayProfile == CpuDelayProfile::tungstenT3 &&
            (word == kDelayLoopT3Sync[0] || word == kDelayLoopT3Delay[0] || word == kDelayLoopT3Driver[0] ||
             word == kDelayLoopT3Long[0])) ||
           ((t5 || cpu->delayProfile == CpuDelayProfile::treo680) && word == kDelayLoopT5Dal[0]) ||
           (t5 && word == kDelayLoopLifeDriveDal[0]) ||
           ((treo || t5) && (word == kDelayLoopTreoIpl[0] || word == kDelayLoopTreoTpl[0]));
}

// FROND_POLL_SKIP=0 disables GPIO polls and the Treo and X51v OSCR skips.
static bool cpuPrvPollSkipOn = [] {
    const char *v = getenv("FROND_POLL_SKIP");
    return !(v && *v && !strcmp(v, "0"));
}();

// Whether pc is one of the delay loop heads cpuJitPlain noted (a run stops there for cpuPrvDelaySkip).
static FORCE_INLINE bool cpuPrvDelayHead(const ArmCpu *cpu, uint32_t pc) {
    for (uint32_t i = 0, n = cpu->delayLive(); i < n; i++)
        if (pc == cpu->delayHeads[i]) return true;
    return false;
}

// The delay loop whose head is at pc, or null. PXA Fast with a timer hooked (cpuSetDelayTimer) only. Kept
// per head (cpu->delayMatch) and dropped as the idle loop matches are (cpuPrvIdleLoopAt); *match is it, or
// null when the loop's pages can't be watched.
static const DelayLoop *cpuPrvDelayLoopAt(ArmCpu *cpu, uint32_t pc, bool thumb, ArmCpu::IdleMatch **match = nullptr) {
    if (match) *match = nullptr;
    if (!cpuPrvDelaySkipOn || !cpu->delayPeek || cpuPrvFastBlocksModel(cpu) || !cpu->jit ||
        (cpu->delayProfile == CpuDelayProfile::x51v && !cpuPrvPollSkipOn) || (pc & (thumb ? 1 : 3)))
        return nullptr;
    const uint32_t mapGen = mmuFlushCount(cpu->memorySystem.mmu);
    const uint64_t perm = cpuJitPermContext(cpu);
    for (auto &m : cpu->delayMatch)
        if (m.pc == pc && m.delay->thumb == thumb && m.mapGen == mapGen && m.permContext == perm &&
            m.privileged == cpu->privileged) {
            // WinCE can edit a slot mapping without flushing an uncached translation.
            if (delayProfileIsWinCe(cpu->delayProfile) && !cpuPrvDelayCodeAt(cpu, pc, *m.delay)) continue;
            if (match) *match = &m;
            return m.delay;
        }
    for (const DelayLoop &l : kDelayLoops) {
        if (l.thumb != thumb) continue;
        if (l.only != CpuDelayProfile::common && l.only != cpu->delayProfile) continue;
        if (l.kind == DelayLoopKind::corgiCountdown &&
            (cpu->costCore != uint8_t(cost::Core::pxa25x) || !cpu->privileged))
            continue;
        if (!delayProfileIsWinCe(l.only) && l.only != CpuDelayProfile::tungstenT3 && l.start != kNoLow &&
            ((!delayProfileIsTreo(cpu->delayProfile) && cpu->delayProfile != CpuDelayProfile::t5) ||
             !cpuPrvPollSkipOn))
            continue;
        if (!cpuPrvDelayCodeAt(cpu, pc, l)) continue;
        // Kept in the slot already at pc, else an empty one, else one not at a current head, else the last.
        ArmCpu::IdleMatch *slot = nullptr;
        const uint32_t live = cpu->delayLive();
        for (uint32_t i = 0; i < live; i++)
            if (cpu->delayMatch[i].pc == pc) slot = &cpu->delayMatch[i];
        for (uint32_t i = 0; i < live; i++)
            if (!slot && !cpu->delayMatch[i].pc) slot = &cpu->delayMatch[i];
        for (uint32_t i = 0; i < live; i++)
            if (!slot && !cpuPrvDelayHead(cpu, cpu->delayMatch[i].pc)) slot = &cpu->delayMatch[i];
        if (!slot) slot = &cpu->delayMatch[live - 1];
        *slot = ArmCpu::IdleMatch{};
        slot->delay = &l;
        if (cpuPrvIdleWatch(cpu, *slot, pc, (l.thumb ? 2 : 4) * l.count)) {
            slot->pc = pc;
            slot->mapGen = mapGen;
            slot->permContext = perm;
            slot->privileged = cpu->privileged;
            if (match) *match = slot;
        }
        return &l;
    }
    return nullptr;
}

// At a delay loop's head (cpuJitPlain leaves it to the interpreter, so a run stops there), the passes that
// stay in the loop go at once, each charged what it costs, up to all but the last pass that fits in left.
// Pass k loads OSCR at the cycles in progress now plus k passes plus the load's own charge (its cost, and
// its region charge with memory charges), as the interpreter would show it, so the loop leaves on the pass
// Exact's would. A Fast run without the skip reads the OSCR of the run's start until the run ends. The
// skip stops short of a load that would reach a timer match, so that load raises its interrupt. The loaded
// register and the flags are left as the last skipped pass leaves them. Returns the cycles passed, 0 if none.
static uint32_t cpuPrvDelaySkip(ArmCpu *cpu, uint32_t left) {
    uint32_t *r = cpu->regs;
    const uint32_t pc = r[REG_NO_PC];
    if (!cpuPrvDelayHead(cpu, pc) || !pc || !left || !cpu->cyclesInProgress ||
        (cpu->waitingIrqs && !cpu->I) || (cpu->waitingFiqs && !cpu->F) || cpu->nativeCallDepth || cpu->modePace)
        return 0;
    ArmCpu::IdleMatch *match;
    const DelayLoop *l = cpuPrvDelayLoopAt(cpu, pc, cpu->T, &match);
    if (!l) return 0;
    if (l->kind == DelayLoopKind::corgiCountdown) {
        // Leave the exit pass to the CPU. The last skipped SUBS has carry set and a nonzero result.
        if (r[0] < 2) return 0;
        uint32_t unusedLoad;
        const uint32_t pass = delayPassCost(*l, cpu->ic->costOn, cost::Core(cpu->costCore), &unusedLoad);
        const uint32_t passes = std::min(r[0] - 1, (left - 1) / pass);
        if (!passes) return 0;
        r[0] -= passes;
        cpu->flags = (r[0] & ARM_SR_N) | ARM_SR_C | (r[0] == 0x7fffffffu ? ARM_SR_V : 0);
        cpuPrvDelaySkips++;
        cpuPrvDelaySkipCycles += uint64_t(passes) * pass;
        return passes * pass;
    }
    uint32_t base = r[l->base];
    if (l->literalAt != kNoLow) {
        // After a pass the elapsed register says so, and the literal's line is in the data cache.
        if (r[l->elapsed] != r[l->value] - r[l->start]) return 0;
        uint32_t w;
        const uint32_t at = pc + 4 * l->literalAt;
        if (!cpuJitFetch(cpu, at, &w) || !cpuJitFetch(cpu, at + 8 + (w & 0xfff), &base)) return 0;
        if (cpu->costMemory) {
            struct ArmMmu *mmu = cpu->memorySystem.mmu;
            const MMUTranslateResult lit =
                mmuTranslateCached<false, true>(mmu, cpuPrvXscaleMva(cpu, at + 8 + (w & 0xfff)), cpu->privileged);
            if (!MMU_TRANSLATE_RESULT_OK(lit) || !MMU_TRANSLATE_RESULT_CACHEABLE(lit) || !mmu->dcOn) return 0;
        }
    }
    const uint32_t va = base + l->offset;
    if (va & 3) return 0;
    const MMUTranslateResult t = mmuTranslateCached<false, true>(cpu->memorySystem.mmu, cpuPrvXscaleMva(cpu, va), cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(t) || MMU_TRANSLATE_RESULT_PA(t) != cpu->delayOscrPa) return 0;
    const bool on = cpu->ic->costOn;
    const cost::Core core = cost::Core(cpu->costCore);
    uint32_t pass, load;
    if (match) {
        const uint32_t key = ((uint32_t(on) << 8) | cpu->costCore) + 1;
        if (match->costKey != key) {
            match->costKey = key;
            match->cost[0] = delayPassCost(*l, on, core, &match->cost[1]);
        }
        pass = match->cost[0];
        load = match->cost[1];
    } else {
        pass = delayPassCost(*l, on, core, &load);
    }
    // The load's region charge (Fast at Original), which the interpreter adds before the access.
    if (cpu->costMemory) {
        const uint32_t charge = cpu->regionCharge[cpuPrvPxaRegion(cpu, cpu->delayOscrPa)][0];
        pass += charge;
        load += charge;
    }
    const uint32_t most = (left - 1) / pass;
    if (!most) return 0;
    const uint32_t now = *cpu->cyclesInProgress + cpu->jitHint.pending + load;
    auto stays = [&](uint32_t k, uint32_t &v) {
        return cpu->delayPeek(cpu->delayPeekContext, now + k * pass, &v) && delayStays(*l, v, r);
    };
    uint32_t first, last;
    if (!stays(0, first)) return 0;
    // OSCR wrapping within the budget would make the passes that stay not a run from the first.
    cpu->delayPeek(cpu->delayPeekContext, now + (most - 1) * pass, &last);
    if (last < first || delayValue(*l, last, r) < delayValue(*l, first, r)) return 0;
    // Passes below lo stay; hi is the first that doesn't, or most.
    uint32_t lo = 1, hi = most;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        uint32_t v;
        if (stays(mid, v)) lo = mid + 1;
        else hi = mid;
    }
    const uint32_t passes = lo;
    cpu->delayPeek(cpu->delayPeekContext, now + (passes - 1) * pass, &last);
    const uint32_t value = delayValue(*l, last, r);
    cpu->flags = delayFlags(*l, value, r);
    r[l->value] = l->elapsed == kNoLow ? value : last;
    if (l->elapsed != kNoLow) r[l->elapsed] = value;
    cpuPrvDelaySkips++;
    cpuPrvDelaySkipCycles += uint64_t(passes) * pass;
    return passes * pass;
}

// Fast GPIO level poll skip (poll_loops.h).
static uint64_t cpuPrvPollSkips = 0, cpuPrvPollSkipCycles = 0;

void cpuSetPollSkip(bool on) { cpuPrvPollSkipOn = on; }
void cpuJitPollSkips(uint64_t *skips, uint64_t *cycles) {
    *skips = cpuPrvPollSkips;
    *cycles = cpuPrvPollSkipCycles;
}

void cpuSetJitHot(ArmCpu *cpu, uint32_t hot) {
    if (cpu->jit) jitSetHot(cpu->jit, hot);
}

void cpuSetJitTtbTags(ArmCpu *cpu, bool on) {
    cpu->jitTtbTags = on;
    if (cpu->jit) jitSetTtbTags(cpu->jit, on);
}

void cpuSetVsyncWait(ArmCpu *cpu, uint32_t (*span)(void *, uint32_t, bool, uint32_t, uint32_t), void *context) {
    cpu->vsyncWait = span;
    cpu->vsyncWaitContext = context;
    cpuPrvIdleForget(cpu);
}

void cpuSetPollPeek(ArmCpu *cpu, bool (*peek)(void *, uint32_t, uint32_t *), void *context) {
    cpu->pollPeek = peek;
    cpu->pollPeekContext = context;
    cpuPrvIdleForget(cpu);
}

static bool cpuPrvPollCodeAt(ArmCpu *cpu, uint32_t va, const PollLoop &l) {
    for (uint32_t i = 0; i < l.count; ++i) {
        uint32_t w;
        if (!cpuJitFetch(cpu, va + 4 * i, &w) || w != l.code[i]) return false;
    }
    return true;
}

// Whether word (at a word aligned pc, ARM) is a poll loop's first instruction.
static FORCE_INLINE bool cpuPrvPollFirst(const ArmCpu *cpu, uint32_t word, bool thumb) {
    if (thumb) return false;
    if (cpu->delayProfile == CpuDelayProfile::e2) return word == kPollLoopE2NandReady[0] || word == kPollLoopE2NandBusy[0];
    if (cpu->delayProfile == CpuDelayProfile::zaurus)
        return word == kPollLoopZaurusI2sTx[0] || word == kPollLoopCorgiI2sTx[0];
    if (cpu->delayProfile == CpuDelayProfile::treo650)
        return word == kPollLoopTreo700pNandReady[0] || word == kPollLoopTreo700pNandBusy[0];
    return cpu->delayProfile == CpuDelayProfile::tx && word == kPollLoopTxNandReady[0];
}

static FORCE_INLINE bool cpuPrvPollHead(const ArmCpu *cpu, uint32_t pc) {
    return pc == cpu->pollHeads[0] || pc == cpu->pollHeads[1] ||
           (cpu->vsyncWait && (pc == cpu->vsyncHeads[0] || pc == cpu->vsyncHeads[1]));
}

// The poll loop whose head is at pc, or null. PXA Fast with a level peek hooked (cpuSetPollPeek) only.
// Kept per head (cpu->pollMatch) and dropped as the delay loop matches are (cpuPrvDelayLoopAt).
static const PollLoop *cpuPrvPollLoopAt(ArmCpu *cpu, uint32_t pc, bool thumb, ArmCpu::IdleMatch **match = nullptr) {
    if (match) *match = nullptr;
    if (!cpuPrvPollSkipOn || !cpu->pollPeek || cpuPrvFastBlocksModel(cpu) || !cpu->jit || thumb || (pc & 3))
        return nullptr;
    const uint32_t mapGen = mmuFlushCount(cpu->memorySystem.mmu);
    const uint64_t perm = cpuJitPermContext(cpu);
    for (auto &m : cpu->pollMatch)
        if (m.pc == pc && m.mapGen == mapGen && m.permContext == perm && m.privileged == cpu->privileged) {
            if (match) *match = &m;
            return m.poll;
        }
    const auto find = [&]() -> const PollLoop * {
        for (const PollLoop &l : kPollLoops)
            if ((l.only == CpuDelayProfile::common || l.only == cpu->delayProfile) && cpuPrvPollCodeAt(cpu, pc, l))
                return &l;
        if (cpu->vsyncWait)
            for (const PollLoop &l : kSpitzLoops)
                if (cpuPrvPollCodeAt(cpu, pc, l)) return &l;
        return nullptr;
    };
    if (const PollLoop *found = find()) {
        const PollLoop &l = *found;
        // Kept in the slot already at pc, else an empty one, else one not at a current head.
        ArmCpu::IdleMatch *slot = &cpu->pollMatch[0];
        for (auto &m : cpu->pollMatch)
            if (m.pc == pc) slot = &m;
        if (slot->pc != pc) {
            if (cpu->pollMatch[0].pc && (!cpu->pollMatch[1].pc || cpuPrvPollHead(cpu, cpu->pollMatch[0].pc)))
                slot = &cpu->pollMatch[1];
        }
        *slot = ArmCpu::IdleMatch{};
        slot->poll = &l;
        if (cpuPrvIdleWatch(cpu, *slot, pc, 4 * l.count)) {
            slot->pc = pc;
            slot->mapGen = mapGen;
            slot->permContext = perm;
            slot->privileged = cpu->privileged;
            if (match) *match = slot;
        }
        return &l;
    }
    return nullptr;
}

// The SL-C3000 VSYNC wait (kSpitzLoops) at its head: the passes whose every read the span callback says
// stays go at once, each charged its instructions and the region charges of its five loads, leaving room
// in left for one whole pass after them. Each pass reloads what it tests, so the registers stay as they
// are, and the whole pass after the skip runs as usual and leaves r2, r3 and the flags as Exact has them
// wherever the run stops. Returns the cycles passed, 0 if none.
static uint32_t cpuPrvVsyncWaitSkip(ArmCpu *cpu, const PollLoop &l, ArmCpu::IdleMatch *match, uint32_t left) {
    uint32_t *r = cpu->regs;
    if (!cpu->vsyncWait || !cpu->cyclesInProgress) return 0;
    // LCCR0, GPLR2, ICPR, OSCR and OSMR0, through r4, lr + 8, ip + 16, r1 + 16 and r1.
    static constexpr uint32_t kPa[5] = {0x44000000, 0x40e00008, 0x40d00010, 0x40a00010, 0x40a00000};
    const uint32_t va[5] = {r[4], r[14] + 8, r[12] + 16, r[1] + 16, r[1]};
    uint32_t charges = 0;
    for (int i = 0; i < 5; i++) {
        const MMUTranslateResult t = mmuTranslateCached<false, true>(cpu->memorySystem.mmu, cpuPrvXscaleMva(cpu, va[i]), cpu->privileged);
        if (!MMU_TRANSLATE_RESULT_OK(t) || MMU_TRANSLATE_RESULT_PA(t) != kPa[i]) return 0;
        if (cpu->costMemory) charges += cpu->regionCharge[cpuPrvPxaRegion(cpu, kPa[i])][0];
    }
    const bool on = cpu->ic->costOn;
    const cost::Core core = cost::Core(cpu->costCore);
    uint32_t pass, load;
    if (match) {
        const uint32_t key = ((uint32_t(on) << 8) | cpu->costCore) + 1;
        if (match->costKey != key) {
            match->costKey = key;
            match->cost[0] = pollPassCost(l, on, core, &match->cost[1]);
        }
        pass = match->cost[0];
    } else {
        pass = pollPassCost(l, on, core, &load);
    }
    pass += charges;
    if (left / pass < 2) return 0;
    const uint32_t most = left / pass - 1;
    const uint32_t now = *cpu->cyclesInProgress + cpu->jitHint.pending;
    const uint32_t passes = cpu->vsyncWait(cpu->vsyncWaitContext, now, l.staysSet, r[0], most * pass) / pass;
    if (!passes) return 0;
    cpuPrvPollSkips++;
    cpuPrvPollSkipCycles += uint64_t(passes) * pass;
    return passes * pass;
}

// At a poll loop's head (cpuJitPlain leaves it to the interpreter, so a run stops there), the passes that
// stay in the loop go at once, each charged what it costs, up to all but the last pass that fits in left,
// or up to the pass its counter leaves on. The polled level changes only at scheduler events, which come
// between runs, so every pass in this run reads what the peek gives now, as in Exact; the loop leaves on
// the first pass after the event that changes it. The loaded register, counter and flags are left as the
// last skipped pass leaves them. Returns the cycles passed, 0 if none.
static uint32_t cpuPrvPollSkip(ArmCpu *cpu, uint32_t left) {
    uint32_t *r = cpu->regs;
    const uint32_t pc = r[REG_NO_PC];
    if (!cpuPrvPollHead(cpu, pc) || !pc || !left || cpu->T ||
        (cpu->waitingIrqs && !cpu->I) || (cpu->waitingFiqs && !cpu->F) || cpu->nativeCallDepth || cpu->modePace)
        return 0;
    ArmCpu::IdleMatch *match;
    const PollLoop *l = cpuPrvPollLoopAt(cpu, pc, false, &match);
    if (!l) return 0;
    if (l->kind == PollLoopKind::spitzVsyncLow || l->kind == PollLoopKind::spitzVsyncHigh)
        return cpuPrvVsyncWaitSkip(cpu, *l, match, left);
    uint32_t base = r[l->base];
    uint32_t literalCharge = 0;
    if (l->kind == PollLoopKind::corgiI2sTx) {
        const auto literalVa = cpuPrvXscaleMva(cpu, pc + kCorgiI2sLiteralOffset);
        const auto literal = mmuTranslateCached<false, true>(cpu->memorySystem.mmu, literalVa, cpu->privileged);
        if (!MMU_TRANSLATE_RESULT_OK(literal)) return 0;
        const uint32_t literalPa = MMU_TRANSLATE_RESULT_PA(literal);
        const uint8_t* host = memRamHost(cpu->mem, literalPa);
        if (!host) return 0;
        memcpy(&base, host, sizeof(base));
        if (cpu->costMemory) literalCharge = cpu->regionCharge[cpuPrvPxaRegion(cpu, literalPa)][0];
    }
    const uint32_t va = base + l->offset;
    if (va & 3) return 0;
    const MMUTranslateResult t = mmuTranslateCached<false, true>(cpu->memorySystem.mmu, cpuPrvXscaleMva(cpu, va), cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(t)) return 0;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(t);
    uint32_t v;
    if (!cpu->pollPeek(cpu->pollPeekContext, pa, &v)) return 0;
    uint32_t most = pollStaying(*l, v, r);
    if (!most) return 0;
    const bool on = cpu->ic->costOn;
    const cost::Core core = cost::Core(cpu->costCore);
    uint32_t pass, load;
    if (match) {
        const uint32_t key = ((uint32_t(on) << 8) | cpu->costCore) + 1;
        if (match->costKey != key) {
            match->costKey = key;
            match->cost[0] = pollPassCost(*l, on, core, &match->cost[1]);
        }
        pass = match->cost[0];
    } else {
        pass = pollPassCost(*l, on, core, &load);
    }
    // The load's region charge (Fast at Original), which the interpreter adds before the access.
    if (cpu->costMemory) pass += cpu->regionCharge[cpuPrvPxaRegion(cpu, pa)][0] + literalCharge;
    most = std::min(most, (left - 1) / pass);
    if (!most) return 0;
    if (l->kind == PollLoopKind::corgiI2sTx) r[l->base] = base;
    cpu->flags = pollAfter(*l, v, most, r, cpu->flags);
    cpuPrvPollSkips++;
    cpuPrvPollSkipCycles += uint64_t(most) * pass;
    return most * pass;
}

// ARM710A spans may read registers and flags, and end with a direct branch. Memory, exceptions and
// PSR control need the interpreter. Only the final branch can have a conditional charge above one.
static bool cpuPrvArm7100JitPlain(uint32_t word) {
    if (word >> 28 == 15) return false;
    if ((word & 0x0e000000) == 0x0a000000) return true;
    if ((word & 0x0c000000) || (!(word & 0x02000000) && (word & 0x10))) return false;
    const unsigned opcode = (word >> 21) & 15, dest = (word >> 12) & 15;
    if (opcode >= 8 && opcode <= 11) return (word & (1 << 20)) && dest == 0;
    if ((opcode == 13 || opcode == 15) && ((word >> 16) & 15)) return false;
    return dest != 15;
}

// ARM920T Fast blocks without a cost model (every instruction 1 clock): the kernel's exception returns, FCSE PID
// writes and TLB invalidates run in generated code (cpuPrvJitKernelWord). FROND_JIT_KERNEL_OPS=0 turns it off.
static bool cpuPrvJitKernelOps(const ArmCpu *cpu) {
    static const bool on = [] {
        const char *v = getenv("FROND_JIT_KERNEL_OPS");
        return !v || strcmp(v, "0") != 0;
    }();
    return on && cpu->model == ArmCpuModel::arm920t && cpu->jitBlocks && !cpu->ic->costOn && !cpu->costMemory;
}

bool cpuJitKernelOps(const ArmCpu *cpu) { return cpuPrvJitKernelOps(cpu); }

// LDM with PC and the S bit, not PC as the base or the base in the list with writeback.
static bool cpuPrvJitLdmReturnWord(uint32_t word) {
    if ((word >> 28) == 15 || (word & 0x0e508000) != 0x08508000) return false;
    const uint32_t rn = (word >> 16) & 15;
    return rn != 15 && !((word & (1u << 21)) && (word & (1u << rn)));
}

// The words cpuPrvJitKernelOps lets in: MOVS PC, Rm and SUBS PC, Rn, #imm with any register, LDM with PC and the
// S bit (an exception return through the JIT's psr slot, a plain LDM in USR and SYS mode), and MCR p15 c13 (FCSE
// PID) and the c8 TLB invalidates the ARM920T's coprocessor 15 takes (the JIT's p15 slot, jitCp15KernelWord920).
static bool cpuPrvJitKernelWord(uint32_t word) {
    if ((word >> 28) == 15) return false;
    if ((word & 0x0ffffff0) == 0x01b0f000) return (word & 15) != 15;
    if ((word & 0x0ff0f000) == 0x0250f000) return ((word >> 16) & 15) != 15;
    if ((word & 0x0e508000) == 0x08508000) return cpuPrvJitLdmReturnWord(word);
    return jitCp15KernelWord920(word) && ((word >> 12) & 15) != 15;
}

// Fast's WinCE slot HLE (wince_hle.h). FROND_WINCE_HLE=0 turns it off, for measuring.
static bool cpuPrvWinceHleOn = [] {
    const char *v = getenv("FROND_WINCE_HLE");
    return !(v && *v && !strcmp(v, "0"));
}();

void cpuSetWinceHle(bool on) { cpuPrvWinceHleOn = on; }
bool cpuWinceHleOn() { return cpuPrvWinceHleOn; }

// Which slot routine starts at pc (wincehle::headAt), when the WinCE HLE may run it: ARM920T Fast blocks
// under the FCSE, and every word of the routine and what it calls as some kernel build's table has them. 0 otherwise.
int cpuJitWinceHleHead(ArmCpu *cpu, uint32_t pc, uint32_t) {
    if (!cpuPrvWinceHleOn || !cpu->jitFcseMva || !cpuPrvFastBlocksModel(cpu) || !cpu->jitBlocks) return 0;
    for (const wincehle::Kernel *k : wincehle::kKernels) {
        const int head = wincehle::headAt(*k, pc);
        if (!head || !wincehle::kernelOn(*k)) continue;
        uint32_t n;
        const wincehle::Range *ranges = wincehle::rangesOf(*k, head, &n);
        bool all = true;
        for (uint32_t i = 0; i < n && all; i++) {
            uint32_t w[128];
            all = ranges[i].count <= 128;
            for (uint32_t j = 0; j < ranges[i].count && all; j++) all = cpuJitFetch(cpu, ranges[i].va + 4 * j, &w[j]);
            all = all && wincehle::rangeMatches(ranges[i], w);
        }
        if (all) return head;
    }
    return 0;
}

// Fast's native LZX decoder loops (wince_lzx_hle.h). FROND_LZX_HLE=0 turns them off, for measuring.
static bool cpuPrvLzxHleOn = [] {
    const char *v = getenv("FROND_LZX_HLE");
    return !(v && *v && !strcmp(v, "0"));
}();

void cpuSetLzxHle(bool on) { cpuPrvLzxHleOn = on; }
bool cpuLzxHleOn() { return cpuPrvLzxHleOn; }

// Whether pc is a head of the LZX decoder's loops with all of its code there.
bool cpuJitLzxHead(ArmCpu *cpu, uint32_t pc) {
    if (!cpuPrvLzxHleOn || !cpu->jitFcseMva || wincelzx::loopAt(pc) == wincelzx::none || !cpuPrvFastBlocksModel(cpu) ||
        !cpu->jitBlocks)
        return false;
    for (const wincehle::Range &g : wincelzx::kRanges) {
        const uint8_t *host = cpuJitHostWords(cpu, g.va, nullptr);
        if (!host || wincehle::hashBytes(host, 4 * g.count) != g.hash) return false;
    }
    return true;
}

// Whether a word store at va in the current mode would land in plain memory with no abort (ARM920T Fast blocks).
bool cpuJitStoreAllowed(ArmCpu *cpu, uint32_t va) {
    if (!cpuPrvFastBlocksModel(cpu) || !cpu->leanPage || (va & 3)) return false;
    const MMUTranslateResult r =
        mmuTranslateInspectAccess(cpu->memorySystem.mmu, cpuPrvMva(cpu, va), cpu->privileged, true);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    bool counted;
    return cpu->leanPage(cpu->leanContext, MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu, true, &counted) != nullptr;
}

uint32_t cpuJitFoldPa(const ArmCpu *cpu, uint32_t pa) { return cpuPrvArm920FoldPa(cpu, pa); }

// The host address of the word at va as an instruction fetch would read it (ARM920T Fast blocks, RAM or
// ROM the lean pages hold), valid up to the end of its 4 KB page. Null otherwise.
const uint8_t *cpuJitHostWords(ArmCpu *cpu, uint32_t va, uint32_t *paOut) {
    if (!cpuPrvFastBlocksModel(cpu) || !cpu->jitBlocks || !cpu->leanPage) return nullptr;
    const MMUTranslateResult r = mmuTranslate(cpu->memorySystem.mmu, cpuPrvMva(cpu, va), cpu->privileged, false);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return nullptr;
    bool counted;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r);
    if (paOut) *paOut = pa;
    const uint8_t *page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &counted);
    return page ? page + (pa & 0xffcu) : nullptr;
}

bool cpuJitPlain(ArmCpu *cpu, uint32_t pc, uint32_t word, bool thumb) {
    // The guest channel's question goes to the interpreter. Its call is undefined, which the JIT never runs.
    if (unlikely(cpu->observer != nullptr) && cpu->observer->channel &&
        (thumb ? uint16_t(word >> ((pc & 2) * 8)) == armChannelProbeThumb : word == armChannelProbe))
        return false;
    const uint32_t address = pc | uint32_t(thumb);
    if (unlikely(cpu->jitNativePcBreak && cpu->nativePc[0])) {
        if (address == cpu->nativePc[0] || (address && address == cpu->nativePc[1])) return false;
    }
    // A code hook's pc goes to the step.
    if (unlikely(cpu->codeHookCount) && cpuPrvCodeHookAt(cpu, pc)) return false;
    // A GLES HLE export's entry (gles_hle.h): the JIT's interpreter fallback hands the call to the HLE.
    if (unlikely(gleshle::Armed()) && !thumb && gleshle::InText(pc) &&
        gleshle::EntryAt(cpu, pc, true) >= 0)
        return false;
    // A Zodiac TwGfx entry (zodiac_twgfx_hle.h): the JIT's interpreter fallback runs the call as host code.
    if (unlikely(twgfxhle::Armed()) && !thumb && twgfxhle::EntryAt(pc) >= 0) return false;
    // The software blit's row start (blit_hle.h).
    if (unlikely(cpu->blit != nullptr) && !thumb && blitRowAt(cpu, pc, word)) return false;
    // A WinCE slot routine's head: the JIT's interpreter fallback runs the routine natively (Env::Hle).
    if (unlikely(cpu->jitFcseMva) && !thumb && cpuJitWinceHleHead(cpu, pc, word)) return false;
    // One of the LZX decoder's loop heads, the same way (Env::LzxHle).
    if (unlikely(cpu->jitFcseMva) && !thumb && cpuJitLzxHead(cpu, pc)) return false;
    if (cpuPrvArmOnly<ARM_KIND_ANY>(cpu) && !cpu->saLate) return !thumb && !(pc & 3) && cpuPrvArm7100JitPlain(word);
    // StrongARM late charges: coprocessor instructions and the unconditional space go to the step, which has the
    // SA-1100's own.
    if (cpu->saLate && (thumb || (pc & 3) || (word >> 28) == 15 ||
                        ((word & 0x0c000000) == 0x0c000000 && (word & 0x0f000000) != 0x0f000000)))
        return false;
    // ARMv5TE and v6 doubleword and exclusive forms (LDRD, STRD, LDREX...) are undefined on the SA-1100, and the
    // late log has no 64-bit record (a 64-bit write would read as a fetch line).
    if (cpu->saLate && ((word & 0x0e1000d0) == 0x000000d0 || (word & 0x0f8000f0) == 0x01800090)) return false;
    if (!thumb && word == spitzAllocate[0] && cpuPrvSpitzAllocateAt(cpu, pc)) return false;
    // A delay loop's head ends a run, for cpuPrvDelaySkip.
    if (cpuPrvDelayFirst(cpu, pc, word, thumb) && cpuPrvDelayLoopAt(cpu, pc, thumb)) {
        if (!cpuPrvDelayHead(cpu, pc)) {
            for (uint32_t i = cpu->delayLive() - 1; i; i--) cpu->delayHeads[i] = cpu->delayHeads[i - 1];
            cpu->delayHeads[0] = pc;
        }
        return false;
    }
    // A poll loop's head ends a run, for cpuPrvPollSkip.
    if (cpuPrvPollFirst(cpu, word, thumb) || (cpu->vsyncWait && !thumb && word == kPollLoopSpitzVsyncLow[0])) {
        if (const PollLoop *loop = cpuPrvPollLoopAt(cpu, pc, thumb)) {
            if (loop->kind == PollLoopKind::spitzVsyncLow) cpu->vsyncHeads[0] = pc;
            else if (loop->kind == PollLoopKind::spitzVsyncHigh) cpu->vsyncHeads[1] = pc;
            else if (pc != cpu->pollHeads[0] && pc != cpu->pollHeads[1]) {
                cpu->pollHeads[1] = cpu->pollHeads[0];
                cpu->pollHeads[0] = pc;
            }
            return false;
        }
    }
    // An idle loop's head ends a run, for cpuPrvIdleSkip.
    if (!thumb && (word == kIdleLoopZire72[0] || word == kIdleLoopTx[0] || word == kIdleLoopLifeDrive[0]) && cpuPrvIdleLoopAt(cpu, pc, word)) {
        if (pc != cpu->idleHeads[0] && pc != cpu->idleHeads[1]) {
            cpu->idleHeads[1] = cpu->idleHeads[0];
            cpu->idleHeads[0] = pc;
        }
        return false;
    }
    const bool arm925 = cpu->model == ArmCpuModel::arm925t;
    if (cpuPrvFastBlocksModel(cpu) || arm925) {
        // Fast blocks: MRC and MCR p15, 0, Rd, c3, c0, 0 (the domain access control register) run in the JIT's
        // p15 slot, which does what the ARM920T's coprocessor 15 does for them. So do the slot's other words
        // (jitCp15SlotWord920: ID, control and table base reads, cache operations), through its handler. The
        // ARM710T's slot (jitCp15SlotWord710) leaves out the words its handler refuses.
        const bool dacr = cpu->jitBlocks && !thumb && (word & 0x0fef0fff) == 0x0e030f10 && ((word >> 12) & 15) != 15;
        if (cpu->jitBlocks && !thumb && !dacr && ((word >> 12) & 15) != 15 && (word >> 28) != 15 &&
            (cpu->model == ArmCpuModel::arm710t ? jitCp15SlotWord710(word) : jitCp15SlotWord920(word))) {
            // As below, a fetch buffer word other than memory's stays with the interpreter.
            uint32_t buffered;
            return !(icacheBufferedWord(cpu->ic, cpuPrvXscaleMva(cpu, pc & ~3u), &buffered) && buffered != word);
        }
        if (!thumb && cpuPrvJitKernelWord(word) && cpuPrvJitKernelOps(cpu)) {
            uint32_t buffered;
            return !(icacheBufferedWord(cpu->ic, cpuPrvXscaleMva(cpu, pc & ~3u), &buffered) && buffered != word);
        }
        if (!thumb) {
            // ARM920T and ARM710T word stores use PC+12; the JIT uses the ARMv5 PC+8 value.
            if ((word & 0x0e108000) == 0x08008000 ||
                (word & 0x0c50f000) == 0x0400f000) return false;
            // ARM710T: a register-specified shift reads PC as Rm or Rn at PC+12 (the JIT has PC+8).
            if ((cpu->model == ArmCpuModel::arm710t || arm925) && cpuPrvArm710PcShift(word)) return false;
            // ARM710T and StrongARM late charges: an unconditional SWI runs in blocks, through cpuJitSwi.
            const bool swi710 = (cpu->model == ArmCpuModel::arm710t || cpu->saLate) &&
                                (word & 0x0f000000) == 0x0f000000 && (word >> 28) == 14;
            // ARM925T: an unconditional SWI, and the p15 slot's words (jitCp15SlotWord) but the I-cache line
            // invalidate. The checks below still see them.
            const bool slot925 = arm925 && ((word & 0xff000000) == 0xef000000 ||
                                            (jitCp15SlotWord(word) && (word & 0x0fff0fff) != 0x0e070f35));
            // PLD, which never executes on the ARM920T (execFn_noop), is a no-op in the JIT too.
            if (((word >> 28) == 15 && (arm925 || (word & 0x0D70F000UL) != 0x0550F000UL)) ||
                (word & 0x0ffffff0) == 0x012fff30 ||
                (word & 0x0fff0ff0) == 0x016f0f10 ||
                (word & 0x0f9000f0) == 0x01000050 ||
                (word & 0x0f900090) == 0x01000080 ||
                (word & 0x0e1000d0) == 0x000000d0 ||
                (word & 0x0ff000f0) == 0x01200070 ||
                (word & 0x0fb00ff0) == 0x01000090 || // Swap shares the backing-range preflight.

                ((word & 0x0c000000) == 0x0c000000 && !dacr && !swi710 && !slot925)) return false;
        } else {
            const uint16_t h = (pc & 2) ? word >> 16 : word;
            if ((h & 0xff80) == 0x4780 || (h & 0xf800) == 0xe800 ||
                (h & 0xff00) == 0xbe00) return false;
            // CMP with two low registers (Zodiac only): dynarmic calls it unpredictable, so the interpreter runs
            // it. PXA devices keep handing it to dynarmic as before.
            if ((h & 0xffc0) == 0x4500) return false;
            // The second half is interpreted separately at a line boundary (Fast blocks: at a page boundary).
            if (h >= 0xf000 && h < 0xf800) {
                // A single-stepped run stops between the two Thumb BL halfwords.
                if (cpu->jit && jitMaxUnchecked(cpu->jit) == 1) return false;
                uint32_t next;
                if ((pc & (cpu->jitBlocks ? 0xfff : 31)) == (cpu->jitBlocks ? 0xffe : 30) ||
                    !cpuJitFetch(cpu, (pc + 2) & ~3u, &next)) return false;
                if ((((pc + 2) & 2) ? next >> 16 : next & 0xffff) < 0xf800) return false;
            }
        }
        // Fast blocks: what the lean path leaves to the step stays out too (CP15, exception returns, S-bit
        // LDM/STM, unpredictable forms), except MSR of the CPSR control field, which the JIT runs through
        // cpuJitSetCpsr (a pending interrupt it unmasks ends the run), the two exception returns below, SWI,
        // which cpuJitSwi takes as the step would (the run ends at the vector), and PLD, a no-op in both.
        if (cpu->jitBlocks) {
            if (!thumb) {
                const bool msrCpsr = (word & 0x0ff0fff0) == 0x0120f000 || (word & 0x0ff0f000) == 0x0320f000;
                // MOVS PC, LR and SUBS PC, LR, #4 return through cpuJitExceptionReturn.
                const bool exceptionReturn = (word & 0x0fffffff) == 0x01b0f00e || (word & 0x0fffffff) == 0x025ef004;
                const bool swi = (word & 0x0f000000) == 0x0f000000 && (word >> 28) != 15;
                const bool pld = (word >> 28) == 15 && (word & 0x0D70F000UL) == 0x0550F000UL;
                // StrongARM late charges: LDR PC, [PC, #imm], as at the exception vectors.
                const bool ldrPcLiteral = cpu->saLate && (word & 0x0f7ff000) == 0x051ff000;
                if (!msrCpsr && !exceptionReturn && !dacr && !swi && !pld && !ldrPcLiteral &&
                    cpuPrvLeanClassArm(word) == LeanClass::exit)
                    return false;
            } else {
                const uint16_t h = (pc & 2) ? word >> 16 : word & 0xffff;
                if ((h & 0xff00) != 0xdf00 && cpuPrvLeanClassThumb(h) == LeanClass::exit) return false;
            }
        }
    }
    // ARM coprocessor encodings other than the p15 slot's (jitCp15SlotWord) and iWMMXt
    // never go to the JIT (cpuPrvJitPlainArm), so they're turned down before any other
    // check, and so is everything with cond NV there. iWMMXt (cp0 and cp1) also needs the
    // unit and its CPAR bit. SWI goes on to cpuPrvJitPlainArm.
    const bool pxa310 = cpu->model == ArmCpuModel::pxa310;
    const bool pxa310Cp15 = pxa310 && (word >> 28) != 15 && jitCp15SlotWord310(word);
    // WinCE's abort handler words, PID writes and TLB invalidates (cpuSetJitXscaleKernelOps), once the JIT runs under
    // PID tags.
    const bool xscaleCe = !thumb && (word >> 28) != 15 &&
                          (jitCpSlotWordXscaleCe(word) || jitCp15KernelWord920(word)) && cpuJitXscaleKernelOps(cpu) &&
                          cpu->jit && jitXscaleFcse(cpu->jit);
    // Its exception returns, LDM with PC and the S bit, under the same setting (the JIT's psr slot, Env::LdmReturn).
    const bool xscaleLdm = !thumb && cpuPrvJitLdmReturnWord(word) && cpuJitXscaleKernelOps(cpu) && cpu->jit &&
                           jitXscaleFcse(cpu->jit);
    if (!thumb && (word & 0x0c000000) == 0x0c000000 && !jitCp15SlotWord(word) && !pxa310Cp15 && !xscaleCe) {
        const uint32_t cp = (word >> 8) & 15;
        if ((word & 0x0f000000) == 0x0f000000) {
            if ((word >> 28) == 15) return false;
        } else if (cp > 1 || !cpu->wmmx || !(cpu->CPAR & (1u << cp))) {
            return false;
        }
    }
    // The interpreter runs a fetch buffer's words before memory's. A buffer can hold other
    // words than memory, like the patched PACE entry a session restores while its RAM has
    // the original, so those instructions go to the interpreter.
    uint32_t buffered;
    if (icacheBufferedWord(cpu->ic, cpuPrvXscaleMva(cpu, pc & ~3u), &buffered) && buffered != word) return false;
    if (!thumb) {
        if (pxa310Cp15 || xscaleCe) return ((word >> 12) & 15) != 15;
        if (xscaleLdm) return true;
        if (pxa310 && (word & 0x0f000010) == 0x0e000000 && ((word >> 8) & 14) == 0)
            return pxa3xxWmmxJitValid(word);
        // Without Palm OS syscall patches those loads are plain (patchDispatchAddPatch drops translated code). The
        // ARM710T and the StrongARM Psions run EPOC and the Zaurus Linux, which have no such dispatch.
        if ((cpu->model == ArmCpuModel::arm710t || cpu->saLate || cpu->epocKernel ||
             (cpu->jitTtbTags && patchDispatchEmpty(cpu->patchDispatch))) &&
            (cpuPrvJitLdrWord(word, 9, 12) || cpuPrvJitLdrWord(word, 12, 15)))
            return cpuPrvJitPlainArm(word, false, false);
        const int syscall = cpuPrvJitSyscallPlain(cpu, pc, word);
        return syscall >= 0 ? syscall : cpuPrvJitPlainArmMemo(word, false);
    }
    const uint16_t h = (pc & 2) ? word >> 16 : word & 0xffff;
    const uint32_t top = h >> 11;
    // Dynarmic reads any halfword from 0xe800 up as the first half of a Thumb-2 pair. Only a
    // BL or BLX prefix with its suffix next goes to it; a suffix on its own, or a prefix
    // followed by anything else, runs in the interpreter.
    if (h >= 0xe800) {
        if (top != 0x1e) return false;
        const uint32_t next = pc + 2;
        uint32_t w;
        if (next & 2) {
            w = word;
        } else {
            if (!cpuJitFetch(cpu, next, &w)) return false;
            if (icacheBufferedWord(cpu->ic, cpuPrvXscaleMva(cpu, next), &buffered) && buffered != w) return false;
        }
        const uint16_t s = (next & 2) ? w >> 16 : w & 0xffff;
        if (!(s >= 0xf800 || ((s >> 11) == 0x1d && !(s & 1)))) return false;
        return !(cpu->earlyAudioHook &&
                 (next == cpu->earlyAudioFrom[0] || next == cpu->earlyAudioFrom[1]));
    }
    if (const uint32_t t = table_thumb2arm[h]) return cpuPrvJitPlainArmMemo(t, true);
    // Forms the interpreter runs as Thumb: LDR PC-relative, ADD Rd, PC/SP, and ADD, MOV,
    // BX and BLX with high registers.
    if (top == 0x09 || (h >> 12) == 0xa || (h & 0xfc00) == 0x4400) return true;
    return false;
}

void cpuPrvJitInval(void *ctx, uint32_t va, uint32_t size, bool guest) {
    ArmCpu *cpu = (ArmCpu *)ctx;
    if (cpu->model == ArmCpuModel::cortexA8) {
        if (!size) jitClear(cpu->jit);
        return;
    }
    // Host writes (patches, a test's code) don't flag code lines; they invalidate instead.
    if (cpu->model == ArmCpuModel::arm1136jfs && guest) {
        // Retain translations while the line guard requires a resident byte-for-byte match.
        jitArm926GuestInvalidate(cpu->jit, va, size);
        return;
    }
    if (cpu->model == ArmCpuModel::arm926ejs && guest) {
        if (cpu->jitArm926Blocks) jitArm926GuestInvalidate(cpu->jit, va, size);
        return;
    }
    cpuPrvIdleForget(cpu);
    if (size)
        jitInvalidate(cpu->jit, va, size);
    else if (guest)
        jitGuestInvalidateAll(cpu->jit, cpu->curInstrPC);
    else
        jitClear(cpu->jit);
}

// FROND_JIT overrides the engine for the PXA and OMAP cores. The ARM920T's per-instruction JIT is its
// machine's own choice (imx1MachineCreate's fast): with FROND_JIT=1 the Zodiac's Fast engine would find
// it in place and run without its Fast blocks (cpuArm920SetJit).
bool cpuPrvJitWanted(ArmCpuModel model, bool allowEnvironment) {
    if (model == ArmCpuModel::arm920t) return cpuPrvFastEngine;
    // The ARM710T's Fast engine is its machine's own (WindermereMachine::setFastEngine), with its block JIT.
    if (cpuModelIsArm710(model) || model == ArmCpuModel::sa1100 || model == ArmCpuModel::arm925t ||
        model == ArmCpuModel::arm926ejs)
        return false;
    const char *v = allowEnvironment ? getenv("FROND_JIT") : nullptr;
    if (v && *v) return strcmp(v, "0") != 0;
    return cpuPrvFastEngine;
}

// One instruction through the interpreter, as cpuCycleLine's slow path does it. With abort,
// the instruction is fetched as usual and then takes that data abort instead of running
// (FROND_JIT_ABORT: the JIT already ran it up to its failed access).
// A fetch abort returns false so the caller can end the slice at the vector.
template <int memorySystemKind>
static bool cpuPrvJitInterpretOne(struct ArmCpu *cpu, uint32_t &acc, const FrondJitAbort *abort = nullptr) {
    if (!abort && unlikely(cpu->jitNativePcBreak && cpu->nativePc[0]) && nativeHook(cpu, false)) return true;
    const uint32_t pc = cpu->regs[REG_NO_PC];
    // A GLES HLE export's entry reached here (a run ended at it, or the JIT passed it on): the HLE or the guest code.
    if (!abort && unlikely(gleshle::Armed()) && !cpu->T && gleshle::InText(pc) &&
        !gleshle::TakePass(pc)) {
        const int index = gleshle::EntryAt(cpu, pc, false);
        uint64_t clocks = 0;
        if (index >= 0 && gleshle::Call(cpu, index, cpu->regs, cpuPrvMaterializeCPSR(cpu), &clocks)) {
            cpu->T = cpu->regs[REG_NO_PC] & 1;
            cpu->regs[REG_NO_PC] &= ~1u;
            acc += uint32_t(clocks);
            return true;
        }
    }
    cpu->curInstrPC = pc;
    acc += 1;
    uint32_t shown = acc;
    uint32_t instr = 0, decoded = 0;
    uint_fast8_t fsr;
    const uint32_t size = cpu->T ? 2 : 4;
    const uint32_t mva = cpuPrvXscaleMva(cpu, pc);
    const bool ok = cpu->T ? icacheFetch<memorySystemKind, 2, false>(cpu->ic, mva, cpu->privileged, &fsr, instr, decoded)
                           : icacheFetch<memorySystemKind, 4, false>(cpu->ic, mva, cpu->privileged, &fsr, instr, decoded);
    // The JIT fetched this instruction before its access, so a fetch that fails now (the
    // access changed the mapping) doesn't stop the abort.
    if (!ok && !abort) {
        cpuPrvHandleMemErr<memorySystemKind>(cpu, pc, false, true, fsr);
        return false;
    }
    if (ok) acc += cpuPrvSlotCharge(cpu, cpu->ic->lastCost) - 1;
    cpu->regs[REG_NO_PC] = pc + size;
    if (abort)
        cpuPrvDataAbort(cpu, abort->addr, abort->size, abort->write, abort->fsr);
    else if (unlikely(cpu->observer != nullptr) && cpu->observer->channel && cpu->regs[0] == armChannelMagic &&
             cpu->observer->call(pc, size == 2)) {
        // The channel took its place.
    } else
        cpuPrvDecompressExecFn(decoded)(cpu, instr);
    cpuPrvTakeCharge(cpu, acc, shown);
    return true;
}

// The X51v scheduler saves the thread here. The system LR identifies Sleep(0).
// Look for frame waits only with a host GL context. Recording unrelated yields affects boot timing.
// The whole pass has to repeat before spinAtTrap can skip it.
static bool cpuPrvSpinHead(const ArmCpu *cpu) {
    const uint32_t pc = cpu->regs[REG_NO_PC];
    return spinTrapPc(pc) ||
           (pc == 0x8c20de88 && cpu->delayProfile == CpuDelayProfile::x51v && !cpu->T &&
            cpu->M == ARM_SR_MODE_SVC && cpu->bank_usr.R14 == 0x8c219e9c && gleshle::interpreterArmed);
}

// FROND_JIT_STATS: the state the interpreter exit counts (jit_kernel_stats.h) compare before and after a word.
static JitKernelNote cpuPrvKernelNote(ArmCpu *cpu, bool abort) {
    JitKernelNote n;
    n.mode = cpu->M & 31;
    n.priv = cpu->privileged;
    n.thumb = cpu->T;
    n.abort = abort;
    n.masked = cpu->I || cpu->F;
    if (!abort && !cpu->T) cpuJitFetch(cpu, cpu->regs[REG_NO_PC], &n.word);
    return n;
}

template <int memorySystemKind>
uint32_t cpuPrvCycleJit(struct ArmCpu *cpu, uint32_t cycles) {
    uint32_t acc = 0;
    CycleProgress progress(cpu, &acc);
    static bool faultReported = false;
    // An idle skip and the run after it show peripherals the time at the start of the run
    // that reached the loop's head, as one run without the skip would (see cpuPrvIdleSkip).
    uint32_t held = 0;
    bool holding = false;
    const bool allowSkips = !cpu->nativePc[0];
    static const bool kernelStats = jitKernelStatsOn();

    while (acc < cycles) {
        if (armKindIsArm920(memorySystemKind) && icacheArm920ContinuationPending(cpu->ic)) {
            cpuPrvJitInterpretOne<memorySystemKind>(cpu, acc);
            if (cpu->slowPath) break;
            continue;
        }
        // A pass of a likely idle loop, noted as it runs (spin_skip.h).
        if (unlikely(cpu->spin && spinRecording(cpu->spin))) {
            cpu->jitResume = false;
            SpinNext next;
            while ((next = spinBeforeInstruction(cpu, cpu->costClock + acc, cycles - acc)) == SpinNext::record) {
                cpuPrvJitInterpretOne<memorySystemKind>(cpu, acc);
                // Settle charges at the loop head, as at the end of a run there.
                if (cpu->lateOn && cpuPrvSpinHead(cpu)) acc += cpuLateSettle(cpu);
                spinAfterInstruction(cpu, cpu->costClock + acc);
                if (cpu->slowPath || acc >= cycles) break;
            }
            if (next == SpinNext::hold) acc = cycles;
            if (cpu->slowPath) break;
            continue;
        }
        // A row of a software blit the last call ended in, or an interrupt came in (blit_hle.h).
        if (allowSkips && unlikely(cpu->blitHead && cpu->regs[REG_NO_PC] == cpu->blitHead) && cpu->blit &&
            !cpu->slowPath && blitRun(cpu, acc, cycles)) {
            cpu->jitResume = false;
            continue;
        }
        // The rest of a block a cut run left goes to the interpreter, up to its next taken branch.
        if (cpu->jitResume) {
            cpu->jitResume = false;
            if (cpu->regs[REG_NO_PC] == cpu->jitResumePc) {
                const bool thumb = cpu->T;
                for (;;) {
                    const uint32_t pc = cpu->regs[REG_NO_PC];
                    cpuPrvJitInterpretOne<memorySystemKind>(cpu, acc);
                    if (cpu->slowPath || cpu->T != thumb || cpu->regs[REG_NO_PC] != pc + (thumb ? 2 : 4)) break;
                    // A skipped loop's head goes back to the JIT, which hands it to the skip.
                    const uint32_t next = cpu->regs[REG_NO_PC];
                    if (next == cpu->idleHeads[0] || next == cpu->idleHeads[1] || cpuPrvDelayHead(cpu, next) ||
                        cpuPrvPollHead(cpu, next) || cpuJitAtBlit(cpu, next + 8))
                        break;
                    if (acc >= cycles) {
                        cpu->jitResume = true;
                        cpu->jitResumePc = cpu->regs[REG_NO_PC];
                        break;
                    }
                }
                if (cpu->slowPath) break;
                continue;
            }
        }
        uint32_t cpsr = cpuPrvMaterializeCPSR(cpu);
        int stop;
        const uint32_t runStart = acc;
        const bool guarded = cpuPrvArm920<memorySystemKind>(cpu) &&
                             cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->guard.active;
        cpu->costInJitRun = true;
        // Late charges: runs end early enough to hand their charges over in small steps.
        const uint32_t room = cpu->lateOn ? cpuLateRunBudget(cpu, cycles - acc) : cycles - acc;
        cpu->lateCut = room < cycles - acc;
        const uint32_t ran = jitRun(cpu->jit, cpu->regs, cpsr, room, stop);
        acc += ran;
        cpu->costInJitRun = false;
        // The run's memory charges (Fast at Original).
        acc += cpu->jitHint.pending;
        cpu->jitHint.pending = 0;
        cpu->flags = cpsr & 0xf0000000UL;
        cpu->Q = !!(cpsr & ARM_SR_Q);
        cpu->T = !!(cpsr & ARM_SR_T);
        // An idle loop's head: all but its last pass in the budget go at once, then the head
        // goes to the interpreter below as usual.
        if (allowSkips && stop == FROND_JIT_INTERPRET && !cpu->slowPath && acc < cycles &&
            (cpu->regs[REG_NO_PC] == cpu->idleHeads[0] || cpu->regs[REG_NO_PC] == cpu->idleHeads[1])) {
            if (!holding) held = runStart;
            cpu->cyclesInProgress = &held;
            if (const uint32_t skipped = cpuPrvIdleSkip(cpu, cycles - acc)) {
                acc += skipped;
                holding = true;
            }
        } else if (holding) {
            holding = false;
        }
        if (!holding) cpu->cyclesInProgress = &acc;
        if (stop == FROND_JIT_INTERPRET && cpu->regs[REG_NO_PC] == kSpitzAllocatePc && !cpu->slowPath &&
            !holding && acc < cycles) {
            cpuPrvSpitzAllocate(cpu, acc, cycles);
            if (cpu->regs[REG_NO_PC] != kSpitzAllocatePc) continue;
        }
        // An OSCR delay loop's head: the passes before the one that leaves go at once (cpuPrvDelaySkip),
        // then the head goes to the interpreter below as usual.
        if (allowSkips && stop == FROND_JIT_INTERPRET && !cpu->slowPath && acc < cycles &&
            cpuPrvDelayHead(cpu, cpu->regs[REG_NO_PC]))
            acc += cpuPrvDelaySkip(cpu, cycles - acc);
        // A GPIO level poll's head: the same (cpuPrvPollSkip).
        if (allowSkips && stop == FROND_JIT_INTERPRET && !cpu->slowPath && acc < cycles &&
            cpuPrvPollHead(cpu, cpu->regs[REG_NO_PC]))
            acc += cpuPrvPollSkip(cpu, cycles - acc);
        // A Windows CE idle loop goes to its next interrupt (spin_skip.h).
        if (cpu->spin && allowSkips && stop == FROND_JIT_INTERPRET && !cpu->slowPath && acc < cycles &&
            cpuPrvSpinHead(cpu)) {
            const SpinNext next = spinAtTrap(cpu, cpu->costClock + acc, cycles - acc);
            if (next == SpinNext::hold) acc = cycles;
            if (next != SpinNext::run) continue;
        }
        // A row of the software blit (blit_hle.h).
        if (allowSkips && cpu->blit && stop == FROND_JIT_INTERPRET && !cpu->slowPath && acc < cycles &&
            cpuJitAtBlit(cpu, cpu->regs[REG_NO_PC] + 8) && blitRun(cpu, acc, cycles))
            continue;
        if (stop == FROND_JIT_FAULT && !faultReported) {
            faultReported = true;
            fprintf(stderr, "jit: data access fault near pc=0x%08x, guest state is not exact\n",
                    cpu->regs[REG_NO_PC]);
        }
        // Before the slow path check: in Exact the data abort is taken inside the same
        // instruction as the access, before any interrupt an earlier access raised.
        const FrondJitAbort *abort = stop == FROND_JIT_ABORT ? &jitLastAbort(cpu->jit) : nullptr;
        // A D-cache guard the run tripped undid its instruction; the interpreter runs it (its
        // undefined trap) before the guard's slow path ends the call, as Exact does.
        const bool tripped = stop == FROND_JIT_INTERPRET && !guarded && cpuPrvArm920<memorySystemKind>(cpu) &&
                             cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->guard.active;
        if (cpu->slowPath && !abort && !tripped) break;
        // A run that used the whole budget leaves the instruction it stopped at to the next request, as
        // Exact does, unless it is an access that already aborted.
        if (acc >= cycles && !abort) break;
        if (stop == FROND_JIT_INTERPRET || abort) {
            // Stay in the interpreter while the next instruction would come straight back.
            for (bool first = true;; first = false) {
                JitKernelNote before;
                if (kernelStats) before = cpuPrvKernelNote(cpu, first && abort);
                cpuPrvJitInterpretOne<memorySystemKind>(cpu, acc, first ? abort : nullptr);
                int noted = -1;
                if (kernelStats) {
                    const JitKernelNote after = cpuPrvKernelNote(cpu, false);
                    const bool waiting = (cpu->waitingIrqs && !cpu->I) || (cpu->waitingFiqs && !cpu->F);
                    noted = jitKernelNoteWord(before, after, waiting, first);
                }
                if (cpu->slowPath || acc >= cycles) {
                    if (kernelStats) jitKernelNoteOutcome(noted, cpu->slowPath ? 0 : 1);
                    break;
                }
                const uint32_t pc = cpu->regs[REG_NO_PC];
                if (cpuJitAtBlit(cpu, pc + 8)) break;  // to the host's version
                uint32_t word;
                const bool toRun = cpuJitFetch(cpu, pc, &word) && cpuJitPlain(cpu, pc, word, cpu->T);
                if (kernelStats) jitKernelNoteOutcome(noted, toRun ? 2 : 3);
                if (toRun) break;
            }
            if (cpu->slowPath) break;
        } else if (stop == FROND_JIT_TAIL && ran && cpu->lateCut) {
            // Only the late charges' run budget ends within the next block: the next run has room for it.
        } else if (stop == FROND_JIT_TAIL) {
            // The budget ends within the next block: the interpreter runs to it, as Exact does.
            while (acc < cycles && !cpu->slowPath) cpuPrvJitInterpretOne<memorySystemKind>(cpu, acc);
            if (!cpu->slowPath) {
                cpu->jitResume = true;
                cpu->jitResumePc = cpu->regs[REG_NO_PC];
            }
            if (cpu->slowPath) break;
        } else if (stop == FROND_JIT_COLD || stop == FROND_JIT_QUEUED) {
            // Retry cold code at the next taken branch. A pending PXA270 job can wait a few branches.
            const bool queued = stop == FROND_JIT_QUEUED;
            unsigned branches = queued ? jitQueuedBranches(cpu->jit) : 1;
            const bool startingPrivilege = cpu->privileged;
            for (;;) {
                const uint32_t pc = cpu->regs[REG_NO_PC];
                const bool thumb = cpu->T;
                cpuPrvJitInterpretOne<memorySystemKind>(cpu, acc);
                if (cpu->slowPath || acc >= cycles) break;
                if (cpu->T != thumb || (queued && (cpu->privileged != startingPrivilege || cpu->modePace))) break;
                if (cpu->regs[REG_NO_PC] != pc + (thumb ? 2 : 4) && --branches == 0) break;
            }
            if (cpu->slowPath) break;
        }
    }

    if (kernelStats) jitKernelNoteClocks(acc, cpu->costClocks.core);
    return acc;
}

template uint32_t cpuPrvCycleJit<ARM_MEMORY_SYSTEM_MMU>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleJit<ARM_MEMORY_SYSTEM_MPU>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleJit<ARM_MEMORY_SYSTEM_ARM920T>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleJit<ARM_MEMORY_SYSTEM_ARM710T>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleJit<ARM_MEMORY_SYSTEM_ARM926EJS>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleJit<ARM_MEMORY_SYSTEM_ARM925T>(struct ArmCpu *cpu, uint32_t cycles);

uint32_t cpuArm1136JitCrc(ArmCpu* cpu, uint32_t* regs, uint32_t& cpsr, uint32_t budget) {
    return cpuArm1136Crc(cpu, regs, cpsr, budget);
}

// These handlers can run at a JIT dispatch boundary without touching a device.
uint32_t cpuArm1136JitKernelStep(ArmCpu* cpu, uint32_t* regs, uint32_t& cpsr, uint32_t word) {
    if ((cpsr & (ARM_SR_T | ARM_SR_E)) || cpu->jitNativePcBreak) return 0;
    if (cpu->privileged && (word == 0xf1080080u || word == 0xf10c0080u)) {
        cpu->I = word == 0xf10c0080u;
        cpsr = cpu->I ? cpsr | ARM_SR_I : cpsr & ~ARM_SR_I;
        cpuUpdateSlowPath<ARM_MEMORY_SYSTEM_ARM1136JFS>(cpu);
        regs[15] += 4;
        return 1;
    }
    const bool psr = (word & 0x0ffffff0u) == 0x016ff000u ||
                     (word & 0x0ffffff0u) == 0x01b0f000u ||
                     (word & 0x0fff0fffu) == 0x014f0000u;
    if (!psr) {
        if (word >> 28 == 15) return 0;
        const unsigned base = (word >> 16) & 15;
        const unsigned rd = (word >> 12) & 15;
        const unsigned rm = word & 15;
        if (base == 15 || rd == 15) return 0;

        uint32_t va = regs[base];
        unsigned size = 4;
        bool privileged = cpu->privileged;
        bool write = false;
        bool readBeforeWrite = false;
        if ((word & 0x0ff00fffu) == 0x01900f9fu) {
            // LDREX
        } else if ((word & 0x0ff00ff0u) == 0x01800f90u) {
            if (rm == 15 || rd == base || rd == rm) return 0;
            write = true;
        } else if ((word & 0x0f200000u) == 0x04200000u) {
            // Post-indexed unprivileged transfers use the user permissions.
            if (rd == base) return 0;
            privileged = false;
            size = (word & (1u << 22)) ? 1 : 4;
            write = !(word & (1u << 20));
        } else if ((word & 0x0fb00ff0u) == 0x01000090u) {
            if (rm == 15) return 0;
            size = (word & (1u << 22)) ? 1 : 4;
            write = true;
            readBeforeWrite = true;
        } else if ((word & 0x0f7000d0u) == 0x014000d0u) {
            if ((rd & 1) || rd == 14) return 0;
            const uint32_t offset = ((word >> 4) & 0xf0) | (word & 15);
            va = (word & (1u << 23)) ? va + offset : va - offset;
            size = 8;
            write = (word & 0x20) != 0;
        } else {
            return 0;
        }

        if (va & (size - 1)) return 0;
        auto* mmu = cpu->memorySystem.mmu;
        const uint32_t mva = mmuIsOn(mmu) ? cpuPrvMva(cpu, va) : va;
        auto& state = mmu->arm1136;
        auto slot = state.recent[0];
        if (!arm1136TlbMatches(state.tlb[slot], mva, state.asid))
            slot = state.pageHint[(mva >> 12) & 1023];
        const auto& entry = state.tlb[slot];
        const bool live = mmuIsOn(mmu) && arm1136TlbMatches(entry, mva, state.asid);
        const auto hit = live ? arm1136Result(mmu, entry, mva, privileged, write, false, true)
                              : mmuTranslateInspectAccess(mmu, mva, privileged, write);
        if (!MMU_TRANSLATE_RESULT_OK(hit)) return 0;
        const auto pa = MMU_TRANSLATE_RESULT_PA(hit);
        const auto& ram = cpu->mem->regions[REGION_RAM];
        if (pa < ram.pa || uint64_t(pa) + size > ram.ub) return 0;
        // Post-indexed user transfers can use the JIT registers on a live RAM translation.
        const auto cond = word >> 28;
        if (live && (word & 0x0f200000u) == 0x04200000u && (cond == 14 || cond == 5) &&
            (!write || !cpu->armv6ExclusiveSize)) {
            if (cond == 14 || !(cpsr & ARM_SR_N)) {
                state.recent[0] = slot;
                if (size == 1) {
                    uint8_t byte = regs[rd];
                    if (write) ramAccessInline<1, true>(ram.uD, pa, &byte);
                    else {
                        ramAccessInline<1, false>(ram.uD, pa, &byte);
                        regs[rd] = byte;
                    }
                } else if (write) ramAccessInline<4, true>(ram.uD, pa, &regs[rd]);
                else ramAccessInline<4, false>(ram.uD, pa, &regs[rd]);
                const uint32_t offset = word & 4095;
                regs[base] = word & (1u << 23) ? va + offset : va - offset;
            }
            regs[15] += 4;
            return 1;
        }
        // An unconditional word exclusive can use the JIT register file directly.
        const bool ldrex = (word & 0xfff00fffu) == 0xe1900f9fu;
        const bool strex = (word & 0xfff00ff0u) == 0xe1800f90u;
        if ((ldrex || strex) && !(ram.pa & 4095)) {
            if (live) state.recent[0] = slot;
            else {
                const auto actual = mmuTranslate(mmu, mva, privileged, write);
                if (!MMU_TRANSLATE_RESULT_OK(actual) || MMU_TRANSLATE_RESULT_PA(actual) != pa) return 0;
            }
            if (ldrex) {
                ramAccessInline<4, false>(ram.uD, pa, &regs[rd]);
                cpu->armv6ExclusiveAddress = pa;
                cpu->armv6ExclusiveSize = 4;
                auto* memory = static_cast<ArmRam*>(ram.uD);
                jitArm1136ReservePage(cpu->jit, memory->buf.buffer + ((pa & ~4095u) - memory->adr));
            } else {
                const bool reserved = cpu->armv6ExclusiveSize == 4 && cpu->armv6ExclusiveAddress == pa;
                cpu->armv6ExclusiveSize = 0;
                if (reserved) ramAccessInline<4, true>(ram.uD, pa, &regs[rm]);
                regs[rd] = !reserved;
            }
            regs[15] += 4;
            return 1;
        }
        if (readBeforeWrite) {
            const auto read = mmuTranslateInspectAccess(mmu, mva, privileged, false);
            if (!MMU_TRANSLATE_RESULT_OK(read) || MMU_TRANSLATE_RESULT_PA(read) != pa) return 0;
        }
    } else if (!cpu->privileged || word >> 28 == 15) {
        return 0;
    }

    std::memcpy(cpu->regs, regs, sizeof(cpu->regs));
    cpu->flags = cpsr & 0xf0000000u;
    cpu->Q = (cpsr & ARM_SR_Q) != 0;
    cpu->T = false;
    cpu->armv6Status = (cpu->armv6Status & ~(ARM_SR_GE | ARM_SR_E | ARM_SR_A)) |
                       (cpsr & (ARM_SR_GE | ARM_SR_E | ARM_SR_A));
    uint32_t clocks = 0;
    cpuPrvJitInterpretOne<ARM_MEMORY_SYSTEM_ARM1136JFS>(cpu, clocks);
    cpsr = cpuPrvMaterializeCPSR(cpu);
    std::memcpy(regs, cpu->regs, sizeof(cpu->regs));
    return clocks;
}

bool cpuArm1136CallStopAt(const ArmCpu* cpu, uint32_t pc, bool thumb) {
    return thumb && (pc | 1) == cpu->arm1136CallStop;
}

static bool cpuArm1136StartBlock(ArmCpu* cpu, uint32_t pc) {
    const auto* line = cpuArm1136RefreshLine(cpu, pc, cpu->T);
    if (!line) return false;
    uint32_t word;
    std::memcpy(&word, line + (pc & 28), sizeof(word));
    return cpuArm1136JitPlain(word, cpu->T, pc);
}

uint32_t cpuPrvCycleArm1136Jit(ArmCpu* cpu, uint32_t cycles) {
    FROND_COST_GRANT();
    uint32_t acc = 0;
    CycleProgress progress(cpu, &acc);
    while (acc < cycles && !cpu->slowPath) {
        const auto pc = cpu->regs[REG_NO_PC];
        // With SCTLR.L4 set, loading PC must preserve ARM state even for odd addresses.
        if (!(cpu->armv6Status & ARM_SR_E) &&
            !(*cpu->cp15ControlWord & 0x8000) && !cpu->costMemory &&
            !cpu->ic->arm920ContinuationCount && !(pc & (cpu->T ? 1u : 3u)) && cpuArm1136StartBlock(cpu, pc)) {
            jitArm1136Context(cpu->jit, icacheFetchKey(cpu->ic, cpu->privileged));
            uint32_t cpsr = cpuPrvMaterializeCPSR(cpu);
            int stop;
            cpu->costInJitRun = true;
            const uint32_t ran = jitRun(cpu->jit, cpu->regs, cpsr, cycles - acc, stop);
            cpu->costInJitRun = false;
            acc += ran;
            cpu->flags = cpsr & 0xf0000000u;
            cpu->Q = (cpsr & ARM_SR_Q) != 0;
            cpu->T = (cpsr & ARM_SR_T) != 0;
            cpu->armv6Status = (cpu->armv6Status & ~ARM_SR_GE) | (cpsr & ARM_SR_GE);
            if (acc >= cycles || cpu->slowPath) break;
            // The board gets the call first. If it starts a batch here again the guest's own code runs.
            if (acc && cpuArm1136CallStopAt(cpu, cpu->regs[REG_NO_PC], cpu->T)) break;
            if (stop == FROND_JIT_COLD || stop == FROND_JIT_TAIL) {
                // Give cold straight-line code one chance to warm at its start.
                const bool thumb = cpu->T;
                do {
                    const uint32_t here = cpu->regs[REG_NO_PC];
                    if (!cpuPrvJitInterpretOne<ARM_MEMORY_SYSTEM_ARM1136JFS>(cpu, acc)) return acc;
                    if (cpu->T != thumb || cpu->regs[REG_NO_PC] != here + (thumb ? 2 : 4)) break;
                } while (acc < cycles && !cpu->slowPath);
                continue;
            }
            if (ran && stop == FROND_JIT_BUDGET) continue;
        }
        // CP15, VFP, exclusives and exceptions share the Exact state and handlers.
        if (!cpuPrvJitInterpretOne<ARM_MEMORY_SYSTEM_ARM1136JFS>(cpu, acc)) break;
    }
    return acc;
}

bool cpuCortexA8SetJit(ArmCpu* cpu, bool on) {
    if (cpu->model != ArmCpuModel::cortexA8) return false;
    if (!on) {
        cpuDropJit(cpu);
    } else if (!cpu->jit) {
        cpu->jit = jitCreate(cpu, false);
        icacheSetInvalHook(cpu->ic, cpuPrvJitInval, cpu);
    }
    return true;
}

bool cpuArm1136SetJit(ArmCpu* cpu, bool on) {
    if (cpu->model != ArmCpuModel::arm1136jfs) return false;
    if (!on) {
        cpuDropJit(cpu);
    } else if (!cpu->jit) {
        cpu->arm1136ExactOptimisations = false;
        cpu->jit = jitCreate(cpu, false);
        cpu->memorySystem.mmu->arm1136DropSlot = jitArm1136DropSlot;
        cpu->memorySystem.mmu->arm1136DropContext = cpu->jit;
        icacheSetInvalHook(cpu->ic, cpuPrvJitInval, cpu);
    }
    return true;
}

bool cpuArm926SetJit(ArmCpu* cpu, bool on) { return cpuArm926SetJit(cpu, on, false); }

bool cpuArm926SetJit(ArmCpu* cpu, bool on, bool blocks) {
    if (cpu->model != ArmCpuModel::arm926ejs) return false;
    if (!on) {
        cpuDropJit(cpu);
    } else if (!cpu->jit) {
        cpu->jitLoopOnly = true;
        cpu->jitArm926Blocks = blocks;
        cpu->jit = jitCreate(cpu, false, blocks);
        icacheSetInvalHook(cpu->ic, cpuPrvJitInval, cpu);
    }
    return true;
}

static bool cpuPrvArm926BlocksReady(ArmCpu* cpu) {
    const auto* ic = cpu->ic;
    return cpu->jitArm926Blocks && cpu->jit && !cpu->T && ic->arm920Enabled && !ic->arm920Prefetched &&
           !icacheArm920ContinuationPending(ic) && !cpu->arm920Waiting && !cpu->modePace && !cpu->nativeCallDepth &&
           !cpu->nativePc[0] && !cpu->debugStub && !cpu->costMemory && !ic->costOn && !cpu->arm920DataCache->guard.active &&
           !(cpu->slowPath & SLOW_PATH_REASON_CP15) && !patchDispatchTailpatchPending(cpu->patchDispatch);
}

static uint32_t cpuPrvArm926RunBlocks(ArmCpu* cpu, uint32_t budget) {
    auto* ic = cpu->ic;
    cpuClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                              SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE);
    const uint32_t dataControl = (*cpu->cp15ControlWord & 12) | (uint32_t(cpu->arm920DataCache->usesLines()) << 4);
    jitArm926Context(cpu->jit, ic->memorySystem.mmu->tlbWrites, ic->permGen, cpu->pid, dataControl);
    uint32_t cpsr = cpuPrvMaterializeCPSR(cpu);
    int stop;
    const uint32_t clocks = jitRun(cpu->jit, cpu->regs, cpsr, budget, stop);
    cpu->flags = cpsr & 0xf0000000u;
    cpu->Q = (cpsr & ARM_SR_Q) != 0;
    cpu->T = (cpsr & ARM_SR_T) != 0;
    return clocks;
}

uint32_t cpuArm926RunBlocks(ArmCpu* cpu, uint32_t budget) {
    FROND_COST_GRANT();
    if (!cpuPrvArm926BlocksReady(cpu)) return 0;
    const uint32_t pc = cpu->regs[REG_NO_PC];
    uint32_t word;
    if ((pc & 3) || !cpuArm926JitWord(cpu, pc, &word) || !cpuArm926JitBlockWord(word, cpuArm926JitCacheRuns())) return 0;
    const auto clocks = cpuPrvArm926RunBlocks(cpu, budget);
    cpu->costClock += clocks;
    return clocks;
}

uint32_t cpuArm926RunOpenedBlocks(ArmCpu* cpu, uint32_t budget) {
    FROND_COST_GRANT();
    // Entry code was just fetched by the mixed runner. The JIT still checks its own instruction guards.
    return cpuPrvArm926BlocksReady(cpu) ? cpuPrvArm926RunBlocks(cpu, budget) : 0;
}

bool cpuArm925EnableJit(ArmCpu* cpu) {
    if (cpu->model != ArmCpuModel::arm925t) return false;
    if (!cpu->jit) {
        cpu->jit = jitCreate(cpu, false);
        icacheSetInvalHook(cpu->ic, cpuPrvJitInval, cpu);
        icacheSetFetchWatch(cpu->ic, cpuPrvJitWatchFetch, cpu);
    }
    return true;
}

bool cpuArm920SetJit(ArmCpu *cpu, bool on) {
    if (!cpuPrvFastBlocksModel(cpu)) return false;
    if (!on) {
        cpu->jitBlocks = false;
        return true;
    }
    if (!cpu->leanPage || (*cpu->cp15ControlWord & 0x80)) return false;
    if (!cpu->jit) {
        cpu->jitCode = new Arm920CodeMap;
        cpu->jitLoopOnly = true;
        cpu->jitBlocks = true;
        cpu->jit = jitCreate(cpu, false);
        icacheSetInvalHook(cpu->ic, cpuPrvJitInval, cpu);
    } else if (!cpu->jitLoopOnly) {
        return false;  // the single-step diagnostic JIT
    }
    cpu->jitBlocks = true;
    jitClear(cpu->jit);
    return true;
}

bool cpuArm920JitOn(const ArmCpu *cpu) { return cpu->jitBlocks; }

void cpuDropJit(ArmCpu *cpu) {
    if (!cpu || !cpu->jit) return;
    icacheSetInvalHook(cpu->ic, nullptr, nullptr);
    icacheSetFetchWatch(cpu->ic, nullptr, nullptr);
    if (cpu->model == ArmCpuModel::arm1136jfs) {
        cpu->memorySystem.mmu->arm1136DropSlot = nullptr;
        cpu->memorySystem.mmu->arm1136DropContext = nullptr;
    }
    cpuLateStop(cpu);
    spinDestroy(cpu->spin);
    cpu->spin = nullptr;
    blitDestroy(cpu->blit);
    cpu->blit = nullptr;
    jitDestroy(cpu->jit);
    cpu->jit = nullptr;
    cpu->jitArm926Blocks = false;
    cpu->jitBlocks = cpu->jitLoopOnly = false;
    cpuJitForgetCode(cpu);
    delete cpu->jitCode;
    cpu->jitCode = nullptr;
}

void cpuArm920DropJit(ArmCpu *cpu) {
    if (cpu->jitLoopOnly) cpuDropJit(cpu);
}

uint32_t cpuArm920JitMaxUnchecked(const ArmCpu *cpu) { return cpu->jit ? jitMaxUnchecked(cpu->jit) : 0; }

unsigned cpuArm920JitPidTags(const ArmCpu *cpu, uint64_t *restarts) {
    if (!cpu->jit) {
        if (restarts) *restarts = 0;
        return 0;
    }
    return jitPidTags(cpu->jit, restarts);
}

// Slow path reasons cpuArm920RunJit clears before it runs: none of them needs the step.
static constexpr uint32_t arm920JitClearedSlowPath = SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE |
                                                     SLOW_PATH_REASON_RESCHEDULE | SLOW_PATH_REASON_PACE_SYSCALL_BREAK |
                                                     SLOW_PATH_REASON_INJECTED_CALL_DONE;

bool cpuArm920JitCanRun(const ArmCpu *cpu) {
    // Late: generated code issues at one rate a run, so a clock switch waiting for its bus read is the lean path's.
    // Loads from an armed read buffer (CP15 c9) take its words, which only the interpreter's loads look at.
    if (cpu->model == ArmCpuModel::sa1100 && cpu->saLate &&
        (!cpu->ic->arm920Enabled || cpu->sa1100FullClock != cpu->sa1100ClockSwitch || cpu->sa1100ReadBufferActive))
        return false;
    if (cpu->model == ArmCpuModel::sa1100 && !cpu->saLate &&
        (cpu->ic->arm920Prefetched ||
         (!cpu->ic->arm920Enabled && (cpu->ic->sa1100HasLines ||
          cpu->sa1100WriteBuffer.drainedAt(cpu->costClock) != cpu->costClock))))
        return false;
    return cpu->jitBlocks && cpuArm920StepSkipAllowed(cpu);
}

bool cpuArm920StepSkipAllowed(const ArmCpu *cpu) {
    return !(cpu->slowPath & ~arm920JitClearedSlowPath) && !cpu->arm920Waiting && !cpu->modePace &&
           !cpu->nativeCallDepth && !cpu->nativePc[0] && !cpu->debugStub &&
           !icacheArm920ContinuationPending(cpu->ic);
}

// Use the current StrongARM I-cache line with its live permissions and matching backing bytes.
static bool cpuPrvSa1100JitLineHit(ArmCpu* cpu, bool allowCachedRam) {
    const auto* ic = cpu->ic;
    const auto* mmu = ic->memorySystem.mmu;
    const uint32_t pc = cpu->regs[REG_NO_PC];
    if (pc & 3) return false;
    const uint32_t mva = cpuPrvMva(cpu, pc);
    const auto& memo = ic->armV4Translation;
    if (!memo.valid || memo.page != mva >> 12 || memo.privileged != cpu->privileged ||
        memo.tlbWrites != mmu->tlbWrites || memo.permGen != ic->permGen || memo.ttp != mmu->transTablPA ||
        !memo.cacheable)
        return false;
    const unsigned segment = (mva >> 5) & 7;
    const unsigned recent = ic->arm920Recent[segment] & 63;
    if (ic->arm920Tags[segment][recent] != (mva & ~31u)) return false;
    const uint32_t offset = mva & 0xfe0;
    const uint32_t pa = (memo.paPage << 12) | offset;
    const auto& rom = cpu->mem->regions[REGION_ROM];
    const auto& line = ic->arm920Lines[segment][recent];
    const bool inRom = pa >= rom.pa && uint64_t(pa) + sizeof(line.words) <= rom.ub;
    if ((!inRom && !allowCachedRam) || !cpuJitPlain(cpu, pc, line.words[(mva & 31) / 4], false)) return false;
    bool counted;
    const uint8_t* page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &counted);
    return page && (counted ? allowCachedRam : inRom) &&
           std::memcmp(page + offset, line.words, sizeof(line.words)) == 0;
}

// An ARM load or store with one data access and no base writeback: LDR, STR, LDRB and STRB, and the halfword and
// signed byte forms, with P set and W clear. Not SWP, LDRT/STRT or the doubleword forms.
static bool cpuPrvJitSingleAccess(uint32_t w) {
    if ((w >> 28) == 15) return false;
    if ((w & 0x0c000000) == 0x04000000) return (w & 0x01200000) == 0x01000000 && (w & 0x02000010) != 0x02000010;
    if ((w & 0x0e000090) == 0x00000090 && (w & 0x60) && (w & 0x01200000) == 0x01000000)
        return (w & 0x00100000) || (w & 0x60) == 0x20;
    return false;
}

// ARM920T Fast blocks (cpuJitKernelOps): a run that stopped at an instruction whose step only takes an abort, a
// single access load or store (cpuPrvJitSingleAccess) whose refused access the MMU faults, or one whose fetch
// faults, has it taken here by the same interpreter call the board's step makes. Nothing in that instruction
// reaches a device, so it needn't wait for the board. Its clocks, or 0 when it was left to the board.
static uint32_t cpuPrvArm920JitAbort(ArmCpu *cpu) {
    if (cpu->model != ArmCpuModel::arm920t || !cpuArm920StepSkipAllowed(cpu) ||
        cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->guard.active)
        return 0;
    const uint32_t pc = cpu->regs[REG_NO_PC];
    // The board stops at a code hook before stepping it.
    if (cpuArm920CodeHookAt(cpu, pc) || cpuSpinStopped(cpu, pc)) return 0;
    bool fetch;
    uint32_t word;
    if (const FrondJitAbort *a = jitLastRefused(cpu->jit)) {
        if (cpu->T || a->size > 4 || (a->addr & (a->size - 1)) || !cpuJitFetch(cpu, pc, &word) ||
            !cpuPrvJitSingleAccess(word))
            return 0;
        const uint32_t mva = cpuPrvMva(cpu, a->addr);
        ArmMmu *mmu = cpu->memorySystem.mmu;
        const MMUTranslateResult r = a->write ? mmuTranslateCached<true, true>(mmu, mva, cpu->privileged)
                                              : mmuTranslateCached<false, true>(mmu, mva, cpu->privileged);
        if (MMU_TRANSLATE_RESULT_OK(r)) return 0;
        fetch = false;
    } else {
        if (cpuJitFetch(cpu, pc, &word) || !icacheArm920FetchFault(cpu->ic, pc, cpu->T ? 2 : 4, cpu->privileged))
            return 0;
        fetch = true;
    }
    const uint32_t ran = cpuCycle<ARM_MEMORY_SYSTEM_ARM920T, false>(cpu, 1);
    if (ran) jitNoteAbortTaken(fetch);
    return ran;
}

// The prefetch abort of a fetch at regs[15] inside an ARM920T Fast run, by the same interpreter step
// cpuPrvArm920JitAbort makes after the run ends there. regs and cpsr are the run's and hold the state after the
// step on return. The step's clocks (costClock has them, as after the run), or 0 when it's left to the run's end.
uint32_t cpuJitFetchAbortInRun(ArmCpu *cpu, uint32_t *regs, uint32_t *cpsr) {
    if (cpu->model != ArmCpuModel::arm920t || cpu->T || (*cpsr & ARM_SR_T) || !cpuArm920StepSkipAllowed(cpu) ||
        cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->guard.active || cpu->waitingIrqs || cpu->waitingFiqs ||
        cpu->jitHint.pending)
        return 0;
    const uint32_t pc = regs[REG_NO_PC];
    uint32_t word;
    if (cpuArm920CodeHookAt(cpu, pc) || cpuJitFetch(cpu, pc, &word) ||
        !icacheArm920FetchFault(cpu->ic, pc, 4, cpu->privileged))
        return 0;
    cpu->flags = *cpsr & 0xf0000000UL;
    cpu->Q = !!(*cpsr & ARM_SR_Q);
    memcpy(cpu->regs, regs, 16 * sizeof(uint32_t));
    // As after the run (cpuArm920RunJit): the lean flags off and no access pc.
    const bool leanRun = cpu->leanRun, leanJit = cpu->leanJit, leanExit = cpu->leanExit;
    const uint32_t accessPc = cpu->jitAccessPc;
    cpu->leanRun = cpu->leanJit = cpu->leanExit = false;
    cpu->jitAccessPc = 0;
    const uint32_t ran = cpuCycle<ARM_MEMORY_SYSTEM_ARM920T, false>(cpu, 1);
    cpu->leanRun = leanRun;
    cpu->leanJit = leanJit;
    cpu->leanExit = leanExit;
    cpu->jitAccessPc = accessPc;
    if (ran) jitNoteAbortTaken(true);
    memcpy(regs, cpu->regs, 16 * sizeof(uint32_t));
    *cpsr = cpuPrvMaterializeCPSR(cpu);
    return ran;
}

// The address, size and direction of a single access load or store (cpuPrvJitSingleAccess) at pc with the
// registers regs and the C flag c, as the interpreter would make it. False for forms it doesn't work out.
static bool cpuPrvJitSingleAccessAddress(uint32_t w, uint32_t pc, const uint32_t *regs, bool c, uint32_t *addr,
                                         uint32_t *size, bool *write) {
    if (!cpuPrvJitSingleAccess(w)) return false;
    const auto reg = [&](uint32_t n) { return n == 15 ? pc + 8 : regs[n]; };
    uint32_t offset;
    if ((w & 0x0c000000) == 0x04000000) {
        if (w & 0x02000000) {
            const uint32_t m = reg(w & 15), amount = (w >> 7) & 31;
            switch ((w >> 5) & 3) {
            case 0: offset = m << amount; break;
            case 1: offset = amount ? m >> amount : 0; break;
            case 2: offset = amount ? uint32_t(int32_t(m) >> amount) : uint32_t(int32_t(m) >> 31); break;
            default: offset = amount ? (m >> amount) | (m << (32 - amount)) : (uint32_t(c) << 31) | (m >> 1); break;
            }
        } else {
            offset = w & 0xfff;
        }
        *size = (w & 0x00400000) ? 1 : 4;
    } else {
        offset = (w & 0x00400000) ? ((w >> 4) & 0xf0) | (w & 15) : reg(w & 15);
        *size = (w & 0x60) == 0x40 ? 1 : 2;
    }
    const uint32_t base = reg((w >> 16) & 15);
    *addr = (w & 0x00800000) ? base + offset : base - offset;
    *write = !(w & 0x00100000);
    return true;
}

// The data abort of a single access load or store at regs[15] inside an ARM920T Fast run, whose access at addr
// the MMU faults (a refused access, as cpuPrvArm920JitAbort takes it), by the same interpreter step that makes
// after the run ends there. The instruction must make exactly that access. regs and cpsr are the run's, holding
// the state before the instruction, and the state after the step on return. Its clocks, or 0 when it's left to
// the run's end.
uint32_t cpuJitDataAbortInRun(ArmCpu *cpu, uint32_t *regs, uint32_t *cpsr, uint32_t addr, uint32_t size, bool write) {
    if (cpu->model != ArmCpuModel::arm920t || cpu->T || (*cpsr & ARM_SR_T) || !cpuArm920StepSkipAllowed(cpu) ||
        cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->guard.active || cpu->waitingIrqs || cpu->waitingFiqs ||
        cpu->jitHint.pending || size > 4 || (addr & (size - 1)))
        return 0;
    const uint32_t pc = regs[REG_NO_PC];
    uint32_t word, at, bytes;
    bool store;
    if ((pc & 3) || cpuArm920CodeHookAt(cpu, pc) || !cpuJitFetch(cpu, pc, &word) ||
        !cpuPrvJitSingleAccessAddress(word, pc, regs, *cpsr & ARM_SR_C, &at, &bytes, &store) || at != addr ||
        bytes != size || store != write)
        return 0;
    // The condition passed: the JIT made the access.
    const uint32_t mva = cpuPrvMva(cpu, addr);
    ArmMmu *mmu = cpu->memorySystem.mmu;
    const MMUTranslateResult r = write ? mmuTranslateCached<true, true>(mmu, mva, cpu->privileged)
                                       : mmuTranslateCached<false, true>(mmu, mva, cpu->privileged);
    if (MMU_TRANSLATE_RESULT_OK(r)) return 0;
    cpu->flags = *cpsr & 0xf0000000UL;
    cpu->Q = !!(*cpsr & ARM_SR_Q);
    memcpy(cpu->regs, regs, 16 * sizeof(uint32_t));
    // As after the run (cpuArm920RunJit): the lean flags off and no access pc.
    const bool leanRun = cpu->leanRun, leanJit = cpu->leanJit, leanExit = cpu->leanExit;
    const uint32_t accessPc = cpu->jitAccessPc;
    cpu->leanRun = cpu->leanJit = cpu->leanExit = false;
    cpu->jitAccessPc = 0;
    const uint32_t ran = cpuCycle<ARM_MEMORY_SYSTEM_ARM920T, false>(cpu, 1);
    cpu->leanRun = leanRun;
    cpu->leanJit = leanJit;
    cpu->leanExit = leanExit;
    cpu->jitAccessPc = accessPc;
    if (ran) jitNoteAbortTaken(false);
    memcpy(regs, cpu->regs, 16 * sizeof(uint32_t));
    *cpsr = cpuPrvMaterializeCPSR(cpu);
    return ran;
}

static uint32_t cpuPrvArm920RunJit(ArmCpu* cpu, uint32_t budget, int* stop, uint32_t span,
                                  uint32_t* instructions, bool allowCachedRam) {
    FROND_COST_GRANT();
    *stop = arm920JitExit;
    if (instructions) *instructions = 0;
    if (!cpu->jitBlocks || !budget) return 0;
    cpuPrvClearSlowPath(cpu, arm920JitClearedSlowPath);
    if (!cpuArm920JitCanRun(cpu)) return 0;
    const bool strongArm = cpu->model == ArmCpuModel::sa1100 && !cpu->saLate;
    const bool strongArmCached = strongArm && cpu->ic->arm920Enabled;
    if (strongArmCached) {
        if (!cpuPrvSa1100JitLineHit(cpu, allowCachedRam)) return 0;
        // A second block would need another I-cache and permission check.
        budget = 1;
    }
    // ARM710A and StrongARM translate only instructions without data accesses.
    cpu->leanRun = !cpuPrvArmOnly<ARM_KIND_ANY>(cpu) || cpu->saLate;
    cpu->leanJit = cpu->leanRun;
    // StrongARM late charges: the run's base for its records' clocks. Its fetches start a line afresh after it.
    // Its code counts full rate ticks, so the budget is in ticks and what it ran is scaled to issue clocks.
    if (cpu->saLate) {
        cpu->saLateScale = cpuSa1100JitIssueScale(cpu);
        budget = std::max<uint32_t>(std::min(budget, cpuLateMaxBudget) / cpu->saLateScale, 1);
        cpuSa1100LateRun(cpu, budget);
        cpu->saLateLine = ~0u;
    }
    cpu->leanExit = false;
    cpu->leanDone = 0;
    // In a JIT run leanBudget only gives the access hooks their left.
    cpu->leanBudget = span ? span : budget;
    // ARM710T and StrongARM late charges: a run that ends at a privilege change goes on at the other level here, as
    // the board's next run would, with the budget and span less what it ran. Each part starts afresh for the access
    // hooks (jitCharged, leanBudget). StrongARM also goes on past an instruction the JIT refuses (the uncached
    // exception vector) with a lean run of one, as the board would, and stops at a settle (a register access).
    const bool goOn = (cpu->model == ArmCpuModel::arm710t || cpu->saLate) && !cpu->jitSwiHalt;
    const uint64_t settles = cpu->saLate ? cpuSa1100LateSettles(cpu) : 0;
    uint32_t ran = 0, done = 0;
    uint64_t lateRan = 0;  // StrongARM late charges: issue clocks put on costClock so far
    int jitStop;
    for (;;) {
        cpu->jitAccessPc = 0;
        cpu->jitCharged = 0;
        uint32_t cpsr = cpuPrvMaterializeCPSR(cpu);
        const uint32_t partRan = jitRun(cpu->jit, cpu->regs, cpsr, budget, jitStop);
        ran += partRan;
        // A marked access that faulted, or ended the run, leaves its pc behind.
        cpu->jitAccessPc = 0;
        const uint32_t part = jitLastInstructions(cpu->jit);
        done += part;
        cpu->flags = cpsr & 0xf0000000UL;
        cpu->Q = !!(cpsr & ARM_SR_Q);
        cpu->T = !!(cpsr & ARM_SR_T);
        if (cpu->saLate) {
            // Generated code issues by the switch (cpuSa1100JitIssueScale), and some fill marks it.
            if (part) cpu->sa1100FullClock = cpu->sa1100ClockSwitch;
            const uint64_t clocks = uint64_t(partRan) * cpu->saLateScale;
            cpu->costClock += clocks;
            lateRan += clocks;
            if (!goOn || (!part && jitStop != FROND_JIT_INTERPRET) || partRan >= budget ||
                cpuSa1100LateSettles(cpu) != settles || cpuSa1100JitIssueScale(cpu) != cpu->saLateScale)
                break;
            budget -= partRan;
            bool leanOne = jitStop == FROND_JIT_INTERPRET && !cpuPrvJitKernelOps(cpu);
            if (leanOne && !part) cpu->saLateRefused = cpu->regs[REG_NO_PC];
            else if (!leanOne && jitStop == FROND_JIT_BUDGET && jitLastSwitched(cpu->jit) &&
                     cpu->regs[REG_NO_PC] == cpu->saLateRefused)
                leanOne = true;
            if (leanOne) {
                uint32_t blNext, leanClocks = 0;
                uint64_t bus;
                cpu->leanJit = false;
                const uint32_t one = cpuArm920RunLeanFor(cpu, budget * cpu->saLateScale, 1, &blNext, &bus, &leanClocks);
                cpu->leanRun = cpu->leanJit = true;
                if (!one) break;
                done += one;
                lateRan += leanClocks;
                const uint32_t ticks = (leanClocks + cpu->saLateScale - 1) / cpu->saLateScale;
                jitStop = FROND_JIT_BUDGET;
                if (ticks >= budget || cpuSa1100LateSettles(cpu) != settles) break;
                budget -= ticks;
            } else if (jitStop != FROND_JIT_BUDGET || !jitLastSwitched(cpu->jit)) {
                break;
            }
            cpuPrvClearSlowPath(cpu, arm920JitClearedSlowPath);
            if (!cpuArm920JitCanRun(cpu)) break;
            cpuSa1100LateRun(cpu, budget);
            cpu->saLateLine = ~0u;
            cpu->leanExit = false;
            cpu->leanDone = 0;
            cpu->leanBudget = budget;
            continue;
        }
        if (!goOn || jitStop != FROND_JIT_BUDGET || !part || part >= budget || !jitLastSwitched(cpu->jit)) break;
        budget -= part;
        if (span) span -= std::min(span, part);
        cpuPrvClearSlowPath(cpu, arm920JitClearedSlowPath);
        if (!cpuArm920JitCanRun(cpu)) break;
        cpu->leanExit = false;
        cpu->leanDone = 0;
        cpu->leanBudget = span ? span : budget;
    }
    if (cpu->saLate) ran = uint32_t(lateRan);
    if (strongArm) {
        if (strongArmCached) ran = done * cpuPrvSlotCharge(cpu, 1);
        else if (done && cpuSa1100FetchClocks(cpu)) cpu->sa1100FullClock = cpu->sa1100ClockSwitch;
        cpu->costClock += ran;
    }
    *stop = jitStop == FROND_JIT_BUDGET ? arm920JitBudget :
            jitStop == FROND_JIT_HALT   ? arm920JitHalt :
            jitStop == FROND_JIT_COLD   ? arm920JitCold : arm920JitExit;
    cpu->leanRun = false;
    cpu->leanJit = false;
    cpu->leanExit = false;
    // An abort the step would take goes now, and the board goes on as after a run that used its budget.
    if (jitStop == FROND_JIT_INTERPRET && cpuPrvJitKernelOps(cpu))
        if (const uint32_t clocks = cpuPrvArm920JitAbort(cpu)) {
            ran += clocks;
            done += 1;
            *stop = arm920JitBudget;
        }
    if (instructions) *instructions = done;
    return ran;
}

uint32_t cpuArm920RunJit(ArmCpu* cpu, uint32_t budget, int* stop, uint32_t span, uint32_t* instructions) {
    return cpuPrvArm920RunJit(cpu, budget, stop, span, instructions, false);
}

uint32_t cpuSa1100RunCachedRamJit(ArmCpu* cpu, uint32_t budget, int* stop, uint32_t* instructions) {
    return cpuPrvArm920RunJit(cpu, budget, stop, 0, instructions, true);
}


uint32_t cpuArm7100RunJit(ArmCpu *cpu, uint32_t budget, uint32_t *instructions) {
    FROND_COST_GRANT();
    *instructions = 0;
    // One block can run past its JIT budget. Leave room for its fetch misses and the outstanding writes.
    constexpr auto charges = cost::kArm710Charges;
    constexpr uint32_t most = arm7100JitMaxInstructions * (3 + charges.fill) +
                              cost::Arm710Cache::kBuffer * charges.store;
    if (cpu->model != ArmCpuModel::arm7100 || budget < most || !cpuArm920JitCanRun(cpu)) return 0;

    const uint32_t start = cpu->regs[REG_NO_PC];
    uint32_t first;
    if ((start & 3) || !cpuPrvJitFetchMva(cpu, start, &first) || !cpuJitPlain(cpu, start, first, false)) return 0;
    int stop;
    const uint32_t base = cpuArm920RunJit(cpu, 1, &stop, 0, instructions);
    if (!*instructions) return 0;

    // The block stays on one verified memory page and has no data accesses. Apply the first
    // fetch's charge at each cache line, or each fetch's charge when uncached.
    uint32_t clocks = 0;
    if (cpu->arm710Cost) {
        auto* mmu = cpu->memorySystem.mmu;
        const bool cached = (*cpu->cp15ControlWord & 4) && mmuIsOn(mmu) && mmu->tlb[start >> 12].c;
        const uint32_t end = start + *instructions * 4;
        uint32_t pc = start;
        do {
            const uint32_t words = cached ? std::min((16 - (pc & 15)) / 4, (end - pc) / 4) : 1;
            const uint64_t now = cpu->costClock + clocks + 1;
            clocks += cpu->arm710Cache.read(pc, cached, now, charges) + words;
            pc += words * 4;
        } while (pc != end);
        clocks -= *instructions;
    }
    cpu->curInstrPC = start + (*instructions - 1) * 4;
    clocks += base;
    cpu->costClock += clocks;
    return clocks;
}
#else
uint32_t cpuArm7100RunJit(ArmCpu *, uint32_t, uint32_t *instructions) {
    *instructions = 0;
    return 0;
}

uint64_t cpuJitExceptionReturns() { return 0; }
uint64_t cpuJitKeepStoreDrops() { return 0; }
uint64_t cpuJitMapDrops() { return 0; }
uint64_t cpuJitTtbEvicts() { return 0; }
uint64_t cpuJitPageResumes() { return 0; }
uint64_t cpuJitDomainCalls() { return 0; }
uint64_t cpuJitCpsrWrites() { return 0; }
uint64_t cpuJitCpsrInterprets() { return 0; }
void cpuSetIdleSkip(bool) {}
void cpuJitIdleSkips(uint64_t *skips, uint64_t *cycles) { *skips = *cycles = 0; }
void cpuSetDelaySkip(bool) {}
void cpuJitDelaySkips(uint64_t *skips, uint64_t *cycles) { *skips = *cycles = 0; }
void cpuSetDelayTimer(ArmCpu *, uint32_t, bool (*)(void *, uint32_t, uint32_t *), void *, CpuDelayProfile) {}
void cpuSetDelayCounter(ArmCpu *, uint32_t, uint64_t (*)(void *, uint32_t), void *) {}
void cpuSetPollSkip(bool) {}
void cpuJitPollSkips(uint64_t *skips, uint64_t *cycles) { *skips = *cycles = 0; }
void cpuSetPollPeek(ArmCpu *, bool (*)(void *, uint32_t, uint32_t *), void *) {}
void cpuSetVsyncWait(ArmCpu *, uint32_t (*)(void *, uint32_t, bool, uint32_t, uint32_t), void *) {}
void cpuSetJitHot(ArmCpu *, uint32_t) {}
void cpuSetJitTtbTags(ArmCpu *, bool) {}
void cpuArm926ForgetDataLine(ArmCpu*, uint32_t) {}
void cpuArm926ForgetDataLines(ArmCpu*) {}
bool cpuArm926SetJit(ArmCpu*, bool on) { return !on; }
bool cpuArm926SetJit(ArmCpu*, bool on, bool) { return !on; }
uint32_t cpuArm926RunBlocks(ArmCpu*, uint32_t) { return 0; }
bool cpuArm925EnableJit(ArmCpu*) { return false; }
bool cpuCortexA8SetJit(ArmCpu*, bool on) { return !on; }
bool cpuArm1136SetJit(ArmCpu*, bool on) { return !on; }
bool cpuArm920SetJit(ArmCpu *, bool on) { return !on; }
bool cpuArm920JitOn(const ArmCpu *) { return false; }
void cpuArm920DropJit(ArmCpu *) {}
void cpuDropJit(ArmCpu *) {}
uint32_t cpuArm920JitMaxUnchecked(const ArmCpu *) { return 0; }
unsigned cpuArm920JitPidTags(const ArmCpu *, uint64_t *restarts) {
    if (restarts) *restarts = 0;
    return 0;
}
bool cpuArm920JitCanRun(const ArmCpu *) { return false; }
bool cpuArm920StepSkipAllowed(const ArmCpu *) { return false; }
// The GLES HLE finds Dell's exports through these; without them it matches none and the guest runs its own code.
bool cpuJitCodePa(ArmCpu *, uint32_t, uint32_t *, uint32_t *) { return false; }
uint32_t cpuSa1100RunCachedRamJit(ArmCpu* cpu, uint32_t budget, int* stop, uint32_t* instructions) {
    return cpuArm920RunJit(cpu, budget, stop, 0, instructions);
}
bool cpuJitFetch(ArmCpu *, uint32_t, uint32_t *) { return false; }
uint32_t cpuArm920RunJit(ArmCpu *, uint32_t, int *stop, uint32_t, uint32_t *instructions) {
    *stop = arm920JitExit;
    if (instructions) *instructions = 0;
    return 0;
}
#endif
