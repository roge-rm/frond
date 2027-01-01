// dynarmic JIT for ordinary guest code (trial). Built as C++20 with FROND_DYNARMIC.
// MRS and MSR run in generated code through the fork's psr_coprocessor, and iWMMXt data
// processing and register transfers through the cp0 and cp1 slots, some p15 accesses
// through the p15 slot, and SWI through CallSVC. Each CPU has one JIT per privilege level
// (user, privileged), each with its own code cache and page table, so switching between
// them keeps both. Other privileged, coprocessor and Frond's special instructions end the
// block and go back to the interpreter, which also takes every other exception and IRQ
// between runs.
#include "jit_dynarmic.h"
#include "arm926_jit_fetch.h"
#include "arm926_jit_lines.h"
#include "arm926_jit_resume.h"
#include "cost_split.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__ANDROID__) && defined(__aarch64__)
#include <boost/container/small_vector.hpp>
#endif

#if defined(__aarch64__) || (defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__))
#define FROND_PXA270_CONTEXT_HEAT
#endif

#include "CPU.h"
#include "cortex_a8_jit.h"
#include "arm1136_crc.h"
#include "jit_fastmem_arena.h"
#include "jit_kernel_stats.h"
#include "jit_page_index.h"
#include "MMU.h"
#include "pxa270_WMMX.h"
#include "pxa3xx_WMMX.h"
#include "spin_skip.h"
#include "wince_hle.h"
#include "wince_lzx_hle.h"
#include "gles_hle.h"
#include "zodiac_twgfx_hle.h"
#include "zodiac_twgfx_charges.h"
#include "xscale_cost.h"
#include "dynarmic/frontend/A32/a32_ir_emitter.h"
#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/interface/A32/frond_arm1136_icache.h"
#include "dynarmic/ir/terminal.h"

extern bool cpuArm1136BusPages();
extern const uint8_t* cpuArm1136RefreshLine(ArmCpu*, uint32_t, bool);
extern const uint8_t* cpuArm1136JitLineBytes(ArmCpu*, uint32_t);
extern bool cpuArm1136JitWord(ArmCpu*, uint32_t, uint32_t&);

static void jitPrvTableLineDirty(FrondJit *j, const uint8_t *lineHost, uint32_t pa);
static void jitPrvTableLineClean(FrondJit *j, const uint8_t *lineHost, uint32_t pa);

namespace {

using namespace Dynarmic;
using PageTable = std::array<std::uint8_t *, A32::UserConfig::NUM_PAGE_TABLE_ENTRIES>;
using WordTable = std::array<const std::uint64_t *, A32::UserConfig::NUM_PAGE_TABLE_ENTRIES>;
#ifdef FROND_GUEST_MEMORY_PLATFORM
static_assert(JitFastmemArena::pageCount == A32::UserConfig::NUM_PAGE_TABLE_ENTRIES);
#endif

// MRC and MCR p15 c3 run in privileged mode from generated code, for jitDomainCalls.
std::atomic<uint64_t> domainCalls{0};
std::atomic<uint64_t> delaySkips{0};
std::atomic<uint64_t> psrInterprets{0};

// Lookup caches in front of the code page map and the store callback's page maps (Env::FindCode, Env::PageCount).
// FROND_JIT_LOOKUP_CACHE=0 turns them off for comparisons.
bool LookupCacheOn() {
    static const bool on = [] {
        const char *v = getenv("FROND_JIT_LOOKUP_CACHE");
        return !(v && *v && !strcmp(v, "0"));
    }();
    return on;
}

// A direct-mapped cache of a map's lookups by key (pa >> 6 of a table line), in front of its find. Only hits are
// kept; every erase of a key and clear of the map goes through Erase and Clear. none is a value no key maps to.
template <typename V, V none>
struct LineCache {
    struct Slot {
        uint32_t key = ~0u;
        V value = none;
    };
    std::array<Slot, 1024> slots{};
    // The slots set since the last Clear, so a Clear empties only those; past kUsed it empties them all.
    static constexpr unsigned kUsed = 32;
    std::array<uint16_t, kUsed> used{};
    unsigned usedCount = 0;
    static uint32_t Index(uint32_t key) { return (key * 0x9e3779b1u) >> 22; }
    Slot &At(uint32_t key) { return slots[Index(key)]; }
    void Set(uint32_t key, V v) {
        const uint32_t i = Index(key);
        if (usedCount < kUsed) used[usedCount] = uint16_t(i);
        if (usedCount <= kUsed) usedCount++;
        slots[i] = {key, v};
    }
    template <typename M>
    V Find(const M &map, uint32_t key) {
        Slot &s = At(key);
        if (s.key == key) return s.value;
        const auto it = map.find(key);
        if (it == map.end()) return none;
        if (LookupCacheOn()) Set(key, it->second);
        return it->second;
    }
    // Find that remembers a missing key too: every insert into map has to Erase its key.
    template <typename M>
    V FindOrNone(const M &map, uint32_t key) {
        Slot &s = At(key);
        if (s.key == key) return s.value;
        const auto it = map.find(key);
        const V v = it == map.end() ? none : it->second;
        if (LookupCacheOn()) Set(key, v);
        return v;
    }
    void Erase(uint32_t key) {
        if (Slot &s = At(key); s.key == key) s = {};
    }
    void Clear() {
        if (usedCount > kUsed) slots.fill({});
        else
            for (unsigned k = 0; k < usedCount; k++) slots[used[k]] = {};
        usedCount = 0;
    }
};

// Counters for FROND_JIT_STATS=1.
struct Stats {
    uint64_t reuseSaved = 0, reuseEvicted = 0, reuseMatch = 0, reuseChanged = 0, reuseShort = 0;
    bool profileReuse = std::getenv("FROND_JIT_REUSE_PROFILE") != nullptr;
    struct MappingProfile {
        uint64_t sameTable = 0, newTable = 0, pages = 0, moved = 0;
        uint64_t stale[2][2] = {}; // same or different table, then fetch or word mismatch
    } mapping[2]; // user and privileged
    uint64_t runs = 0, ran = 0, interpret = 0, halt = 0, fault = 0, aborts = 0, invalAll = 0, invalRange = 0, clears = 0;
    uint64_t cold = 0;  // runs ended at code not compiled yet
    uint64_t queued = 0;  // of those, at code waiting for the compile thread
    uint64_t psr = 0;  // MSR CPSR and MOVS PC calls from generated code
    uint64_t psrInterpret = 0;  // MSR CPSRs the in-place check sent to the interpreter
    uint64_t cp15 = 0, cp15User = 0;  // MRC and MCR p15 c3 and c7 c5 1 calls, and those in user mode
    uint64_t psrInPlace = 0, cp15Kernel = 0;  // ARM920T kernel words (cpuJitKernelOps): MSR CPSRs, PID and TLB MCRs
    uint64_t psrCallback = 0;  // MSR CPSRs through the callback (Env::SetCpsr), psr_immediate_callback's among them
    uint64_t xscaleCe = 0;  // XScale WinCE coprocessor words run in generated code (jitCpSlotWordXscaleCe)
    uint64_t xscaleMsr = 0, xscaleLdm = 0;  // XScale WinCE MSR CPSRs in place (PsrInPlace), LDM^s with PC (LdmReturn)
    uint64_t abortData = 0, abortFetch = 0;  // ARM920T aborts the CPU took right after a run (jitNoteAbortTaken)
    uint64_t hleClears = 0, hleClearsEmpty = 0, hleRestores = 0, hleFallbacks = 0;  // WinCE slot HLE (Env::Hle)
    uint64_t lzxCalls = 0, lzxInstructions = 0, lzxFallbacks = 0;  // LZX decoder loops (Env::LzxHle)
    uint64_t hleAborts = 0;  // data aborts whose handler and slot restore ran natively (Env::HleAbort)
    struct InvalLineProfile {
        uint64_t calls = 0, samples = 0, ns = 0, sameLine = 0, clockNs = 0;
        uint32_t lastLine = 0, random = 0x9e3779b9, untilSample = 1;
        std::array<uint64_t, 5> buckets{};
    };
    std::unordered_map<uint32_t, InvalLineProfile> invalLinePc;
    bool profileInvalLine = std::getenv("FROND_JIT_INVAL_LINE_PROFILE") != nullptr;
    uint64_t icacheLine = 0;  // of those, MCR p15 c7 c5 1 (I-cache line invalidate)
    uint64_t privSwitches = 0;  // runs ended by a privilege change in generated code
    uint64_t swi = 0;  // SWIs taken from generated code
    uint64_t wmmx = 0;  // iWMMXt calls from generated code
    uint64_t wmmxXfer = 0, wmmxFaults = 0;  // of those, WLDR and WSTR, and those that failed
    uint64_t cparWrites = 0, cparChanges = 0;  // CPAR writes, and those changing iWMMXt permissions
    // Interpreter exits at cp0 and cp1 words (not SWI) by class: CDP, MCR/MRC, MCRR/MRRC,
    // LDC/STC, and cond NV forms of any of them. Counted with FROND_JIT_STATS only.
    uint64_t interpWmmx[5] = {};
    // Code pages noted, dropped for a write, a changed mapping, a guest invalidation
    // (unwatched pages only) or lost fetch permission, and how often the mappings were checked.
    uint64_t codePages = 0, unwatched = 0, pagesWritten = 0, mapChecks = 0, mapChanged = 0, unwatchedDropped = 0;
    uint64_t fetchDropped = 0;
    // ARM920T: code pages of another PID's slot a flush found moved, those found mapped as before when the
    // PID came back, compile-thread blocks installed under another PID than the one they were fetched under,
    // and suspended pages whose blocks at their MVA a later flush dropped.
    uint64_t suspends = 0, resumes = 0, otherPidInstalls = 0, suspendedMvaDrops = 0;
    // ARM920T: of those suspends, pages parked under the fault word that unmapped them, and the resumes made by the
    // store that put the entry back (Env::ParkedFilled) and by their PID's return (Env::ResumeSlot).
    uint64_t parks = 0, fillResumes = 0, slotResumes = 0;
    // ResumeSlot calls, list entries, kept, and kept with no walk (SlotMemoMisses)
    uint64_t slotResumeCalls = 0, slotResumeItems = 0, slotResumeKept = 0, slotResumeSkips = 0;
    uint64_t guardExits = 0, guardAbsent = 0, guardParkedClear = 0;
    // PXA270 TTB tags (jitSetTtbTags): tags handed out, tags taken back from the least recently run TTB with
    // their code pages dropped, the pages that took, and mapping checks of the incoming tag's pages.
    uint64_t ttbAssigns = 0, ttbEvicts = 0, ttbEvictedPages = 0, ttbChecks = 0;
    // ARM920T Fast blocks: page table clears for PID changes and guest TLB invalidations alone (keepClears), the
    // entries they kept and dropped, the table line checks they made and the lines found changed.
    uint64_t keepClears = 0, keptPages = 0, keepDrops = 0, keepLineChecks = 0, keepLinesChanged = 0;
    // WinCE slot cache: filled entries stashed by the slot HLE's clear, put back by its restore, and found changed.
    uint64_t slotStashed = 0, slotUnstashed = 0, slotStashMisses = 0;
    // WinCE slot gates: code pages the slot HLE's clear suspended without a mapping check, those its restore resumed
    // with their walk unchanged, and those it left to their guard.
    uint64_t slotGated = 0, slotGateResumes = 0, slotGateMisses = 0;
    // Word hide: fault stores that hid a first-level word's entries, entries hidden, shown again, dropped at the show
    // (a walk word moved) and dropped by another store; code-side stores left to CheckHidden and checks it marked.
    uint64_t wordHides = 0, wordHidden = 0, wordShown = 0, wordHideMisses = 0, wordHideDrops = 0, codeHides = 0,
             codeHideChecks = 0, codeHideBacks = 0, codeHideSyncs = 0, lazyReads = 0;
    // Word hide ordering: hides made while the slot's PID ran, code-side clears refused as the running slot's or for
    // code read at the slot's MVA; at CheckHidden each word still clear, back as its copy, or another word; and at
    // each run start under a new nonzero slot (stats on), whether one of its words was hidden and still clear, or
    // hidden and back.
    uint64_t wordHideOwn = 0, codeHideOwn = 0, codeHideMvaCode = 0, hiddenClear = 0, hiddenBack = 0,
             hiddenOther = 0, slotReturns = 0, slotReturnsClear = 0, slotReturnsBack = 0;
    // CheckHidden's gate for words still clear at the PID return: code pages gated and parked with no walk, words
    // left to the line check (a page reading it couldn't be gated), and returns that also checked recheck's pages.
    uint64_t hideGates = 0, hideGateRefusals = 0, hideGateRechecks = 0;
    JitKernelStats ek;  // interpreter exits by kernel word (EK1), counted with the stats on
    uint64_t trapAborts = 0;  // WinCE API trap prefetch aborts taken inside the run (Env::TrapAbort)
    // Data aborts of generated code's loads and stores taken inside the run (Env::AbortInRun): all of them, those
    // whose handler and slot restore then ran there and the access went again, and those that ended the run.
    uint64_t dataAbortsInRun = 0, dataAbortRestores = 0, dataAbortEnds = 0;
    uint64_t pidInRun = 0;  // ARM920T FCSE PID writes whose run went on under the new tag (Env::PidInRun)
    uint64_t tlbInRun = 0;  // and TLB flushes whose run went on (Env::TlbFlushInRun)
    // With the memory cost model: full clears after PID changes and TLB invalidations alone (the soft path's, were it
    // on: it is by MVA), and callbacks to a line or store half the data cache hint held just before the last of them and doesn't now.
    uint64_t hintSoftClears = 0, hintHeldReads = 0, hintHeldWrites = 0;
    // Callbacks below 32 MB under a PID whose line (or store half) the hint holds by MVA, which generated code
    // compares with the VA.
    uint64_t hintMvaReads = 0, hintMvaWrites = 0;
    uint64_t subpagedFills = 0, subpagedUnkept = 0;  // XScale pages of 1 KB subpages filled (cpuJitSubpagedPage)
    // Page table entries dropped by stores that changed a table word, by the word's physical address.
    std::unordered_map<uint32_t, uint64_t> keepDropWord;
    uint64_t keepStoreDrops = 0;  // stores that changed a noted table word (KeepWordsWritten)
    // ARM920T Fast blocks: mapping checks that went through every code page (the rest took only the pages
    // of table lines that changed), the pages all checks walked, the changed lines and the most lines kept.
    uint64_t fullMapChecks = 0, mapPagesChecked = 0, tableLinesChanged = 0, tableLines = 0;
    // Fills of code pages the MMU didn't list (all live pages scanned), code pages taken for those and listed
    // fills, pages they dropped outside a check, and filled pages whose entry is the mapping their code has.
    uint64_t tlbLiveScans = 0, fillRechecks = 0, fillDrops = 0, fillSame = 0;
    uint64_t tableMoves = 0;  // mapping checks run with no flush, for table words that changed
    uint64_t tableFaultFills = 0;  // stores of an entry over a fault one in a walked table word (no check)
    std::unordered_map<uint32_t, uint64_t> interpPc;
    // Instruction at each interpreted PC (Thumb: the halfword), and the guest PC current
    // at each whole-cache invalidation with the word there.
    std::unordered_map<uint32_t, uint32_t> interpWord;
    std::unordered_map<uint32_t, std::pair<uint64_t, uint32_t>> invalAllPc;
    std::unordered_map<uint32_t, uint64_t> writtenPage;  // virtual page dropped for a write
    std::unordered_map<uint32_t, uint64_t> writtenAt;    // virtual address of each write that dropped code
    // Stores to a flagged line that overlapped no block, and line flag updates after writes (pages
    // left with code, pages with none left).
    uint64_t writesMissed = 0, remasks = 0, remaskFreed = 0;
    std::atomic<uint64_t> translated{0};  // blocks translated, on either thread
    // Blocks translated at 32 MB and up, and their distinct PCs (FROND_JIT_STATS=1), on either thread.
    std::mutex highMutex;
    uint64_t highTranslated = 0;
    std::unordered_set<uint32_t> highPcs;
    std::atomic<uint64_t> highAll{0};  // blocks translated at 32 MB and up, always counted (tests)
    void NoteTranslated(uint32_t pc) {
        translated++;
        if (pc >= 0x02000000u) highAll++;
        if (!on || pc < 0x02000000u) return;
        std::lock_guard<std::mutex> lock(highMutex);
        highTranslated++;
        highPcs.insert(pc);
    }
    // Callback reads and writes by virtual page (bit 31 of the key set for writes).
    std::unordered_map<uint32_t, uint64_t> callbackPage;
    void NoteCallback(uint32_t va, bool write) {
        if (on) callbackPage[(va >> 12) | (write ? 0x80000000u : 0)]++;
    }
    // Refused accesses that ended a run, by virtual address, size and direction.
    std::unordered_map<uint64_t, uint64_t> faultAccess;
    std::unordered_map<uint32_t, uint64_t> faultPc;  // pc of the instruction a refused access ended the run on
    std::unordered_map<uint32_t, uint32_t> faultWord;  // its word
    const bool on = [] {
        const char *v = getenv("FROND_JIT_STATS");
        return v && *v && strcmp(v, "0");
    }();
    uint64_t domainLists = 0, domainSkips = 0, domainPartials = 0, domainWalks = 0;
    uint64_t arm926ReadHits = 0;
    uint64_t arm926LineAdmits = 0, arm926LineFills = 0;
    uint64_t arm926Refetches = 0, arm926RefetchReady = 0, arm926RefetchInRun = 0, arm926Resumed = 0;
    uint64_t pageClears = 0, pageFills = 0, reads = 0, writes = 0, domainChecks = 0, pageDrops = 0, pageReadOnly = 0;
    // Pages mapped for direct stores, and pages sent back to the callbacks by
    // jitWriteProtect or a code flag.
    uint64_t writeMaps = 0, writeProtects = 0;
    uint64_t wordMaps = 0;  // read-only code page entries given their store word mask (frond_write_words)
    uint64_t hintWordMaps = 0;  // XScale read-only entries given a store word mask (frond_hint_write_words)
    // Stores MapHintWords looked at and found no mask for, and those it skipped for a page marked refused.
    uint64_t hintWordRefusals = 0, hintWordRefusalSkips = 0;
    // Cost hint page drops (cpuJitCostHintDropPage) that walked the page's line entries and those that didn't.
    uint64_t hintDropWalks = 0, hintDropSkips = 0;
#ifdef FROND_GUEST_MEMORY_PLATFORM
    JitFastmemArenaStats arena;
#endif
    // Compile thread counts: JITs still alive at exit, and those of JITs gone before.
    std::vector<const A32::Jit *> jits;  // under jitsMutex: user level JITs are made on emulation threads
    std::mutex jitsMutex;
    A32::Jit::CompileStats compiled;
    void AddCompiled(const A32::Jit &jit) {
        const A32::Jit::CompileStats c = jit.GetCompileStats();
        compiled.queued += c.queued;
        compiled.installed += c.installed;
        compiled.stale += c.stale;
        compiled.cancelled += c.cancelled;
        compiled.overflow += c.overflow;
        compiled.no_space += c.no_space;
        compiled.ahead_queued += c.ahead_queued;
        compiled.ahead_compiled += c.ahead_compiled;
        compiled.ahead_used += c.ahead_used;
        compiled.ahead_skipped += c.ahead_skipped;
    }
    ~Stats() {
        if (!on) return;
#ifdef FROND_GUEST_MEMORY_PLATFORM
        if (arena.reservations || arena.failures)
            fprintf(stderr,
                    "jit: fastmem arenas %llu maps %llu protects %llu drops %llu clears %llu "
                    "unbacked %llu checks %llu checkedPages %llu failures %llu faults %llu "
                    "retries %llu slowSites %llu cappedSites %llu pendingSlowFaults %llu\n",
                    (unsigned long long)arena.reservations.load(), (unsigned long long)arena.maps.load(),
                    (unsigned long long)arena.protects.load(), (unsigned long long)arena.drops.load(),
                    (unsigned long long)arena.clears.load(), (unsigned long long)arena.unbacked.load(),
                    (unsigned long long)arena.checks.load(), (unsigned long long)arena.checkedPages.load(),
                    (unsigned long long)arena.failures.load(), (unsigned long long)arena.faults.load(),
                    (unsigned long long)arena.retries.load(), (unsigned long long)arena.slowSites.load(),
                    (unsigned long long)arena.cappedSites.load(), (unsigned long long)arena.pendingSlowFaults.load());
#endif
        for (const A32::Jit *j : jits) AddCompiled(*j);
        fprintf(stderr,
                "jit: compile thread queued %llu installed %llu stale %llu cancelled %llu overflow %llu "
                "noSpace %llu\n",
                (unsigned long long)compiled.queued, (unsigned long long)compiled.installed,
                (unsigned long long)compiled.stale, (unsigned long long)compiled.cancelled,
                (unsigned long long)compiled.overflow, (unsigned long long)compiled.no_space);
        fprintf(stderr, "jit: compile ahead queued %llu compiled %llu used %llu unused %llu skipped %llu\n",
                (unsigned long long)compiled.ahead_queued, (unsigned long long)compiled.ahead_compiled,
                (unsigned long long)compiled.ahead_used,
                (unsigned long long)(compiled.ahead_compiled - compiled.ahead_used),
                (unsigned long long)compiled.ahead_skipped);
        fprintf(stderr,
                "jit: runs %llu ran %llu interpret %llu cold %llu queued %llu halt %llu fault %llu aborts %llu invalAll %llu "
                "invalRange %llu clears %llu pageClears %llu domainChecks %llu pageDrops %llu pageReadOnly %llu pageFills %llu reads %llu writes %llu\n",
                (unsigned long long)runs, (unsigned long long)ran, (unsigned long long)interpret, (unsigned long long)cold,
                (unsigned long long)queued,
                (unsigned long long)halt, (unsigned long long)fault, (unsigned long long)aborts, (unsigned long long)invalAll,
                (unsigned long long)invalRange, (unsigned long long)clears, (unsigned long long)pageClears,
                (unsigned long long)domainChecks, (unsigned long long)pageDrops, (unsigned long long)pageReadOnly,
                (unsigned long long)pageFills, (unsigned long long)reads, (unsigned long long)writes);
        if (arm926ReadHits)
            fprintf(stderr, "jit: ARM926 read-line hits %llu\n", (unsigned long long)arm926ReadHits);
        if (arm926Resumed)
            fprintf(stderr, "jit: ARM926 branch and return fallbacks in run %llu\n", (unsigned long long)arm926Resumed);
        if (arm926LineAdmits)
            fprintf(stderr, "jit: ARM926 direct line admissions %llu fills %llu\n",
                    (unsigned long long)arm926LineAdmits, (unsigned long long)arm926LineFills);
        if (arm926Refetches)
            fprintf(stderr, "jit: ARM926 entry refetch attempts %llu ready %llu in-run %llu\n",
                    (unsigned long long)arm926Refetches, (unsigned long long)arm926RefetchReady,
                    (unsigned long long)arm926RefetchInRun);
        fprintf(stderr, "jit: domainLists %llu domainSkips %llu domainPartials %llu domainWalks %llu\n", (unsigned long long)domainLists,
                (unsigned long long)domainSkips, (unsigned long long)domainPartials, (unsigned long long)domainWalks);
        fprintf(stderr,
                "jit: codePages %llu unwatched %llu pagesWritten %llu mapChecks %llu mapChanged %llu "
                "unwatchedDropped %llu fetchDropped %llu msrCpsr %llu writeMaps %llu writeProtects %llu cp15 %llu "
                "cp15User %llu icacheLine %llu privSwitches %llu swi %llu msrCpsrInterpret %llu msrCpsrInPlace %llu "
                "cp15Kernel %llu xscaleCe %llu xscaleMsr %llu xscaleLdm %llu abortData %llu abortFetch %llu "
                "wordMaps %llu hintWordMaps %llu\n",
                (unsigned long long)codePages, (unsigned long long)unwatched, (unsigned long long)pagesWritten,
                (unsigned long long)mapChecks, (unsigned long long)mapChanged, (unsigned long long)unwatchedDropped,
                (unsigned long long)fetchDropped,
                (unsigned long long)psr, (unsigned long long)writeMaps, (unsigned long long)writeProtects,
                (unsigned long long)cp15, (unsigned long long)cp15User, (unsigned long long)icacheLine,
                (unsigned long long)privSwitches, (unsigned long long)swi, (unsigned long long)psrInterpret,
                (unsigned long long)psrInPlace, (unsigned long long)cp15Kernel, (unsigned long long)xscaleCe,
                (unsigned long long)xscaleMsr, (unsigned long long)xscaleLdm,
                (unsigned long long)abortData,
                (unsigned long long)abortFetch, (unsigned long long)wordMaps, (unsigned long long)hintWordMaps);
        if (hleClears || hleRestores || hleFallbacks || hleAborts)
            fprintf(stderr, "jit: wince hle clears %llu (empty %llu) restores %llu aborts %llu fallbacks %llu\n",
                    (unsigned long long)hleClears, (unsigned long long)hleClearsEmpty,
                    (unsigned long long)hleRestores, (unsigned long long)hleAborts, (unsigned long long)hleFallbacks);
        if (slotStashed)
            fprintf(stderr, "jit: wince slot cache stashed %llu unstashed %llu misses %llu\n",
                    (unsigned long long)slotStashed, (unsigned long long)slotUnstashed,
                    (unsigned long long)slotStashMisses);
        if (trapAborts) fprintf(stderr, "jit: wince api trap aborts in run %llu\n", (unsigned long long)trapAborts);
        if (dataAbortsInRun)
            fprintf(stderr, "jit: wince data aborts in run %llu restored %llu run ends %llu\n",
                    (unsigned long long)dataAbortsInRun, (unsigned long long)dataAbortRestores,
                    (unsigned long long)dataAbortEnds);
        if (pidInRun || tlbInRun)
            fprintf(stderr, "jit: pid writes in run %llu tlb flushes in run %llu\n", (unsigned long long)pidInRun,
                    (unsigned long long)tlbInRun);
        if (wordHides || codeHides)
            fprintf(stderr, "jit: word hide stores %llu hidden %llu shown %llu misses %llu drops %llu code %llu checks %llu backs %llu syncs %llu\n",
                    (unsigned long long)wordHides, (unsigned long long)wordHidden, (unsigned long long)wordShown,
                    (unsigned long long)wordHideMisses, (unsigned long long)wordHideDrops,
                    (unsigned long long)codeHides, (unsigned long long)codeHideChecks,
                    (unsigned long long)codeHideBacks, (unsigned long long)codeHideSyncs);
        if (lazyReads) fprintf(stderr, "jit: word hide lazy reads %llu\n", (unsigned long long)lazyReads);
        if (wordHides || codeHides || slotReturns)
            fprintf(stderr, "jit: word hide order own-pid hides %llu code refused own %llu mva code %llu; at check clear %llu back %llu other %llu; slot returns %llu clear %llu back %llu\n",
                    (unsigned long long)wordHideOwn, (unsigned long long)codeHideOwn,
                    (unsigned long long)codeHideMvaCode, (unsigned long long)hiddenClear,
                    (unsigned long long)hiddenBack, (unsigned long long)hiddenOther, (unsigned long long)slotReturns,
                    (unsigned long long)slotReturnsClear, (unsigned long long)slotReturnsBack);
        if (hideGates || hideGateRefusals)
            fprintf(stderr, "jit: word hide gates pages %llu refused %llu rechecks %llu\n",
                    (unsigned long long)hideGates, (unsigned long long)hideGateRefusals,
                    (unsigned long long)hideGateRechecks);
        if (slotGated)
            fprintf(stderr, "jit: wince slot gates gated %llu resumed %llu misses %llu\n",
                    (unsigned long long)slotGated, (unsigned long long)slotGateResumes,
                    (unsigned long long)slotGateMisses);
        for (unsigned level = 0; level < 2; ++level) {
            const auto &m = mapping[level];
            fprintf(stderr, "jit: mapping profile %s same-table %llu new-table %llu pages %llu moved %llu "
                            "stale same-table fetch %llu word %llu new-table fetch %llu word %llu\n",
                    level ? "privileged" : "user", (unsigned long long)m.sameTable,
                    (unsigned long long)m.newTable, (unsigned long long)m.pages, (unsigned long long)m.moved,
                    (unsigned long long)m.stale[0][0], (unsigned long long)m.stale[0][1],
                    (unsigned long long)m.stale[1][0], (unsigned long long)m.stale[1][1]);
        }
        for (const auto &[pc, line] : invalLinePc)
            fprintf(stderr, "jit: icache line pc %08x calls %llu same-line %llu samples %llu sampled-ns %llu "
                            "clock-ns %llu bins-under-100ns/250ns/1us/10us/other %llu %llu %llu %llu %llu\n",
                    pc, (unsigned long long)line.calls, (unsigned long long)line.sameLine,
                    (unsigned long long)line.samples, (unsigned long long)line.ns, (unsigned long long)line.clockNs,
                    (unsigned long long)line.buckets[0], (unsigned long long)line.buckets[1],
                    (unsigned long long)line.buckets[2], (unsigned long long)line.buckets[3],
                    (unsigned long long)line.buckets[4]);
        if (profileReuse)
            fprintf(stderr, "jit: reuse probe saved %llu evicted %llu match %llu changed %llu short %llu\n",
                    (unsigned long long)reuseSaved, (unsigned long long)reuseEvicted,
                    (unsigned long long)reuseMatch, (unsigned long long)reuseChanged,
                    (unsigned long long)reuseShort);
        fprintf(stderr,
                "jit: keepClears %llu keptPages %llu keepDrops %llu keepLineChecks %llu keepLinesChanged %llu "
                "keepStoreDrops %llu\n",
                (unsigned long long)keepClears, (unsigned long long)keptPages, (unsigned long long)keepDrops,
                (unsigned long long)keepLineChecks, (unsigned long long)keepLinesChanged,
                (unsigned long long)keepStoreDrops);
        fprintf(stderr, "jit: hintDropWalks %llu hintDropSkips %llu hintWordRefusals %llu hintWordRefusalSkips %llu\n",
                (unsigned long long)hintDropWalks, (unsigned long long)hintDropSkips,
                (unsigned long long)hintWordRefusals, (unsigned long long)hintWordRefusalSkips);
        fprintf(stderr, "jit: hintSoftClears %llu hintHeldReads %llu hintHeldWrites %llu hintMvaReads %llu hintMvaWrites %llu\n",
                (unsigned long long)hintSoftClears, (unsigned long long)hintHeldReads,
                (unsigned long long)hintHeldWrites, (unsigned long long)hintMvaReads, (unsigned long long)hintMvaWrites);
        fprintf(stderr, "jit: subpagedFills %llu subpagedUnkept %llu\n", (unsigned long long)subpagedFills,
                (unsigned long long)subpagedUnkept);
        fprintf(stderr, "jit: guardExits %llu guardAbsent %llu guardParkedClear %llu\n",
                (unsigned long long)guardExits, (unsigned long long)guardAbsent, (unsigned long long)guardParkedClear);
        fprintf(stderr, "jit: ttbAssigns %llu ttbEvicts %llu ttbEvictedPages %llu ttbChecks %llu\n",
                (unsigned long long)ttbAssigns, (unsigned long long)ttbEvicts, (unsigned long long)ttbEvictedPages,
                (unsigned long long)ttbChecks);
        fprintf(stderr, "jit: suspends %llu resumes %llu otherPidInstalls %llu suspendedMvaDrops %llu parks %llu "
                "fillResumes %llu slotResumes %llu\n",
                (unsigned long long)suspends, (unsigned long long)resumes, (unsigned long long)otherPidInstalls,
                (unsigned long long)suspendedMvaDrops, (unsigned long long)parks, (unsigned long long)fillResumes,
                (unsigned long long)slotResumes);
        fprintf(stderr, "jit: slot resume calls %llu items %llu kept %llu skips %llu\n",
                (unsigned long long)slotResumeCalls, (unsigned long long)slotResumeItems,
                (unsigned long long)slotResumeKept, (unsigned long long)slotResumeSkips);
        fprintf(stderr,
                "jit: fullMapChecks %llu mapPagesChecked %llu tableLinesChanged %llu tableLines %llu tlbLiveScans %llu "
                "fillRechecks %llu fillDrops %llu fillSame %llu tableMoves %llu tableFaultFills %llu\n",
                (unsigned long long)fullMapChecks, (unsigned long long)mapPagesChecked,
                (unsigned long long)tableLinesChanged, (unsigned long long)tableLines,
                (unsigned long long)tlbLiveScans, (unsigned long long)fillRechecks, (unsigned long long)fillDrops,
                (unsigned long long)fillSame, (unsigned long long)tableMoves,
                (unsigned long long)tableFaultFills);
        fprintf(stderr,
                "jit: wmmx %llu ldc/stc %llu failed %llu cparWrites %llu cparChanges %llu interpret wmmx "
                "cdp %llu mcr/mrc %llu mcrr/mrrc %llu ldc/stc %llu nv %llu\n",
                (unsigned long long)wmmx, (unsigned long long)wmmxXfer, (unsigned long long)wmmxFaults,
                (unsigned long long)cparWrites, (unsigned long long)cparChanges,
                (unsigned long long)interpWmmx[0], (unsigned long long)interpWmmx[1],
                (unsigned long long)interpWmmx[2], (unsigned long long)interpWmmx[3],
                (unsigned long long)interpWmmx[4]);
        ek.Print();
        std::vector<std::pair<uint64_t, uint32_t>> top;
        for (auto &[pc, n] : interpPc) top.push_back({n, pc});
        std::sort(top.rbegin(), top.rend());
        const size_t interpretLimit = std::getenv("FROND_JIT_EXIT_HISTOGRAM") ? top.size() : 12;
        for (size_t i = 0; i < top.size() && i < interpretLimit; i++)
            fprintf(stderr, "jit: interpret %08x %llu word %08x\n", top[i].second,
                    (unsigned long long)top[i].first, interpWord[top[i].second]);
        top.clear();
        for (auto &[pc, e] : invalAllPc) top.push_back({e.first, pc});
        std::sort(top.rbegin(), top.rend());
        for (size_t i = 0; i < top.size() && i < 12; i++)
            fprintf(stderr, "jit: invalAll at %08x %llu word %08x\n", top[i].second,
                    (unsigned long long)top[i].first, invalAllPc[top[i].second].second);
        top.clear();
        for (auto &[page, n] : writtenPage) top.push_back({n, page});
        std::sort(top.rbegin(), top.rend());
        for (size_t i = 0; i < top.size() && i < 8; i++)
            fprintf(stderr, "jit: written page %08x %llu\n", top[i].second << 12, (unsigned long long)top[i].first);
        top.clear();
        fprintf(stderr, "jit: translated %llu writesMissed %llu remasks %llu remaskFreed %llu\n",
                (unsigned long long)translated.load(), (unsigned long long)writesMissed, (unsigned long long)remasks,
                (unsigned long long)remaskFreed);
        fprintf(stderr, "jit: high translated %llu pcs %zu (%.3f a pc)\n", (unsigned long long)highTranslated,
                highPcs.size(), highPcs.empty() ? 0.0 : double(highTranslated) / double(highPcs.size()));
        for (auto &[va, n] : writtenAt) top.push_back({n, va});
        std::sort(top.rbegin(), top.rend());
        for (size_t i = 0; i < top.size() && i < 12; i++)
            fprintf(stderr, "jit: written at %08x %llu\n", top[i].second, (unsigned long long)top[i].first);
        top.clear();
        for (auto &[pa, n] : keepDropWord) top.push_back({n, pa});
        std::sort(top.rbegin(), top.rend());
        for (size_t i = 0; i < top.size() && i < 8; i++)
            fprintf(stderr, "jit: keep drops at table word %08x %llu\n", top[i].second, (unsigned long long)top[i].first);
        top.clear();
        for (auto &[key, n] : callbackPage) top.push_back({n, key});
        std::sort(top.rbegin(), top.rend());
        for (size_t i = 0; i < top.size() && i < 16; i++)
            fprintf(stderr, "jit: callback %s page %08x %llu\n", top[i].second >> 31 ? "write" : "read",
                    top[i].second << 12, (unsigned long long)top[i].first);
        std::vector<std::pair<uint64_t, uint64_t>> faults;
        for (auto &[key, n] : faultAccess) faults.push_back({n, key});
        std::sort(faults.rbegin(), faults.rend());
        for (size_t i = 0; i < faults.size() && i < 12; i++)
            fprintf(stderr, "jit: fault %s %08x size %u %llu\n", faults[i].second >> 40 ? "write" : "read",
                    uint32_t(faults[i].second), unsigned(faults[i].second >> 32) & 0xff,
                    (unsigned long long)faults[i].first);
        top.clear();
        for (auto &[pc, n] : faultPc) top.push_back({n, pc});
        std::sort(top.rbegin(), top.rend());
        for (size_t i = 0; i < top.size() && i < 12; i++)
            fprintf(stderr, "jit: fault at %08x %llu word %08x\n", top[i].second, (unsigned long long)top[i].first,
                    faultWord[top[i].second]);
    }
} stats;

// Shared high code for JITs made from now on: FROND_JIT_SHARED_HIGH=0 turns it off, jitSetSharedHigh (tests) sets it.
std::atomic<int> gSharedHigh{-1};
bool SharedHighOn() {
    if (gSharedHigh.load() < 0) {
        const char *v = getenv("FROND_JIT_SHARED_HIGH");
        gSharedHigh = !v || std::strcmp(v, "0") != 0 ? 1 : 0;
    }
    return gSharedHigh.load() != 0;
}

// Tags ride in FPSCR bits that only VFP vector code reads, which the ARM920T has none of: Len (16-18) and
// Stride (20-21). Neither reaches the host (MXCSR on x64; the arm64 prelude masks them out of FPCR). AHP,
// rounding mode, FZ and DN stay 0, as they would reach the host's FP state.
constexpr unsigned kPidTags = 32;
constexpr unsigned kAbsentTag = kPidTags - 1;  // not handed out (it was the absent tag)
constexpr uint32_t jitPrvTagFpscr(unsigned tag) { return ((tag & 7u) << 16) | (((tag >> 3) & 3u) << 20); }
static_assert(jitPrvTagFpscr(kPidTags - 1) == 0x00370000);

constexpr unsigned kGuardTags = (jitPrvTagFpscr(kPidTags - 1) >> 16) + 1;

constexpr HaltReason kInterpret = HaltReason::UserDefined2;
constexpr HaltReason kSlowPath = HaltReason::UserDefined3;
// A data access that faults ends the run on that instruction (check_halt_on_memory_access)
// with the fault in Env::dataAbort, and the CPU takes the abort there without running the
// instruction again (FROND_JIT_ABORT): the accesses before it in the same instruction (an
// LDM or STM's first words) are done once, as in Exact. An unaligned access is refused
// before it's tried, and the interpreter runs the instruction instead.
constexpr HaltReason kFault = HaltReason::MemoryAbort;
// The block at PC isn't compiled yet (ShouldCompile), for the interpreter.
constexpr HaltReason kCold = HaltReason::UserDefined4;
// MSR CPSR or an exception return changed the privilege: the run ends there and the next
// one goes to the other privilege level's JIT.
constexpr HaltReason kPrivilege = HaltReason::UserDefined5;
// A SWI from generated code: the run ends at the vector.
constexpr HaltReason kSwi = HaltReason::UserDefined6;
// Fast at Original: the run stops where the interpreter would, with the rest of the budget left to it
// (A32::UserConfig::frond_deadline_halt): a block that doesn't fit ends the run at its start, and a
// callback whose charges pass the deadline before the block's last instruction ends it after its own.
constexpr HaltReason kDeadline = HaltReason::UserDefined7;
// A p15 slot FCSE PID write or TLB invalidate (jitCp15KernelWord920) the run can't go on after (Env::Cp15Kernel):
// the run ends after its block, as at the budget, so the next one starts under the new PID tag and checks the mappings.
constexpr HaltReason kStepped = HaltReason::UserDefined8;

// The instructions the p15 slot runs (jitCp15SlotWord), and the XScale's p7 PSFS read. Each ends its block, so a
// user mode one (or a p7 one with CPAR bit 7 clear) can be undone and handed to the interpreter, which raises the
// undefined instruction, and the budget is checked right after it, as after an interpreted one.
inline bool Cp15Slot(uint32_t w, bool arm920) {
    // cpuJitPlain checks the CPU model and setting before admitting the PXA310 and XScale WinCE words.
    return arm920 ? jitCp15SlotWord920(w) || jitCp15KernelWord920(w)
                  : jitCp15SlotWord(w) || jitCp15SlotWord310(w) || jitCpSlotWordXscaleCe(w) || jitCp15KernelWord920(w);
}

// The p15 slot's instructions end their block (Cp15Slot).
// Translation and emission of a block run back to back on one thread (the guest thread or
// the compile thread), so the block's one p15 instruction is still current there when the
// coprocessor compiles it.
// Slot for the fork's psr_coprocessor, one XScale doesn't have. Real coprocessor
// instructions never reach dynarmic (cpuJitPlain), so the slot is only used for MRS and MSR (and the
// ARM920T's access pcs).
constexpr std::size_t kPsrCoprocessor = 8;

thread_local uint32_t cp15Pc = ~0u, cp15Rd = 0, cp15Word = 0;

// ARM920T access pcs (cpuArm920SetJitAccessPcs) that start their block: the block before one links to it, so
// only finished blocks' ticks come before its access. The slot is cleared again so a marked access that went to a
// host page, or none, leaves nothing set for a later read at another pc: by the marked block's second
// instruction, and by every other block as it starts, for a marked block that ended right after its access (a
// capped or single-step block, a load to pc, a line bound). clearPending: the clear is still to come in this
// block. The entry clear for a conditional block runs when the condition passes.
thread_local bool clearPending = false;

inline void ClearAccessPc(A32::IREmitter &ir) {
    ir.CoprocSendOneWord(kPsrCoprocessor, false, 3, A32::CoprocReg::C0, A32::CoprocReg::C0, 0, ir.Imm32(0));
}

// Before the code read. startBlocks: the access pcs start their blocks (cpuArm920JitAccessPcsStartBlocks).
bool AccessPcSplit(bool startBlocks, bool startsBlock, A32::VAddr pc, A32::IREmitter &ir) {
    const bool start = pc == A32::LocationDescriptor{ir.block.Location()}.PC();
    if (start) {
        clearPending = startBlocks;
    } else if (std::exchange(clearPending, false)) {
        ClearAccessPc(ir);
    }
    if (startsBlock && !start) {
        ir.SetTerm(IR::Term::LinkBlock{ir.current_location});
        return false;
    }
    return true;
}

// Not an instruction IsConditionPassed sees with a condition: ARM's cond field, Thumb's IT blocks and B<c> (T1).
// word is the aligned word holding the instruction.
inline bool Unconditional(bool thumb, uint32_t word, A32::VAddr pc, const A32::IREmitter &ir) {
    if (!thumb) return word >> 28 == 14;
    const uint32_t half = (pc & 2) ? word >> 16 : word & 0xffff;
    return !ir.current_location.IT().IsInITBlock() && !((half & 0xf000) == 0xd000 && (half & 0x0e00) != 0x0e00);
}

// After a code read that goes to the JIT. A marked pc's value goes to cpuJitAccessPcSlot before the instruction
// (psr slot, opc1 3). One that starts its block is only noted unconditional, as a failed one would leave the slot
// set when the block is skipped.
void NoteAccessPc(bool thumb, uint32_t word, bool marked, bool startsBlock, A32::VAddr pc, A32::IREmitter &ir) {
    const bool note = marked && (!startsBlock || Unconditional(thumb, word, pc, ir));
    if (clearPending && !note && pc == A32::LocationDescriptor{ir.block.Location()}.PC()) {
        ClearAccessPc(ir);
        clearPending = false;
    }
    if (!note) return;
    ir.CoprocSendOneWord(kPsrCoprocessor, false, 3, A32::CoprocReg::C0, A32::CoprocReg::C0, 0, ir.Imm32(pc));
    clearPending = startsBlock;
}

// PreCodeReadHook's work: the instruction at pc goes to the JIT if plain(pc, word) says
// so (word gets the aligned word holding it); a p15 c3 access ends its block after it.
// quiet925: Env::quiet925, under which jitCp15QuietWord925's words don't end their block.
// sharedHigh: Env::sharedHigh, under which a block from 32 MB up is the same under every tag.
template <typename Plain>
bool CodeReadHook(bool thumb, bool arm920, bool sharedHigh, bool quiet925, A32::VAddr pc, A32::IREmitter &ir, Plain plain) {
    if (pc == A32::LocationDescriptor{ir.block.Location()}.PC()) {
        cp15Pc = ~0u;
    } else if (cp15Pc != ~0u && pc == cp15Pc + 4) {
        // After an ARM920T FCSE PID write the next block is looked up under the tag it may have switched to
        // (Env::Cp15Kernel), so it isn't linked, unless it's shared high code. The XScale's end the run.
        if (arm920 && (cp15Word & 0x0fff0fff) == 0x0e0d0f10 && !(sharedHigh && pc >= 0x02000000u)) {
            ir.BranchWritePC(ir.Imm32(pc));
            ir.SetTerm(IR::Term::ReturnToDispatch{});
        } else {
            ir.SetTerm(IR::Term::LinkBlock{ir.current_location});
        }
        return false;
    }
    uint32_t w;
    if (plain(pc, w)) {
        if (!thumb && Cp15Slot(w, arm920) && !(quiet925 && jitCp15QuietWord925(w))) {
            cp15Pc = pc;
            cp15Rd = (w >> 12) & 15;
            cp15Word = w;
        }
        return true;
    }
    ir.SetTerm(IR::Term::Interpret(ir.current_location));
    return false;
}

// Instructions after which dynarmic surely ends the block: branches and writes to PC. The
// snapshot stops there; if translation goes on anyway, it overflows and a whole one is taken.
bool EndsBlock(uint32_t w, uint32_t pc, bool thumb) {
    if (thumb) {
        const uint32_t h = (pc & 2) ? w >> 16 : w & 0xffff;
        if (h >= 0xe000 && h < 0xe800) return true;                        // B
        if ((h & 0xf000) == 0xd000 && (h & 0x0f00) < 0x0e00) return true;  // B<cond>
        if (h >= 0xf000) return true;                                      // BL, BLX pair
        if ((h & 0xff00) == 0xdf00) return true;                           // SWI
        if ((h & 0xff00) == 0x4700 || (h & 0xff00) == 0xbd00) return true;  // BX, BLX, POP {pc}
        return (h & 0xfd87) == 0x4487;                                     // ADD, MOV pc
    }
    if ((w & 0x0e000000) == 0x0a000000) return true;  // B, BL, BLX imm
    if ((w >> 28) == 15) return false;
    if ((w & 0x0f000000) == 0x0f000000) return true;  // SWI
    if ((w & 0x0ffffff0) == 0x012fff10 || (w & 0x0ffffff0) == 0x012fff30) return true;  // BX, BLX
    if ((w & 0x0e108000) == 0x08108000) return true;  // LDM with PC
    if ((w & 0x0c10f000) == 0x0410f000) return true;  // LDR PC
    return (w & 0x0c00f000) == 0x0000f000;            // data processing to PC
}

// The code one block may read, for the compile thread: the words from its start and
// whether each instruction may go to the JIT (cpuJitPlain), taken on the guest thread at
// the request, so translation there gives what it would have given in place then.
// Translation marks the words it reads; before the block is installed they are fetched
// again and compared (Env::CodeUnchanged).
// Ticks per instruction from the cost model (xscale_cost.h), as the interpreter charges them: the
// table's cost when the condition passed, 1 when it failed. On PXA a tick is a core clock. On the
// ARM920T a tick holds the clocks above bit 32 and the instructions below (a Thumb pair counts 2,
// as the board steps each half), since its board counts both; budgets there are clocks << 32, so a
// run still stops once its clocks reach the budget. With no cost model there a Thumb pair is 2 clocks
// too, so clocks are instructions and a budget can be given in instructions.
// The models that run Fast blocks (cpuArm920SetJit): the ARM920T and the ARM710T.
inline bool jitPrvFastBlocksModel(ArmCpuModel m) {
    return m == ArmCpuModel::arm920t || m == ArmCpuModel::arm710t || m == ArmCpuModel::arm7100 ||
           m == ArmCpuModel::sa1100;
}
inline bool jitPrvFastBlocksModel(const ArmCpu *cpu) { return jitPrvFastBlocksModel(cpuGetModel(cpu)); }

struct TickModel {
    bool on = false;
    uint8_t core = 0;
    unsigned shift = 0;
    uint32_t fetchClocks = 0, issueScale = 1;
    uint32_t pairTicks = 1;  // a Thumb BL pair with no cost model and no shift: 2 on the ARM925T, as its board counts

    uint64_t Ticks(bool thumb, uint32_t instruction) const {
        const uint64_t n = thumb && instruction > 0xffff ? 2 : 1;
        if (!shift) return on ? cost::jitInstructionCost(thumb, instruction, cost::Core(core)) : n == 2 ? pairTicks : 1;
        const uint64_t c = on ? cost::jitInstructionCost(thumb, instruction, cost::Core(core)) : n;
        return ((c * issueScale + fetchClocks) << shift) | n;
    }
    uint64_t Failed() const { return shift ? (uint64_t(issueScale + fetchClocks) << shift) | 1 : 1; }
};

TickModel jitPrvTickModel(ArmCpu *cpu) {
    TickModel m;
    uint8_t core = 0;
    m.on = cpuJitCostCore(cpu, &core);
    m.core = core;
    const ArmCpuModel model = cpuGetModel(cpu);
    m.shift = (jitPrvFastBlocksModel(model) || (m.on && model == ArmCpuModel::arm1136jfs)) ? 32 : 0;
    if (model == ArmCpuModel::arm925t) m.pairTicks = 2;
    if (model == ArmCpuModel::sa1100) {
        m.fetchClocks = cpuSa1100FetchClocks(cpu);
        // Late charges scale each run's ticks instead (cpuArm920RunJit).
        m.issueScale = cpuSa1100Late(cpu) ? 1 : cpuSa1100JitIssueScale(cpu);
    }
    return m;
}

#if defined(__ANDROID__) && defined(__aarch64__)
// Most snapshots fit inline and avoid repeated small allocations on the guest thread.
template<typename T, size_t N>
using SnapshotVector = boost::container::small_vector<T, N>;
#else
template<typename T, size_t N>
using SnapshotVector = std::vector<T>;
#endif

static bool Arm1136DirectPsr(uint32_t word) {
    return (word >> 28) != 15 && (word & 0x0ffffff0u) == 0x0121f000u && (word & 15) != 15;
}

static uint32_t Arm1136CompiledWord(uint32_t word) {
    // Data cache clean by MVA has no effect on synchronous RAM.
    if ((word & 0xffff0ffbu) == 0xee070f3au && ((word >> 12) & 15) != 15)
        return 0xe1a00000u;
    return word;
}

static bool Arm1136CrcOn() {
    static const bool enabled = [] {
#if defined(__aarch64__) && defined(__ANDROID__)
        constexpr bool defaultOn = true;
#else
        constexpr bool defaultOn = false;
#endif
        const char* value = std::getenv("FROND_ARM1136_CRC_BATCH");
        return value ? std::strcmp(value, "1") == 0 : defaultOn;
    }();
    return enabled;
}

template <typename ReadWord>
static bool Arm1136CrcHead(uint32_t pc, ReadWord readWord) {
    constexpr unsigned prefix = 5;
    if ((pc & 31) > 32 - prefix * 4) return false;
    for (unsigned i = 1; i < prefix; ++i)
        if (readWord(pc + i * 4) != arm1136CrcWords[i]) return false;
    return true;
}

struct Arm1136Snapshot final : public A32::CodeSnapshot {
    uint32_t base = 0;
    bool privileged = false;
    std::array<uint32_t, 8> words{};

    std::optional<uint32_t> MemoryReadCode(A32::VAddr va) override {
        const auto i = (va - base) >> 2;
        if (i >= words.size()) {
            overflow = true;
            return std::nullopt;
        }
        return privileged ? Arm1136CompiledWord(words[i]) : words[i];
    }

    bool PreCodeReadHook(bool, A32::VAddr pc, A32::IREmitter& ir) override {
        if (pc == A32::LocationDescriptor{ir.block.Location()}.PC()) stats.NoteTranslated(pc);
        if ((pc & ~31u) != base) {
            ir.SetTerm(IR::Term::LinkBlock{ir.current_location});
            return false;
        }
        const auto word = MemoryReadCode(pc);
        const bool crc = privileged && word == arm1136CrcWords[0] && Arm1136CrcOn() &&
                         Arm1136CrcHead(pc, [this](uint32_t va) { return MemoryReadCode(va); });
        if (word && !crc && ((privileged && Arm1136DirectPsr(*word)) || cpuArm1136JitPlain(*word, false, pc)))
            return true;
        ir.SetTerm(IR::Term::Interpret(ir.current_location));
        return false;
    }

    uint64_t GetTicksForCode(bool, A32::VAddr, uint32_t) override { return 1; }
    uint64_t GetTicksForConditionFailed() override { return 1; }
};

struct Snapshot final : public A32::CodeSnapshot {
    uint32_t base = 0;  // the word holding the first instruction
    SnapshotVector<uint32_t, 16> words;
    SnapshotVector<uint8_t, 16> fetched, read;  // per word
    SnapshotVector<std::pair<uint32_t, bool>, 24> plain;  // each instruction in order, and its check
    std::vector<uint32_t> marked;  // access pcs among them
    uint32_t splitAt = ~0u;  // the marked pc the snapshot stopped before (startBlocks), which ends the block
    size_t next = 0;
    bool arm920 = false;
    bool sharedHigh = false;  // Env::sharedHigh
    bool quiet925 = false;    // Env::quiet925
    unsigned codeBoundaryShift = 0;
    bool startBlocks = false;  // cpuJitAccessPcsStartBlocks when fetched: a marked pc only ever starts the block
    uint32_t ttb = 0, firstPc = 0;
    uint8_t permissionTag = 0;
    bool thumb = false;
    uint32_t pid = 0;  // ARM920T: the FCSE PID the words were fetched under
    uint32_t codeKey = 0;  // Env::codeKey when fetched
    uint64_t tagOwner = 0;  // the tag's TtbTagSlot::owner then
    // ARM920T, fetched under a PID below 32 MB: each VA page's physical page and access then, for a check
    // at install when another PID runs and the slot isn't mapped (Env::CodeUnchanged).
    struct PageMap {
        uint32_t page, pa, access;
    };
    std::vector<PageMap> maps;
    const PageMap *MapOf(uint32_t va) const {
        for (const auto &m : maps)
            if (m.page == va >> 12) return &m;
        return nullptr;
    }
    TickModel model;

    std::uint64_t GetTicksForCode(bool thumb, A32::VAddr, std::uint32_t instruction) override {
        return model.Ticks(thumb, instruction);
    }
    std::uint64_t GetTicksForConditionFailed() override { return model.Failed(); }

    std::optional<std::uint32_t> MemoryReadCode(A32::VAddr va) override {
        const uint32_t i = (va - base) >> 2;
        if (va < base || i >= words.size()) {
            overflow = true;
            return std::nullopt;
        }
        read[i] = 1;
        if (!fetched[i]) return std::nullopt;
        return words[i];
    }

    bool PreCodeReadHook(bool thumb, A32::VAddr pc, A32::IREmitter &ir) override {
        if (pc == A32::LocationDescriptor{ir.block.Location()}.PC()) stats.NoteTranslated(pc);
        if (codeBoundaryShift && (pc >> codeBoundaryShift) != (base >> codeBoundaryShift)) {
            ir.SetTerm(IR::Term::LinkBlock{ir.current_location});
            return false;
        }
        const bool isMarked = pc == splitAt || std::find(marked.begin(), marked.end(), pc) != marked.end();
        if (!AccessPcSplit(startBlocks, isMarked && startBlocks, pc, ir)) return false;
        uint32_t word = 0;
        const bool ok = CodeReadHook(thumb, arm920, sharedHigh, quiet925, pc, ir, [&](uint32_t at, uint32_t &w) {
            while (next < plain.size() && plain[next].first != at) next++;
            if (next == plain.size()) {
                overflow = true;
                return false;
            }
            const uint32_t i = (at - base) >> 2;
            w = words[i];
            word = w;
            return plain[next].second;
        });
        if (ok) NoteAccessPc(thumb, word, isMarked, isMarked && startBlocks, pc, ir);
        return ok;
    }
};

struct Env final : public A32::UserCallbacks {
    uint64_t loopPasses = 0;
    ArmCpu *cpu = nullptr;
    bool arm926 = false;
    bool arm926Blocks = false;
    bool arm1136 = false;
    bool GuardsInstructionLines() const { return arm926Blocks || arm1136; }
    bool arm926Refetch = false, arm926RefetchInRun = false;
    bool arm926RunExits = false;
    std::unique_ptr<uint32_t[]> arm926Guard;
    std::unique_ptr<FrondArm926ReadLine[]> arm926ReadLines, arm926WriteLines;
    std::unordered_map<uint32_t, std::array<uint32_t, 8>> arm926Code;
    uint32_t arm926Line = 0;
    const uint32_t* arm926Words = nullptr;
    bool arm920 = false;
    bool fcse = false;
    bool xscaleFcse = false;  // an XScale in the JIT's FCSE mode (FrondJit::xscaleFcse)
    bool retryUnmappedEntry = false;
    // ARM920T: lineBound for the probe's single-step diagnostic mode, blocks ended at each 32-byte line.
    // Otherwise (Fast blocks) code pages are watched by physical page and 64-byte line through the lean
    // path's stores (jitCodeWrittenPa), so the guest's I-cache invalidations change nothing.
    bool lineBound = false;
    unsigned codeBoundaryShift = 0;
    std::unordered_map<uint32_t, std::vector<uint32_t>> byPa;  // Fast blocks: virtual code pages by physical page
    // How many keys of a page map fall on each hashed slot, so a store's callback skips the map's lookup for a
    // page it can't hold (most stores that come there are to page tables). Off with FROND_JIT_LOOKUP_CACHE=0.
    struct PageCount {
        std::array<uint16_t, 4096> n{};
        static uint32_t At(uint32_t page) { return (page * 0x9e3779b1u) >> 20; }
        bool Maybe(uint32_t page) const { return !LookupCacheOn() || n[At(page)]; }
        void Add(uint32_t page) { n[At(page)]++; }
        void Remove(uint32_t page) { n[At(page)]--; }
        void Clear() { n.fill(0); }
    };
    PageCount byPaCount;
    uint64_t blocks = 0, instructions = 0;
    A32::Jit *jit = nullptr;
    PageTable *pages = nullptr;
#ifdef FROND_GUEST_MEMORY_PLATFORM
    std::unique_ptr<JitFastmemArena> arena;
    bool verifyArena = false;
#endif
#if defined(FROND_GUEST_MEMORY_PLATFORM) && defined(__aarch64__)
    bool fastmemConfigured = false;
#endif
    // Filled page table entries by their page's domain (MMU_DOMAIN_NONE with the MMU off,
    // MMU_DOMAIN_UNKNOWN when the TLB didn't hold the page), each with what its TLB entry
    // allows while the domain is a client (cpuJitPageClientAccess).
    // ARM920T Fast blocks: an entry also holds the page table words its walk read (Filled::words, kWordsNone when
    // it can't be kept, 0 with the MMU off), each as a 64-byte table line (keepLines) and an offset in it, with the
    // word's value then. A PID change drops only entries below 32 MB, and a guest TLB invalidation only those whose
    // words changed (KeepPages), as a walk after it would give the rest again. The noted words are marked in the
    // CPU's code map (cpuJitWatchTableWord), so a store that changes one drops the entries whose walks read it right
    // away (KeepWordsWritten): after an invalidation the guest may change a mapping with no other one before using it.
    static constexpr uint8_t kWordsNone = 0xff;
    struct Filled {
        uint32_t page;
        uint8_t client;
        uint8_t words = kWordsNone;
        uint8_t offset[kJitPageWords] = {};
        uint16_t line[kJitPageWords] = {};
        uint32_t value[kJitPageWords] = {};
        // Word hide (HideWord): the page table entry, taken out while the first-level word its walk read is a fault
        // entry; the entry stays in its list and keep lines. Null for a live entry.
        uint8_t *hidden = nullptr;
    };
    // Two lists per domain (and one pair for an unknown domain): entries at 32 MB and up (even), below (odd).
    std::array<std::vector<Filled>, 2 * (MMU_DOMAIN_UNKNOWN + 1)> filled;
    // Per list: CheckDomain left every entry as the DACR bits in checkedBits allow, and since then no entry joined
    // the list, became writable or got a store word mask, so another check at those bits would change nothing.
    std::array<bool, 2 * (MMU_DOMAIN_UNKNOWN + 1)> domainChecked{};
    std::array<uint8_t, 2 * (MMU_DOMAIN_UNKNOWN + 1)> checkedBits{};
    // Without keepOn: pages whose entry gained (DomainGains) in order, and per list how many of them its last check
    // saw. A list checked at the same bits again only looks at the entries of later ones (CheckGained), as the rest
    // would come out unchanged. Past kGainLogMax every list is checked in full again.
    static constexpr size_t kGainLogMax = 64;
    std::vector<uint32_t> gainLog;
    std::array<uint32_t, 2 * (MMU_DOMAIN_UNKNOWN + 1)> gainSeen{};
    std::vector<uint32_t> gainCandidates;
    // Without keepOn, where each page's entry is in filled, from the first CheckGained on. FROND_JIT_GAIN_VERIFY=1
    // compares it with a walk of every list at each use and aborts on a miss.
    JitPageIndex gainAt;
    // Set when an entry was noted with no words; cleared by an invalidation that found none left.
    bool anyUnkept = false;
    // A watched table line: its host address (null when free) and physical address (pa >> 6, 64-byte aligned), a
    // copy as of the last check, how many entries' words are in it, the words marked (a bit each), the pages of the
    // entries noted with words in it (some may have left or been noted again since), and changed when the next check
    // has to look at its entries' words.
    struct KeepLine {
        const uint8_t *host = nullptr;
        uint32_t pa = 0;
        uint32_t uses = 0;
        uint16_t words = 0;
        bool changed = false;
        bool listed = false;  // in keepTouched
        alignas(16) uint8_t copy[64];
        std::vector<uint32_t> pages;
        size_t compactAt = 32;
    };
    std::vector<KeepLine> keepLines;
    std::unordered_map<uint32_t, uint16_t> keepLineAt;  // by pa >> 6
    static constexpr uint16_t kNoKeepLine = 0xffff;  // indices stop at 0xfffe
    LineCache<uint16_t, kNoKeepLine> keepLineCache;
    std::vector<uint16_t> keepFree;
    // Lines set changed since the last invalidation (TouchKeep), the only ones it compares with their copies: every
    // store to a noted word comes through KeepWordsWritten, which drops or stashes the entries that read the line,
    // so a line no one touched holds every noted word as its entries have it. FROND_JIT_KEEP_TOUCHED=0 compares every
    // line instead; FROND_JIT_KEEP_VERIFY=1 checks every entry's words at each invalidation and aborts on a miss.
    std::vector<uint16_t> keepTouched, scratchKeepTouched;
    static bool KeepEnv(const char *name, bool fallback) {
        const char *v = getenv(name);
        return v && *v ? strcmp(v, "0") != 0 : fallback;
    }
    static bool KeepTouchedOn() {
        static const bool on = KeepEnv("FROND_JIT_KEEP_TOUCHED", true);
        return on;
    }
    static bool KeepVerify() {
        static const bool on = KeepEnv("FROND_JIT_KEEP_VERIFY", false);
        return on;
    }
    void TouchKeep(uint16_t li) {
        KeepLine &l = keepLines[li];
        l.changed = true;
        if (l.listed || keepCompare || !KeepTouchedOn()) return;
        l.listed = true;
        keepTouched.push_back(li);
    }
    // With keepOn, where each page's entry is in filled: its list << 24 | its index, kNoRecord for none.
    static constexpr uint32_t kNoRecord = ~0u;
    std::vector<uint32_t> recordAt;
    std::vector<uint32_t> scratchKeepPages;
    bool keepCompare = false;  // cpuJitKeepsTables: table words are compared at each flush, never watched
    std::vector<uint32_t> scratchChanged;
    std::vector<uint32_t> unkept;  // with keepCompare, the pages Unkept was told of since the last flush
    bool keepOn = false;  // ARM920T Fast blocks without the memory cost model (its hint is cleared with the table)
    // ARM920T Fast blocks and XScale ones under the FCSE (the fork's frond_fcse_mva): the page table, store word
    // masks and filled lists are kept by MVA, so a PID change leaves every entry. Generated code reads the PID at
    // mvaPid, set before each run and at a PID write in one (the XScale's PID writes end the run).
    bool mva = false;
    uint32_t *mvaPid = nullptr;
    uint32_t Mva(uint32_t va) const { return mva && va < 0x02000000u ? va | cpuGetPid(cpu) : va; }
    uint32_t softEpoch = 0, softPid = 0, softTlb = 0;  // cpuJitSoftFlushes at the last GenChanged
    // The privilege level this JIT runs at, and the other level's Env (null until that one
    // first runs). Everything here is only used while the CPU is at this level, apart from
    // what both get: invalidations, clears, write protection and code writes.
    bool privileged = true;
    Env *other = nullptr;
    // ARM920T Fast blocks under the FCSE: blocks run at VAs, and below 32 MB the code there depends on the
    // PID, so each run's PID goes into the blocks' location as a tag (jitRun). Code pages (code, byPa) are
    // kept by MVA. pidTags is the FrondJit's tag by PID >> 25, 0 for none yet; tag the one this JIT has now.
    const uint8_t *pidTags = nullptr;
    uint8_t tag = 0;
    // Shared high code (A32::UserConfig::frond_shared_from): blocks from 32 MB up are kept under kAbsentTag for
    // every PID, and lowTag (the fork's Jit::FrondLowTagSlot) holds tag's FPSCR bits for the blocks below.
    bool sharedHigh = false;
    // ARM925T: its access callbacks map on-chip RAM pages (cpuJitSramPage), and quiet925 is set for privileged code,
    // where jitCp15QuietWord925's words do nothing.
    bool arm925 = false, quiet925 = false;
    uint32_t *lowTag = nullptr;
    // A32::UserConfig::frond_access_pc: the pc of the instruction whose access is in the callback (AbortInRun).
    const uint32_t *accessPc = nullptr;
    const uint32_t *delayPc = nullptr;  // the same, for DelayLoop on the machines that have a delay counter
    // AbortInRun ended the run with the abort taken: it goes on at rewindPc, as after a run that used its budget.
    bool abortEnded = false;
    // Ticks of the current block not yet taken from *live.ticks while HLE runs inside a memory callback.
    uint32_t hleHeld = 0;
    // PXA270 user level with TTB tags (jitSetTtbTags): Linux maps each process's code at the same VAs, so
    // each run's TTB and iWMMXt permissions (CPAR & 3) pick a tag for the blocks' location (TtbTag), and
    // code pages are kept by tag and VA page, as key tag << 20 | page (PageOf). codeKey is the current
    // tag << 20, 0 without TTB tags. A run checks the mappings of its own tag's pages only, when the TLB
    // was flushed or the TTB written since that tag's last check; the other tags' pages wait as they were.
    // Their blocks can't run before then: every TTB write flushes (mmuSetTTP). Dropping a page drops the
    // blocks at its VA under every tag, which is never wrong, only more than needed. Unwatched (ROM, flash)
    // pages under a tag that isn't running stay until an I-cache invalidation; the SL-C3000 runs no user code there.
    // A page found unmapped is suspended behind its tag's page guard instead of dropped (Linux unmaps code
    // pages at exits and execs and faults them back in at the same physical page): its blocks stay, and the
    // guard checks it again before any of them runs. Tag 0's runs aren't guarded, so tags start at 1.
    bool ttbTags = false, deferPages = false;
    uint32_t codeKey = 0;
    struct TtbTagSlot {
        uint32_t ttb = 0;
        uint8_t cpar = 0;
        bool used = false, checked = false;
        uint32_t checkedGen = 0;  // cpuJitMapGen at this tag's last mapping check
        uint64_t lastRun = 0;
        uint64_t owner = 0;  // which assignment of the tag this is, for blocks that outlive it (OwnsTag)
    };
    std::array<TtbTagSlot, kPidTags> ttbSlots{};
    uint64_t ttbOwners = 0;  // never goes back, so a reset's tags differ too
    uint64_t ttbRuns = 0;
    uint8_t lastTtbTag = 0;
    // Rehashing code keeps page addresses stable. Forget removes the entry before erasing the page.
    struct CodePage;
    std::array<std::vector<std::pair<uint32_t, CodePage *>>, kPidTags> tagPages;
    void ResetTtbTags() {
        ttbSlots = {};
        ttbRuns = 0;
        lastTtbTag = 0;
        for (auto &t : tagPages) t.clear();
    }
    static uint32_t PageOf(uint32_t key) { return key & 0xfffffu; }
    // ARM920T Fast blocks: the FrondJit's code page map for the MMU's fill watch (cpuJitSetFillWatch), with this
    // level's bit in it set for each page in code, and the watched fill count this level has taken (TakeFills).
    uint8_t *fillWatch = nullptr;
    uint8_t watchBit = 0;
    uint32_t seenFills = 0;

    // Page table entries with bit 0 set are read-only (the fork's page_table_write_protect_bit):
    // stores to them come to the callbacks. A RAM page is filled read-only and made writable
    // by its first store through Write, which marks it dirty (and the frame buffer, where it
    // overlaps) as if all of it was written. Whoever clears that dirty state write-protects the
    // page again (jitWriteProtect), and so does a code flag on any of its lines, so the
    // flag's check runs on stores. Writable entries by host page:
    std::unordered_map<uint8_t *, std::vector<uint32_t>> writable;
    // Slot stash: set for a page when any writable listing of it goes, cleared when a writable entry of it is
    // stashed. A writable page table entry is always listed, so a stashed one whose mark is still clear is listed
    // still and Unstash needn't look it up. FROND_JIT_STASH_LISTED=0 always looks it up.
    std::vector<uint8_t> unlisted;
    static bool StashListedOn() {
        static const bool on = KeepEnv("FROND_JIT_STASH_LISTED", true);
        return on;
    }
    void Unlisted(uint32_t page) {
        if (!unlisted.empty()) unlisted[page] = 1;
    }

    static uint8_t *ReadOnly(uint8_t *host) { return (uint8_t *)(uintptr_t(host) | 1); }

    // ARM920T Fast blocks (the fork's frond_write_words): a read-only entry of a RAM page holding code may also point
    // at the CPU's store word mask for its physical page (cpuJitStoreWords), and generated code then stores to the
    // words the mask leaves clear itself, as cpuJitCodePageWrite would. Set by Write once the MMU allowed a store
    // there in this mode (MapStoreWords), cleared with every change of the page's entry (SetPage) and when the
    // domain loses its write rights (CheckDomain). Null for other cores, the single-step JIT and with
    // FROND_JIT_NO_STORE_WORDS=1.
    WordTable *writeWords = nullptr;

    // XScale with the cost hint (the fork's frond_hint_write_words): a read-only entry of a plain RAM page whose 1 KB
    // subpages don't all take stores may point at a store word mask (cpuJitSubpagedStoreWords), and generated code
    // then makes a store the hint let through (a hit, or one the store thunk took and charged) to a clear word
    // itself; everything else still goes to the callbacks, which charge it. Set by Write after a store the MMU
    // allowed (MapHintWords), cleared with every change of the page's entry (SetPage), when the domain loses its
    // write rights (CheckDomain) and when a line of the host page gets a code or table flag (ProtectHost,
    // Protect), to be made again at the next store there. Masks are kept by host page and allowed subpages.
    WordTable *hintWords = nullptr;
    // With hintWords: pages whose store found every subpage writable (no mask to make), so MapHintWords skips them.
    // That holds while the entry and the domain's rights do: cleared by SetPage and CheckDomain.
    std::vector<uint8_t> hintRefused;
    std::vector<uint32_t> refusedPages;  // pages hintRefused was set on, some since cleared
    std::unordered_map<uintptr_t, std::unique_ptr<uint64_t[]>> hintMasks;
    static constexpr unsigned kMaskAllowed = 16;  // a mask's subpages that take stores, after its words
    std::unordered_map<const uint8_t *, std::vector<uint32_t>> hintPages;  // pages given a mask, by host page
    // A word newly watched on a line already flagged (cpuJitWatchTableWord): the host page's masks take it.
    void HintWordWatched(const uint8_t *host, uint32_t offset) {
        if (!hintWords || !hintPages.count(host)) return;
        const uint64_t bit = uint64_t(1) << ((offset >> 2) & 63);
        for (uint32_t allowed = 1; allowed < 16; allowed++)
            if (const auto it = hintMasks.find(uintptr_t(host) | allowed); it != hintMasks.end())
                it->second[offset >> 8] |= bit;
    }
    // A table line with walked words went dirty (MarkDirty): every store to it goes to the callbacks until the check
    // that cleans it, as a store to any of its words then counts as a mapping change (TableWordsWritten).
    void HintLineWhole(const uint8_t *host, unsigned line) {
        if (!hintWords) return;
        if (!hintPages.count(host)) return;
        for (uint32_t allowed = 1; allowed < 16; allowed++)
            if (const auto it = hintMasks.find(uintptr_t(host) | allowed); it != hintMasks.end())
                it->second[line >> 2] |= uint64_t(0xffff) << ((line & 3) * 16);
    }
    void DropHintWords(const uint8_t *host) {
        const auto it = hintPages.find(host);
        if (it == hintPages.end()) return;
        for (uint32_t page : it->second) (*hintWords)[page] = nullptr;
        hintPages.erase(it);
    }

#ifdef __aarch64__
    // arm64 generated code reads these instead (the fork's frond_read_page_table and frond_write_page_table):
    // the host page less the guest page for loads, and for stores where the entry is writable, null otherwise.
    PageTable *readPages = nullptr, *writePages = nullptr;
#endif
    // Every page table entry is set here, which keeps the split tables and the arena in step.
    void SetPage(uint32_t page, uint8_t *entry) {
        // A new fill with no record yet: NoteFilled marks its list straight after.
        const bool fresh = keepOn && !(*pages)[page] && (recordAt.empty() || recordAt[page] == kNoRecord);
        (*pages)[page] = entry;
        if (entry && page >> 8 < wordHides.size()) NoteLive(page);
        if (entry && !(uintptr_t(entry) & 1) && !fresh) DomainGains(page);
        if (writeWords) (*writeWords)[page] = nullptr;
        if (hintWords) {
            (*hintWords)[page] = nullptr;
            hintRefused[page] = 0;
        }
#ifdef __aarch64__
        const uintptr_t host = uintptr_t(entry) & ~uintptr_t(1), offset = uintptr_t(page) << 12;
        (*readPages)[page] = entry ? (uint8_t *)(host - offset) : nullptr;
        (*writePages)[page] = entry && !(uintptr_t(entry) & 1) ? (uint8_t *)(host - offset) : nullptr;
#endif
#ifdef FROND_GUEST_MEMORY_PLATFORM
        if (arena) {
            arena->setPage(page, entry);
            CheckArena();
        }
#endif
    }

#ifdef FROND_GUEST_MEMORY_PLATFORM
    void CheckArena() {
#ifdef __aarch64__
        if (fastmemConfigured && !arena->base()) jit->FrondDisableFastmem();
#endif
    }

    void VerifyArena() const {
        if (!arena || !arena->base()) return;
        size_t checked = 0;
        for (const auto& list : filled) {
            for (const Filled f : list) {
                if (arena->verifyPage(f.page, (*pages)[f.page], checked)) continue;
                fprintf(stderr, "jit: fastmem shadow mismatch at %08x, privileged %d\n", f.page << 12, privileged);
                abort();
            }
        }
        if (!arena->verifyCount(checked)) {
            fprintf(stderr, "jit: fastmem shadow page count mismatch, privileged %d\n", privileged);
            abort();
        }
    }
#endif

    void ProtectHost(uint8_t *host) {
        if (hintWords) DropHintWords(host);
        const auto it = writable.find(host);
        if (it == writable.end()) return;
        for (uint32_t page : it->second) {
            Unlisted(page);
            if ((*pages)[page] == host) SetPage(page, ReadOnly(host));
        }
        stats.writeProtects++;
        writable.erase(it);
    }

    void Protect(const uint8_t *host, uint32_t size) {
        if (hintWords)
            for (auto it = hintPages.begin(); it != hintPages.end();) {
                if (it->first + 0x1000 > host && it->first < host + size) {
                    for (uint32_t page : it->second) (*hintWords)[page] = nullptr;
                    it = hintPages.erase(it);
                } else {
                    ++it;
                }
            }
        for (auto it = writable.begin(); it != writable.end();) {
            if (it->first + 0x1000 > host && it->first < host + size) {
                for (uint32_t page : it->second) {
                    Unlisted(page);
                    if ((*pages)[page] == it->first) SetPage(page, ReadOnly(it->first));
                }
                stats.writeProtects++;
                it = writable.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Each virtual page dynarmic has read code from, with the physical page it came from
    // and its host page. Each 64-byte RAM line code is read from is flagged, and the first
    // write to one comes back through CodeWritten and drops the code of every virtual page
    // on that host page. Lines keep code and data apart on pages that hold both, like the
    // vector page. ROM only changes from the host side, which
    // clears everything. Pages that are neither (host null) can't be watched, so the
    // guest's I-cache invalidations drop them instead.
    // Dynarmic keeps blocks by PC and CPSR state, not permissions, so each code page also
    // has its domain and AP (access). When the domains, S or R change, the code of every
    // page that can't be fetched now is dropped, and fetching it again takes the prefetch
    // abort. Each Env only runs at its own privilege, so that isn't part of the context.
    struct TableLine;
    struct CodePage {
        uint32_t pa;  // physical page, or ~0u when the page tables had no mapping
        uint8_t *host;
        uint8_t *lines;  // RAM code flags for the page, null for ROM and unwatched pages
        uint32_t access;
        bool arm710Rom = false;
        bool trackable = true;
        bool suspended = false;  // kept behind its PID tag's page guard
        bool stale = false;  // suspended, and its blocks from before were read from another physical page
        bool noted = false;  // suspended, and code was noted from it since: blocks at its MVA may be live
        // Suspended by a check that found its table entry a fault (Park): listed in parkedAt under that word and,
        // when warm, in parkedSlot, with the walk that mapped it before (parkWalk). parkGen tells its current
        // listing from older ones.
        bool parked = false;
        uint8_t warm = 0;  // visits of its PID it is still resumed for at the PID's return (kWarmVisits)
        uint32_t parkPa = 0, parkGen = 0;
        // Parked by CheckHidden's gate (GateHidden) under the DACR then: its restore resumes it only under that DACR.
        bool parkGated = false;
        uint32_t parkDacr = 0;
        MmuCodeWalkMemo parkWalk{};
        MmuCodeWalkMemo walk{};  // the last mapping check's table words (CodePa)
        uint32_t watched = 0;  // walk.walks when its table words were last watched
        uint32_t stamp = 0;  // the watched mapping check that last took it
        bool rechecking = false;  // in recheck
        // Suspended by the slot HLE's clear (GateSlot), listed in its 4 MB block's gate under gateGen, and still in
        // its table lines' page lists, so the restore can resume it with no walk.
        bool gated = false;
        uint32_t gateGen = 0;
        bool mvaCode = false;  // FCSE: code was read from it at its MVA (a VA from 32 MB up), so blocks there may be live
        std::array<TableLine *, 10> walkLines{};  // the line of each of walk's words, once watched
    };
    std::unordered_map<uint32_t, uint32_t> accessPages;  // code pages by access
    uint64_t permContext = ~0ull;
    std::unordered_map<uint32_t, CodePage> code;
    // XScale without the FCSE or TTB tags: the table words the last full check of the mappings went by, once each.
    // While they and the TTB are the same and mapVersion hasn't moved (a page came, went or was walked again), only
    // pages with another mapping in a live TLB entry and loose ones can check differently. No page is suspended here.
    struct MapSummary {
        bool set = false;
        uint32_t version = 0, ttb = 0;
        std::vector<std::pair<const uint8_t *, uint32_t>> words;
        std::vector<MmuPageMapping> pages;  // the pages the words vouch for
        std::vector<uint32_t> loose;  // pages whose walk doesn't give their mapping, checked every time
        std::vector<uint32_t> other;
    } summary;
    uint32_t mapVersion = 0;
    // A direct-mapped cache of code's lookups (FindCode), by key. code's nodes stay put until erased, so an entry
    // stays right until its key leaves code (Forget) or code is cleared. FROND_JIT_LOOKUP_CACHE=0 turns it off.
    struct CodeSlot {
        uint32_t page = ~0u;
        CodePage *c = nullptr;
    };
    std::array<CodeSlot, 2048> codeCache{};
    CodeSlot &CodeCacheAt(uint32_t page) { return codeCache[(page * 0x9e3779b1u) >> 21]; }
    CodePage *FindCode(uint32_t page) {
        CodeSlot &s = CodeCacheAt(page);
        if (s.page == page) return s.c;
        const auto it = code.find(page);
        if (it == code.end()) return nullptr;
        if (LookupCacheOn()) s = {page, &it->second};
        return &it->second;
    }
    std::unordered_map<uint8_t *, std::vector<uint32_t>> byHost;
    std::vector<uint32_t> unwatched;
    uint32_t mapGen = 0, profileTtb = ~0u;
    // Suspended FCSE code stays guarded under its PID tag until an entry or compile tries to use it. With TTB
    // tags the guard covers Linux's user code and libraries below 0x60000000 instead (ttbGuardEnd), allocated
    // zeroed and untouched until a page is suspended.
    static constexpr uint32_t pidGuardEnd = 0x02000000, ttbGuardEnd = 0x60000000;
    uint32_t guardEnd = pidGuardEnd;
    uint32_t guardPages = guardEnd >> 12;
    std::vector<uint8_t> guard;
    struct FreeGuard {
        void operator()(uint8_t *p) const { free(p); }
    };
    std::unique_ptr<uint8_t[], FreeGuard> ttbGuard;
    uint8_t *guardBase = nullptr;  // guard's or ttbGuard's bytes, null without a guard
    uint32_t guardExitPage = ~0u;
    bool lateCharged = false;  // the last run wrote the late charge log (cpuLateEnterRun)
    bool saLate = false;       // StrongARM late charges (cpuSa1100SetLate): data accesses and fetch lines logged
    std::vector<uint32_t> scratchMoved, scratchFilled, scratchFillMoved;
    // ARM920T Fast blocks: a copy of each 64-byte line of page table words the code pages' walk memos read,
    // with the pages that read it, so a mapping check compares the lines touched since the last one and walks
    // only the pages of lines that changed, and the pages in recheck: new ones, suspended ones with code newly
    // noted, and those whose walk couldn't be remembered or was answered by a live TLB entry. A TTB change
    // checks everything. A line's pages may include pages that left or no longer read it; they go when it
    // changes, as do suspended pages with no code noted, and lines with no pages left go every kSweepChecks checks.
    // A page walked outside a check (RevalidateGuard, NoteSuspended) against words other than a line's copy marks the
    // line dirty, so the next check takes its pages even if the words are back as copied by then.
    struct TableLine {
        const uint8_t *host;
        uint32_t pa;  // pa >> 6
        bool dirty = false;
        bool touched = false;  // in touchedLines
        uint16_t words = 0;  // the words walks read, a bit per word; only these count as a change
        uint16_t hidden = 0;  // words HideCodeAt left cleared, a bit per word; CheckHidden owes their pages a check
        uint8_t copy[64];
        std::vector<uint32_t> pages;
        // Whether a word walks read differs from the copy.
        bool Moved() const {
            if (std::memcmp(host, copy, sizeof(copy)) == 0) return false;
            for (uint32_t m = words & ~hidden; m; m &= m - 1) {
                const unsigned at = unsigned(__builtin_ctz(m)) * 4;
                if (std::memcmp(host + at, copy + at, 4)) return true;
            }
            return false;
        }
    };
    static constexpr uint32_t kSweepChecks = 4096;
    bool arm7100 = false;
    bool watchTables = false, checking = false, tablesWritten = false;
    uint32_t checkedTtb = ~0u, checkStamp = 0;
    std::vector<std::unique_ptr<TableLine>> tableLines;
    FrondJit *owner = nullptr;  // the JIT this level belongs to
    // Store word masks follow a line's dirty state (HintLineWhole, HintTableWords).
    void MarkDirty(TableLine &l) {
        if (l.dirty) return;
        l.dirty = true;
        jitPrvTableLineDirty(owner, l.host, l.pa << 6);
    }
    std::unordered_map<uint32_t, TableLine *> tableLineAt;  // by pa >> 6
    LineCache<TableLine *, nullptr> tableLineCache;
    // Lines (pa >> 6) touched since the last watched check by a store to a walked word, a walk off the copy or a
    // newly watched word (WatchWalk): the only lines that can differ from their copies, as every store to a walked
    // word comes through TableWordsWritten (the words are marked in the CPU's code map).
    std::vector<uint32_t> touchedLines, scratchTouched;
    void Touch(TableLine &l) {
        if (l.touched) return;
        l.touched = true;
        touchedLines.push_back(l.pa);
    }
    std::vector<uint32_t> recheck, scratchRecheck, scratchCheck;
    // ARM920T Fast blocks: suspended pages unmapped by a fault entry, by that table word (physical address) and by
    // slot, each with its parkGen (CodePage::parked). WinCE clears a process's
    // first-level entries when it switches away, and its abort handler stores them back when something touches the
    // slot again. A page is resumed by that store when its PID is running (ParkedFilled), or else when its PID runs
    // again with the entry back as it was (ResumeSlot), so its blocks don't stop at the guard on each switch.
    // Listings whose page left, resumed otherwise or was parked again are skipped.
    // Only warm pages are resumed that way: pages whose blocks ran at their guard in one of the PID's last
    // kWarmVisits visits. Each resume without a guard exit uses up a visit, as nothing tells whether the blocks
    // ran then; a cold page would otherwise be resumed and suspended again on every switch.
    static constexpr uint8_t kWarmVisits = 16;
    using Parked = std::pair<uint32_t, uint32_t>;  // page, parkGen
    // Lists that empty stay in the map with their storage for the next park there; parkedLists counts the
    // non-empty ones.
    std::unordered_map<uint32_t, std::vector<Parked>> parkedAt;
    uint32_t parkedLists = 0;
    // A direct-mapped cache of parkedAt's lists by word: the map's nodes stay put until parkedAt.clear(), which
    // empties it too.
    struct ParkedSlot {
        uint32_t at = ~0u;
        std::vector<Parked> *list = nullptr;
    };
    std::array<ParkedSlot, 512> parkedCache{};
    std::vector<Parked> *ParkedList(uint32_t at, bool make) {
        ParkedSlot &s = parkedCache[((at >> 2) * 0x9e3779b1u) >> 23];
        if (s.at == at) return s.list;
        std::vector<Parked> *list;
        if (make) {
            list = &parkedAt[at];
        } else {
            const auto it = parkedAt.find(at);
            if (it == parkedAt.end()) return nullptr;
            list = &it->second;
        }
        s = {at, list};
        return list;
    }
    std::array<std::vector<Parked>, 128> parkedSlot;
    uint32_t parkGen = 0, lastSlot = ~0u;
    std::vector<std::pair<uint32_t, uint32_t>> scratchFills;
    std::vector<uint32_t> scratchGate;

    // The page dynarmic keeps code by (the run's VA) for a code page here (an MVA), and the code page of a VA.
    // An MVA page past 32 MB whose PID has a tag may also have blocks at its VA below 32 MB under that tag.
    template <typename F>
    void PcPages(uint32_t page, F f) const {
        f(page);
        if (fcse && page >= 0x2000 && pidTags[page >> 13]) f(page & 0x1fff);
    }
    uint32_t CodePageOf(uint32_t va) const { return (fcse ? cpuJitCodeMva(cpu, va) : va) >> 12; }

    uint32_t CodePa(uint32_t page, uint32_t &access) {
        uint32_t pa;
        return cpuJitCodePa(cpu, page << 12, &pa, &access) ? pa >> 12 : ~0u;
    }
    // The same for a noted page, through its walk memo: most flushes leave the tables a page uses alone.
    // With the table lines watched, a new walk's lines are copied, and a page the memo can't vouch for until
    // the next check goes to recheck.
    uint32_t CodePa(uint32_t page, CodePage &c, uint32_t &access) {
        uint32_t pa;
        const uint32_t walks = c.walk.walks;
        const uint32_t r = cpuJitCodePaMemo(cpu, page << 12, &pa, &access, &c.walk) ? pa >> 12 : ~0u;
        if (c.walk.walks != walks) mapVersion++;
        if (fcse && !arm920)
            c.trackable = r != ~0u && (access == MMU_ACCESS_ANY || c.walk.tlb || c.walk.n);
        if (watchTables) {
            if (c.walk.walks != c.watched) WatchWalk(page, c);
            if (c.walk.tlb || !c.walk.n) {
                Recheck(page, c);
            } else if (!checking) {
                for (uint8_t i = 0; i < c.walk.n; i++) {
                    uint32_t v;
                    std::memcpy(&v, c.walkLines[i]->copy + (c.walk.pa[i] & 60), 4);
                    if (v != c.walk.value[i]) {
                        MarkDirty(*c.walkLines[i]);
                        Touch(*c.walkLines[i]);
                    }
                }
            }
        }
        return r;
    }

    void Recheck(uint32_t page, CodePage &c) {
        if (c.rechecking) return;
        c.rechecking = true;
        recheck.push_back(page);
    }

    // The memo's words are in RAM or ROM host pages (cpuPrvTableWord), so a word's whole 64-byte line is too.
    void WatchWalk(uint32_t page, CodePage &c) {
        c.watched = c.walk.walks;
        for (uint8_t i = 0; i < c.walk.n; i++) {
            const uint32_t key = c.walk.pa[i] >> 6;
            TableLine *lp = tableLineCache.Find(tableLineAt, key);
            if (!lp) {
                auto [at, added] = tableLineAt.try_emplace(key, nullptr);
                if (added) {
                    TableLine &l = *tableLines.emplace_back(std::make_unique<TableLine>());
                    l.host = c.walk.word[i] - (c.walk.pa[i] & 63);
                    l.pa = key;
                    std::memcpy(l.copy, l.host, 64);
                    at->second = &l;
                }
                lp = at->second;
            }
            TableLine &l = *lp;
            c.walkLines[i] = &l;
            const unsigned word = (c.walk.pa[i] & 63) >> 2;
            if (!(l.words & (1u << word))) {
                // No page read this word before, so its copy only has to hold what this walk read. A walk a live
                // TLB entry answered may hold an older word than the table's; the next check takes the line then.
                // Outside a check, translated code may still store to a newly marked page through its page table
                // until its next run starts (CheckGen), so the next check, which comes after that, takes the line.
                l.words |= uint16_t(1u << word);
                if (!checking || std::memcmp(l.host + word * 4, &c.walk.value[i], 4)) Touch(l);
                std::memcpy(l.copy + word * 4, &c.walk.value[i], 4);
                cpuJitWatchTableWord(cpu, (l.pa << 6) | (word << 2));
            }
            if (std::find(l.pages.begin(), l.pages.end(), page) == l.pages.end()) l.pages.push_back(page);
        }
    }

    // A line with pages left may be in their walkLines (WatchWalk), so only empty ones go.
    void SweepTableLines() {
        std::erase_if(tableLines, [&](std::unique_ptr<TableLine> &l) {
            std::erase_if(l->pages, [&](uint32_t page) {
                const auto c = code.find(page);
                return c == code.end() || !WalkUses(c->second, l->pa);
            });
            if (!l->pages.empty()) return false;
            tableLineAt.erase(l->pa);
            tableLineCache.Erase(l->pa);
            return true;
        });
        stats.tableLines = std::max<uint64_t>(stats.tableLines, tableLines.size());
    }

    // Whether the page's walk memo read a word in line (pa >> 6).
    static bool WalkUses(const CodePage &c, uint32_t line) {
        for (uint8_t i = 0; i < c.walk.n; i++)
            if (c.walk.pa[i] >> 6 == line) return true;
        return false;
    }

    void NoteCode(uint32_t va) { NoteCodeAt(CodePageOf(va) | codeKey, va & 0xfffu, fcse && va >= 0x02000000u); }

    // va: an address in the code page (an MVA page on the ARM920T) at the code's offset. page: the code
    // page's key (with TTB tags, the tag above the page).
    void NoteCodeAt(uint32_t page, uint32_t va, bool atMva = false) {
        // Code read at a slot's MVA while words of the slot are hidden: settle them as the slot's PID return would,
        // and stop the run after this block for the mapping check.
        if (atMva) {
            const uint32_t slot = (PageOf(page) >> 13) & 127;
            if (!codeHiddenAt[slot].empty() && CheckHidden(slot) && inRun) jit->HaltExecution(kCold);
        }
        auto it = code.find(page);
        if (it == code.end()) it = NotePage(page);
        else if (it->second.suspended) it = NoteSuspended(it, page);
        if (atMva) {
            it->second.mvaCode = true;
            mvaCodeSlot[(PageOf(page) >> 13) & 127] = 1;
        }
        // A suspended page with code noted is checked again at flushes, the next one included.
        if (it->second.suspended && !it->second.noted) {
            it->second.noted = true;
            if (watchTables) Recheck(page, it->second);
        }
        // Fast blocks: the CPU keeps the 64-byte lines by physical page; a store to one drops the page's code.
        if (arm920 && !lineBound && it->second.host) cpuJitNoteArm920Code(cpu, (it->second.pa << 12) | (va & 0xfffu));
        uint8_t *lines = it->second.lines;
        if (lines && !(lines[(va & 0xfffu) >> 6] & 1)) {
            // The flags are the CPU's, so both privilege levels' direct stores to the page
            // have to come back through the callbacks.
            lines[(va & 0xfffu) >> 6] |= 1;
            ProtectHost(it->second.host);
            if (other) other->ProtectHost(it->second.host);
        }
    }

    std::unordered_map<uint32_t, CodePage>::iterator NotePage(uint32_t page) {
        uint32_t access;
        const uint32_t pa = CodePa(PageOf(page), access);
        if (saLate && pa != ~0u) cpuSa1100LateJitFetchMap(cpu, PageOf(page) << 12, pa << 12, privileged);
        return NotePage(page, pa, access);
    }

    std::unordered_map<uint32_t, CodePage>::iterator NotePage(uint32_t page, uint32_t pa, uint32_t access) {
        uint8_t *lines = nullptr;
        bool rom = false;
        uint8_t *host = pa == ~0u ? nullptr : cpuJitWatchCode(cpu, pa << 12, &lines, rom);
        const auto [it, added] = code.emplace(page, CodePage{pa, host, lines, access, rom && arm7100});
        codeWordsSet = false;
        if (ttbTags && added) tagPages[page >> 20].emplace_back(page, &it->second);
        mapVersion++;
        if (fillWatch) fillWatch[PageOf(page)] |= watchBit;
        accessPages[access]++;
        stats.codePages++;
        if (watchTables) Recheck(page, it->second);
        if (fcse && !arm920 && pa != ~0u) {
            uint32_t currentAccess;
            CodePa(PageOf(page), it->second, currentAccess);
        }
        if (arm920 && !lineBound && host) {
            // A newly watched RAM page may have dropped the lean TLB; empty the page table now, as code
            // can run straight on after this compile. The probe's single-step mode (lineBound) has no lean
            // path, so its pages are watched by host page like the other cores'.
            const auto [at, added] = byPa.try_emplace(pa);
            if (added) byPaCount.Add(pa);
            at->second.push_back(page);
            CheckGen();
        } else if (host) {
            byHost[host].push_back(page);
        } else {
            stats.unwatched++;
            unwatched.push_back(page);
        }
        return it;
    }

    // An uncached XScale translation must have table words we can watch for edits.
    bool TrackableCode(uint32_t mva) {
        if (!fcse || arm920) return true;
        const uint32_t page = mva >> 12;
        auto it = code.find(page);
        if (it == code.end()) it = NotePage(page);
        return it->second.pa != ~0u && it->second.trackable;
    }

    // New code from a suspended page (from 32 MB up, or another PID's below): if the page is mapped to
    // another physical page now, it's watched there, and the blocks from before (which can't run until
    // RevalidateGuard) are marked stale so the guard drops them.
    std::unordered_map<uint32_t, CodePage>::iterator NoteSuspended(std::unordered_map<uint32_t, CodePage>::iterator it,
                                                                   uint32_t page) {
        uint32_t access;
        const uint32_t pa = CodePa(PageOf(page), it->second, access);
        if (pa == ~0u || (pa == it->second.pa && access == it->second.access)) return it;
        const bool mvaCode = it->second.mvaCode;
        Forget(page, false);
        it = NotePage(page);
        it->second.suspended = it->second.stale = true;
        it->second.mvaCode = mvaCode;
        return it;
    }

    void Drop(uint32_t page) {
        PcPages(PageOf(page), [&](uint32_t p) { jit->InvalidateCacheRange(p << 12, 4096); });
        Forget(page);
    }

    // Forgets a code page that holds no code now, so the next compile from it watches it again.
    void Forget(uint32_t page, bool clearGuard = true) {
        const auto it = code.find(page);
        if (it == code.end()) return;
        if (clearGuard && it->second.suspended) PageGuard(page) = 0;
        const auto n = accessPages.find(it->second.access);
        if (!--n->second) accessPages.erase(n);
        if (fillWatch) fillWatch[PageOf(page)] &= ~watchBit;
        if (ttbTags) {
            auto &pages = tagPages[page >> 20];
            const auto pos = std::find_if(pages.rbegin(), pages.rend(), [page](auto &item) { return item.first == page; });
            *pos = pages.back();
            pages.pop_back();
        }
        mapVersion++;
        // A page ever gated may still be listed (a resume elsewhere leaves its entry), so it leaves its gate here.
        if (it->second.gateGen)
            std::erase_if(gates[page >> 10].pages, [&](const GatePage &g) { return g.c == &it->second; });
        if (CodeSlot &s = CodeCacheAt(page); s.page == page) s = {};
        codeWordsSet = false;
        code.erase(it);
    }

    // Drops the code of pages that can't be fetched with the current domains, S and R. Only a
    // change of those can make a page unfetchable without a TLB flush.
    void CheckFetch() {
        const uint64_t context = cpuJitPermContext(cpu);
        if (context == permContext) return;
        permContext = context;
        std::vector<uint32_t> lost;
        for (const auto &[access, n] : accessPages)
            if (!cpuJitAccessReadable(cpu, access)) lost.push_back(access);
        if (lost.empty()) return;
        std::vector<uint32_t> drop;
        for (const auto &[page, c] : code)
            if (std::find(lost.begin(), lost.end(), c.access) != lost.end()) drop.push_back(page);
        for (uint32_t page : drop) {
            stats.fetchDropped++;
            Drop(page);
        }
    }

    // A store to [offset, offset + size) of a watched code page (by physical page for Fast blocks on the
    // ARM920T, by host page otherwise): drops only the blocks whose code it overlaps, in each virtual page
    // mapped there. True if it dropped any. The page's line flags are worked out again from the code left
    // (CodeLines) before the next run.
    bool RangeWritten(const std::vector<uint32_t> &pages, uint32_t offset, uint32_t size, bool byPhysical,
                      uint32_t key, uint8_t *host) {
        bool dropped = false;
        for (uint32_t page : pages) {
            const auto c = code.find(page);
            if (c == code.end() || (byPhysical ? c->second.pa != key : c->second.host != host)) continue;
            PcPages(PageOf(page), [&](uint32_t p) {
                const uint32_t va = (p << 12) | offset;
                if (!jit->HasCodeIn(va, size)) return;
                stats.pagesWritten++;
                if (stats.on) stats.writtenPage[p]++, stats.writtenAt[va]++;
                jit->InvalidateCacheRange(va, size);
                dropped = true;
            });
        }
        if (!dropped) stats.writesMissed++;
        return dropped;
    }

    // known: this level holds code from the page. True if the store dropped any.
    bool CodeWrittenPa(uint32_t pa, uint32_t offset, uint32_t size, const void *data) {
        if (!hleMarks.empty() && hleMarkCount.Maybe(pa)) HleWritten(pa, offset, size);
        if (watchTables) TableWordsWritten(pa, offset, size, data);
        if (!keepLineAt.empty()) KeepWordsWritten(pa, offset, size, data);
        if (!byPaCount.Maybe(pa)) return false;
        const auto it = byPa.find(pa);
        return it != byPa.end() && RangeWritten(it->second, offset, size, true, pa, nullptr);
    }

    bool CodeWritten(uint8_t *host, uint32_t offset, uint32_t size, bool &known) {
        const auto it = byHost.find(host);
        if (it == byHost.end()) return false;
        known = true;
        return RangeWritten(it->second, offset, size, false, 0, host);
    }

    // ORs into words (16) the 4-byte words of the page that this level's live blocks hold code from, with
    // any requested invalidation done first. Not while running.
    void CodeWords(const std::vector<uint32_t> &pages, bool byPhysical, uint32_t key, uint8_t *host, uint64_t *words) {
        for (uint32_t page : pages) {
            const auto c = code.find(page);
            if (c == code.end() || (byPhysical ? c->second.pa != key : c->second.host != host)) continue;
            PcPages(PageOf(page), [&](uint32_t p) { jit->CodeWords(p << 12, words); });
        }
    }
    void CodeWordsPa(uint32_t pa, uint64_t *words) {
        if (const auto it = byPa.find(pa); it != byPa.end()) CodeWords(it->second, true, pa, nullptr, words);
        TableWordsPa(pa, words);
    }
    // The words but the code's: table words walks read, kept entries' words and the slot HLE's routine words.
    // Safe in a run (no Dynarmic call).
    void TableWordsPa(uint32_t pa, uint64_t *words) {
        for (const auto &l : tableLines)
            if (l->pa >> 6 == pa) words[(l->pa & 63) >> 2] |= uint64_t(l->words) << ((l->pa & 3) * 16);
        KeepWordsPa(pa, words);
        if (const auto it = hleMarks.find(pa); it != hleMarks.end())
            for (unsigned i = 0; i < 16; i++) words[i] |= it->second[i];
    }

    // A store to [offset, offset + size) of physical page pa hit a word marked in the CPU's code map: the table
    // lines there with words walks read are dirty, for the next mapping check. data is what an aligned word
    // store puts there, with the old word still in place (null if not known). Such a store that keeps the
    // word, or puts an entry where a fault one was (WinCE maps a slot back that way), moves no code page's
    // mapping: a page whose walk reads a fault entry there was dropped or suspended by the check after the
    // store that put it there, and RevalidateGuard and NoteSuspended walk it again. A fill through the new entry
    // (TakeFills) is for such a page too, or for code compiled from it since, which has that mapping.
    void TableWordsWritten(uint32_t pa, uint32_t offset, uint32_t size, const void *data) {
        std::vector<std::pair<uint32_t, uint32_t>> &filled = scratchFills;
        filled.clear();
        for (uint32_t line = offset >> 6; line <= (offset + size - 1) >> 6; line++) {
            TableLine *const lp = tableLineCache.Find(tableLineAt, (pa << 6) | line);
            if (!lp || !lp->words) continue;
            TableLine &l = *lp;
            if (data && size == 4 && !(offset & 3) && !l.dirty) {
                if (!(l.words & (1u << ((offset & 63) >> 2)))) continue;
                uint32_t old, now;
                std::memcpy(&old, l.host + (offset & 63), 4);
                std::memcpy(&now, data, 4);
                if (old == now) continue;
                if (!(old & 3)) {
                    stats.tableFaultFills++;
                    // A word HideCodeAt left put back as the copy holds it changes nothing a check would see.
                    uint32_t was;
                    std::memcpy(&was, l.copy + (offset & 63), 4);
                    if (parkedLists) filled.emplace_back((pa << 12) | offset, now);
                    const uint16_t bit = uint16_t(1u << ((offset & 63) >> 2));
                    if (was == now && WordHideOn() && cpuJitWordHide(cpu)) {
                        stats.codeHideBacks++;
                        continue;
                    }
                    // A hidden word put back as another one: its pages weren't suspended at the clear, so this
                    // is a mapping change like any other store.
                    if (!(l.hidden & bit)) {
                        Touch(l);
                        continue;
                    }
                    l.hidden &= uint16_t(~bit);
                    MarkDirty(l);
                    Touch(l);
                    tablesWritten = true;
                    continue;
                }
                if (!(now & 3) && HideCodeAt(l, (pa << 12) | offset, old)) continue;
            } else if (data && size == 4 && !(offset & 3) && (l.words & (1u << ((offset & 63) >> 2)))) {
                // A dirty line: the check that comes still leaves the word's pages to CheckHidden.
                uint32_t old, now;
                std::memcpy(&old, l.host + (offset & 63), 4);
                std::memcpy(&now, data, 4);
                // A check HideCodeAt makes on the way brings the line up to date.
                if ((old & 3) && !(now & 3) && HideCodeAt(l, (pa << 12) | offset, old) && !l.dirty) continue;
            }
            MarkDirty(l);
            Touch(l);
            tablesWritten = true;
        }
        for (const auto &[at, now] : filled) ParkedFilled(at, now);
    }
    // TableWordsPa for store word masks: dirty lines whole.
    void HintTableWords(uint32_t pa, uint64_t *words) {
        TableWordsPa(pa, words);
        for (const auto &l : tableLines)
            if (l->pa >> 6 == pa && l->dirty) words[(l->pa & 63) >> 2] |= uint64_t(0xffff) << ((l->pa & 3) * 16);
    }
    void CodeWordsHost(uint8_t *host, uint64_t *words) {
        if (const auto it = byHost.find(host); it != byHost.end()) CodeWords(it->second, false, 0, host, words);
    }

    // The page holds no code at either level any more: forget it, so a compile from it watches it again.
    void ForgetPa(uint32_t pa) {
        const auto it = byPa.find(pa);
        if (it == byPa.end()) return;
        for (uint32_t page : it->second)
            if (const auto c = code.find(page); c != code.end() && c->second.pa == pa) Forget(page);
        byPa.erase(it);
        byPaCount.Remove(pa);
    }
    void ForgetHost(uint8_t *host) {
        const auto it = byHost.find(host);
        if (it == byHost.end()) return;
        for (uint32_t page : it->second)
            if (const auto c = code.find(page); c != code.end() && c->second.host == host) Forget(page);
        byHost.erase(it);
    }

    // XScale with word hide (cpuSetJitWordHide): CheckPage suspends and parks the running slot's unmapped pages as on
    // the ARM920T. FROND_JIT_XSCALE_RUN_SUSPEND=0 drops them instead.
    static bool XscaleRunSuspendOn() {
        static const bool on = KeepEnv("FROND_JIT_XSCALE_RUN_SUSPEND", true);
        return on;
    }

    // One page's mapping check: a page whose mapping moved is listed in moved, to be dropped. ARM920T Fast
    // blocks: a page of another PID's slot (with a tag), or of the running PID's slot now unmapped, is suspended
    // instead, dropping only blocks run at its MVA, which any PID can reach. Suspended pages wait at their guard;
    // one with code noted since (compiled at its MVA, by another PID or the owner on a guarded page) drops the
    // blocks at its MVA again when it moves. Unmapped ones are parked (Park).
    void CheckPage(uint32_t page, CodePage &c, std::vector<uint32_t> &moved) {
        if (c.arm710Rom) return;  // Its live mapping is checked at entry to each block.
        stats.mapPagesChecked++;
        uint32_t access;
        // ARM920T and XScale under the FCSE: the walk that gave the page its mapping, for Park.
        const bool runSuspend = arm920 || (xscaleFcse && cpuJitWordHide(cpu) && XscaleRunSuspendOn());
        const bool parkable =
            runSuspend && fcse && !lineBound && !c.suspended && c.walk.n && c.walk.n != 0xff;
        MmuCodeWalkMemo before;
        if (parkable) before = c.walk;
        const uint32_t pa = CodePa(PageOf(page), c, access);
        const bool same = pa == c.pa && access == c.access;
        if (!c.trackable && pa != ~0u) {
            moved.push_back(page);
            return;
        }
        if (ttbTags) {
            // Unmapped: suspended (or left so). Back as it was: its blocks run again. Elsewhere, or stale (blocks
            // from another physical page, NoteSuspended): dropped.
            if (c.suspended && same && !c.stale) Resume(page, c);
            else if (pa == ~0u && (c.suspended || TtbSuspend(page, c))) return;
            else if (!same || c.stale) moved.push_back(page);
            return;
        }
        if (same) return;
        if (c.suspended) {
            c.noted = false;
            if (jit->HasCodeIn(page << 12, 4096)) {
                stats.suspendedMvaDrops++;
                jit->InvalidateCacheRange(page << 12, 4096);
            }
            return;
        }
        // ARM920T and XScale: a page of the running PID's slot whose entry is now a fault is suspended too, as WinCE
        // clears a slot's entries before it switches away (CE 4.2 often puts them back only after it switches back);
        // its guard is on for the running tag at once.
        const uint32_t slot = page >> 13;
        const bool away = slot != cpuGetPid(cpu) >> 25;
        if (fcse && !lineBound && slot && pidTags[slot] && (away || (runSuspend && pa == ~0u))) {
            stats.suspends++;
            Suspend(page, c);
            c.noted = false;
            if (c.mvaCode && jit->HasCodeIn(page << 12, 4096)) jit->InvalidateCacheRange(page << 12, 4096);
            if (parkable && pa == ~0u) Park(page, c, before);
            return;
        }
        moved.push_back(page);
    }

    // The ARM710A enters one block in one page after checking the guest TLB and fetch permission.
    // A flush can leave its ROM blocks cached. Check the physical page and access before reusing one.
    bool Arm710RomChanged(uint32_t va) {
        const uint32_t page = va >> 12;
        const auto it = code.find(page);
        if (it == code.end() || !it->second.arm710Rom) return false;
        uint32_t access;
        const uint32_t pa = CodePa(page, access);
        return pa != it->second.pa || access != it->second.access;
    }

    void CheckArm710RomEntry(uint32_t va) {
        if (!Arm710RomChanged(va)) return;
        stats.mapChanged++;
        Drop(va >> 12);
    }

    // keepCompare: the table words each code page's walk read, so a check only walks the pages of words that changed.
    // Set again by a full check once the code pages change. looseCode: pages with no walk to go by.
    struct CodeWord {
        const uint8_t *host;
        uint32_t value, page;
    };
    std::vector<CodeWord> codeWords;
    std::vector<uint32_t> looseCode, changedCode;
    uint32_t codeWordsTtb = 0;
    bool codeWordsSet = false;

    void NoteCodeWords(uint32_t page, CodePage &c) {
        // A live TLB entry goes with the next flush, so the tables count here even where it answered the check.
        if (c.walk.tlb && (!c.walk.n || c.walk.ttb != cpuJitTtb(cpu))) cpuJitWalkMemo(cpu, page << 12, &c.walk);
        if (!c.walk.n || !MMU_TRANSLATE_RESULT_OK(c.walk.result) ||
            MMU_TRANSLATE_RESULT_PA(c.walk.result) >> 12 != c.pa || c.walk.access != c.access)
            looseCode.push_back(page);
        else
            for (uint8_t i = 0; i < c.walk.n; i++) codeWords.push_back({c.walk.word[i], c.walk.value[i], page});
    }

    void NoteCodeWords() {
        codeWords.clear();
        looseCode.clear();
        for (auto &[page, c] : code) NoteCodeWords(page, c);
        codeWordsTtb = cpuJitTtb(cpu);
        codeWordsSet = true;
    }

    // Checks run after a whole TLB flush, so a page's words alone give its mapping. False without a list to go by.
    bool CheckCodeWords(std::vector<uint32_t> &moved) {
        if (!codeWordsSet || codeWordsTtb != cpuJitTtb(cpu)) return false;
        changedCode.clear();
        changedCode.swap(looseCode);
        for (const CodeWord &w : codeWords) {
            uint32_t now;
            std::memcpy(&now, w.host, 4);
            if (now != w.value) changedCode.push_back(w.page);
        }
        if (changedCode.empty()) return true;
        std::sort(changedCode.begin(), changedCode.end());
        changedCode.erase(std::unique(changedCode.begin(), changedCode.end()), changedCode.end());
        std::erase_if(codeWords, [&](const CodeWord &w) {
            return std::binary_search(changedCode.begin(), changedCode.end(), w.page);
        });
        for (uint32_t page : changedCode)
            if (const auto c = code.find(page); c != code.end()) {
                CheckPage(page, c->second, moved);
                NoteCodeWords(page, c->second);
            }
        return true;
    }

    // After a TLB flush, or a change to the table words code pages' walks read (TablesMoved), drop the code
    // of every page whose mapping moved (CheckPage), or guard it until first use.
    void CheckMappings(uint32_t entry = ~0u) {
        stats.mapChecks++;
        const uint64_t oldPages = stats.mapPagesChecked;
        auto &profile = stats.mapping[privileged];
        if (stats.on) {
            const uint32_t ttb = cpuJitTtb(cpu);
            if (ttb == profileTtb) ++profile.sameTable;
            else ++profile.newTable;
            profileTtb = ttb;
        }
        std::vector<uint32_t> &moved = scratchMoved;
        moved.clear();
        const auto check = [&](uint32_t page, CodePage &c) { CheckPage(page, c, moved); };
        // A watched check brings the copies of changed lines up to date before walking any page; a full one
        // leaves them, so its walks mark lines that differ dirty.
        checking = true;
        const bool watched = CheckWatched(check) || (keepCompare && CheckCodeWords(moved));
        checking = false;
        if (!watched) {
            stats.fullMapChecks++;
            for (uint32_t page : recheck)
                if (const auto c = code.find(page); c != code.end()) c->second.rechecking = false;
            recheck.clear();
            const bool summed = !fcse && !ttbTags && !arm920 && cpuJitXscale(cpu);
            if (ttbTags) {
                // Only this tag's pages: the other TTBs' pages wait for their tag's check.
                const auto &pages = tagPages[codeKey >> 20];
                if (deferPages && entry != ~0u) {
                    // Check the entry page now. Other pages below the guard limit wait until first use.
                    auto *guard = &GuardByte(uint8_t(codeKey >> 20), 0);
                    for (const auto &[page, c] : pages) {
                        const uint32_t va = PageOf(page);
                        if (va >= guardPages || va == entry) check(page, *c);
                        else if (!guard[va]) TtbSuspend(page, *c);
                    }
                } else {
                    for (const auto &[page, c] : pages) check(page, *c);
                }
            } else if (!summed || !CheckSummary(check)) {
                for (auto &[page, c] : code) {
                    if (c.suspended && !c.noted) continue;
                    check(page, c);
                }
                if (summed && moved.empty()) SumMappings();
                if (keepCompare) NoteCodeWords();
            }
        }
        if (stats.on) {
            profile.pages += stats.mapPagesChecked - oldPages;
            profile.moved += moved.size();
        }
        for (uint32_t page : moved) {
            stats.mapChanged++;
            Drop(page);
        }
    }

    // Whether the page's last walk gives its mapping now, by the words it read.
    bool WalkVouches(const CodePage &c, uint32_t ttb) const {
        if (!c.walk.n || c.walk.n == 0xff || c.walk.ttb != ttb) return false;
        for (uint8_t i = 0; i < c.walk.n; i++)
            if (std::memcmp(c.walk.word[i], &c.walk.value[i], 4)) return false;
        return cpuJitMemoPage(cpu, &c.walk) == c.pa && c.walk.access == c.access;
    }
    void SumMappings() {
        MapSummary &m = summary;
        m.ttb = cpuJitTtb(cpu);
        m.set = m.ttb != MMU_DISABLED_TTP;
        if (!m.set) return;
        m.version = mapVersion;
        m.words.clear();
        m.pages.clear();
        m.loose.clear();
        for (auto &[page, c] : code) {
            // The TLB answers for a page it holds, so its walk may be of an older table.
            if (!WalkVouches(c, m.ttb)) cpuJitWalkMemo(cpu, page << 12, &c.walk);
            if (!WalkVouches(c, m.ttb)) {
                m.loose.push_back(page);
                continue;
            }
            for (uint8_t i = 0; i < c.walk.n; i++) {
                const std::pair<const uint8_t *, uint32_t> w{c.walk.word[i], c.walk.value[i]};
                if (std::find(m.words.rbegin(), m.words.rend(), w) == m.words.rend()) m.words.push_back(w);
            }
            m.pages.push_back({page, c.pa, c.access});
        }
    }
    // The full check by the summary: false when it doesn't stand any more and every page has to be checked.
    template <typename F>
    bool CheckSummary(F &check) {
        MapSummary &m = summary;
        if (!m.set || m.version != mapVersion || m.ttb != cpuJitTtb(cpu)) return false;
        for (const auto &[word, value] : m.words)
            if (std::memcmp(word, &value, 4)) return false;
        m.other.resize(m.pages.size());
        const uint32_t n = cpuJitTlbOtherPages(cpu, m.pages.data(), uint32_t(m.pages.size()), m.other.data());
        for (uint32_t i = 0; i < n; i++)
            if (const auto c = code.find(m.pages[m.other[i]].page); c != code.end()) check(c->first, c->second);
        for (uint32_t page : m.loose)
            if (const auto c = code.find(page); c != code.end()) check(page, c->second);
        return true;
    }

    // ARM920T Fast blocks: whether a store hit a table word a code page's walk read since the last mapping
    // check (TableWordsWritten). A guest may edit a table word with no flush when the TLB holds no entry for
    // it, and fetches then walk the new word; jitRun checks the mappings before the next run when this says so.
    bool TablesMoved() const { return tablesWritten; }

    // TLB entries the MMU made live for code pages (cpuJitWatchedFills) since this level last looked: a fetch
    // goes by those first, so each of its pages is checked again now. In a check (inCheck) the pages go to
    // recheck; otherwise they are checked here, before the next block runs (moved pages are dropped, so a
    // run in progress stops after its current block). More fills than the MMU kept a list of take every code
    // page a live entry answers.
    void TakeFills(bool inCheck) {
        const uint32_t *ring;
        const uint32_t n = cpuJitWatchedFills(cpu, &ring), count = n - seenFills;
        if (!count) return;
        seenFills = n;
        // With no store to a walked table word since the last mapping check, a fill walked the words that
        // check saw, so it holds the mapping each code page has.
        if (!tablesWritten) return;
        std::vector<uint32_t> &pages = scratchFilled;
        pages.clear();
        const auto take = [&](uint32_t page, CodePage &c) {
            if (c.suspended && !c.noted) return;  // The guard rechecks it before its code can run
            // An entry a flush took again since answers nothing, and one with the mapping the code came from
            // changes nothing.
            if (!cpuJitTlbLive(cpu, page << 12)) return;
            uint32_t pa, access;
            if (cpuJitCodePa(cpu, page << 12, &pa, &access) && pa >> 12 == c.pa && access == c.access) {
                stats.fillSame++;
                return;
            }
            stats.fillRechecks++;
            if (inCheck) Recheck(page, c);
            else pages.push_back(page);
        };
        if (count > 8) {
            stats.tlbLiveScans++;
            for (auto &[page, c] : code)
                if (!c.rechecking && cpuJitTlbLive(cpu, page << 12)) take(page, c);
        } else {
            for (uint32_t i = n - count; i != n; i++) {
                const uint32_t first = ring[i & 7] & 0xfffff, last = first + (ring[i & 7] >> 20);
                for (uint32_t page = first; page <= last; page++)
                    if (fillWatch[page] & watchBit)
                        if (const auto c = code.find(page); c != code.end() && !c->second.rechecking)
                            take(page, c->second);
            }
        }
        if (inCheck || pages.empty()) return;
        std::vector<uint32_t> &moved = scratchFillMoved;
        moved.clear();
        for (uint32_t page : pages)
            if (const auto c = code.find(page); c != code.end()) CheckPage(page, c->second, moved);
        for (uint32_t page : moved) {
            stats.mapChanged++;
            stats.fillDrops++;
            Drop(page);
        }
    }

    // The watched mapping check: only the pages of table lines that changed, and recheck. False when
    // everything has to be checked instead (MMU off, the first check or a TTB change).
    template <typename F>
    bool CheckWatched(F &check) {
        watchTables = (arm920 || fcse) && !lineBound;
        if (!watchTables) return false;
        static const bool fullXscaleChecks = [] {
            const char *value = std::getenv("FROND_JIT_XSCALE_FULL_MAP");
            return value && std::strcmp(value, "1") == 0;
        }();
        // CodePa puts walks without a host watch in recheck.
        if (fcse && !arm920 && fullXscaleChecks) {
            tablesWritten = false;
            return false;
        }
        const uint32_t ttb = cpuJitTtb(cpu);
        if (ttb != checkedTtb || ttb == MMU_DISABLED_TTP) {
            checkedTtb = ttb;
            const uint32_t *ring;
            seenFills = cpuJitWatchedFills(cpu, &ring);  // the full check walks every page
            tablesWritten = false;
            return false;
        }
        // The TLB answers a code fetch before the tables, and its entries can differ from them (a table word
        // edited and put back with no flush in between, or entries kept over a TTB write). Pages filled since
        // the last look go to recheck, which keeps them while the TLB answers.
        TakeFills(true);
        tablesWritten = false;
        if (++checkStamp == 0) {
            for (auto &[page, c] : code) c.stamp = 0;
            checkStamp = 1;
        }
        if (checkStamp % kSweepChecks == 0) SweepTableLines();
        std::vector<uint32_t> &pages = scratchCheck;
        pages.clear();
        std::vector<uint32_t> &touched = scratchTouched;
        touched.clear();
        touched.swap(touchedLines);
        for (uint32_t key : touched) {
            TableLine *const lp = tableLineCache.Find(tableLineAt, key);
            if (!lp) continue;
            TableLine &l = *lp;
            l.touched = false;
            // Hidden words still cleared keep their copies, and their pages wait for CheckHidden.
            uint8_t keep[64];
            if (l.hidden) {
                for (uint32_t m = l.hidden; m; m &= m - 1) {
                    const unsigned w = unsigned(__builtin_ctz(m));
                    if (l.host[w * 4] & 3) l.hidden &= uint16_t(~(1u << w));
                }
                if (l.hidden) std::memcpy(keep, l.copy, 64);
            }
            if (!l.dirty && !l.Moved()) continue;
            std::memcpy(l.copy, l.host, 64);
            for (uint32_t m = l.hidden; m; m &= m - 1) {
                const unsigned w = unsigned(__builtin_ctz(m));
                std::memcpy(l.copy + w * 4, keep + w * 4, 4);
            }
            if (l.dirty) {
                l.dirty = false;
                jitPrvTableLineClean(owner, l.host, l.pa << 6);
            }
            stats.tableLinesChanged++;
            // A suspended page with no code noted leaves the list: RevalidateGuard and NoteSuspended walk it again
            // before its code can run, and their CodePa puts it back (watched no longer matches walks).
            std::erase_if(l.pages, [&](uint32_t page) {
                CodePage *const c = FindCode(page);
                if (!c || !WalkUses(*c, l.pa)) return true;
                if (c->suspended && !c->noted) {
                    if (c->gated) return false;  // stays listed for its gate (GateSlot)
                    c->watched = c->walk.walks - 1;
                    return true;
                }
                if (l.hidden && HiddenWalk(*c, l)) return false;
                if (c->stamp != checkStamp) {
                    c->stamp = checkStamp;
                    pages.push_back(page);
                }
                return false;
            });
        }
        std::vector<uint32_t> &again = scratchRecheck;
        again.clear();
        again.swap(recheck);
        for (uint32_t page : again) {
            CodePage *const c = FindCode(page);
            if (!c) continue;
            c->rechecking = false;
            if (c->stamp == checkStamp) continue;
            c->stamp = checkStamp;
            pages.push_back(page);
        }
        for (uint32_t page : pages) {
            CodePage *const c = FindCode(page);
            if (!c) continue;
            // RevalidateGuard walks a suspended page again before its code can run (a walk off its line's copy marks
            // the line dirty), and one with code noted is in recheck.
            if (c->suspended && !c->noted) continue;
            check(page, *c);
        }
        return true;
    }

    // Whether a code page's walk reads a word of line l that HideCodeAt left cleared.
    static bool HiddenWalk(const CodePage &c, const TableLine &l) {
        for (uint8_t i = 0; i < c.walk.n; i++)
            if (c.walkLines[i] == &l && (l.hidden >> ((c.walk.pa[i] & 63) >> 2) & 1)) return true;
        return false;
    }

    uint8_t &GuardByte(uint8_t pidTag, uint32_t page) {
        const uint32_t index = jitPrvTagFpscr(pidTag) >> 16;
        return guardBase[index * guardPages + page % guardPages];
    }

    // A code page's guard byte: under its PID's tag (FCSE) or its TTB tag.
    uint8_t &PageGuard(uint32_t page) {
        return ttbTags ? GuardByte(uint8_t(page >> 20), PageOf(page)) : GuardByte(pidTags[page >> 13], page);
    }

    bool Guarded(uint32_t pc) {
        return guardBase && tag && pc < guardEnd && GuardByte(tag, pc >> 12);
    }

    void Suspend(uint32_t page, CodePage &c) {
        c.suspended = true;
        PageGuard(page) = 1;
    }

    // TTB tags: suspend a page if its tag is guarded and the guard reaches it.
    bool TtbSuspend(uint32_t page, CodePage &c) {
        if (!guardBase || !(page >> 20) || PageOf(page) >= guardPages) return false;
        stats.suspends++;
        Suspend(page, c);
        return true;
    }

    void Resume(uint32_t page, CodePage &c) {
        c.suspended = c.stale = c.gated = false;
        PageGuard(page) = 0;
        if (saLate && c.pa != ~0u) cpuSa1100LateJitFetchMap(cpu, PageOf(page) << 12, c.pa << 12, privileged);
        stats.resumes++;
    }

    // A page CheckPage suspended as unmapped: parked under the fault word its walk ended at, when the walk that
    // mapped it (before) read that word and its result is the page's mapping. A store that puts the entry back with
    // no data known (TableWordsWritten) leaves its listings behind, so a long list sheds them first.
    void Park(uint32_t page, CodePage &c, const MmuCodeWalkMemo &before) {
        if (!c.walk.n || c.walk.n == 0xff || c.walk.tlb || before.ttb != c.walk.ttb) return;
        if (cpuJitMemoPage(cpu, &before) != c.pa || before.access != c.access) return;
        const uint32_t at = c.walk.pa[c.walk.n - 1];
        bool reads = false;
        for (uint8_t i = 0; i < before.n; i++) reads |= before.pa[i] == at;
        if (!reads) return;
        c.parked = true;
        c.parkGated = false;
        c.parkPa = at;
        c.parkGen = ++parkGen;
        c.parkWalk = before;
        ListParked(page, c, at);
        // ResumeSlot runs at the PID return on the ARM920T only.
        if (c.warm && arm920) parkedSlot[page >> 13].emplace_back(page, c.parkGen);
        stats.parks++;
    }
    void ListParked(uint32_t page, const CodePage &c, uint32_t at) {
        std::vector<Parked> &list = *ParkedList(at, true);
        parkedLists += list.empty();
        if (list.size() >= 64) std::erase_if(list, [&](const Parked &p) { return !ParkedPage(p); });
        list.emplace_back(page, c.parkGen);
    }

    CodePage *ParkedPage(const Parked &p) {
        CodePage *const c = FindCode(p.first);
        if (!c || !c->parked || c->parkGen != p.second) return nullptr;
        return c;
    }

    // Resumes a parked page with its old walk as its memo and its table lines watched again, as RevalidateGuard
    // would at its guard.
    void Unpark(uint32_t page, CodePage &c, bool resume) {
        c.parked = false;
        if (!resume) return;
        // Still listed on its lines when nothing walked it since it was parked with its watched walk (GateHidden
        // parks that way); a check that takes it off a line sets watched apart from the walk.
        const bool listed = c.walk.walks == c.parkWalk.walks && c.watched == c.walk.walks;
        c.walk = c.parkWalk;
        Resume(page, c);
        if (watchTables && !listed) WatchWalk(page, c);
    }

    // A store of word now over a fault entry at table word at (physical address): each page parked under it whose
    // PID is running, and whose old walk reads the same words with now in place, is mapped as before and resumes.
    // The store lands after this returns, before anything walks the page again. A live TLB entry for the page
    // would answer its fetches instead, so such a page is left to its guard. Other PIDs' pages stay parked.
    void ParkedFilled(uint32_t at, uint32_t now) {
        std::vector<Parked> *const p = ParkedList(at, false);
        if (!p || p->empty()) return;
        const uint32_t slot = cpuGetPid(cpu) >> 25, ttb = cpuJitTtb(cpu);
        std::vector<Parked> &list = *p;
        size_t kept = 0;
        for (size_t i = 0; i < list.size(); i++) {
            const uint32_t page = list[i].first;
            CodePage *c = ParkedPage(list[i]);
            if (!c || c->parkPa != at) continue;
            if (page >> 13 != slot) {
                list[kept++] = list[i];
                continue;
            }
            const MmuCodeWalkMemo &w = c->parkWalk;
            bool same = c->warm && c->suspended && !c->stale && c->trackable && w.ttb == ttb &&
                        (!c->parkGated || c->parkDacr == cpuJitGetDomain(cpu)) && !cpuJitTlbLive(cpu, page << 12);
            for (uint8_t k = 0; same && k < w.n; k++)
                same = w.pa[k] == at ? w.value[k] == now : std::memcmp(w.word[k], &w.value[k], 4) == 0;
            Unpark(page, *c, same);
            if (same) {
                c->warm--;
                stats.fillResumes++;
            }
        }
        list.resize(kept);
        parkedLists -= list.empty();
    }

    // ResumeSlot's skip of pages whose memo still says they aren't mapped as before. FROND_JIT_SLOT_SKIP=0 walks
    // each one through its old walk every time.
    static bool SlotSkipOn() {
        static const bool on = KeepEnv("FROND_JIT_SLOT_SKIP", true);
        return on;
    }
    // Whether page's walk memo is one mmuTranslateCodeAccessMemo would answer from now, with a result other than the
    // page's mapping (pa and access).
    bool SlotMemoMisses(uint32_t page, const CodePage &c) {
        const MmuCodeWalkMemo &w = c.walk;
        if (!w.n || w.n == 0xff || w.tlb || w.ttb != cpuJitTtb(cpu) || cpuJitTlbLive(cpu, PageOf(page) << 12))
            return false;
        for (uint8_t k = 0; k < w.n; k++)
            if (std::memcmp(w.word[k], &w.value[k], 4)) return false;
        return cpuJitMemoPage(cpu, &w) != c.pa || w.access != c.access;
    }

    // The PID of slot runs now: its warm parked pages mapped as before resume. The rest stay parked for the store
    // that puts their entry back, or their guard.
    void ResumeSlot(uint32_t slot) {
        std::vector<Parked> &list = parkedSlot[slot];
        stats.slotResumeCalls++;
        stats.slotResumeItems += list.size();
        size_t kept = 0;
        for (size_t i = 0; i < list.size(); i++) {
            const uint32_t page = list[i].first;
            CodePage *c = ParkedPage(list[i]);
            if (!c) continue;
            if (!c->warm) continue;  // stays parked for its guard
            if (!c->suspended || c->stale || !c->trackable) {
                c->parked = false;
                continue;
            }
            // Its current memo (the walk that found it unmapped, or the last try here) answers as a walk would
            // while its TTB and words hold and no live TLB entry does: one that doesn't map it as before keeps it
            // parked with no walk. Only its table lines are watched again if a check took it off them.
            if (SlotSkipOn() && SlotMemoMisses(page, *c)) {
                if (c->watched != c->walk.walks && watchTables) WatchWalk(page, *c);
                stats.slotResumeSkips++;
                list[kept++] = list[i];
                continue;
            }
            // Through the old walk as its memo: a compare while its words are as they were, else a walk. CodePa
            // watches its table lines again: a check may have taken the page off them with watched set to the old
            // walk's count, so watched is set apart from it first.
            c->walk = c->parkWalk;
            c->watched = c->walk.walks - 1;
            uint32_t access;
            const uint32_t pa = CodePa(PageOf(page), *c, access);
            if (pa == c->pa && access == c->access) {
                c->parked = false;
                c->warm--;
                Resume(page, *c);
                stats.slotResumes++;
                continue;
            }
            list[kept++] = list[i];
        }
        list.resize(kept);
        stats.slotResumeKept += kept;
    }

    // A section can supply many 4 KiB host pages. Retire the whole list on replacement.
    struct DirectPages {
        std::array<std::vector<uint32_t>, 256> slots;
        std::vector<unsigned> active;
        std::array<bool, 256> listed{};
        // The RAM buffer can start between host pages. Match the actual
        // buffer address when revoking stores through virtual aliases.
        std::array<std::vector<uint32_t>, 4096> writablePages;
        auto& WritableBucket(const uint8_t* host) {
            return writablePages[(uintptr_t(host) >> 12) & (writablePages.size() - 1)];
        }
        // Keep the address and the translated bytes in one host cache line.
        struct alignas(64) Code {
            uint32_t tag;
            std::array<uint32_t, 8> words;
        };
        std::array<Code, 32768> code{};
        Code& Line(uint32_t pc) {
            const uint32_t line = pc >> 5;
            return code[(line ^ (line >> 15)) & (code.size() - 1)];
        }
    };
    std::unique_ptr<DirectPages> direct;
    std::unique_ptr<std::array<DirectPages::Code, 1024>> arm926CodeMemo;
    bool arm926LineFetch = false;
    std::vector<uint32_t> openGuards;

    bool Arm1136DirectGuardIndex() const {
#if defined(__x86_64__)
        return arm1136;
#else
        return false;
#endif
    }
    size_t InstructionGuardCount() const {
        return Arm1136DirectGuardIndex() ? A32::FrondArm1136InstructionCache::count
                                         : A32::UserConfig::frond_instruction_lines;
    }
    size_t InstructionGuardIndex(uint32_t pc) const {
        return Arm1136DirectGuardIndex() ? A32::FrondArm1136InstructionCache::Index(pc)
                                         : A32::UserConfig::FrondInstructionLineIndex(pc);
    }
    static constexpr size_t sparseLimit = 2048;

    void DropArm1136Slot(unsigned slot) {
        auto& pagesInSlot = direct->slots[slot];
        for (uint32_t page : pagesInSlot) {
            const auto* host = (*pages)[page];
            if (host && !(uintptr_t(host) & 1)) std::erase(direct->WritableBucket(host), page);
            SetPage(page, nullptr);
        }
        pagesInSlot.clear();
    }

    void ClearArm1136Pages() {
        for (auto slot : direct->active) {
            DropArm1136Slot(slot);
            direct->listed[slot] = false;
        }
        direct->active.clear();
    }

    void MapArm1136Page(uint32_t va, bool write) {
        const auto page = va >> 12;
        auto* old = (*pages)[page];
        if (old && (!write || !(uintptr_t(old) & 1))) return;
        unsigned slot;
        uint8_t* host = cpuArm1136DataPage(cpu, va, write, slot);
        if (!host || (uintptr_t(host) & 1)) return;
        if (!old) {
            if (!direct->listed[slot]) {
                direct->active.push_back(slot);
                direct->listed[slot] = true;
            }
            direct->slots[slot].push_back(page);
        }
        if (write) direct->WritableBucket(host).push_back(page);
        SetPage(page, write ? host : ReadOnly(host));
    }

    void CloseInstructionLines() {
        if ((arm1136 || arm926Blocks) && openGuards.size() < sparseLimit) {
            for (auto index : openGuards) arm926Guard[index] = 0;
        } else {
            std::fill_n(arm926Guard.get(), InstructionGuardCount(), 0);
        }
        openGuards.clear();
    }

    void CloseArm926Line(uint32_t pc) {
        auto& slot = arm926Guard[InstructionGuardIndex(pc)];
        if (slot == A32::UserConfig::FrondInstructionLineTag(pc)) slot = 0;
    }

    // A compiler callback can use an unchanged line. Replace stale translations after the run returns.
    bool OpenInstructionLine(uint32_t pc, bool replace, const uint8_t* bytes = nullptr) {
        const size_t maxLines = arm1136 ? 131072 : 16384;
        if (!bytes) bytes = arm1136 ? cpuArm1136JitLineBytes(cpu, pc)
                                   : reinterpret_cast<const uint8_t*>(cpuArm926JitLine(cpu, pc));
        if (!bytes) return false;
        const auto line = pc & ~31u;
        const uint32_t key = line >> 5;
        auto* memo = arm1136 ? &direct->Line(pc)
                   : arm926CodeMemo ? &(*arm926CodeMemo)[(key ^ (key >> 15)) & (arm926CodeMemo->size() - 1)]
                   : nullptr;
        if (memo && memo->tag == (line | 1u) && !std::memcmp(memo->words.data(), bytes, 32)) {
            OpenGuard(pc);
            return true;
        }
        const auto it = arm926Code.find(line);
        auto* saved = it == arm926Code.end() ? nullptr : &it->second;
        if (!saved) {
            if (arm926Code.size() >= maxLines) {
                if (!replace) return false;
                jit->ClearCache();
                if (arm1136) direct->code.fill({});
                if (arm926CodeMemo) arm926CodeMemo->fill({});
                arm926Code.clear();
                CloseInstructionLines();
            }
            saved = &arm926Code.try_emplace(line).first->second;
            std::memcpy(saved->data(), bytes, 32);
        } else if (std::memcmp(saved->data(), bytes, 32) != 0) {
            if (!replace) return false;
            jit->InvalidateCacheRange(line, 32);
            std::memcpy(saved->data(), bytes, 32);
        }
        if (memo) *memo = {line | 1u, *saved};
        OpenGuard(pc);
        return true;
    }

    void OpenGuard(uint32_t pc) {
        const auto guardIndex = InstructionGuardIndex(pc);
        if ((arm1136 || arm926Blocks) && !arm926Guard[guardIndex] && openGuards.size() < sparseLimit)
            openGuards.push_back(uint32_t(guardIndex));
        arm926Guard[guardIndex] = A32::UserConfig::FrondInstructionLineTag(pc);
    }

    bool RefetchArm926Entry(uint32_t line, bool replace) {
        const uint32_t pc = jit->Regs()[15];
        if ((jit->Cpsr() & 32) || (pc & ~31u) != line) return false;
        if (stats.on) ++stats.arm926Refetches;
        if (!cpuArm926JitPrimeLine(cpu, pc) || !OpenInstructionLine(line, replace)) return false;
        if (stats.on) ++stats.arm926RefetchReady;
        return true;
    }

    // A parked page whose walk reads its park word, still a fault entry under the same TTB, with no live TLB entry
    // for the page: a walk would fault. Its guard leaves it to the fetch's abort with no walk, so its memo and its
    // line copy stay as parked (a walk off the copy would dirty the line, and the word's restore would then end the
    // run for a mapping check), and the store that puts the word back resumes it (ParkedFilled). Runs with late
    // charges keep the walk: their charges settle at exits, so fewer exits would move their results.
    bool ParkedStillClear(uint32_t mvaPage, const CodePage &c) {
        if (lateCharged || !c.parked || c.stale || !c.trackable) return false;
        const MmuCodeWalkMemo &w = c.parkWalk;
        if (!w.n || w.n == 0xff || w.tlb || w.ttb != cpuJitTtb(cpu)) return false;
        for (uint8_t k = 0; k < w.n; k++) {
            if (w.pa[k] != c.parkPa) continue;
            uint32_t v;
            std::memcpy(&v, w.word[k], 4);
            return !(v & 3) && !cpuJitTlbLive(cpu, mvaPage << 12);
        }
        return false;
    }

    // Called after the JIT returns. An absent mapping stays guarded so the guest can fault it in.
    bool RevalidateGuard(uint32_t vaPage, bool room) {
        if (GuardsInstructionLines()) {
            const uint32_t line = vaPage << 5;
            return OpenInstructionLine(line, true) || (arm926Refetch && room && RefetchArm926Entry(line, true));
        }
        const uint32_t page = CodePageOf(vaPage << 12) | codeKey;
        const auto it = code.find(page);
        if (it == code.end() || !it->second.suspended) {
            GuardByte(tag, vaPage) = 0;
            return true;
        }
        CodePage &c = it->second;
        if (ParkedStillClear(PageOf(page), c)) {
            stats.guardAbsent++;
            stats.guardParkedClear++;
            return false;
        }
        uint32_t access;
        const uint32_t pa = CodePa(PageOf(page), c, access);
        if (!c.stale && pa == ~0u) {
            stats.guardAbsent++;
            return false;
        }
        if (c.trackable && !c.stale && pa == c.pa && access == c.access) {
            c.suspended = c.gated = false;
            c.parked = false;
            c.warm = kWarmVisits;
            GuardByte(tag, vaPage) = 0;
            if (saLate) cpuSa1100LateJitFetchMap(cpu, PageOf(page) << 12, pa << 12, privileged);
            stats.resumes++;
        } else {
            stats.mapChanged++;
            Drop(page);
        }
        return true;
    }

    void MarkGuardMiss(A32::VAddr address) {
        stats.guardExits++;
        guardExitPage = address >> (GuardsInstructionLines() ? 5 : 12);
        jit->HaltExecution(kCold);
    }

    void FrondPageGuardExit(A32::VAddr address) override { MarkGuardMiss(address); }

    bool FrondInstructionLineMiss(A32::VAddr address) override {
        if (arm1136 && address == jit->Regs()[15] && TicksLeft() > 0) {
            const auto& memo = direct->Line(address);
            __builtin_prefetch(&memo);
            const auto* bytes = cpuArm1136RefreshLine(cpu, address, jit->Cpsr() & 32);
            if (bytes && memo.tag == A32::UserConfig::FrondInstructionLineTag(address) &&
                !std::memcmp(bytes, memo.words.data(), 32)) {
                OpenGuard(address);
                return true;
            }
            if (OpenInstructionLine(address, false)) return true;
        }
        if (arm926RefetchInRun && (address & ~31u) == (jit->Regs()[15] & ~31u) && TicksLeft() > 0) {
            if (arm926LineFetch && !(jit->Cpsr() & 32)) {
                bool filled;
                if (const auto* words = cpuArm926JitFetchLine(cpu, address, filled)) {
                    if (!OpenInstructionLine(address, false, reinterpret_cast<const uint8_t*>(words))) {
                        MarkGuardMiss(address);
                        return false;
                    }
                    if (stats.on) {
                        ++stats.arm926RefetchInRun;
                        ++stats.arm926LineAdmits;
                        stats.arm926LineFills += filled;
                    }
                    return true;
                }
            }
            if (OpenInstructionLine(address, false) || RefetchArm926Entry(address & ~31u, false)) {
                if (stats.on) ++stats.arm926RefetchInRun;
                return true;
            }
        }
        MarkGuardMiss(address);
        return false;
    }

    // The TTB tag for a run (ttbTags): the one this TTB and CPAR had, or a free one. With every tag taken,
    // the least recently run one is taken back and its code pages dropped.
    uint8_t TtbTag(uint32_t ttb, uint8_t cpar) {
        ttbRuns++;
        TtbTagSlot *s = &ttbSlots[lastTtbTag];
        if (s->used && s->ttb == ttb && s->cpar == cpar) {
            s->lastRun = ttbRuns;
            return lastTtbTag;
        }
        // Tag 0's runs aren't guarded, so with a guard only tags 1 up are used.
        const unsigned first = guardBase ? 1 : 0;
        unsigned pick = kPidTags;
        for (unsigned t = first; t < kPidTags && pick == kPidTags; t++)
            if (ttbSlots[t].used && ttbSlots[t].ttb == ttb && ttbSlots[t].cpar == cpar) pick = t;
        if (pick == kPidTags) {
            pick = first;
            for (unsigned t = first + 1; t < kPidTags; t++) {
                const TtbTagSlot &o = ttbSlots[t], &p = ttbSlots[pick];
                if (p.used && (!o.used || o.lastRun < p.lastRun)) pick = t;
            }
            if (ttbSlots[pick].used) {
                stats.ttbEvicts++;
                auto &pages = tagPages[pick];
                stats.ttbEvictedPages += pages.size();
                while (!pages.empty()) Drop(pages.back().first);
            }
            stats.ttbAssigns++;
            ttbSlots[pick] = TtbTagSlot{ttb, cpar, true};
            ttbSlots[pick].owner = ++ttbOwners;
        }
        ttbSlots[pick].lastRun = ttbRuns;
        lastTtbTag = uint8_t(pick);
        return lastTtbTag;
    }

    void DropUnwatched(uint32_t first, uint32_t last) {
        std::erase_if(unwatched, [&](uint32_t page) {
            if (PageOf(page) < first || PageOf(page) > last) return false;
            const auto c = code.find(page);
            if (c != code.end() && !c->second.host) {
                stats.unwatchedDropped++;
                Drop(page);
            }
            return true;
        });
    }

    // Host side clears (reset, session load, patching) also reset dynarmic's own state at
    // the next run (return stack buffer, halt flags, exclusive monitor, FP control), so a
    // load starts from the same state as a fresh process.
    void Clear() {
        // StrongARM idle switches may request another clear before this level runs. Its translations
        // are already gone and the JIT state reset is still pending.
        if (resetState && cpuGetModel(cpu) == ArmCpuModel::sa1100) return;
        stats.clears++;
        ClearCode();
        resetState = true;
    }

    // Drops translated code and keeps dynarmic's state between runs.
    void ClearCode() {
        ClearPages();
        jit->ClearCache();
        std::fill(heat.begin(), heat.end(), Heat{});
#ifdef FROND_PXA270_CONTEXT_HEAT
        if (!contextHeat.empty()) {
            std::fill(contextHeat.begin(), contextHeat.end(), ContextHeat{});
            heatTtb = cpuJitTtb(cpu);
        }
#endif
        if (fillWatch)
            for (const auto &[page, c] : code) fillWatch[PageOf(page)] &= ~watchBit;
        if (ttbGuard)
            for (const auto &[page, c] : code)
                if (c.suspended) PageGuard(page) = 0;
        for (Gate &g : gates) g.pages.clear();
        code.clear();
        summary.set = false;
        codeWordsSet = false;
        codeCache.fill({});
        // A clear or a session load starts the tags afresh, as a boot does.
        ResetTtbTags();
        accessPages.clear();
        permContext = cpuJitPermContext(cpu);
        byHost.clear();
        byPa.clear();
        byPaCount.Clear();
        unwatched.clear();
        std::fill(guard.begin(), guard.end(), 0);
        tableLines.clear();
        tableLineAt.clear();
        tableLineCache.Clear();
        touchedLines.clear();
        recheck.clear();
        parkedAt.clear();
        parkedLists = 0;
        parkedCache.fill({});
        for (auto &l : parkedSlot) l.clear();
        for (auto &v : codeHiddenAt) v.clear();
        mvaCodeSlot.fill(0);
        checkedTtb = ~0u;
        cpuJitForgetCode(cpu);
        // The other level's kept entries and slot HLE checks lose their marks with the code map.
        HleForget();
        if (other) {
            other->ClearPages();
            other->HleForget();
        }
        gen = ~0ull;
        mapGen = cpuJitMapGen(cpu);
    }

    bool resetState = false;

    uint64_t gen = ~0ull;
    uint64_t budget = 0, ran = 0;

    uint32_t domains = 0;  // DACR at the last CheckGen

    void ClearPages() {
        if (arm1136) ClearArm1136Pages();
        stats.pageClears++;
        filledTtb = ~0u;
        filledMixed = false;
        // The data cache hint is keyed by address (the MVA with frond_fcse_mva, else the VA) and assumes the
        // policy each page had when its entry was noted, so it goes with the mappings.
        cpuCostHintClear(cpu);
#ifdef FROND_GUEST_MEMORY_PLATFORM
        if (arena) {
            arena->clear();
            CheckArena();
        }
#endif
        if (gainAt) gainAt.Clear(filled);
        for (auto &list : filled) {
            for (const Filled &f : list) {
                SetPage(f.page, nullptr);
                if (keepOn) recordAt[f.page] = kNoRecord;
            }
            list.clear();
        }
        // Erased one by one: libc++ clear() walks every bucket, and the table keeps the bucket count of its busiest
        // moment, while a clear here usually finds a few entries. Same buckets left either way.
        while (!writable.empty()) writable.erase(writable.begin());
        keepLines.clear();
        keepLineAt.clear();
        keepLineCache.Clear();
        keepFree.clear();
        keepTouched.clear();
        for (uint16_t b : stashUsed) {
            stash[b].entries.clear();
            stash[b].listed = false;
        }
        stashUsed.clear();
        stashOld.clear();
        for (uint16_t mb : wordHideUsed) {
            wordHides[mb].hidden = {};
            wordHides[mb].on = wordHides[mb].listed = wordHides[mb].back = wordHides[mb].scanned = false;
            wordHides[mb].live.clear();
        }
        wordHideUsed.clear();
    }

    // Drops a filled entry's page table entry and its writable listing and table lines.
    void DropFilled(const Filled &f) {
        uint8_t *const entry = f.hidden ? f.hidden : (*pages)[f.page];
        if (entry && !(uintptr_t(entry) & 1)) {
            const auto it = writable.find(entry);
            if (it != writable.end()) {
                std::erase(it->second, f.page);
                Unlisted(f.page);
                if (it->second.empty()) writable.erase(it);
            }
        }
        SetPage(f.page, nullptr);
        if (keepOn) recordAt[f.page] = kNoRecord;
        ReleaseWords(f);
    }

    // Takes the entry at index pos of filled[d] out of its list and drops it.
    void RemoveFilled(uint32_t d, uint32_t pos) {
        auto &list = filled[d];
        const Filled f = list[pos];
        if (pos + 1 != list.size()) {
            list[pos] = list.back();
            recordAt[list[pos].page] = d << 24 | pos;
        }
        list.pop_back();
        DropFilled(f);
    }

    void ReleaseWords(const Filled &f) {
        if (f.words == kWordsNone) return;
        for (uint8_t i = 0; i < f.words; i++) {
            KeepLine &l = keepLines[f.line[i]];
            if (--l.uses) continue;
            keepLineAt.erase(l.pa);
            keepLineCache.Erase(l.pa);
            l.host = nullptr;
            l.words = 0;
            l.pages.clear();
            l.compactAt = 32;
            keepFree.push_back(f.line[i]);
        }
    }

    // Whether entry f's walk read a word in keep line index li.
    static bool UsesLine(const Filled &f, uint16_t li) {
        if (f.words == kWordsNone) return false;
        for (uint8_t i = 0; i < f.words; i++)
            if (f.line[i] == li) return true;
        return false;
    }

    // A store to [offset, offset + size) of physical page pa that hit a marked word (CodeWrittenPa). data is what an
    // aligned word store puts there, with the old word still in place (null if not known). Entries whose walks read a
    // word the store changes, or may change, go now, so none outlives the mapping the guest makes there.
    void KeepWordsWritten(uint32_t pa, uint32_t offset, uint32_t size, const void *data) {
        for (uint32_t line = offset >> 6; line <= (offset + size - 1) >> 6; line++) {
            const uint16_t li = keepLineCache.FindOrNone(keepLineAt, (pa << 6) | line);
            if (li == kNoKeepLine) continue;
            KeepLine &l = keepLines[li];
            const uint32_t from = std::max(offset, line << 6) & 63;
            const uint32_t to = std::min(offset + size, (line + 1) << 6) - (line << 6);
            uint16_t mask = 0;
            for (uint32_t w = from >> 2; w <= (to - 1) >> 2; w++) mask |= uint16_t(1u << w);
            if (!(mask & l.words)) {
                // No entry reads the word, so the copy (which only says whether to check entries) can take it.
                if (data && size == 4 && !(offset & 3) && l.host) std::memcpy(l.copy + (offset & 63), data, 4);
                continue;
            }
            if (data && size == 4 && !(offset & 3)) {
                uint32_t old, now;
                std::memcpy(&old, l.host + (offset & 63), 4);
                std::memcpy(&now, data, 4);
                if (old == now) continue;
                if (HideWordAt(pa, offset, old, now, li)) continue;
            }
            stats.keepStoreDrops++;
            TouchKeep(li);
            std::vector<uint32_t> &list = scratchKeepPages;
            list.clear();
            list.swap(l.pages);
            l.compactAt = 32;
            for (uint32_t page : list) {
                const uint32_t at = recordAt[page];
                if (at == kNoRecord) continue;
                const uint32_t d = at >> 24, pos = at & 0xffffff;
                if (!UsesLine(filled[d][pos], li)) continue;
                // A hidden entry stays: ShowWord checks its words.
                if (filled[d][pos].hidden) {
                    l.pages.push_back(page);
                    continue;
                }
                if (page - stashFrom < stashPages) {
                    StashFilled(d, pos);
                    continue;
                }
                stats.keepDrops++;
                if (stats.on) stats.keepDropWord[(pa << 12) | (offset & ~3u)]++;
                RemoveFilled(d, pos);
            }
            // No filled entry uses the line now (stashed ones check their words when put back), so with the stored
            // word known the copy takes it and the next invalidation needn't check every entry.
            if (data && size == 4 && !(offset & 3) && l.host) {
                std::memcpy(l.copy, l.host, 64);
                std::memcpy(l.copy + (offset & 63), data, 4);
                l.changed = false;
            }
        }
    }

    // Word hide (ARM920T FCSE, no kernel words): a store of a fault entry over a first-level word of the current
    // table from 32 MB to 2 GB (a WinCE slot clear) takes the page table entries of the filled pages whose walk read
    // it out and leaves them hidden in their lists and keep lines, instead of dropping them. A store that puts the
    // same word back under the same TTB and DACR shows each one again whose walk words all still hold what they held,
    // as a fill through the word would give the same entry. Any other store to the word drops them. Hidden entries
    // stay through stores to their other words (ShowWord checks them) and go with a fill of their page (NoteFilled).
    // The code side: TableWordsWritten leaves such a store's table line untouched when the word's slot isn't the
    // running PID's and no code was read at the slot's MVA, so its code pages aren't suspended and resumed; before a
    // run or an in-run PID write puts that slot's PID back, CheckHidden marks the line dirty where the word moved,
    // as the store would have. ARM920T and XScale FCSE, only for machines that ask for it (cpuSetJitWordHide: the
    // S3C2442 WinCE boards and the XScale WinCE machines); FROND_JIT_WORD_HIDE=0 turns both off.
    static bool WordHideOn() {
        static const bool on = KeepEnv("FROND_JIT_WORD_HIDE", true);
        return on;
    }
    struct WordHide {
        std::array<uint64_t, 4> hidden{};  // pages of the MB (by page & 255) whose entries may be hidden
        uint32_t at = 0, value = 0, ttb = 0, dacr = 0;  // the word's physical address and its value at the clear
        bool on = false, listed = false;                // listed: in wordHideUsed
        bool back = false;  // the word holds its value again: hidden entries come back one by one (ShowEntry)
        // After a scan of the MB, the pages given an entry since (SetPage), for the next HideWord instead of a scan.
        bool scanned = false;
        std::vector<uint32_t> live;
        template <typename F>
        void Each(F f) const {
            for (uint32_t i = 0; i < 4; i++)
                for (uint64_t m = hidden[i]; m; m &= m - 1) f(i * 64 + uint32_t(__builtin_ctzll(m)));
        }
        bool Has(uint32_t page) const { return hidden[(page >> 6) & 3] >> (page & 63) & 1; }
        void Set(uint32_t page) { hidden[(page >> 6) & 3] |= uint64_t(1) << (page & 63); }
        void Clear(uint32_t page) { hidden[(page >> 6) & 3] &= ~(uint64_t(1) << (page & 63)); }
    };
    std::vector<WordHide> wordHides;  // by MVA MB, made on first use
    std::vector<uint16_t> wordHideUsed;
    std::vector<uint32_t> scratchHidden;
    uint32_t filledTtb = ~0u;  // the TTB entries were filled under since ClearPages; filledMixed: more than one
    bool filledMixed = false;
    std::array<std::vector<uint32_t>, 128> codeHiddenAt;  // by slot: first-level words whose clear CheckHidden owes
    std::array<uint8_t, 128> mvaCodeSlot{};  // by slot: code was read at its MVA at some point (CodePage::mvaCode)

    // The MVA MB of the first-level word at physical address at in the current table, or 0 when it's none from
    // 32 MB to 2 GB or the word hide is off. Needs the page table by MVA (mva), where the MB's entries are its pages.
    uint32_t HideMb(uint32_t at) const {
        if (!WordHideOn() || !cpuJitWordHide(cpu) || stashPages || !fcse || !(arm920 || xscaleFcse) || lineBound || !mva)
            return 0;
        const uint32_t ttb = cpuJitTtb(cpu);
        if (ttb == MMU_DISABLED_TTP || at - ttb >= 0x4000) return 0;
        const uint32_t mb = (at - ttb) >> 2;
        return mb >= 32 && mb < 2048 ? mb : 0;
    }

    static bool UsesWord(const Filled &f, uint16_t li, uint8_t offset) {
        if (f.words == kWordsNone) return false;
        for (uint8_t i = 0; i < f.words; i++)
            if (f.line[i] == li && f.offset[i] == offset) return true;
        return false;
    }

    // KeepWordsWritten: an aligned word store of now over old at offset of physical page pa, in keep line li, which
    // a filled entry reads. True when the word hide took it.
    bool HideWordAt(uint32_t pa, uint32_t offset, uint32_t old, uint32_t now, uint16_t li) {
        if (!keepOn || recordAt.empty()) return false;
        const uint32_t at = (pa << 12) | offset, mb = HideMb(at);
        if (!mb) return false;
        if (wordHides.empty()) wordHides.resize(2048);
        WordHide &h = wordHides[mb];
        if ((old & 3) && !(now & 3)) {
            HideWord(li, h, mb, at, old, now);
            return true;
        }
        if (!h.on) return false;
        if (!(old & 3) && (now & 3) && h.at == at) {
            ShowWord(li, h, at, now);
            return true;
        }
        DropHidden(h);
        return false;
    }

    void HideWord(uint16_t li, WordHide &h, uint32_t mb, uint32_t at, uint32_t old, uint32_t now) {
        // Entries left hidden since the word came back stay hidden (ShowEntry checks their words), unless the TTB or
        // DACR moved since.
        if (h.on || (h.back && (h.ttb != cpuJitTtb(cpu) || h.dacr != cpuJitGetDomain(cpu)))) DropHidden(h);
        h.on = true;
        h.back = false;
        h.at = at;
        h.value = old;
        h.ttb = cpuJitTtb(cpu);
        h.dacr = cpuJitGetDomain(cpu);
        if (!h.listed) {
            h.listed = true;
            wordHideUsed.push_back(uint16_t(mb));
        }
        stats.wordHides++;
        if (mb >> 5 == cpuGetPid(cpu) >> 25) stats.wordHideOwn++;
        const uint8_t offset = uint8_t(at & 63);
        if (!filledMixed && filledTtb == h.ttb) {
            // Every entry was filled under this TTB, so the ones that read the word are in its MB: the pages given an
            // entry since the last scan, or all of them.
            const auto hide = [&](uint32_t page) {
                // Only hidden records have no entry (everything else that takes an entry takes its record too).
                if (!(*pages)[page]) return;
                const uint32_t r = recordAt[page];
                if (r == kNoRecord) return;
                const uint32_t d = r >> 24, pos = r & 0xffffff;
                Filled &f = filled[d][pos];
                if (f.hidden || !UsesWord(f, li, offset)) return;
                HideEntry(h, page, d, pos, f);
            };
            if (h.scanned) {
                std::vector<uint32_t> &list = scratchHidden;
                list.swap(h.live);
                h.live.clear();
                for (uint32_t page : list) hide(page);
                list.clear();
            } else {
                h.live.clear();
                for (uint32_t page = mb << 8; page != (mb + 1) << 8; page++) hide(page);
                h.scanned = true;
            }
            if (keepLines[li].host) std::memcpy(keepLines[li].copy + offset, &now, 4);
            return;
        }
        std::vector<uint32_t> &list = scratchKeepPages;
        list.clear();
        list.swap(keepLines[li].pages);
        keepLines[li].compactAt = 32;
        for (uint32_t page : list) {
            const uint32_t r = recordAt[page];
            if (r == kNoRecord) continue;
            const uint32_t d = r >> 24, pos = r & 0xffffff;
            Filled &f = filled[d][pos];
            if (!UsesLine(f, li)) continue;
            if (!f.hidden && UsesWord(f, li, offset)) {
                if (page >> 8 != mb) {
                    stats.keepDrops++;
                    RemoveFilled(d, pos);
                    continue;
                }
                if (!HideEntry(h, page, d, pos, f)) continue;
            }
            // Entries that read other words of the line keep them as they are; hidden ones wait for ShowWord.
            KeepLine &l = keepLines[li];
            if (l.pages.empty() || l.pages.back() != page) l.pages.push_back(page);
        }
        // No live entry reads the word now.
        if (keepLines[li].host) std::memcpy(keepLines[li].copy + offset, &now, 4);
    }

    void NoteLive(uint32_t page) {
        WordHide &h = wordHides[page >> 8];
        if (!h.scanned) return;
        if (h.live.size() < 256) {
            h.live.push_back(page);
        } else {
            h.scanned = false;
            h.live.clear();
        }
    }

    // One entry reading the hidden word leaves the page table until ShowWord. False when it had none and went.
    bool HideEntry(WordHide &h, uint32_t page, uint32_t d, uint32_t pos, Filled &f) {
        uint8_t *const entry = (*pages)[page];
        if (!entry) {
            stats.keepDrops++;
            RemoveFilled(d, pos);
            return false;
        }
        f.hidden = entry;
        SetPage(page, nullptr);
        if (!(uintptr_t(entry) & 1) && StashListedOn()) {
            if (unlisted.empty()) unlisted.assign(size_t(1) << 20, 1);
            unlisted[page] = 0;
        }
        h.Set(page);
        stats.wordHidden++;
        return true;
    }

    // The word at at goes back to now (a valid entry) after HideWord: its hidden entries come back where right.
    void ShowWord(uint16_t li, WordHide &h, uint32_t at, uint32_t now) {
        const bool same = now == h.value && h.ttb == cpuJitTtb(cpu) && h.dacr == cpuJitGetDomain(cpu);
        const uint8_t offset = uint8_t(at & 63);
        if (same && LazyShowOn()) {
            // Only the entries an access asks for come back, at that access (ShowEntry).
            h.on = false;
            h.back = true;
            if (keepLines[li].host) std::memcpy(keepLines[li].copy + offset, &now, 4);
            return;
        }
        std::vector<uint32_t> &list = scratchHidden;
        list.clear();
        const uint32_t base = uint32_t(&h - wordHides.data()) << 8;
        h.Each([&](uint32_t i) { list.push_back(base | i); });
        h.hidden = {};
        for (uint32_t page : list) {
            const uint32_t r = recordAt[page];
            if (r == kNoRecord) continue;
            const uint32_t d = r >> 24, pos = r & 0xffffff;
            Filled &f = filled[d][pos];
            if (!f.hidden) continue;
            bool ok = same;
            for (uint8_t i = 0; ok && i < f.words; i++) {
                uint32_t w;
                // The store hasn't landed yet: its word is now.
                if (f.line[i] == li && f.offset[i] == offset) w = now;
                else std::memcpy(&w, keepLines[f.line[i]].host + f.offset[i], 4);
                ok = w == f.value[i];
            }
            if (!ok) {
                stats.wordHideMisses++;
                RemoveFilled(d, pos);
                continue;
            }
            uint8_t *entry = f.hidden;
            if (!(uintptr_t(entry) & 1) && (unlisted.empty() || unlisted[page])) {
                const auto it = writable.find(entry);
                if (it == writable.end() || std::find(it->second.begin(), it->second.end(), page) == it->second.end())
                    entry = ReadOnly(entry);
            }
            if (memoryCost && mva) HintDropPage(page, false);
            f.hidden = nullptr;
            SetPage(page, entry);
            domainChecked[d] = false;
            stats.wordShown++;
        }
        h.on = false;
        if (keepLines[li].host) std::memcpy(keepLines[li].copy + offset, &now, 4);
    }

    // The hidden entries of h go (the word changed some other way).
    void DropHidden(WordHide &h) {
        const uint32_t base = uint32_t(&h - wordHides.data()) << 8;
        h.Each([&](uint32_t i) {
            const uint32_t r = recordAt[base | i];
            if (r == kNoRecord || !filled[r >> 24][r & 0xffffff].hidden) return;
            stats.keepDrops++;
            stats.wordHideDrops++;
            RemoveFilled(r >> 24, r & 0xffffff);
        });
        h.hidden = {};
        h.on = h.back = false;
    }

    // Lazy show (FROND_JIT_LAZY_SHOW=0 shows every hidden entry when the word comes back): an access that found no
    // entry for page, whose entry is hidden behind a word that came back. It comes back when its walk words all hold
    // what they held at its fill, under the TTB and DACR of the clear, as a fill would give the same entry. True when
    // it's back.
    static bool LazyShowOn() {
        static const bool on = KeepEnv("FROND_JIT_LAZY_SHOW", true);
        return on;
    }
    bool ShowEntry(uint32_t page) {
        const uint32_t mb = page >> 8;
        if (mb >= wordHides.size()) return false;
        WordHide &h = wordHides[mb];
        if (!h.back || !h.Has(page)) return false;
        const uint32_t r = recordAt[page];
        if (r == kNoRecord) return false;
        const uint32_t d = r >> 24, pos = r & 0xffffff;
        Filled &f = filled[d][pos];
        if (!f.hidden) return false;
        h.Clear(page);
        bool ok = h.ttb == cpuJitTtb(cpu) && h.dacr == cpuJitGetDomain(cpu);
        for (uint8_t i = 0; ok && i < f.words; i++) {
            uint32_t w;
            std::memcpy(&w, keepLines[f.line[i]].host + f.offset[i], 4);
            ok = w == f.value[i];
        }
        if (!ok) {
            stats.wordHideMisses++;
            RemoveFilled(d, pos);
            return false;
        }
        uint8_t *entry = f.hidden;
        if (!(uintptr_t(entry) & 1) && (unlisted.empty() || unlisted[page])) {
            const auto it = writable.find(entry);
            if (it == writable.end() || std::find(it->second.begin(), it->second.end(), page) == it->second.end())
                entry = ReadOnly(entry);
        }
        if (memoryCost && mva && !cpuJitCostHintKept(cpu, page << 12)) HintDropPage(page, false);
        f.hidden = nullptr;
        SetPage(page, entry);
        domainChecked[d] = false;
        stats.wordShown++;
        return true;
    }

    // TableWordsWritten: a store of a fault entry over the walked first-level word at physical address at. True when
    // its code side waits for CheckHidden (the word's slot isn't the running PID's and no code was read at its MVA).
    // XScale: FROND_JIT_XSCALE_CODE_HIDE=0 turns it off there. CE 4.2 mostly puts the word back after the PID write,
    // so CheckHidden gates the pages of a word still clear at the PID return (GateHidden).
    static bool XscaleCodeHideOn() {
        static const bool on = KeepEnv("FROND_JIT_XSCALE_CODE_HIDE", true);
        return on;
    }
    bool HideCodeAt(TableLine &l, uint32_t at, uint32_t old) {
        if (!arm920 && !XscaleCodeHideOn()) return false;
        const uint32_t mb = HideMb(at);
        if (!mb) return false;
        const uint32_t slot = mb >> 5;
        if (slot == cpuGetPid(cpu) >> 25) {
            stats.codeHideOwn++;
            return false;
        }
        if (mvaCodeSlot[slot]) {
            stats.codeHideMvaCode++;
            return false;
        }
        if (!pidTags[slot]) return false;
        // The copy has to hold the word the pages were last checked against. A change no check saw yet (the word put
        // back after a check took the clear) is checked now, before the store lands.
        if (std::memcmp(l.copy + (at & 63), &old, 4)) {
            if (checking || !watchTables) return false;
            stats.codeHideSyncs++;
            CheckMappings();
            if (std::memcmp(l.copy + (at & 63), &old, 4)) return false;
        }
        auto &v = codeHiddenAt[slot];
        if (std::find(v.begin(), v.end(), at) == v.end()) v.push_back(at);
        l.hidden |= uint16_t(1u << ((at & 63) >> 2));
        stats.codeHides++;
        return true;
    }

    // Stats only: a run starts under slot; on a change to a nonzero slot, whether a word of it is hidden and still
    // clear (its restore comes after the PID write) or hidden and back.
    uint32_t returnSlot = 0;
    void NoteSlotReturn(uint32_t slot) {
        if (slot == returnSlot) return;
        returnSlot = slot;
        if (!slot) return;
        stats.slotReturns++;
        bool clear = false, back = false;
        for (uint16_t mb : wordHideUsed) {
            if (mb >> 5 != slot) continue;
            clear |= wordHides[mb].on;
            back |= wordHides[mb].back;
        }
        if (clear) stats.slotReturnsClear++;
        else if (back) stats.slotReturnsBack++;
    }

    // FROND_JIT_HIDE_GATE=0: CheckHidden marks the line of a word still clear dirty instead of gating its pages.
    static bool HideGateOn() {
        static const bool on = KeepEnv("FROND_JIT_HIDE_GATE", true);
        return on;
    }

    // CheckHidden at slot's PID return with the hidden word at (physical) still a fault entry: each code page whose
    // current walk memo read the word as line l's copy holds it is suspended and parked under the word with that
    // walk, as CheckPage would after a walk found it unmapped, with no walk. The store that puts the same word back
    // under the same TTB and DACR resumes them (ParkedFilled); a fetch before that goes to the guard, which walks.
    // A page already behind its guard is left there. False, with nothing changed, when another page reads the word
    // (suspended with code noted since, or a memo that isn't current): the line check then takes them all.
    bool GateHidden(TableLine &l, uint32_t at, uint32_t slot) {
        if (!HideGateOn() || !guardBase || !watchTables || lineBound) return false;
        const uint32_t ttb = cpuJitTtb(cpu);
        if (ttb == MMU_DISABLED_TTP) return false;
        uint32_t copy;
        std::memcpy(&copy, l.copy + (at & 63), 4);
        if (!(copy & 3)) return false;
        std::vector<uint32_t> &pages = scratchGate;
        pages.clear();
        for (uint32_t page : l.pages) {
            CodePage *const c = FindCode(page);
            if (!c || !c->walk.n || c->walk.n == 0xff || (c->suspended && !c->noted)) continue;
            int i = c->walk.n - 1;
            while (i >= 0 && c->walk.pa[i] != at) i--;
            if (i < 0) continue;
            if (c->suspended || !c->trackable || c->stale || c->rechecking || c->walk.tlb || c->walk.ttb != ttb ||
                c->watched != c->walk.walks || c->walk.value[i] != copy || page >> 13 != slot ||
                cpuJitMemoPage(cpu, &c->walk) != c->pa || c->walk.access != c->access) {
                stats.hideGateRefusals++;
                return false;
            }
            pages.push_back(page);
        }
        const uint32_t dacr = cpuJitGetDomain(cpu);
        for (uint32_t page : pages) {
            CodePage *const c = FindCode(page);
            if (!c) continue;
            Suspend(page, *c);
            c->noted = false;
            c->parked = true;
            c->parkGated = true;
            c->parkDacr = dacr;
            c->parkPa = at;
            c->parkGen = ++parkGen;
            c->parkWalk = c->walk;
            ListParked(page, *c, at);
            stats.parks++;
            stats.hideGates++;
            if (c->mvaCode && jit->HasCodeIn(page << 12, 4096)) jit->InvalidateCacheRange(page << 12, 4096);
        }
        // A page of the slot the memo can't vouch for (in recheck) waits for the next check, as after the store.
        for (uint32_t page : recheck)
            if (page >> 13 == slot) {
                tablesWritten = true;
                stats.hideGateRechecks++;
                break;
            }
        return true;
    }

    // The PID of slot runs now: each first-level word of its slot HideCodeAt left that doesn't hold what its line's
    // copy does marks the line dirty, as the store would have. At a run start (gate), one still a fault entry gates
    // its pages instead where it can (GateHidden). True when a line was marked.
    bool CheckHidden(uint32_t slot, bool gate = false) {
        auto &v = codeHiddenAt[slot & 127];
        if (v.empty()) return false;
        bool any = false;
        for (uint32_t at : v) {
            TableLine *const l = tableLineCache.Find(tableLineAt, at >> 6);
            if (!l) continue;
            l->hidden &= uint16_t(~(1u << ((at & 63) >> 2)));
            if (!std::memcmp(l->copy + (at & 63), l->host + (at & 63), 4)) {
                stats.hiddenBack++;
                continue;
            }
            if (l->host[at & 63] & 3) {
                stats.hiddenOther++;
            } else {
                stats.hiddenClear++;
                if (gate && !l->dirty && GateHidden(*l, at, slot & 127)) continue;
            }
            MarkDirty(*l);
            Touch(*l);
            any = true;
        }
        v.clear();
        if (any) {
            tablesWritten = true;
            stats.codeHideChecks++;
        }
        return any;
    }

    // WinCE slot cache (Fast slot HLE): while the HLE clears a slot's first-level entries (stashFrom, stashPages: the
    // MVA pages of the slot), the filled entries those stores drop go to the stash of their 4 MB block instead, with
    // their table lines held. The slot restore that maps the block again puts back each one whose walk's words all
    // hold what they held when it was filled, under the same DACR and TTB, as a fill through the new entries would
    // give the same entry. A writable one comes back writable only while its writable listing is still there (a
    // write protect of its host page takes it away). ClearPages empties the stash.
    struct Stashed {
        Filled f;
        uint8_t *entry;
        uint8_t list;
    };
    struct StashBlock {
        std::vector<Stashed> entries;
        uint32_t dacr = 0, ttb = 0;
        uint32_t clear = 0;   // the stashClear that stashed them
        bool listed = false;  // in stashUsed
    };
    std::array<StashBlock, 1024> stash;  // by MVA >> 22
    std::vector<uint16_t> stashUsed;     // blocks that may hold entries
    uint32_t stashFrom = 0, stashPages = 0, stashClear = 0;
    // A block's entries from an earlier clear, replaced by this one's: released once the clear's stores are done.
    std::vector<Stashed> stashOld;

    // Takes a writable entry's listing for page away unless the page's entry is that host page, writable.
    void UnlistWritable(uint32_t page, uint8_t *host) {
        if ((*pages)[page] == host) return;
        const auto it = writable.find(host);
        if (it == writable.end()) return;
        std::erase(it->second, page);
        Unlisted(page);
        if (it->second.empty()) writable.erase(it);
    }

    void ReleaseStashed(const Stashed &s) {
        ReleaseWords(s.f);
        if (!(uintptr_t(s.entry) & 1)) UnlistWritable(s.f.page, s.entry);
    }
    void ReleaseOldStash() {
        for (const Stashed &s : stashOld) ReleaseStashed(s);
        stashOld.clear();
    }

    // Moves the entry at index pos of filled[d] into its block's stash (KeepWordsWritten under stashFrom).
    void StashFilled(uint32_t d, uint32_t pos) {
        auto &list = filled[d];
        const Filled f = list[pos];
        if (pos + 1 != list.size()) {
            list[pos] = list.back();
            recordAt[list[pos].page] = d << 24 | pos;
        }
        list.pop_back();
        uint8_t *const entry = (*pages)[f.page];
        SetPage(f.page, nullptr);
        recordAt[f.page] = kNoRecord;
        if (f.words == kWordsNone || !entry) {
            if (entry && !(uintptr_t(entry) & 1)) UnlistWritable(f.page, entry);
            ReleaseWords(f);
            stats.keepDrops++;
            return;
        }
        StashBlock &b = stash[f.page >> 10];
        if (b.clear != stashClear) {
            stashOld.insert(stashOld.end(), b.entries.begin(), b.entries.end());
            b.entries.clear();
            b.clear = stashClear;
            b.dacr = cpuJitGetDomain(cpu);
            b.ttb = cpuJitTtb(cpu);
        }
        if (!b.listed) {
            b.listed = true;
            stashUsed.push_back(uint16_t(f.page >> 10));
        }
        Stashed &s = b.entries.emplace_back();
        s.f = f;
        s.entry = entry;
        s.list = uint8_t(d);
        if (!(uintptr_t(entry) & 1) && StashListedOn()) {
            if (unlisted.empty()) unlisted.assign(size_t(1) << 20, 1);
            unlisted[f.page] = 0;
        }
        stats.slotStashed++;
    }

    // The slot restore mapped 4 MB block (MVA >> 22) again: its stashed entries come back where still right.
    void Unstash(uint32_t block) {
        StashBlock &b = stash[block];
        if (b.entries.empty()) return;
        const bool same = b.dacr == cpuJitGetDomain(cpu) && b.ttb == cpuJitTtb(cpu) && keepOn && !recordAt.empty();
        for (const Stashed &s : b.entries) {
            const Filled &f = s.f;
            bool ok = same && recordAt[f.page] == kNoRecord && !(*pages)[f.page];
            for (uint8_t i = 0; ok && i < f.words; i++)
                ok = !std::memcmp(keepLines[f.line[i]].host + f.offset[i], &f.value[i], 4);
            if (!ok) {
                stats.slotStashMisses++;
                ReleaseStashed(s);
                continue;
            }
            uint8_t *entry = s.entry;
            if (!(uintptr_t(entry) & 1) && (unlisted.empty() || unlisted[f.page])) {
                const auto it = writable.find(entry);
                if (it == writable.end() || std::find(it->second.begin(), it->second.end(), f.page) == it->second.end())
                    entry = ReadOnly(entry);
            }
            if (memoryCost && mva) HintDropPage(f.page, false);
            SetPage(f.page, entry);
            auto &list = filled[s.list];
            list.push_back(f);
            domainChecked[s.list] = false;
            recordAt[f.page] = uint32_t(s.list) << 24 | uint32_t(list.size() - 1);
            for (uint8_t i = 0; i < f.words; i++) {
                KeepLine &l = keepLines[f.line[i]];
                if (!l.pages.empty() && l.pages.back() == f.page) continue;
                l.pages.push_back(f.page);
                if (l.pages.size() > l.compactAt) CompactKeepPages(l, f.line[i]);
            }
            stats.slotUnstashed++;
        }
        b.entries.clear();
    }

    // WinCE slot gates (Fast slot HLE): the code pages a slot clear unmaps are suspended by the clear itself, with
    // their walk memos and table line listings kept, and listed in their 4 MB block's gate. The restore that maps the
    // block again resumes each one whose walk's words all hold what they held, under the same DACR and TTB with no
    // live TLB entry for it, as a mapping check would. The rest wait at their guard (RevalidateGuard).
    // A gated page: its code entry stays where it is while listed, as Forget takes out every page with a gateGen.
    // An entry whose page is no longer gated under its gen is stale; OpenGate skips those, and the clear drops them once
    // the list grows past compactAt.
    struct GatePage {
        uint32_t page, gen;
        CodePage *c;
    };
    struct Gate {
        std::vector<GatePage> pages;
        uint32_t dacr = 0, ttb = 0;
        size_t compactAt = 32;  // stale entries are dropped once the list grows past this (OpenGate skips them)
    };
    std::array<Gate, 1024> gates;  // by MVA >> 22
    uint32_t gateGen = 0;

    // The clear is about to store fault entries over the 32 first-level words from MB mb0. Each code page there whose
    // walk memo is current and read its word is suspended now, as CheckPage would after the store, but not walked
    // or parked. Its blocks at its MVA go as there. Anything else is left to the next mapping check.
    void GateSlot(uint32_t mb0) {
        if (!watchTables || !fcse || !(arm920 || xscaleFcse) || lineBound || !guardBase || mb0 < 32 || mb0 + 32 > 1024)
            return;
        const uint32_t ttb = cpuJitTtb(cpu);
        if (ttb == MMU_DISABLED_TTP) return;
        const uint32_t dacr = cpuJitGetDomain(cpu);
        for (uint32_t b = mb0 >> 2; b < (mb0 + 32) >> 2; b++) {
            Gate &g = gates[b];
            if (LookupCacheOn() && g.pages.size() <= g.compactAt) continue;
            std::erase_if(g.pages, [](const GatePage &p) { return !p.c->gated || p.c->gateGen != p.gen; });
            g.compactAt = std::max<size_t>(32, 2 * g.pages.size());
        }
        for (uint32_t pa = ttb + 4 * mb0; pa < ttb + 4 * (mb0 + 32); pa += 64) {
            TableLine *const line = tableLineCache.Find(tableLineAt, pa >> 6);
            if (!line) continue;
            for (uint32_t page : line->pages) {
                if (page >> 8 < mb0 || page >> 8 >= mb0 + 32 || !pidTags[page >> 13]) continue;
                // A page behind its guard is suspended already (Suspend and Resume keep the two in step), so it
                // isn't looked up.
                if (LookupCacheOn() && PageGuard(page)) continue;
                CodePage *const cp = FindCode(page);
                if (!cp) continue;
                CodePage &c = *cp;
                if (c.suspended || !c.trackable || c.stale || c.rechecking || !c.walk.n || c.walk.n == 0xff ||
                    c.walk.tlb || c.walk.ttb != ttb || c.watched != c.walk.walks)
                    continue;
                bool reads = false;
                for (uint8_t i = 0; i < c.walk.n; i++) reads |= c.walk.pa[i] == ttb + 4 * (page >> 8);
                if (!reads) continue;
                Suspend(page, c);
                c.noted = false;
                if (c.mvaCode && jit->HasCodeIn(page << 12, 4096)) jit->InvalidateCacheRange(page << 12, 4096);
                c.gated = true;
                // Gen 0 means never gated, so a wrap skips it.
                if (++gateGen == 0) ++gateGen;
                c.gateGen = gateGen;
                Gate &g = gates[page >> 10];
                if (!g.pages.empty() && (g.dacr != dacr || g.ttb != ttb)) g.pages.clear();
                g.dacr = dacr;
                g.ttb = ttb;
                g.pages.push_back({page, c.gateGen, &c});
                stats.slotGated++;
            }
        }
    }

    // The restore mapped 4 MB block (MVA >> 22) again: its gated pages resume where their walks still hold.
    void OpenGate(uint32_t block) {
        Gate &g = gates[block];
        if (g.pages.empty()) return;
        const bool same = g.ttb == cpuJitTtb(cpu) && g.dacr == cpuJitGetDomain(cpu);
        for (const GatePage &p : g.pages) {
            CodePage &c = *p.c;
            const uint32_t page = p.page;
            if (!c.gated || c.gateGen != p.gen) continue;
            c.gated = false;
            bool ok = same && c.suspended && !c.stale && c.trackable && !cpuJitTlbLive(cpu, page << 12);
            for (uint8_t k = 0; ok && k < c.walk.n; k++) ok = !std::memcmp(c.walk.word[k], &c.walk.value[k], 4);
            if (ok) {
                Resume(page, c);
                stats.slotGateResumes++;
            } else {
                stats.slotGateMisses++;
            }
        }
        g.pages.clear();
    }

    // The words of the keep lines in physical page pa, into words (16) as CodeWordsPa gives them.
    void KeepWordsPa(uint32_t pa, uint64_t *words) const {
        if (keepLineAt.empty()) return;
        for (uint32_t line = 0; line < 64; line++) {
            const auto it = keepLineAt.find((pa << 6) | line);
            if (it != keepLineAt.end()) words[line >> 2] |= uint64_t(keepLines[it->second].words) << ((line & 3) * 16);
        }
    }

    // Keeps a line's page list to the entries with words in it, each once.
    void CompactKeepPages(KeepLine &l, uint16_t li) {
        std::sort(l.pages.begin(), l.pages.end());
        l.pages.erase(std::unique(l.pages.begin(), l.pages.end()), l.pages.end());
        std::erase_if(l.pages, [&](uint32_t page) {
            const uint32_t at = recordAt[page];
            return at == kNoRecord || !UsesLine(filled[at >> 24][at & 0xffffff], li);
        });
        l.compactAt = std::max<size_t>(32, 2 * l.pages.size());
    }

    // An entry with no table words noted, which goes at the next guest TLB invalidation.
    void Unkept(uint32_t page) {
        anyUnkept = true;
        if (keepCompare) unkept.push_back(page);
    }

    // Notes the table words of a filled entry for host (writable when write) at page, so it can be kept (Filled).
    void NoteWords(Filled &f, const uint8_t *host, bool write) {
        ReleaseWords(f);
        f.words = kWordsNone;
        if (!keepOn || (memoryCost && !mva)) return;
        const uint8_t *words[kJitPageWords];
        uint32_t pas[kJitPageWords];
        const int n = cpuJitPageWords(cpu, f.page << 12, host, write, words, pas);
        if (n < 0) {
            Unkept(f.page);
            return;
        }
        bool watched = true;  // each word is marked, so a store to it comes to KeepWordsWritten
        for (int i = 0; i < n; i++) {
            // Lines by physical address: the host copy of RAM needn't be 64-byte aligned.
            const uint8_t *const at = words[i] - (pas[i] & 63);
            auto [it, added] = keepLineAt.try_emplace(pas[i] >> 6, 0);
            if (added) {
                keepLineCache.Erase(it->first);  // it may remember the line missing (FindOrNone)
                if (keepFree.empty()) {
                    if (keepLines.size() > 0xfffe) {  // no line index left: this entry isn't kept
                        keepLineCache.Erase(it->first);
                        keepLineAt.erase(it);
                        f.words = uint8_t(i);
                        ReleaseWords(f);
                        f.words = kWordsNone;
                        Unkept(f.page);
                        return;
                    }
                    it->second = uint16_t(keepLines.size());
                    keepLines.emplace_back();
                } else {
                    it->second = keepFree.back();
                    keepFree.pop_back();
                }
                KeepLine &l = keepLines[it->second];
                l.host = at;
                l.pa = pas[i] >> 6;
                l.changed = false;
                std::memcpy(l.copy, at, 64);
            }
            KeepLine &l = keepLines[it->second];
            l.uses++;
            f.line[i] = it->second;
            f.offset[i] = uint8_t(words[i] - at);
            std::memcpy(&f.value[i], words[i], 4);
            // Marking a page new to the code map flushes the host TLB, and the next GenChanged drops every entry
            // (this one too) with no store to it missed after.
            const uint16_t bit = uint16_t(1u << (f.offset[i] >> 2));
            if (!keepCompare && !(l.words & bit)) {
                if (cpuJitWatchTableWord(cpu, pas[i] & ~3u))
                    l.words |= bit;
                else
                    watched = false;
            }
            // A word that moved on since the copy: the next check looks at this line's entries whatever it holds then.
            if (std::memcmp(l.copy + f.offset[i], words[i], 4)) TouchKeep(it->second);
        }
        f.words = uint8_t(n);
        if (!watched) {
            ReleaseWords(f);
            f.words = kWordsNone;
            Unkept(f.page);
            return;
        }
        for (int i = 0; i < n; i++) {
            KeepLine &l = keepLines[f.line[i]];
            if (!l.pages.empty() && l.pages.back() == f.page) continue;
            l.pages.push_back(f.page);
            if (l.pages.size() > l.compactAt) CompactKeepPages(l, f.line[i]);
        }
        // An entry given its words here without SetPage (MapStoreWords) has to be in its MB's live list too.
        if (f.page >> 8 < wordHides.size()) NoteLive(f.page);
    }

    // keepCompare: drops the entries whose noted words moved on, from the page lists of the changed lines, and takes
    // the lines' copies again.
    void DropChanged() {
        for (size_t li = 0; li < keepLines.size(); li++) {
            if (!keepLines[li].host || !keepLines[li].changed) continue;
            stats.keepLinesChanged++;
            std::vector<uint32_t> &pages = scratchChanged;
            pages = keepLines[li].pages;
            for (uint32_t page : pages) {
                const uint32_t at = recordAt[page];
                if (at == kNoRecord) continue;
                const Filled &f = filled[at >> 24][at & 0xffffff];
                if (f.words == kWordsNone) continue;
                bool drop = false;
                for (uint8_t i = 0; i < f.words && !drop; i++) {
                    uint32_t now;
                    std::memcpy(&now, keepLines[f.line[i]].host + f.offset[i], 4);
                    drop = now != f.value[i];
                }
                if (drop) {
                    stats.keepDrops++;
                    RemoveFilled(at >> 24, at & 0xffffff);
                } else {
                    stats.keptPages++;
                }
            }
            KeepLine &l = keepLines[li];
            if (!l.host) continue;  // its last entry went
            std::memcpy(l.copy, l.host, 64);
            l.changed = false;
        }
    }

    // After PID changes (pid) and guest TLB invalidations (tlb) alone: entries below 32 MB go with a PID change
    // (unless kept by MVA), and with an invalidation each entry whose walk read a table word that now differs, or
    // that has none noted.
    // A changed line's copy is brought up to date once its entries are checked.
    void KeepPages(bool pid, bool tlb) {
        stats.keepClears++;
        if (mva) pid = false;
        bool changed = false;
        std::vector<uint16_t> &touched = scratchKeepTouched;
        touched.clear();
        const bool byTouch = !keepCompare && KeepTouchedOn();
        if (tlb && byTouch) {
            touched.swap(keepTouched);
            for (uint16_t li : touched) {
                KeepLine &l = keepLines[li];
                l.listed = false;
                if (!l.host) continue;
                stats.keepLineChecks++;
                l.changed = l.changed || std::memcmp(l.copy, l.host, 64) != 0;
                changed |= l.changed;
            }
            if (KeepVerify()) VerifyKeep();
        } else if (tlb) {
            for (KeepLine &l : keepLines) {
                if (!l.host) continue;
                stats.keepLineChecks++;
                l.changed = l.changed || std::memcmp(l.copy, l.host, 64) != 0;
                changed |= l.changed;
            }
        }
        // With no changed line and every entry noted, an invalidation leaves the entries at 32 MB and up as they are.
        // With keepCompare the entries with none noted go by their own list.
        const bool all = tlb && !keepCompare && (changed || anyUnkept);
        if (tlb && keepCompare) {
            if (changed) DropChanged();
            for (uint32_t page : unkept) {
                const uint32_t at = recordAt[page];
                if (at == kNoRecord || filled[at >> 24][at & 0xffffff].words != kWordsNone) continue;
                stats.keepDrops++;
                RemoveFilled(at >> 24, at & 0xffffff);
            }
            unkept.clear();
            anyUnkept = false;
            return;
        }
        if (all) anyUnkept = false;
        if (!all && !pid) return;  // no list changes, and with no line changed none needs its copy taken
        for (size_t d = 0; d < filled.size(); d++) {
            const bool low = d & 1;
            if (!all && !(pid && low)) continue;
            auto &list = filled[d];
            if (pid && low) {
                stats.keepDrops += list.size();
                for (Filled &f : list) DropFilled(f);
                list.clear();
                continue;
            }
            size_t kept = 0;
            for (Filled &f : list) {
                // A hidden entry's words are checked by ShowWord; its first-level word is a fault entry till then.
                bool drop = f.words == kWordsNone && !f.hidden;
                for (uint8_t i = 0; i < f.words && !drop && !f.hidden; i++) {
                    const KeepLine &l = keepLines[f.line[i]];
                    uint32_t now;
                    std::memcpy(&now, l.host + f.offset[i], 4);
                    drop = l.changed && now != f.value[i];
                }
                if (drop) {
                    stats.keepDrops++;
                    DropFilled(f);
                } else {
                    stats.keptPages++;
                    recordAt[f.page] = uint32_t(d) << 24 | uint32_t(kept);
                    list[kept++] = f;
                }
            }
            list.resize(kept);
        }
        if (changed) {
            const auto refresh = [&](KeepLine &l) {
                if (!l.host || !l.changed) return;
                stats.keepLinesChanged++;
                std::memcpy(l.copy, l.host, 64);
                l.changed = false;
            };
            if (byTouch) {
                for (uint16_t li : touched) refresh(keepLines[li]);
            } else {
                for (KeepLine &l : keepLines) refresh(l);
            }
        }
    }

    // FROND_JIT_KEEP_VERIFY: an entry whose noted word moved on while its line isn't marked changed would be kept by
    // the touched lines' check where comparing every line would drop it.
    void VerifyKeep() {
        for (const auto &list : filled)
            for (const Filled &f : list)
                for (uint8_t i = 0; f.words != kWordsNone && !f.hidden && i < f.words; i++) {
                    const KeepLine &l = keepLines[f.line[i]];
                    uint32_t now;
                    std::memcpy(&now, l.host + f.offset[i], 4);
                    if (now == f.value[i] || l.changed) continue;
                    fprintf(stderr, "jit: keep verify: page %05x word %08x was %08x now %08x, line not touched\n",
                            f.page, (l.pa << 6) | f.offset[i], f.value[i], now);
                    abort();
                }
    }

    static uint32_t FilledList(int access, uint32_t page) {
        return 2 * (access < 0 ? MMU_DOMAIN_UNKNOWN : access >> 2) + (page < 0x2000);
    }

    // The data cache hint's entries for page go for its new entry (cpuJitCostHintDropPage), its line entries only
    // when noted under another policy than the entry's.
    void HintDropPage(uint32_t page, bool afterAccess) {
        if (cpuJitCostHintDropPage(cpu, page << 12, cpuJitCostPagePolicy(cpu, page << 12, afterAccess)))
            stats.hintDropWalks++;
        else
            stats.hintDropSkips++;
    }

    void NoteFilled(uint32_t page, const uint8_t *host, bool write) {
        // Kept across PID changes and TLB invalidations with the memory cost model on, the data cache hint may hold
        // lines of this page noted under an earlier mapping with another policy; they go with the new entry. The
        // fill's access was the last one charged.
        if (memoryCost && mva) HintDropPage(page, true);
        // A hidden entry left for the page goes first (its word was mapped again with another entry, or its walk
        // changed), keeping the page table entry the caller just set.
        if (keepOn && !recordAt.empty() && recordAt[page] != kNoRecord) {
            const uint32_t at = recordAt[page], d0 = at >> 24, pos = at & 0xffffff;
            auto &old = filled[d0];
            const Filled f = old[pos];
            if (f.hidden) {
                if (page >> 8 < wordHides.size()) wordHides[page >> 8].Clear(page);
                if (pos + 1 != old.size()) {
                    old[pos] = old.back();
                    recordAt[old[pos].page] = d0 << 24 | pos;
                }
                old.pop_back();
                recordAt[page] = kNoRecord;
                if (!(uintptr_t(f.hidden) & 1)) UnlistWritable(page, f.hidden);
                ReleaseWords(f);
            }
        }
        if (const uint32_t t = cpuJitTtb(cpu); t != filledTtb) {
            filledMixed = filledTtb != ~0u;
            filledTtb = t;
        }
        const int access = cpuJitPageClientAccess(cpu, page << 12, privileged);
        const uint32_t d = FilledList(access, page);
        auto &list = filled[d];
        list.push_back({page, uint8_t(access < 0 ? 0 : access & 3)});
        domainChecked[d] = false;
        if (keepOn) {
            if (recordAt.empty()) recordAt.assign(size_t(1) << 20, kNoRecord);
            recordAt[page] = d << 24 | uint32_t(list.size() - 1);
        }
        if (gainAt) gainAt.Added(page, d, list.size() - 1);
        NoteWords(list.back(), host, write);
    }

    // XScale with FCSE table watching: pages of 1 KB subpages get entries (cpuJitSubpagedPage). FROND_JIT_NO_SUBPAGED=1
    // turns it off for comparisons.
    bool SubpagedFills() const {
        static const bool off = [] {
            const char *v = getenv("FROND_JIT_NO_SUBPAGED");
            return v && *v && strcmp(v, "0");
        }();
        return fcse && !arm920 && keepOn && !off;
    }

    // An entry for a page of 1 KB subpages (cpuJitSubpagedPage), just noted. Every access to such a page walks the
    // tables, so it stays only while its walk's words are watched: a store to one drops it (KeepWordsWritten).
    void KeepSubpaged(uint32_t page) {
        const uint32_t at = recordAt.empty() ? kNoRecord : recordAt[page];
        if (at != kNoRecord && filled[at >> 24][at & 0xffffff].words != kWordsNone) {
            stats.subpagedFills++;
            return;
        }
        stats.subpagedUnkept++;
        if (at != kNoRecord) RemoveFilled(at >> 24, at & 0xffffff);
        else DropFilled(Filled{page, 0});
    }

    // A read-only entry made writable: its words are noted again for the store, or it goes at the next invalidation.
    // It stays listed by the domain and AP it was filled with, so if the TLB now holds others it isn't kept. With
    // write false, a read-only entry given a store word mask (MapStoreWords): noted for reads, as its entry stays.
    void NoteWritable(uint32_t page, const uint8_t *host, bool write = true) {
        if (!keepOn || (memoryCost && !mva) || recordAt.empty() || recordAt[page] == kNoRecord) return;
        const uint32_t at = recordAt[page];
        Filled &f = filled[at >> 24][at & 0xffffff];
        const int access = cpuJitPageClientAccess(cpu, page << 12, privileged);
        if (FilledList(access, page) != at >> 24 || (access >= 0 && f.client != (access & 3))) {
            ReleaseWords(f);
            f.words = kWordsNone;
            Unkept(f.page);
            return;
        }
        NoteWords(f, host, write);
    }

    // Only the DACR changed since the pages were filled, so each page has the mapping and
    // TLB entry it was filled with. Pages in domains that lost rights (and pages whose
    // domain wasn't known) are checked again: a writable entry the MMU now allows reads
    // only on goes read-only, and an entry it allows no reads on is dropped. The rest grant
    // no more than the MMU does now, so the work goes with the pages in those domains.
    void CheckDomains(uint32_t from, uint32_t to) {
        stats.domainChecks++;
        for (unsigned d = 0; d < 16; d++) {
            const uint32_t before = (from >> (2 * d)) & 3, now = (to >> (2 * d)) & 3;
            if (mmuDomainRank(now) < mmuDomainRank(before))
                for (unsigned low = 0; low < 2; low++) CheckDomain(2 * d + low, now);
        }
        for (unsigned low = 0; low < 2; low++) CheckDomain(2 * MMU_DOMAIN_UNKNOWN + low, 0);
        // Once every checked list has seen the whole log it can start again.
        if (!gainLog.empty()) {
            for (size_t d = 0; d < filled.size(); d++)
                if (domainChecked[d] && gainSeen[d] != gainLog.size()) return;
            gainLog.clear();
            gainSeen.fill(0);
        }
    }

    // The pages of one domain (filled[d]) whose two DACR bits are now bits.
    void CheckDomain(uint32_t d, uint32_t bits) {
        stats.domainLists++;
        if (domainChecked[d] && checkedBits[d] == bits) {
            if (gainSeen[d] == gainLog.size()) {
                stats.domainSkips++;
                return;
            }
            if (CheckGained(d, bits)) return;
        }
        auto &list = filled[d];
        if (keepOn) {
            size_t kept = 0;
            for (Filled &f : list) {
                if (!CheckEntry(f, bits)) continue;
                recordAt[f.page] = d << 24 | uint32_t(kept);
                list[kept++] = f;
            }
            list.resize(kept);
        } else {
            jitFilterList(list, d, gainAt, [&](Filled &f) { return CheckEntry(f, bits); });
        }
        domainChecked[d] = true;
        checkedBits[d] = uint8_t(bits);
        gainSeen[d] = uint32_t(gainLog.size());
    }

    // One entry of a list checked at DACR bits: false when it was dropped.
    [[gnu::always_inline]] bool CheckEntry(Filled &f, uint32_t bits) {
        const unsigned access = bits == 3 ? 3 : bits == 1 ? f.client : 0;
        // A hidden entry is changed where it waits (its page table entry is null).
        uint8_t *const entry = f.hidden ? f.hidden : (*pages)[f.page];
        const bool writableEntry = entry && !(uintptr_t(entry) & 1);
        if (writeWords && !(access & 2)) (*writeWords)[f.page] = nullptr;
        if (hintWords) {
            if (!(access & 2)) (*hintWords)[f.page] = nullptr;
            hintRefused[f.page] = 0;
        }
        if (!(access & 1) || (writableEntry && !(access & 2))) {
            if (writableEntry) {
                const auto it = writable.find(entry);
                if (it != writable.end()) {
                    std::erase(it->second, f.page);
                    Unlisted(f.page);
                    if (it->second.empty()) writable.erase(it);
                }
            }
            if (access & 1) {
                if (f.hidden) f.hidden = ReadOnly(entry);
                else SetPage(f.page, ReadOnly(entry));
                stats.pageReadOnly++;
            } else {
                SetPage(f.page, nullptr);
                if (keepOn) recordAt[f.page] = kNoRecord;
                ReleaseWords(f);
                stats.pageDrops++;
                return false;
            }
        }
        return true;
    }

    // A list last checked at bits, since when only pages in gainLog gained: the full check would change only the
    // entries of those pages and of pages hintRefused holds, so only those are checked. False when there are too many
    // and the caller checks it in full. Only without keepOn (recordAt isn't kept up here).
    [[gnu::noinline]] bool CheckGained(uint32_t d, uint32_t bits) {
        auto &c = gainCandidates;
        c.assign(gainLog.begin() + gainSeen[d], gainLog.end());
        if (hintWords)
            for (uint32_t p : refusedPages)
                if (hintRefused[p]) c.push_back(p);
        if (c.size() > 32) return false;
        stats.domainPartials++;
        if (!c.empty() && (gainAt || gainAt.Make(filled)) && GainVerify()) VerifyGained();
        if (!jitFilterPages(filled[d], d, gainAt, c, [&](Filled &f) { return CheckEntry(f, bits); }))
            stats.domainWalks++;
        gainSeen[d] = uint32_t(gainLog.size());
        if (hintWords) std::erase_if(refusedPages, [&](uint32_t p) { return !hintRefused[p]; });
        return true;
    }

    static bool GainVerify() {
        static const bool on = KeepEnv("FROND_JIT_GAIN_VERIFY", false);
        return on;
    }

    // FROND_JIT_GAIN_VERIFY: every entry has to be where gainAt says, and every place it says has to have its entry.
    void VerifyGained() {
        const auto miss = [](uint32_t page) {
            fprintf(stderr, "jit: gain verify: page %05x isn't where the index has it\n", page);
            abort();
        };
        size_t entries = 0, places = 0;
        for (size_t d = 0; d < filled.size(); d++)
            for (size_t i = 0; i < filled[d].size(); i++) {
                const uint32_t v = gainAt[filled[d][i].page];
                if (v == JitPageIndex::kMany) continue;
                if (v != JitPageIndex::Value(uint32_t(d), i)) miss(filled[d][i].page);
                entries++;
            }
        for (uint32_t page = 0; page < 1u << 20; page++)
            places += gainAt[page] != JitPageIndex::kNone && gainAt[page] != JitPageIndex::kMany;
        if (places != entries) miss(~0u);
    }

    // An entry for page may now grant more than its list's last CheckDomain left: that list is checked in full next
    // time (every list when the page's isn't known).
    void DomainGains(uint32_t page) {
        if (keepOn && !recordAt.empty() && recordAt[page] != kNoRecord) {
            domainChecked[recordAt[page] >> 24] = false;
        } else if (keepOn || gainLog.size() >= kGainLogMax) {
            domainChecked.fill(false);
            gainLog.clear();
            gainSeen.fill(0);
        } else {
            gainLog.push_back(page);
        }
    }

    void CheckGen() {
        const uint64_t g = cpuJitPageGen(cpu);
        if (g != gen) GenChanged(g);
    }

    // After a callback access through the MMU, which may have filled a code page's TLB entry.
    void AfterFill() {
        if (fillWatch) TakeFills(false);
    }

    [[gnu::noinline]] void GenChanged(uint64_t g) {
        if (arm1136) {
            ClearArm1136Pages();
            gen = g;
            return;
        }
        const uint32_t d = cpuJitGetDomain(cpu);
        uint32_t epoch, pid, tlb;
        cpuJitSoftFlushes(cpu, &epoch, &pid, &tlb);
        // Every epoch step since the last look was a PID change or a guest TLB invalidation.
        const bool softable = keepOn && gen != ~0ull && epoch - softEpoch == (pid - softPid) + (tlb - softTlb);
        // With the memory cost model only by MVA: the hint is by MVA, so a PID change leaves it right too, and a
        // filled entry drops the hint's entries for its page (NoteFilled).
        const bool soft = softable && (!memoryCost || mva);
        const bool keepPid = pid != softPid, keepTlb = tlb != softTlb;
        softEpoch = epoch, softPid = pid, softTlb = tlb;
        if (stats.on && softable && !soft && memoryCost && hinted && (g >> 32) != (gen >> 32)) SnapHint();
        if (soft && (g >> 32) != (gen >> 32)) {
            KeepPages(keepPid, keepTlb);
            if (d != domains) CheckDomains(domains, d);
        } else if (gen == ~0ull || (g >> 32) != (gen >> 32))
            ClearPages();
        else if (d != domains)
            CheckDomains(domains, d);
        gen = g;
        domains = d;
        CheckFetch();
    }

    void Fault() { jit->HaltExecution(kFault); }

    // FROND_JIT_STATS with the memory cost model, not by MVA: the hint's load and store entries before a clear the soft
    // path would have left, for the callbacks that follow to count the lines it held (hintHeldReads, hintHeldWrites).
    std::vector<uint32_t> hintSnap;
    void SnapHint() {
        stats.hintSoftClears++;
        const uint32_t *h = cpuJitCostHint(cpu);
        hintSnap.assign(h, h + 3072);
    }
    void NoteHintHeld(uint32_t va, bool write) {
        const uint32_t *h = cpuJitCostHint(cpu);
        // The hint notes MVAs; below 32 MB they share the VA's index bits.
        const uint32_t pid = va < 0x02000000u ? cpuGetPid(cpu) : 0, mva = va | pid;
        const uint32_t i = write ? 1024 + ((va >> 4) & 2047) : (va >> 5) & 1023;
        const uint32_t key = mva & (write ? ~15u : ~31u);
        if (pid && h[i] == key) (write ? stats.hintMvaWrites : stats.hintMvaReads)++;
        if (!hintSnap.empty() && hintSnap[i] == key && h[i] != key)
            (write ? stats.hintHeldWrites : stats.hintHeldReads)++;
    }

    // A failed access: a guest fault (fsr set) for the data abort, or a refused one for
    // the interpreter. The run leaves at the check right after the access, so it's the
    // instruction's last; the first fault is kept all the same.
    [[gnu::cold, gnu::noinline]] void AccessFailed(uint32_t va, unsigned size, bool write, uint_fast8_t fsr) {
        if (fsr && !dataAbort.set) {
            stats.aborts++;
            dataAbort = {true, {va, uint8_t(fsr), uint8_t(size), write}};
        } else if (!fsr && !refused.set && !dataAbort.set) {
            refused = {true, {va, 0, uint8_t(size), write}};
        }
        if (stats.on) stats.faultAccess[va | uint64_t(size) << 32 | uint64_t(write) << 40]++;
        Fault();
    }

    // Interpret first: a block is compiled once its start has been reached `hot` times.
    // Before that the run ends there and the interpreter runs the code up to its next taken
    // branch, so code that runs once (an application starting) is never compiled. Counts are
    // kept by PC and Thumb state in a small direct-mapped table; another PC landing on the
    // same entry starts it again. Emptied with the cache.
    struct Heat {
        uint32_t key = 0, count = 0;
    };
    static constexpr unsigned kHeatBits = 14;
    std::vector<Heat> heat = std::vector<Heat>(size_t(1) << kHeatBits);
    uint32_t hot = 1;
#ifdef FROND_PXA270_CONTEXT_HEAT
    struct ContextHeat {
        uint64_t key = 0;
        uint32_t count = 0;
    };
    std::vector<ContextHeat> contextHeat;
    uint32_t heatTtb = 0;
    bool chooseContextHeat = false;
    bool chooseKernelHeat = false;
#endif

    bool ShouldCompile(A32::VAddr pc, bool thumb) override {
        if (GuardsInstructionLines()) {
            if ((!arm1136 && thumb) || (pc & (thumb ? 1u : 3u))) {
                jit->HaltExecution(kInterpret);
                return false;
            }
            if (!OpenInstructionLine(pc, false) &&
                !(arm1136 && pc == jit->Regs()[15] && TicksLeft() > 0 &&
                  cpuArm1136FetchLine(cpu, pc, thumb) && OpenInstructionLine(pc, false))) {
                MarkGuardMiss(pc);
                return false;
            }
        }
        if (Guarded(pc)) {
            MarkGuardMiss(pc);
            return false;
        }
        if (hot <= 1) return true;
        const uint32_t pcKey = pc | uint32_t(thumb);  // PC is even
#ifdef FROND_PXA270_CONTEXT_HEAT
        if (!contextHeat.empty()) {
            const uint64_t key = (uint64_t(heatTtb) << 32) | pcKey;
            const uint32_t hash = (pcKey ^ (heatTtb >> 14)) * 0x9e3779b1u;
            ContextHeat &h = contextHeat[hash >> (32 - kHeatBits)];
            if (h.key != key) h = ContextHeat{key, 0};
            if (++h.count >= hot) return true;
        } else
#endif
        {
            Heat &h = heat[(pcKey * 0x9e3779b1u) >> (32 - kHeatBits)];
            if (h.key != pcKey) h = Heat{pcKey, 0};
            if (++h.count >= hot) return true;
        }
        stats.cold++;
        jit->HaltExecution(kCold);
        return false;
    }

    void AfterIo() {
        // With deadline checks the run ends after this instruction (the check tests kDeadline alone).
        if (*slowPath) jit->HaltExecution(arm920 ? kSlowPath : kSlowPath | kDeadline);
        if (memoryCost) Charged();
    }
    // The run's cycles left and the block's position, read in place (A32::Jit::FrondLiveStateNow). The
    // ticks slot is taken at the first use in each run.
    mutable A32::Jit::FrondLiveState live{};
    uint32_t *pendingCharge = nullptr;  // cpuJitPendingChargeSlot
    const uint32_t *slowPath = nullptr;  // cpuJitSlowPathSlot
    const A32::Jit::FrondLiveState &Live() const {
        if (!live.ticks) live = jit->FrondLiveStateNow();
        return live;
    }
    int64_t TicksLeft() const { return Live().ticks ? *live.ticks : 0; }
    uint32_t CyclesInBlock() const { return Live().cycles_in_block ? *live.cycles_in_block : 0; }

    // jitRanNow for this run, which is the one running.
    uint32_t RanNow() const {
        const int64_t ran = (int64_t(budget) - TicksLeft()) >> model.shift;
        return ran <= 0 ? 0 : uint32_t(std::min<int64_t>(ran, UINT32_MAX));
    }

    // Fast at Original (cpuJitMemoryCost): generated loads and stores check the CPU's data cache
    // hint (cpuJitCostHint) before the page table, and come to the callbacks unless the hint
    // says the access hits or joins a write buffer entry, at no charge. The callbacks charge the
    // data cache and region model. Charged moves each callback's charges from the CPU's pending
    // charge into the run's cycles left, so block links and the dispatcher stop the run where the
    // interpreter would. Code is compiled with the hint check while this is set (frond_cost_hint_on).
    bool memoryCost = false;
    // The lite cost model (cpuJitCostLite): code compiled while it's set sends hint misses to the thunks.
    bool costLite = false;
    bool inRun = false;  // jit.Run is in progress for this level
    bool hinted = true;  // without the hint (jitSetCostHint), the page table stays empty while memoryCost is set

    // Only from memory and coprocessor callbacks: on ARM64 their calls take Xticks back afterwards.
    void Charged() {
        if (inRun && *pendingCharge) ChargedNow();
    }
    __attribute__((noinline)) void ChargedNow() {
        if (const uint32_t charge = std::exchange(*pendingCharge, 0)) {
            Live();
            const int64_t left = *live.ticks -= int64_t(charge) << model.shift;
            // Past the budget the run ends at the next link: hits needn't come here.
            if (left <= 0) cpuJitCostHalted(cpu);
            // Before the block's last instruction, the instructions up to it no longer fit: the run
            // ends after this one and the interpreter goes on from there.
            const uint32_t through = CyclesInBlock(), guard = *live.block_guard;
            if (through && through <= guard && left <= int64_t(guard)) jit->HaltExecution(kDeadline);
        }
    }

    // A read of the delay counter (cpuSetDelayCounter), done and charged, by a loop that waits for it:
    //     L: LDR Rd,[Rn,#imm]; SUB Rd,Rd,Rs; CMP Rd,Rl; BCC L
    // A pass changes only Rd and the flags and always takes the same clocks, so once two reads give those, the passes
    // that would only go round again are taken off the run at once and this read is the last of them. It stays a few
    // passes short of the run's end, so the run stops where it would have.
    struct {
        uint32_t pc = 0, start = 0, limit = 0;
        int64_t left = 0;
        uint64_t calls = 0;
        bool again = false;  // the last read's pass went back to pc, in this run
    } delay;
    void DelayLoop(uint32_t va, uint32_t &v) {
        const uint32_t pc = *delayPc;
        const uint64_t calls = stats.reads + stats.writes;
        const bool again = std::exchange(delay.again, false);
        const bool same = delay.pc == pc && delay.calls + 1 == calls;
        delay.pc = pc;
        delay.calls = calls;
        if (!same || *slowPath) return;
        // Rs and Rl are the state's only while the load is its block's first instruction.
        uint32_t w[4];
        const uint32_t at = pc < 0x02000000u ? pc | cpuGetPid(cpu) : pc;
        Live();
        if (!live.ticks || !cpuInspectRead(cpu, at, w, sizeof w) || (w[0] & 0xfff00000u) != 0xe5900000u ||
            CyclesInBlock() != model.Ticks(false, w[0]))
            return;
        const uint32_t rd = (w[0] >> 12) & 15, rn = (w[0] >> 16) & 15, rs = w[1] & 15, rl = w[2] & 15;
        if ((w[1] & ~15u) != (0xe0400000u | rd << 16 | rd << 12) || (w[2] & ~15u) != (0xe1500000u | rd << 16) ||
            w[3] != 0x3afffffbu || rd == 15 || rn == 15 || rs == 15 || rl == 15 || rd == rn || rd == rs || rd == rl)
            return;
        const auto &r = jit->Regs();
        const uint32_t start = r[rs], limit = r[rl];
        const int64_t pass = delay.left - *live.ticks;
        if (again && delay.start == start && delay.limit == limit && v - start < limit && pass > 0) {
            const uint64_t clocks = cpuJitDelayClocks(cpu, va, limit - (v - start));
            const int64_t room = (*live.ticks - int64_t(*live.block_guard)) / pass - 3;
            const int64_t passes = std::min<int64_t>((clocks + pass - 1) / pass, room);
            if (clocks && passes > 0) {
                *live.ticks -= passes * pass;
                cpuJitDelayRead(cpu, va, &v);
                delaySkips.fetch_add(uint64_t(passes), std::memory_order_relaxed);
            }
        }
        delay.start = start;
        delay.limit = limit;
        delay.left = *live.ticks;
        delay.again = v - start < limit;
    }

    // ARM925T: an access that went to on-chip RAM gives its page an entry, as Read and Write do for primary RAM.
    void MapSram(uint32_t va, bool write) {
        const uint32_t page = va >> 12;
        uint8_t *const entry = (*pages)[page];
        if (entry && !(write && (uintptr_t(entry) & 1))) return;
        uint8_t *const host = cpuJitSramPage(cpu, va, write);
        if (!host || (uintptr_t(host) & 1)) return;
        write ? stats.writeMaps++ : stats.pageFills++;
        SetPage(page, write ? host : ReadOnly(host));
        if (write) writable[host].push_back(page);
        if (entry) NoteWritable(page, host);
        else NoteFilled(page, host, write);
    }

    template <typename T, bool fromCode = false>
    T Read(A32::VAddr va) {
        T v{};
        stats.reads++;
        stats.NoteCallback(va, false);
        if (arm1136) {
            if (!cpuArm1136JitMemory(cpu, va, sizeof(T), &v, false)) AccessFailed(va, sizeof(T), false, 0);
            else MapArm1136Page(va, false);
            return v;
        }
        if (arm926Blocks) {
            uint64_t* hits = stats.on ? &stats.arm926ReadHits : nullptr;
            if (!cpuArm926JitRead(cpu, va, sizeof(T), &v, arm926ReadLines.get(), hits))
                AccessFailed(va, sizeof(T), false, 0);
            return v;
        }
        if (stats.on && memoryCost) NoteHintHeld(va, false);
        // A load the hint sent here from a page with an entry: only its charge is left to do.
        if constexpr (fromCode && sizeof(T) <= 4) {
            if (memoryCost && hinted && !arm920 && !(va & (sizeof(T) - 1))) {
                const uint32_t at = Mva(va), page = at >> 12;
                const uint8_t *entry = (*pages)[page];
                if (!entry && !wordHides.empty() && ShowEntry(page)) entry = (*pages)[page];
                const uint8_t *const host =
                    reinterpret_cast<const uint8_t *>(uintptr_t(entry) & ~uintptr_t(1)) + (va & 0xfffu);
                if (entry && cpuJitPlainLoad(cpu, at, host)) {
                    std::memcpy(&v, host, sizeof(T));
                    AfterIo();
                    return v;
                }
            }
        }
        // ARM920T device accesses go through the lean path.
        if (!arm920) {
            bool ok;
            if (const int io = cpuJitIoRead(cpu, va, sizeof(T), &v, &ok, gen)) {
                if (!ok) {
                    AccessFailed(va, sizeof(T), false, 10);
                    return 0;
                }
                if (io == 2) GenChanged(cpuJitPageGen(cpu));
                AfterIo();
                if constexpr (fromCode && sizeof(T) == 4)
                    if (delayPc) DelayLoop(va, v);
                if (arm925) MapSram(va, false);
                return v;
            }
        }
        // An entry hidden behind a word that came back (ShowEntry): an aligned read goes to it as translated code's would.
        if (!wordHides.empty()) {
            const uint32_t page = Mva(va) >> 12;
            if (!(*pages)[page] && ShowEntry(page) && !memoryCost && !(va & (sizeof(T) - 1))) {
                stats.lazyReads++;
                const uint8_t *host = reinterpret_cast<const uint8_t *>(uintptr_t((*pages)[page]) & ~uintptr_t(1));
                std::memcpy(&v, host + (va & 0xfffu), sizeof(T));
                return v;
            }
        }
        // The ARM920T's lean path refuses without setting fsr: that's an exit, not a guest abort.
        uint_fast8_t fsr = 0;
        if (!cpuJitRead(cpu, va, sizeof(T), &v, &fsr)) {
            // A data abort taken here: the access goes again, from the start, when the handler mapped it and came
            // back to the instruction.
            const InRun taken = fromCode && accessPc && !fsr && sizeof(T) <= 4 ? AbortInRun(va, sizeof(T), false)
                                                                               : InRun::no;
            if (taken == InRun::again) return Read<T>(va);
            if (taken == InRun::no) AccessFailed(va, sizeof(T), false, fsr);
            return 0;
        }
        // Only aligned reads land here for pages the table could hold; fill it.
        CheckGen();
        AfterFill();
        if (memoryCost) {
            AfterIo();
            if (!hinted) return v;
        }
        const uint32_t page = Mva(va) >> 12;
        if (!(*pages)[page]) {
            uint8_t *host = cpuJitReadPage(cpu, va);
            const bool subpaged = !host && SubpagedFills() && (host = cpuJitSubpagedPage(cpu, va, false));
            if (host && !(uintptr_t(host) & 1)) {
                stats.pageFills++;
                if (saLate) cpuJitNoteSaDataPage(cpu, va, false);
                SetPage(page, ReadOnly(host));
                NoteFilled(page, host, false);
                if (subpaged) KeepSubpaged(page);
            } else if (!memoryCost) {
                AfterIo();
            }
        }
        return v;
    }

    template <typename T, bool fromCode = false>
    void Write(A32::VAddr va, T v) {
        stats.writes++;
        stats.NoteCallback(va, true);
        if (arm1136) {
            if (!cpuArm1136JitMemory(cpu, va, sizeof(T), &v, true)) AccessFailed(va, sizeof(T), true, 0);
            else MapArm1136Page(va, true);
            return;
        }
        if (arm926Blocks) {
            const bool ok = arm926WriteLines ? cpuArm926JitWrite(cpu, va, sizeof(T), &v, arm926WriteLines.get())
                                             : cpuArm926JitMemory(cpu, va, sizeof(T), &v, true);
            if (!ok) AccessFailed(va, sizeof(T), true, 0);
            return;
        }
        if (stats.on && memoryCost) NoteHintHeld(va, true);
        // A word of a page the guest may write whole that has flagged lines: a first-level table word, mostly.
        if constexpr (fromCode && sizeof(T) == 4) {
            if (memoryCost && hinted && hintWords && !(va & 3)) {
                const uint32_t at = Mva(va), page = at >> 12;
                const uint64_t *const mask = (*hintWords)[page];
                if (mask && mask[kMaskAllowed] == 15 &&
                    cpuJitPlainStore(cpu, at, reinterpret_cast<uint8_t *>(uintptr_t((*pages)[page]) & ~uintptr_t(1)) +
                                                  (va & 0xfffu), v)) {
                    CheckGen();
                    AfterFill();
                    AfterIo();
                    return;
                }
            }
        }
        if constexpr (sizeof(T) <= 4) {
            if (arm920) {
                // Device pages and RAM code pages never share a page, so the order of the two tables doesn't
                // matter; the device one (ring words) is the busier.
                if (const int device = cpuJitLeanDeviceWrite(cpu, va, sizeof(T), uint32_t(v), RanNow())) {
                    if (device < 0) {
                        AccessFailed(va, sizeof(T), true, 0);
                        return;
                    }
                    CheckGen();
                    AfterFill();
                    AfterIo();
                    return;
                }
                if (!memoryCost && cpuJitCodePageWrite(cpu, va, sizeof(T), uint32_t(v))) {
                    if (writeWords && !(*writeWords)[Mva(va) >> 12]) MapStoreWords(va);
                    AfterIo();
                    return;
                }
            }
        }
        if (!arm920) {
            bool ok;
            if (const int io = cpuJitIoWrite(cpu, va, sizeof(T), &v, &ok, gen)) {
                if (!ok) {
                    AccessFailed(va, sizeof(T), true, 10);
                    return;
                }
                if (io == 2) GenChanged(cpuJitPageGen(cpu));
                AfterIo();
                if (arm925) MapSram(va, true);
                return;
            }
        }
        if (!wordHides.empty())
            if (const uint32_t page = Mva(va) >> 12; !(*pages)[page]) ShowEntry(page);
        uint_fast8_t fsr = 0;
        if (!cpuJitWrite(cpu, va, sizeof(T), &v, &fsr)) {
            const InRun taken = fromCode && accessPc && !fsr && sizeof(T) <= 4 ? AbortInRun(va, sizeof(T), true)
                                                                               : InRun::no;
            if (taken == InRun::again) return Write<T>(va, v);
            if (taken == InRun::no) AccessFailed(va, sizeof(T), true, fsr);
            return;
        }
        // A RAM page the guest may store to in this mode: map it writable. Unaligned stores
        // also land here for pages that already are.
        CheckGen();
        AfterFill();
        if (memoryCost) {
            Charged();
            if (!hinted) {
                AfterIo();
                return;
            }
        }
        const uint32_t page = Mva(va) >> 12;
        uint8_t *const entry = (*pages)[page];
        if (!entry || (uintptr_t(entry) & 1)) {
            uint8_t *host = cpuJitWritePage(cpu, va);
            const bool subpaged = !host && SubpagedFills() && (host = cpuJitSubpagedPage(cpu, va, true));
            if (host && !(uintptr_t(host) & 1)) {
                stats.writeMaps++;
                if (saLate) cpuJitNoteSaDataPage(cpu, va, true);
                SetPage(page, host);
                writable[host].push_back(page);
                if (!entry) NoteFilled(page, host, true);
                else NoteWritable(page, host);
                if (subpaged) KeepSubpaged(page);
            } else if (entry && writeWords && !memoryCost && !(*writeWords)[page]) {
                // A page with subpages that take no stores keeps its read-only entry and may get a mask.
                MapStoreWords(va);
            } else if (entry && hintWords && memoryCost && !(*hintWords)[page]) {
                MapHintWords(va);
            }
        }
        AfterIo();
    }

    // A store to a code page that cpuJitCodePageWrite took, or to a page with subpages that take no stores: the MMU
    // allows stores there in this mode, so the page's read-only entry, when it has one for the same host page,
    // gets the page's store word mask. Its words are noted again (NoteWritable) for reads: the entry stays read-only,
    // and a page with subpages that take no stores (KData) can't be noted for stores, so it would go at every TLB
    // invalidation. The mask goes with any change of the entry (SetPage) or loss of the domain's write rights.
    void MapStoreWords(uint32_t va) {
        const uint32_t page = Mva(va) >> 12;
        uint8_t *const entry = (*pages)[page];
        if (!entry || !(uintptr_t(entry) & 1)) return;
        uint8_t *const host = (uint8_t *)(uintptr_t(entry) & ~uintptr_t(1));
        const uint64_t *const words = cpuJitStoreWords(cpu, va, host);
        if (!words) return;
        NoteWritable(page, host, false);
        (*writeWords)[page] = words;
        DomainGains(page);
        stats.wordMaps++;
    }

    // A store the MMU allowed to a page with a read-only entry (XScale, with the hint): the page's store word mask
    // when its subpages don't all take stores or it has flagged lines (cpuJitSubpagedStoreWords). FROND_JIT_NO_HINT_WORDS=1 turns it off.
    void MapHintWords(uint32_t va) {
        const uint32_t page = Mva(va) >> 12;
        uint8_t *const entry = (*pages)[page];
        if (!entry || !(uintptr_t(entry) & 1)) return;
        if (hintRefused[page]) {
            stats.hintWordRefusalSkips++;
            return;
        }
        const uint8_t *const host = (const uint8_t *)(uintptr_t(entry) & ~uintptr_t(1));
        uint64_t mask[16];
        uint32_t allowed = 0;
        if (!cpuJitSubpagedStoreWords(cpu, va, host, mask, &allowed)) {
            stats.hintWordRefusals++;
            // Every subpage writable and no line flagged: no mask while the entry and the domain's rights stay. Other refusals may hang on passing state (a native call) and aren't kept.
            if (allowed == 15) {
                hintRefused[page] = 1;
                refusedPages.push_back(page);
                if (refusedPages.size() > 64) std::erase_if(refusedPages, [&](uint32_t p) { return !hintRefused[p]; });
            }
            return;
        }
        auto &m = hintMasks[uintptr_t(host) | allowed];
        if (!m) {
            // A handful in practice; past this the pages go through the callbacks as before.
            if (hintMasks.size() > 256) {
                hintMasks.erase(uintptr_t(host) | allowed);
                return;
            }
            m = std::make_unique<uint64_t[]>(kMaskAllowed + 1);
            m[kMaskAllowed] = allowed;
        }
        std::memcpy(m.get(), mask, sizeof mask);
        (*hintWords)[page] = m.get();
        auto &list = hintPages[host];
        if (std::find(list.begin(), list.end(), page) == list.end()) list.push_back(page);
        DomainGains(page);
        stats.hintWordMaps++;
    }

    bool translatingThumb = false;
    std::optional<std::uint32_t> MemoryReadCode(A32::VAddr va) override {
        if (GuardsInstructionLines()) {
            const auto line = va & ~31u;
            const auto* memo = arm1136 ? &direct->Line(va) : nullptr;
            const auto* words = memo && memo->tag == (line | 1u) ? &memo->words : nullptr;
            if (!words) {
                const auto saved = arm926Code.find(line);
                if (saved == arm926Code.end()) return std::nullopt;
                words = &saved->second;
            }
            const auto word = (*words)[(va & 31) / 4];
            if (arm1136 && privileged && !translatingThumb && !model.on)
                return Arm1136CompiledWord(word);
            return word;
        }
        if (arm926) {
            if ((va & ~31u) != arm926Line || !arm926Words) return std::nullopt;
            return arm926Words[(va & 31) / 4];
        }
        NoteCode(va);
        uint32_t w;
        if (!cpuJitFetch(cpu, va, &w)) return std::nullopt;
        return w;
    }

    bool PreCodeReadHook(bool thumb, A32::VAddr pc, A32::IREmitter &ir) override {
        const auto start = A32::LocationDescriptor{ir.block.Location()}.PC();
        if (pc == start) stats.NoteTranslated(pc);
        if (GuardsInstructionLines()) {
            if ((pc ^ start) >> 5) {
                ir.SetTerm(IR::Term::LinkBlock{ir.current_location});
                return false;
            }
            translatingThumb = thumb;
            const auto word = MemoryReadCode(pc & ~3u);
            // MSR CPSR_c can update only the interrupt mask in place. The slot
            // returns a mode change or pending interrupt to the interpreter.
            const bool mask = word && arm1136 && privileged && !thumb && !model.on &&
                Arm1136DirectPsr(*word);
            const bool crc = arm1136 && privileged && !thumb && !model.on && word == arm1136CrcWords[0] &&
                             Arm1136CrcOn() && Arm1136CrcHead(pc, [this](uint32_t va) { return MemoryReadCode(va); });
            const bool plain = word && (arm1136 ? cpuArm1136JitPlain(*word, thumb, pc) &&
                                                      !cpuArm1136CallStopAt(cpu, pc, thumb)
                                                : !thumb && cpuArm926JitBlockWord(*word, cpuArm926JitCacheRuns()));
            if (word && !crc && (mask || plain)) {
                if (pc == start) blocks++;
                return true;
            }
            ir.SetTerm(IR::Term::Interpret(ir.current_location));
            return false;
        }
        if (arm926) {
            const auto word = MemoryReadCode(pc & ~3u);
            if (word && jitArm926Plain(*word, thumb, pc)) {
                if (pc == start) blocks++;
                return true;
            }
            ir.SetTerm(IR::Term::Interpret(ir.current_location));
            return false;
        }
        if (codeBoundaryShift && (pc >> codeBoundaryShift) != (start >> codeBoundaryShift)) {
            ir.SetTerm(IR::Term::LinkBlock{ir.current_location});
            return false;
        }
        const bool marked = arm920 && cpuJitAccessPcMarked(cpu, pc);
        const bool startBlocks = arm920 && cpuJitAccessPcsStartBlocks(cpu);
        const bool startsBlock = marked && startBlocks;
        if (!AccessPcSplit(startBlocks, startsBlock, pc, ir)) return false;
        uint32_t word = 0;
        const bool ok = CodeReadHook(thumb, arm920, sharedHigh, quiet925, pc, ir, [&](uint32_t at, uint32_t &w) {
            const bool plain = cpuJitFetch(cpu, at & ~3u, &w) && cpuJitPlain(cpu, at, w, thumb) &&
                               TrackableCode(CodePageOf(at) << 12);
            if (plain && pc == A32::LocationDescriptor{ir.block.Location()}.PC()) blocks++;
            word = w;
            return plain;
        });
        if (ok) NoteAccessPc(thumb, word, marked, startsBlock, pc, ir);
        return ok;
    }

    // Compile thread. The snapshot runs from pc up to the first instruction that surely
    // ends the block (whole: up to the block length limit), stopping early at one the JIT
    // can't run, as the hook would.
    uint32_t maxInstructions = 0;
    bool fixedPoint = false;

    // Shadow cache of rejected jobs, bounded per guest privilege level.
    struct ReuseProbe {
        uint32_t ttb = 0, pc = 0;
        uint8_t tag = 0;
        bool thumb = false, occupied = false;
        std::vector<uint32_t> words;
        std::vector<uint8_t> read, fetched;
        std::vector<std::pair<uint32_t, bool>> plain;
    };
    std::vector<ReuseProbe> reuseProbe;

    ReuseProbe &ProbeSlot(const Snapshot &s) {
        if (reuseProbe.empty()) reuseProbe.resize(4096);
        const uint32_t key = (s.ttb >> 14) * 0x85ebca6bu ^ s.firstPc * 0x9e3779b1u ^
                             (uint32_t(s.permissionTag) << 19) ^ uint32_t(s.thumb);
        return reuseProbe[(key ^ (key >> 16)) & (reuseProbe.size() - 1)];
    }

    void ProbeReuse(const Snapshot &s) {
        if (!stats.on || !stats.profileReuse || privileged || reuseProbe.empty()) return;
        auto &slot = ProbeSlot(s);
        if (!slot.occupied || slot.ttb != s.ttb || slot.pc != s.firstPc ||
            slot.tag != s.permissionTag || slot.thumb != s.thumb) return;
        slot.occupied = false;
        if (s.words.size() < slot.words.size() || s.plain.size() < slot.plain.size()) {
            ++stats.reuseShort;
            return;
        }
        bool match = std::equal(slot.plain.begin(), slot.plain.end(), s.plain.begin());
        for (size_t i = 0; match && i < slot.words.size(); ++i)
            if (slot.read[i])
                match = slot.fetched[i] == s.fetched[i] && (!slot.fetched[i] || slot.words[i] == s.words[i]);
        if (match) ++stats.reuseMatch;
        else ++stats.reuseChanged;
    }

    void ProbeRejected(const Snapshot &s) {
        if (!stats.on || !stats.profileReuse || privileged || !cpuJitWmmx(cpu) || s.ttb == cpuJitTtb(cpu))
            return;
        auto &slot = ProbeSlot(s);
        stats.reuseEvicted += slot.occupied;
        ++stats.reuseSaved;
        slot = ReuseProbe{s.ttb, s.firstPc, s.permissionTag, s.thumb, true,
                          {s.words.begin(), s.words.end()}, {s.read.begin(), s.read.end()},
                          {s.fetched.begin(), s.fetched.end()}, {s.plain.begin(), s.plain.end()}};
    }

    std::unique_ptr<A32::CodeSnapshot> SnapshotCode(A32::VAddr pc, bool thumb, bool whole) override {
        if (arm1136) {
            if (thumb || model.on) return nullptr;
            const auto base = pc & ~31u;
            const auto line = arm926Code.find(base);
            if (line == arm926Code.end()) return nullptr;
            const auto raw = line->second[(pc & 31) / 4];
            const auto word = privileged ? Arm1136CompiledWord(raw) : raw;
            if (!(privileged && Arm1136DirectPsr(word)) && !cpuArm1136JitPlain(word, false, pc))
                return nullptr;
            auto s = std::make_unique<Arm1136Snapshot>();
            s->base = base;
            s->privileged = privileged;
            s->words = line->second;
            s->runnable = true;
            return s;
        }
        // A snapshot comes when the block isn't compiled yet, which hangs on background compiles: the fetches walk
        // without filling the TLB (late StrongARM only), as installs and ahead snapshots do.
        struct NoFill {
            ArmCpu *c;
            explicit NoFill(ArmCpu *c) : c(c) { cpuJitFetchNoFill(c, true); }
            ~NoFill() { cpuJitFetchNoFill(c, false); }
        } noFill(cpu);
        auto s = std::make_unique<Snapshot>();
        s->arm920 = arm920;
        s->sharedHigh = sharedHigh;
        s->quiet925 = quiet925;
        s->codeBoundaryShift = codeBoundaryShift;
        s->startBlocks = arm920 && cpuJitAccessPcsStartBlocks(cpu);
        s->pid = fcse ? cpuGetPid(cpu) : 0;
        s->codeKey = codeKey;
        s->tagOwner = ttbSlots[codeKey >> 20].owner;
        if (stats.on) s->ttb = cpuJitTtb(cpu);
        if (stats.on && stats.profileReuse) {
            s->firstPc = pc;
            s->permissionTag = tag;
            s->thumb = thumb;
        }
        s->model = model;
        s->base = pc & ~3u;
        const bool mapped = fcse && s->pid && pc < 0x02000000u;
        auto word = [&](uint32_t va) {
            const uint32_t i = (va - s->base) >> 2;
            while (s->words.size() <= i) {
                uint32_t w = 0;
                const uint32_t at = s->base + uint32_t(s->words.size()) * 4;
                const bool ok = cpuJitFetch(cpu, at, &w);
                if (ok && mapped && at < 0x02000000u && !s->MapOf(at)) {
                    uint32_t access;
                    s->maps.push_back({at >> 12, CodePa(CodePageOf(at), access), access});
                }
                s->words.push_back(w);
                s->fetched.push_back(ok);
                s->read.push_back(0);
            }
            return i;
        };
        uint32_t limit = maxInstructions ? maxInstructions : 1024;
        uint32_t at = pc;
        for (uint32_t n = 0; n < limit; n++) {
            if (codeBoundaryShift && (at >> codeBoundaryShift) != (pc >> codeBoundaryShift)) break;
            const uint32_t i = word(at);
            const uint32_t w = s->words[i];
            const bool plain = s->fetched[i] && cpuJitPlain(cpu, at, w, thumb) && TrackableCode(CodePageOf(at) << 12);
            // A marked pc that starts its block ends the snapshot before it unless it's the first.
            const bool marked = arm920 && cpuJitAccessPcMarked(cpu, at);
            if (marked && s->startBlocks && at != pc) {
                s->splitAt = at;
                break;
            }
            s->plain.push_back({at, plain});
            if (!plain) break;
            if (marked) s->marked.push_back(at);
            uint32_t size = 4;
            if (thumb) {
                const uint32_t h = (at & 2) ? w >> 16 : w & 0xffff;
                size = h >= 0xe800 ? 4 : 2;
                if (size == 4) word(at + 2);
            }
#if defined(__x86_64__)
            // A full retry can include both quotient loops. The normal translator keeps its block limit.
            if (fixedPoint && whole && !thumb && n == 8 && limit >= 64 && limit < 115 &&
                s->words[0] == 0xe3520000 && s->words[3] == 0xe3510000) {
                const unsigned words = w == 0xe92d4ff0 ? 115 : w == 0xe92d07f0 ? 70 : 0;
                if ((pc & 4095) + words * 4 <= 4096) limit = std::max(limit, words);
            }
#endif
            if (!whole && EndsBlock(w, at, thumb)) break;
            // p15 slot instructions end their block.
            if (!thumb && Cp15Slot(w, arm920) && !(quiet925 && jitCp15QuietWord925(w))) break;
            at += size;
        }
        s->runnable = s->plain.front().second;
        ProbeReuse(*s);
        return s;
    }

    // Ahead of need: as SnapshotCode, reading only RAM and ROM. Code that reaches anything
    // else isn't compiled ahead.
    std::unique_ptr<A32::CodeSnapshot> SnapshotCodeAhead(A32::VAddr pc, bool thumb, bool whole,
                                                         uint32_t fpscr) override {
        // A completed job can ask for a successor in a different guest context.
        if (fpscr != jitPrvTagFpscr(tag)) return nullptr;
        if (arm1136) return nullptr;
        // A guarded page can't be fetched now.
        if (Guarded(pc)) return nullptr;
        cpuJitMemoryOnly(cpu, true);
        cpuJitFetchNoFill(cpu, true);
        auto s = SnapshotCode(pc, thumb, whole);
        cpuJitFetchNoFill(cpu, false);
        const bool refused = cpuJitRefused(cpu);
        // The PXA310 also requires watchable code outside lookahead.
        cpuJitMemoryOnly(cpu, cpuGetModel(cpu) == ArmCpuModel::pxa310);
        if (refused) return nullptr;
        return s;
    }

    // The words translation read are fetched again; if any changed (or no longer fetch),
    // the block is dropped. Otherwise they are noted as code, as MemoryReadCode does.
    // A word of a block fetched under another PID below 32 MB, whose MVA isn't mapped now (WinCE unmaps a
    // slot while other processes run): read at the physical page it was fetched from, if the page is
    // still watched there or not watched at all. Its guard keeps the block only if the slot maps back
    // the same.
    bool FetchUnmapped(const Snapshot &s, uint32_t va, uint32_t mva, uint32_t *w) {
        const auto *m = s.MapOf(va);
        if (!m || m->pa == ~0u) return false;
        uint32_t access;
        if (CodePa(mva >> 12, access) != ~0u) return false;
        if (const auto c = code.find(mva >> 12); c != code.end() && (c->second.pa != m->pa || c->second.access != m->access))
            return false;
        return cpuJitFetchPa(cpu, (m->pa << 12) | (va & 0xfffu), w);
    }

    bool CodeUnchanged(A32::CodeSnapshot &snapshot) override {
        if (arm1136) {
            // A closed guard keeps this block dormant until the resident
            // bytes match again. The saved bytes can outlive that residency.
            const auto& s = static_cast<const Arm1136Snapshot&>(snapshot);
            const auto line = arm926Code.find(s.base);
            if (model.on || line == arm926Code.end() || line->second != s.words) return false;
            ++blocks;
            return true;
        }
        auto &s = static_cast<Snapshot &>(snapshot);
        // An unmapped entry emits only an interpreter exit, with no instruction read for the page watch.
        // Retry after the guest maps it so later calls can run as translated code. API traps are never mapped and
        // need the exit for the idle loop skip.
        if (retryUnmappedEntry && !s.fetched.front() && !spinTrapPc(s.base)) return false;
        // Queued under another TTB tag: its pages would be noted under this one, so its tag's mapping
        // checks wouldn't cover it (FrondInstallLater keeps it for that tag).
        if (ttbTags && (s.codeKey != codeKey || !OwnsTag(s))) return false;
        // A queued block may be ready while another page is running. Keep blocks from
        // a new mapping out until the entry check has dropped the old page.
        if (arm7100 && Arm710RomChanged(s.base)) return false;
        // Fetched under another PID below 32 MB: the words are checked again at their MVA, which reads the
        // same under every PID. The block keeps the tag it was queued under, that PID's, so it only runs
        // there. PID 0's slot 0 has no MVA of its own. Code from 32 MB up reads the same under every PID.
        const bool otherPid = fcse && s.pid != cpuGetPid(cpu) && s.base < 0x02000000u;
        if (otherPid && !s.pid) return false;
        // Installs come when the compile finishes: the check walks without filling the TLB.
        struct NoFill {
            ArmCpu *c;
            explicit NoFill(ArmCpu *c) : c(c) { cpuJitFetchNoFill(c, true); }
            ~NoFill() { cpuJitFetchNoFill(c, false); }
        } noFill(cpu);
        for (size_t i = 0; i < s.words.size(); i++) {
            if (!s.read[i]) continue;
            uint32_t w = 0;
            const uint32_t va = s.base + uint32_t(i) * 4;
            const bool inSlot = otherPid && va < 0x02000000u;
            const uint32_t mva = inSlot ? va | s.pid : CodePageOf(va) << 12;
            if (!TrackableCode(mva)) return false;
            bool ok = inSlot ? cpuJitFetchMva(cpu, mva, &w) : cpuJitFetch(cpu, va, &w);
            if (!ok && inSlot && s.fetched[i]) ok = FetchUnmapped(s, va, mva, &w);
            const bool fetchChanged = ok != bool(s.fetched[i]);
            if (fetchChanged || (ok && w != s.words[i])) {
                if (stats.on) ++stats.mapping[privileged].stale[s.ttb != cpuJitTtb(cpu)][!fetchChanged];
                ProbeRejected(s);
                return false;
            }
        }
        if (otherPid) stats.otherPidInstalls++;
        for (size_t i = 0; i < s.words.size(); i++) {
            if (!s.read[i]) continue;
            const uint32_t va = s.base + uint32_t(i) * 4;
            if (otherPid && va < 0x02000000u) {
                const uint32_t mva = va | s.pid;
                if (!code.count(mva >> 12)) {
                    // Only FetchUnmapped passes a page that isn't mapped now: watch it at the snapshot's
                    // physical page, suspended until its PID runs again.
                    const auto *m = s.MapOf(va);
                    uint32_t access;
                    if (m && CodePa(mva >> 12, access) == ~0u) {
                        auto it = NotePage(mva >> 12, m->pa, m->access);
                        Suspend(mva >> 12, it->second);
                    }
                }
                NoteCodeAt(mva >> 12, mva & 0xfffu);
            } else {
                NoteCode(va);
            }
        }
        return true;
    }

    // Whether the block's tag still has the TTB and CPAR it was fetched under. iWMMXt code only runs with its CPAR.
    bool OwnsTag(const Snapshot &s) const { return ttbSlots[s.codeKey >> 20].owner == s.tagOwner; }

    bool FrondInstallLater(const A32::CodeSnapshot &snapshot) override {
        if (!ttbTags) return false;
        const auto &s = static_cast<const Snapshot &>(snapshot);
        return s.codeKey != codeKey && OwnsTag(s);
    }

    bool queuedExit = false;
    void CompileQueued(A32::VAddr, bool) override {
        queuedExit = true;
        stats.cold++;
        stats.queued++;
        jit->HaltExecution(kCold);
    }

    // A p15 access in user mode: leave the registers as they were and end the run with the
    // instruction next, for the interpreter.
    uint32_t rewindPc = ~0u;
    void Cp15User(uint32_t pc) {
        stats.cp15User++;
        rewindPc = pc;
        undo = TicksAt(pc, false);
        jit->HaltExecution(kInterpret);
    }

    void FinishFastmemFault([[maybe_unused]] A32::VAddr va, [[maybe_unused]] bool write) {
#if defined(FROND_GUEST_MEMORY_PLATFORM) && defined(__aarch64__)
        if (!fastmemConfigured || !jit->FrondFastmemFaultPending()) return;
        const bool unmapped = !arena->allows(va / JitFastmemArena::pageSize, write);
        using Fault = A32::Jit::FastmemFault;
        const auto fault = jit->FrondFastmemFaultSlow(unmapped);
        stats.arena.faults++;
        if (fault == Fault::Retry) stats.arena.retries++;
        if (fault == Fault::Unmapped) stats.arena.slowSites++;
        if (fault == Fault::Capped) stats.arena.cappedSites++;
        if (fault == Fault::AlreadySlow) stats.arena.pendingSlowFaults++;
#endif
    }
    template <typename T>
    T MemoryRead(A32::VAddr va) {
        FROND_COST_CALL(kCostMemCall, kCountMemCalls);
        const T value = Read<T, true>(va);
        FinishFastmemFault(va, false);
        return value;
    }
    template <typename T>
    void MemoryWrite(A32::VAddr va, T value) {
        FROND_COST_CALL(kCostMemCall, kCountMemCalls);
        Write<T, true>(va, value);
        FinishFastmemFault(va, true);
    }
    std::uint8_t MemoryRead8(A32::VAddr va) override { return MemoryRead<uint8_t>(va); }
    std::uint16_t MemoryRead16(A32::VAddr va) override { return MemoryRead<uint16_t>(va); }
    std::uint32_t MemoryRead32(A32::VAddr va) override { return MemoryRead<uint32_t>(va); }
    std::uint64_t MemoryRead64(A32::VAddr va) override { return MemoryRead<uint64_t>(va); }
    void MemoryWrite8(A32::VAddr va, std::uint8_t v) override { MemoryWrite(va, v); }
    void MemoryWrite16(A32::VAddr va, std::uint16_t v) override { MemoryWrite(va, v); }
    void MemoryWrite32(A32::VAddr va, std::uint32_t v) override { MemoryWrite(va, v); }
    void MemoryWrite64(A32::VAddr va, std::uint64_t v) override { MemoryWrite(va, v); }

    // WinCE slot HLE (wince_hle.h), from the interpreter fallback at a routine's head: the routine runs here and
    // the run goes on at its return address. The ticks of each path piece under the run's tick model (hleModel).
    // Each routine's words are compared with the table once, then marked in the CPU's code map with the first-level
    // entries of the sections they are in (hleMarks), so a store to any of them comes back through CodeWrittenPa
    // and the routine is compared again at its next call. Until then a call only checks the TTB. Marked only when
    // every range is in a section mapping that a walk of the tables gives as the fetch does (no stale TLB entry),
    // in RAM the code map takes; otherwise every call compares.
    // The kernel build whose routines ran last (wince_hle.h kKernels); a machine runs one.
    const wincehle::Kernel *hk = nullptr;
    TickModel hleModel;
    bool hleModelSet = false;
    uint64_t hleTicks[wincehle::kSegCount] = {};
    struct HleCheck {
        bool marked = false;
        uint32_t ttb = 0;
    };
    HleCheck hleCheck[4];  // clear, restore, abort entry, LZX decoder
    // Marked words by folded physical page (pa >> 12): a bit per word, as CodeWordsPa gives them.
    std::unordered_map<uint32_t, std::array<uint64_t, 16>> hleMarks;
    PageCount hleMarkCount;

    void HleForget() {
        for (HleCheck &k : hleCheck) k.marked = false;
        hleModelSet = false;
        hleMarks.clear();
        hleMarkCount.Clear();
    }

    // A store hit marked words of physical page pa: the routines are compared again.
    void HleWritten(uint32_t pa, uint32_t offset, uint32_t size) {
        const auto it = hleMarks.find(pa);
        if (it == hleMarks.end()) return;
        for (uint32_t w = offset >> 2; w <= (offset + size - 1) >> 2 && w < 1024; w++)
            if ((it->second[w >> 6] >> (w & 63)) & 1) {
                HleForget();
                return;
            }
    }

    // Each segment's ticks from the words the guest has there (the ones HleCode compares).
    void HleModel() {
        if (hleModelSet && hleModel.on == model.on && hleModel.core == model.core && hleModel.shift == model.shift &&
            hleModel.fetchClocks == model.fetchClocks && hleModel.issueScale == model.issueScale)
            return;
        hleModel = model;
        bool all = true;
        for (unsigned i = 0; i < wincehle::kSegCount; i++) {
            const wincehle::Seg &g = hk->segs[i];
            uint64_t t = 0;
            for (unsigned k = 0; k < g.count; k++) {
                uint32_t w = 0;
                if (!((g.failed >> k) & 1) && !cpuJitFetch(cpu, g.pc + 4 * k, &w)) all = false;
                t += (g.failed >> k) & 1 ? model.Failed() : model.Ticks(false, w);
            }
            hleTicks[i] = t;
        }
        hleModelSet = all;
    }

    // The kernel build with a routine head at pc whose words the guest has (HleCode's compare, nothing marked).
    bool HlePick(uint32_t pc) {
        if (hk && wincehle::headAt(*hk, pc)) return true;
        const wincehle::Kernel *k =
            wincehle::pickKernel(pc, [&](const wincehle::Range &g) { return HleRangeMatches(g, nullptr); });
        if (!k) return false;
        HleForget();
        hk = k;
        return true;
    }

    // Range g's words as the guest fetches them are the table's (host words in one page); pa their address.
    bool HleRangeMatches(const wincehle::Range &g, uint32_t *pa) {
        const uint8_t *host = (g.va & 0xfffu) + 4 * g.count <= 0x1000 ? cpuJitHostWords(cpu, g.va, pa) : nullptr;
        if (!host) return false;
        return g.words ? !std::memcmp(host, g.words, 4 * g.count) : wincehle::hashBytes(host, 4 * g.count) == g.hash;
    }

    void HleMark(uint32_t pa) {
        const uint32_t folded = cpuJitFoldPa(cpu, pa), at = (folded & 0xfffu) >> 2;
        const auto [it, added] = hleMarks.try_emplace(folded >> 12);
        if (added) hleMarkCount.Add(folded >> 12);
        it->second[at >> 6] |= uint64_t(1) << (at & 63);
    }

    // The routine's words are where the table has them. which: 0 for the clear, 1 for the restore, 2 the abort entry, 3
    // the LZX decoder.
    bool HleCode(const wincehle::Range *ranges, uint32_t n, unsigned which) {
        HleCheck &k = hleCheck[which];
        const uint32_t ttb = cpuJitTtb(cpu);
        if (k.marked && ttb == k.ttb) return true;
        k.marked = false;
        uint32_t pas[16];
        for (uint32_t i = 0; i < n; i++)
            if (!HleRangeMatches(ranges[i], i < 16 ? &pas[i] : nullptr)) {
                hleModelSet = false;  // the ticks came from words that are no longer the table's
                return false;
            }
        if (ttb == MMU_DISABLED_TTP || n > 16) return true;
        // A range in a section has its first-level word watched; one in a coarse table (the vector page) its
        // second-level word too. 0 for none.
        uint32_t second[16];
        for (uint32_t i = 0; i < n; i++) {
            const wincehle::Range &g = ranges[i];
            uint32_t section, pa, access;
            second[i] = 0;
            if (!cpuJitFetchPa(cpu, ttb + 4 * (g.va >> 20), &section) || !cpuJitCodePa(cpu, g.va, &pa, &access) ||
                pa != pas[i] || !cpuJitWatchTableWord(cpu, ttb + 4 * (g.va >> 20)))
                return true;
            if ((section & 3) == 1) {
                second[i] = (section & 0xfffffc00u) + ((g.va >> 10) & 0x3fcu);
                if (!cpuJitWatchTableWord(cpu, second[i])) return true;
            } else if ((section & 3) != 2) {
                return true;
            }
            for (uint32_t w = 0; w < g.count; w++)
                if (!cpuJitWatchTableWord(cpu, pa + 4 * w)) return true;
        }
        for (uint32_t i = 0; i < n; i++) {
            HleMark(ttb + 4 * (ranges[i].va >> 20));
            if (second[i]) HleMark(second[i]);
            for (uint32_t w = 0; w < ranges[i].count; w++) HleMark(pas[i] + 4 * w);
        }
        k.ttb = ttb;
        k.marked = true;
        return true;
    }

    // A word store the routine makes is allowed now and lands in memory (no data abort, nothing the callbacks would
    // refuse): through a writable page table entry or one with a store word mask (the MMU allowed a store there
    // in this mode), else as the MMU has it.
    bool HleWritable(uint32_t va) {
        const uint32_t page = Mva(va) >> 12;
        if (const uint8_t *e = (*pages)[page]) {
            if (!(uintptr_t(e) & 1)) return true;
            if (writeWords && (*writeWords)[page]) return true;
        }
        return cpuJitStoreAllowed(cpu, va);
    }
    // The same for every word of [from, to] (at most 1 KB apart, so at most two 1 KB subpages).
    bool HleWritable(uint32_t from, uint32_t to) { return HleWritable(from) && HleWritable(to); }

    // The word hide takes the clear's and restore's first-level stores (Device Emulator), in place of the slot
    // cache and gates (rx1950).
    bool HleHides() const { return WordHideOn() && cpuJitWordHide(cpu); }

    // HleClear reads the slot's first-level words straight through their page's entry. FROND_JIT_HLE_SCAN=0 reads
    // each through HleLoad.
    static bool HleScanOn() {
        static const bool on = KeepEnv("FROND_JIT_HLE_SCAN", true);
        return on;
    }
    // A word the routine loads: through the page table, as generated code reads it, else as a fetch would.
    bool HleLoad(uint32_t va, uint32_t &v) {
        if (const uint8_t *e = (*pages)[Mva(va) >> 12]) {
            std::memcpy(&v, (const uint8_t *)(uintptr_t(e) & ~uintptr_t(1)) + (va & 0xfffu), 4);
            return true;
        }
        return cpuJitFetch(cpu, va, &v);
    }

    // A stack or kernel variable store: straight to a writable page table entry, or to a read-only one whose
    // store word mask leaves the word clear, as generated code does (EmitFrondWriteWords).
    void HleStore(uint32_t va, uint32_t v) {
        const uint32_t page = Mva(va) >> 12;
        uint8_t *const e = (*pages)[page];
        if (e && !(uintptr_t(e) & 1)) {
            std::memcpy(e + (va & 0xfffu), &v, 4);
            return;
        }
        if (e && writeWords && !memoryCost) {
            const uint64_t *const words = (*writeWords)[page];
            const uint32_t w = (va & 0xfffu) >> 2;
            if (words && !((words[w >> 6] >> (w & 63)) & 1)) {
                std::memcpy((uint8_t *)(uintptr_t(e) & ~uintptr_t(1)) + (va & 0xfffu), &v, 4);
                return;
            }
        }
        Write<uint32_t>(va, v);
    }

    // The ticks t fit in the run's budget: take them. Inside a memory callback the block's ticks through the
    // instruction (hleHeld) aren't taken from *live.ticks yet, so they count as spent.
    bool HleCharge(uint64_t t) {
        Live();
        if (!live.ticks || *live.ticks - int64_t(hleHeld) < int64_t(t)) return false;
        *live.ticks -= int64_t(t);
        return true;
    }

    // The routine at pc may run natively with this CPSR and LR. The real code runs instead with the memory cost
    // model on (its loads and stores would be charged; no ARM920T runs it, as its caches are split) and with an
    // interrupt waiting. Otherwise none can come up inside the routine: HleCharge runs it only when its ticks fit
    // in the run's budget, which the board keeps short of the next event, and the routine touches no device.
    bool HleAllowed(uint32_t pc, uint32_t cpsr, uint32_t lr) {
        if (!cpuWinceHleOn() || !cpuArm920JitFcseMva(cpu) || !cpuJitPrivileged(cpu) || (cpsr & 0x20) || (lr & 3) ||
            memoryCost || *cpuJitWaitingWord(cpu) || cpuArm920CodeHookAt(cpu, pc) || !HlePick(pc))
            return false;
        HleModel();
        return true;
    }

    bool Hle(uint32_t pc) {
        const uint32_t cpsr = jit->Cpsr();
        if (!HleAllowed(pc, cpsr, jit->Regs()[14])) {
            stats.hleFallbacks++;
            return false;
        }
        const bool done = pc == hk->clearHead     ? HleClear(cpsr)
                          : pc == hk->restoreHead ? HleRestore(cpsr)
                                                  : HleAbort(cpsr);
        if (!done) stats.hleFallbacks++;
        return done;
    }

    // SlotClear (wince_hle.h). The mask bit of process 0 never goes (the real loop wouldn't end).
    bool HleClear(uint32_t cpsr) {
        using namespace wincehle::rx1950;
        using wincehle::Flush;
        const wincehle::Kernel &K = *hk;
        if (K.ce42) return HleClear42(cpsr);
        const bool de = K.flush == Flush::deviceEmulator, dbg = K.flush == Flush::deDebug, hp = K.flush == Flush::rx5915;
        if (!HleCode(K.clear, K.clearCount, 0)) return false;
        auto &r = jit->Regs();
        uint32_t thread, key, maskAt, procs, flagAt, mask, flag;
        if (!HleLoad(kCurThread, thread) || !HleLoad(thread + 20, key) || !HleLoad(K.litMask, maskAt) ||
            !HleLoad(K.litProcs, procs) || !HleLoad(K.litFlag, flagAt) || !HleLoad(maskAt, mask) ||
            !HleLoad(flagAt, flag) || flag)
            return false;
        // CE 5.2's second flag (clearH) must be clear too; its address is the flush's r4.
        // CE 5.2's second flag (clearH): clear, or set with the current process's byte 3 at 2 so the code leaves it be
        // (r3 ends as that byte). Its address is the flush's r4.
        uint32_t flag2At = 0, flag2 = 0, proc, procWord;
        if (K.litFlag2 &&
            (!HleLoad(K.litFlag2, flag2At) || !HleLoad(flag2At, flag2) ||
             (flag2 && (!HleLoad(kCurProc, proc) || !HleLoad(proc, procWord) || procWord >> 24 != 2))))
            return false;
        const uint64_t tH = K.litFlag2 ? hleTicks[flag2 ? clearH2 : clearH] : 0;
        // Device Emulator flush: no CeLog call (zone bits 20 and 15 not both set) and a nonzero KData length word,
        // so both TLBs go whole.
        uint32_t zone = 0, tlbSize = 0;
        if (de) {
            uint32_t zoneAt;
            if (!HleLoad(K.litZone, zoneAt) || !HleLoad(zoneAt, zone) || ((zone >> 20) & (zone >> 15) & 1) ||
                !HleLoad(K.tlbSize, tlbSize) || !tlbSize)
                return false;
        }
        // WM 6.5.3's and the rx5915's flush: the same KData length word, no CeLog test.
        if ((dbg || hp) && (!HleLoad(K.tlbSize, tlbSize) || !tlbSize)) return false;
        const uint32_t go = mask & ~key;
        if (go & 1) return false;
        const uint64_t *t = hleTicks;
        uint64_t ticks;
        uint32_t base[32];
        unsigned last = 0;
        if (!go) {
            ticks = t[clearA0] + t[clearE] + tH + t[clearF0] + t[clearG];
        } else {
            last = 31 - __builtin_clz(go);
            const uint64_t memset = t[memset1] + 7 * t[memsetLoopMore] + t[memsetLoopLast] + t[memset2] + t[memset3];
            ticks = t[clearA] + t[clearB];
            for (unsigned k = 1; k <= last; k++) {
                if ((go >> k) & 1) {
                    if (!HleLoad(procs + 240 * k + 12, base[k])) return false;
                    ticks += t[clearTestSet] + t[clearSet] + memset + t[clearAfter];
                } else {
                    ticks += t[clearTestClear];
                }
                ticks += k < last ? t[clearTailMore] : t[clearTailLast];
            }
            ticks += t[clearD] + t[clearE] + tH + t[clearF1] + t[clearG];
            if (dbg) {
                ticks += t[dbgFlush1] + t[dbgFlush2] + t[dbgFlush3] + t[dbgFlush4] + t[dbgFlush5] + t[dbgTlbI] +
                         t[dbgFlush6] + t[dbgFlush7] + t[dbgTlbD] + t[dbgFlush8];
            } else if (hp) {
                for (unsigned i = hpFlush1; i <= hpFlush8; i++) ticks += t[i];
            } else if (de) {
                const bool a = !((zone >> 20) & 1);
                ticks += t[a ? deFlush1A : deFlush1B] + t[deFlush2] + t[deFlush3] + t[deFlush4] + t[deFlush5] +
                         t[deFlush6] + t[deTlbI] + t[deFlush7] + t[deFlush8] + t[deTlbD] + t[a ? deFlush9A : deFlush9B];
            } else {
                const bool irqOn = !(cpsr & 0x80);
                ticks += t[flush1] + t[flush2] + t[flush3] + t[flush4] + t[flush5] + t[flush6] + t[tlbI] + t[flush7] +
                         t[flush8] + t[tlbD] + t[flush9] + t[flush10] + t[flush11] +
                         (irqOn ? t[irqOffWasOn] + t[irqBackOn] : t[irqOffWasOff] + t[irqStaysOff]);
            }
        }
        // Every store the real code makes takes no abort, or the real code runs (and aborts where it does). The
        // flush pushes five words (rx1950, rx5915, WM 6.5.3) or six (Device Emulator) below the clear's eight.
        const uint32_t sp0 = r[13];
        if (!HleWritable(go ? sp0 - (de ? 56 : 52) : sp0 - 32, sp0 - 4) || (go && !HleWritable(maskAt))) return false;
        for (unsigned k = 1; k <= last; k++)
            if (((go >> k) & 1) && !HleWritable((base[k] >> 20) * 4 + kL1, (base[k] >> 20) * 4 + kL1 + 124))
                return false;
        if (!HleCharge(ticks)) return false;
        const uint32_t sp = r[13], lr = r[14];
        for (unsigned i = 0; i < 7; i++) HleStore(sp - 32 + 4 * i, r[4 + i]);
        HleStore(sp - 4, lr);
        uint32_t flags;
        if (!go) {
            r[1] = 0;
            r[2] = mask;
            r[3] = flag2 ? 2 : flag;
            flags = 0x60000000;
            stats.hleClearsEmpty++;
        } else {
            for (unsigned k = 1; k <= last; k++) {
                if (!((go >> k) & 1)) continue;
                const uint32_t at = (base[k] >> 20) * 4 + kL1;
                // With the word hide the stores hide the slot's entries as the real code's would; else the slot's
                // code pages are gated and its entries go to the stash (KeepWordsWritten).
                const bool hides = HleHides();
                if (!hides) {
                    GateSlot(base[k] >> 20);
                    stashClear++;
                    stashFrom = (base[k] >> 20) << 8;
                    stashPages = 32 << 8;
                }
                // The 32 words are in one page (at is 128-byte aligned): read through its entry while it stays put,
                // as HleLoad would, and most of them are 0 already.
                const uint32_t page = Mva(at) >> 12;
                for (uint32_t w = 0; w < 32; w++) {
                    uint32_t old;
                    const uint8_t *const e = (*pages)[page];
                    if (e && HleScanOn()) {
                        std::memcpy(&old, (const uint8_t *)(uintptr_t(e) & ~uintptr_t(1)) + ((at + 4 * w) & 0xfffu), 4);
                        if (!old) continue;
                        Write<uint32_t>(at + 4 * w, 0);
                    } else if (!HleLoad(at + 4 * w, old) || old) {
                        Write<uint32_t>(at + 4 * w, 0);
                    }
                }
                if (!hides) {
                    stashPages = 0;
                    ReleaseOldStash();
                }
            }
            HleStore(maskAt, key & mask);
            // The flush's push: the clear's r4-r7 (and r8, the mask's address, on the Device Emulator) and lr; WM 6.5.3's
            // pushes r0-r2 (0, 0, 0x18), then its sp on entry and lr.
            uint32_t sp2 = sp - 32;
            if (dbg) {
                HleStore(sp2 - 4, 0x18);
                HleStore(sp2 - 8, 0);
                HleStore(sp2 - 12, 0);
                HleStore(sp2 - 16, K.flushReturn);
                HleStore(sp2 - 20, sp2);
            } else {
                HleStore(sp2 - 4, K.flushReturn);
                if (de) {
                    HleStore(sp2 - 8, maskAt);
                    sp2 -= 4;
                }
                HleStore(sp2 - 20, K.litFlag2 ? flag2At : last + 1);
                HleStore(sp2 - 16, procs + 240 * (last + 1));
                HleStore(sp2 - 12, kCurThread);
                HleStore(sp2 - 8, flagAt);
            }
            uint32_t zero = 0;
            cpuJitCp15Xfer(cpu, 0xee080f15, &zero);
            zero = 0;
            cpuJitCp15Xfer(cpu, 0xee080f16, &zero);
            if (mvaPid) *mvaPid = cpuGetPid(cpu);
            if (dbg) {
                // r0 from the TLB routines, r1 0 as passed, r2 the length (0) read back, r3 the KData word, r12 its sp
                // on entry; flags from cmp r2, r3 (0 - length word: C clear, Z clear as the word isn't 0).
                const uint32_t diff = 0u - tlbSize;
                r[0] = 0;
                r[1] = 0;
                r[2] = 0;
                r[3] = tlbSize;
                r[12] = sp2;
                flags = (diff & 0x80000000u) | ((tlbSize & diff & 0x80000000u) >> 3);
            } else if (hp) {
                // r2 0x18 and r1 0 as passed, r0 from the TLB routines, r3 the KData word; flags from cmp r4 (0), r3.
                const uint32_t diff = 0u - tlbSize;
                r[0] = 0;
                r[1] = 0;
                r[2] = 0x18;
                r[3] = tlbSize;
                r[12] = 0;
                flags = (diff & 0x80000000u) | ((tlbSize & diff & 0x80000000u) >> 3);
            } else if (de) {
                // r2 0x18 and r1 0 as passed, r0 from the TLB routines, r3 the zone word; the zone tests leave Z set,
                // N and C clear (rotated immediates), V from cmp r4 (0), the length word.
                r[0] = 0;
                r[1] = 0;
                r[2] = 0x18;
                r[3] = zone;
                r[12] = 0;
                flags = 0x40000000u | (tlbSize == 0x80000000u ? 0x10000000u : 0);
            } else {
                r[0] = 0;
                r[1] = 0x80;
                r[2] = 0xa0000000u | (cpsr & 0x0fffffffu);
                r[3] = 0xfe000000u;
                r[12] = 0;
                flags = 0x20000000;
            }
            stats.hleClears++;
        }
        r[15] = lr;
        jit->SetCpsr((cpsr & 0x0fffffffu) | flags);
        if (go && !TlbFlushInRun()) jit->HaltExecution(kStepped);  // the TLB flush, as Cp15Kernel ends the run
        return true;
    }

    // CE 4.2's clear (wince_hle.h dePpc): the same work as CE 5's, its own pieces and registers. The flag must be 0.
    bool HleClear42(uint32_t cpsr) {
        using namespace wincehle::rx1950;
        const wincehle::Kernel &K = *hk;
        if (!HleCode(K.clear, K.clearCount, 0)) return false;
        auto &r = jit->Regs();
        uint32_t thread, key, maskAt, procs, flagAt, mask, flag;
        if (!HleLoad(kCurThread, thread) || !HleLoad(thread + 20, key) || !HleLoad(K.litMask, maskAt) ||
            !HleLoad(K.litProcs, procs) || !HleLoad(K.litFlag, flagAt) || !HleLoad(maskAt, mask) ||
            !HleLoad(flagAt, flag) || flag)
            return false;
        const uint32_t go = mask & ~key;
        if (go & 1) return false;
        const uint64_t *t = hleTicks;
        uint64_t ticks;
        uint32_t base[32];
        unsigned last = 0;
        if (!go) {
            ticks = t[ce42ClearA0] + t[ce42ClearD] + t[ce42ClearG0];
        } else {
            last = 31 - __builtin_clz(go);
            const uint64_t memset = t[memset1] + 7 * t[memsetLoopMore] + t[memsetLoopLast] + t[memset2] + t[memset3];
            ticks = t[ce42ClearA] + t[ce42ClearB];
            for (unsigned k = 1; k <= last; k++) {
                if ((go >> k) & 1) {
                    if (!HleLoad(procs + K.procStride * k + 12, base[k])) return false;
                    ticks += t[ce42TestSet] + t[ce42Set] + t[ce42Helper] + memset + t[ce42After];
                } else {
                    ticks += t[ce42TestClear];
                }
                ticks += k < last ? t[ce42TailMore] : t[ce42TailLast];
            }
            ticks += t[ce42ClearE] + t[ce42ClearD] + t[ce42ClearG1] + t[ce42Flush1] + t[ce42Flush2] + t[ce42Flush3] +
                     t[ce42Flush4] + t[ce42Flush5] + t[ce42TlbI] + t[ce42Flush6] + t[ce42TlbD] + t[ce42Flush7];
        }
        // The clear pushes r4-r11 and lr; the flush r4-r6 and lr below them.
        const uint32_t sp = r[13], lr = r[14];
        if (!HleWritable(go ? sp - 52 : sp - 36, sp - 4) || (go && !HleWritable(maskAt))) return false;
        for (unsigned k = 1; k <= last; k++)
            if (((go >> k) & 1) && !HleWritable((base[k] >> 20) * 4 + kL1, (base[k] >> 20) * 4 + kL1 + 124))
                return false;
        if (!HleCharge(ticks)) return false;
        for (unsigned i = 0; i < 8; i++) HleStore(sp - 36 + 4 * i, r[4 + i]);
        HleStore(sp - 4, lr);
        uint32_t flags;
        if (!go) {
            // ldr r0 (the flag), r1 the key, r2 the mask, r3 0; cmp r3, #0.
            r[0] = flag;
            r[1] = key;
            r[2] = mask;
            r[3] = 0;
            flags = 0x60000000;
            stats.hleClearsEmpty++;
        } else {
            for (unsigned k = 1; k <= last; k++) {
                if (!((go >> k) & 1)) continue;
                const uint32_t at = (base[k] >> 20) * 4 + kL1;
                const bool hides = HleHides();
                if (!hides) {
                    GateSlot(base[k] >> 20);
                    stashClear++;
                    stashFrom = (base[k] >> 20) << 8;
                    stashPages = 32 << 8;
                }
                const uint32_t page = Mva(at) >> 12;
                for (uint32_t w = 0; w < 32; w++) {
                    uint32_t old;
                    const uint8_t *const e = (*pages)[page];
                    if (e && HleScanOn()) {
                        std::memcpy(&old, (const uint8_t *)(uintptr_t(e) & ~uintptr_t(1)) + ((at + 4 * w) & 0xfffu), 4);
                        if (!old) continue;
                        Write<uint32_t>(at + 4 * w, 0);
                    } else if (!HleLoad(at + 4 * w, old) || old) {
                        Write<uint32_t>(at + 4 * w, 0);
                    }
                }
                if (!hides) {
                    stashPages = 0;
                    ReleaseOldStash();
                }
            }
            HleStore(maskAt, key & mask);
            // The flush's push: the clear's r4 (the process after the last), r5 (last + 1), r6 (0) and lr.
            HleStore(sp - 52, procs + K.procStride * (last + 1));
            HleStore(sp - 48, last + 1);
            HleStore(sp - 44, 0);
            HleStore(sp - 40, K.flushReturn);
            uint32_t zero = 0;
            cpuJitCp15Xfer(cpu, 0xee080f15, &zero);
            zero = 0;
            cpuJitCp15Xfer(cpu, 0xee080f16, &zero);
            if (mvaPid) *mvaPid = cpuGetPid(cpu);
            // r0 from the TLB routines, r1 0 and r2 0x18 as passed, r3 1, r12 0 from the memset; the flush's last
            // compare (r1 0 against 0x1000) leaves N set.
            r[0] = 0;
            r[1] = 0;
            r[2] = 0x18;
            r[3] = 1;
            r[12] = 0;
            flags = 0x80000000u;
            stats.hleClears++;
        }
        r[15] = lr;
        jit->SetCpsr((cpsr & 0x0fffffffu) | flags);
        if (go && !TlbFlushInRun()) jit->HaltExecution(kStepped);
        return true;
    }

    // The slot restore's common path for the fault address addr (wince_hle.h): it maps the block. Everything it
    // loads, and the stores it makes, which must all land.
    struct RestorePlan {
        uint32_t maskAt, mask, bit, at, desc;
        uint32_t r2;  // CE 4.2: the descriptor before its bit 0 is set
    };
    bool HleRestorePlan(uint32_t addr, uint32_t sp, RestorePlan &p) {
        using namespace wincehle::rx1950;
        const uint32_t slot = addr >> 25;
        if ((addr & 0x80000000u) || slot < 2 || slot > 32) return false;
        p.bit = 1u << (slot - 1);
        uint32_t thread, key, procs, page, l1, sect, attrAt, attr;
        if (!HleLoad(kCurThread, thread) || !HleLoad(thread + 20, key) || !(key & p.bit) ||
            !HleLoad(hk->litMask2, p.maskAt) || !HleLoad(hk->litProcs2, procs) || !HleLoad(p.maskAt, p.mask) ||
            !HleLoad(procs + hk->procSect + hk->procStride * (slot - 1) + 4 * ((addr << 7) >> 29), page) || !page)
            return false;
        p.at = ((0xffcu & (addr >> 20)) << 2) + kL1;
        if (!HleLoad(p.at, l1) || l1 || !HleLoad((page >> 20) * 4 + kL1, sect) || !HleLoad(hk->litAttr, attrAt) ||
            !HleLoad(attrAt, attr))
            return false;
        p.r2 = (sect & 0xfff00001u) | (page & 0xff000u) | attr;
        p.desc = p.r2 | 1;
        return HleWritable(sp - HlePush(), sp - 4) && HleWritable(p.maskAt) && HleWritable(p.at, p.at + 12);
    }
    // The bytes the restore pushes: r4-r6 and lr (CE 5), r4-r9 and lr (CE 4.2).
    uint32_t HlePush() const { return hk->ce42 ? 28 : 16; }
    uint64_t HleRestoreTicks() const {
        using namespace wincehle::rx1950;
        const uint64_t *t = hleTicks;
        if (hk->ce42)
            return t[ce42Load1] + t[ce42Load2] + t[ce42Load3] + 3 * t[ce42LoopMore] + t[ce42LoopLast] + t[ce42Load5];
        return t[restore1] + t[restore2] + t[restore3] + t[restore4] + t[restore5] + t[restore6] + t[restore7] +
               3 * t[restoreLoopMore] + t[restoreLoopLast] + t[restore8];
    }
    // The restore's stores: r4 up (HlePush) and lr pushed below sp, the mask bit, the block's four coarse entries;
    // then the slot cache puts the block's entries back.
    void HleRestoreDo(const RestorePlan &p, uint32_t sp, const uint32_t *r, uint32_t lr) {
        const uint32_t n = HlePush() / 4 - 1;
        for (uint32_t i = 0; i < n; i++) HleStore(sp - HlePush() + 4 * i, r[4 + i]);
        HleStore(sp - 4, lr);
        HleStore(p.maskAt, p.mask | p.bit);
        for (uint32_t i = 0; i < 4; i++) Write<uint32_t>(p.at + 4 * i, p.desc + 0x400 * i);
        if (HleHides()) return;
        Unstash((p.at - wincehle::rx1950::kL1) >> 4);
        OpenGate((p.at - wincehle::rx1950::kL1) >> 4);
    }

    // rx1950 slot restore (wince_hle.h): the common path that maps the block, else the real code.
    bool HleRestore(uint32_t cpsr) {
        using namespace wincehle::rx1950;
        if (!HleCode(hk->restore, hk->restoreCount, 1)) return false;
        auto &r = jit->Regs();
        RestorePlan p;
        if (!HleRestorePlan(r[0], r[13], p) || !HleCharge(HleRestoreTicks())) return false;
        HleRestoreDo(p, r[13], r.data(), r[14]);
        r[0] = 1;
        r[1] = 0;
        r[2] = hk->ce42 ? p.r2 : p.desc + 0x1000;
        r[3] = hk->ce42 ? p.desc + 0x1000 : p.at + 12;
        r[15] = r[14];
        jit->SetCpsr((cpsr & 0x0fffffffu) | 0x60000000u);
        stats.hleRestores++;
        return true;
    }

    // rx1950 data abort entry (wince_hle.h) at the vector, in abort mode: a translation fault the slot restore maps,
    // with the handler's pushes, the restore and the LDM^ back to the aborted instruction, which runs again. Left as
    // the real code leaves it: r14_abt the handler's return address, CPSR the SPSR, the abort stack below SP.
    bool HleAbort(uint32_t cpsr) {
        auto &r = jit->Regs();
        uint32_t now;
        if (!HleAbortOn(r.data(), cpsr, now)) return false;
        jit->SetCpsr(now);
        stats.hleAborts++;
        AfterPsr();
        return true;
    }
    // HleAbort on the registers r (the abort mode's view on entry, the aborted mode's on return) and CPSR cpsr,
    // with the CPSR after the LDM^ in now; nothing done when false.
    bool HleAbortOn(uint32_t *r, uint32_t cpsr, uint32_t &now) {
        using namespace wincehle::rx1950;
        if ((cpsr & 0x1f) != 0x17 ||
            !HleCode(hk->abort, hk->abortCount, 2) || !HleCode(hk->restore, hk->restoreCount, 1))
            return false;
        // Back to ARM code in another mode (a nested abort would return through the same banked registers).
        const uint32_t spsr = *cpuJitSpsr(cpu);
        if ((spsr & 0x20) || (spsr & 0x1f) == 0x17) return false;
        const uint32_t pc = r[14] - 8, sp = r[13];
        // An abort in the KData helpers (ffffcb80-ffffcbff) takes the handler's fixup call first.
        if (pc + 0x3480 < 0x80) return false;
        uint32_t far = 0, fsr = 0;
        if (!cpuJitCp15Xfer(cpu, 0xee160f10, &far) || !cpuJitCp15Xfer(cpu, 0xee151f10, &fsr)) return false;
        // Above slot 1 (no PID added, orreq fails) with status 5 (CE 4.2: 5 or 7): the path the segments charge.
        if (!(far & 0xfe000000u) || (fsr & (hk->ce42 ? 13 : 15)) != 5) return false;
        RestorePlan p;
        if (!HleWritable(sp - 24, sp - 4) || !HleRestorePlan(far, sp - 24, p)) return false;
        const uint64_t *t = hleTicks;
        const uint64_t ticks = hk->ce42 ? t[abortVector] + t[ce42Abort1] + HleRestoreTicks() + t[ce42Abort2]
                                        : t[abortVector] + t[abortBranch] + t[abort1] + HleRestoreTicks() + t[abort2];
        if (!HleCharge(ticks)) return false;
        HleStore(sp - 24, r[0]);
        HleStore(sp - 20, r[1]);
        HleStore(sp - 16, r[2]);
        HleStore(sp - 12, r[3]);
        HleStore(sp - 8, r[12]);
        HleStore(sp - 4, pc);
        HleRestoreDo(p, sp - 24, r, hk->abortReturn);
        r[14] = hk->abortReturn;
        // The LDM^: r0-r3 and r12 come back as they were, CPSR = SPSR, pc the aborted instruction.
        // The abort mode flags before it (C from the restore, tst r0 clears N and Z) give way to the SPSR's.
        now = cpuJitExceptionReturn(cpu, r, (cpsr & 0x0fffffffu) | 0x20000000u, pc);
        r[15] = pc;
        return true;
    }

    // FROND_WINCE_ABORT_IN_RUN=0 leaves data aborts of generated code to the run's end.
    static bool AbortInRunOn() {
        static const bool on = KeepEnv("FROND_WINCE_ABORT_IN_RUN", true);
        return on;
    }
    // What AbortInRun did: nothing (the fault goes to the run's end as before), the abort, handler and slot
    // restore with the instruction to run again (its access goes again), or the abort with the run ended.
    enum class InRun { no, again, ended };
    // A load or store of generated code that the MMU faults (a refused access, va, size, write), at *accessPc. Its
    // data abort is taken here by the interpreter step the run's end would make (cpuJitDataAbortInRun), charged as
    // that step. Then, in privileged modes, the abort entry, handler and slot restore run as HleAbort runs them at
    // the vector, and the LDM^ goes back to the instruction with every register and the CPSR as they were, so the
    // block goes on with the access tried again. Otherwise the run ends at the vector, as after the step.
    InRun AbortInRun(uint32_t va, uint32_t size, bool write) {
        if (!AbortInRunOn() || !cpuWinceHleOn() || !fcse || !model.shift || memoryCost || !cpuJitKernelOps(cpu))
            return InRun::no;
        Live();
        // The block's ticks through this instruction are taken at its end, not yet from *live.ticks.
        const uint32_t held = CyclesInBlock();
        if (!live.ticks || *live.ticks - int64_t(held) < int64_t(model.Failed())) return InRun::no;
        auto &jr = jit->Regs();
        uint32_t r[16];
        std::memcpy(r, jr.data(), sizeof r);
        const uint32_t pc = *accessPc, before = jit->Cpsr();
        r[15] = pc;
        uint32_t cpsr = before;
        const uint32_t clocks = cpuJitDataAbortInRun(cpu, r, &cpsr, va, size, write);
        if (!clocks) return InRun::no;
        *live.ticks -= int64_t((uint64_t(clocks) << model.shift) | 1);
        stats.dataAbortsInRun++;
        AfterFill();
        using namespace wincehle::rx1950;
        uint32_t now;
        hleHeld = held;
        const bool restored =
            privileged && r[15] == kAbortHead && HleAllowed(kAbortHead, cpsr, r[14]) && HleAbortOn(r, cpsr, now);
        hleHeld = 0;
        if (restored) {
            stats.hleAborts++;
            if (now == before && r[15] == pc && std::memcmp(r, jr.data(), 15 * sizeof(uint32_t)) == 0) {
                stats.dataAbortRestores++;
                CheckGen();
                ClearSetChange();
                AfterIo();
                return InRun::again;
            }
            cpsr = now;
        }
        // The run ends with the state as it is now and goes on at r[15].
        stats.dataAbortEnds++;
        std::memcpy(jr.data(), r, sizeof r);
        jit->SetCpsr(cpsr);
        rewindPc = r[15];
        abortEnded = true;
        Fault();
        AfterPsr();
        return InRun::ended;
    }


    // FROND_WINCE_API=0 leaves WinCE API traps to the run's end.
    static bool WinceApiOn() {
        static const bool on = KeepEnv("FROND_WINCE_API", true);
        return on;
    }
    // A WinCE API trap: a call to f000xxxx, the kernel's trap area, which has no mapping. Its prefetch abort is taken
    // here by the interpreter step the run's end would make (cpuJitFetchAbortInRun), charged as that step, and the
    // run goes on at the vector.
    bool TrapAbort(uint32_t pc) {
        if (!WinceApiOn() || !cpuWinceHleOn() || !fcse || !model.shift || memoryCost || !cpuJitKernelOps(cpu)) return false;
        Live();
        if (!live.ticks || *live.ticks < int64_t(model.Failed())) return false;
        auto &r = jit->Regs();
        r[15] = pc;
        uint32_t cpsr = jit->Cpsr();
        if (cpuSpinRepeats(cpu, pc, r.data())) return false;
        const uint32_t clocks = cpuJitFetchAbortInRun(cpu, r.data(), &cpsr);
        if (!clocks) return false;
        jit->SetCpsr(cpsr);
        *live.ticks -= int64_t((uint64_t(clocks) << model.shift) | 1);
        stats.trapAborts++;
        AfterFill();
        AfterPsr();
        return true;
    }

    // A Zodiac TwGfx entry (zodiac_twgfx_hle.h, cpuJitPlain left it out of the block): the host code runs the
    // whole call against a journal; when it covers it, the chip stores go to the board as the guest's would (the
    // producer write with its pc), then the RAM stores, r0 and the return, and the call's Exact cycles are charged
    // first (a late charge past the budget ends the run after it). A call it declines runs as guest code: the
    // entry's first instruction here and the rest in blocks, so the run doesn't end at it.
    static bool TwGfxRead(void *context, uint32_t va, uint32_t size, uint32_t *value) {
        auto *self = static_cast<Env *>(context);
        uint32_t w;
        const uint32_t page = (va < 0x02000000u ? va | self->twgfxPid : va) >> 12;
        if (const uint8_t *e = (*self->pages)[page]) {
            std::memcpy(&w, (const uint8_t *)(uintptr_t(e) & ~uintptr_t(1)) + (va & 0xffcu), 4);
        } else if (!cpuJitFetch(self->cpu, va & ~3u, &w)) {
            return false;
        }
        *value = size == 4 ? w : (w >> (8 * (va & 3))) & 0xff;
        return true;
    }
    struct TwGfxReader {
        Env *env;
        bool operator()(uint32_t va, uint32_t *w) const {
            const uint32_t page = (va < 0x02000000u ? va | env->twgfxPid : va) >> 12;
            if (const uint8_t *e = (*env->pages)[page]) {
                std::memcpy(w, (const uint8_t *)(uintptr_t(e) & ~uintptr_t(1)) + (va & 0xffcu), 4);
                return true;
            }
            return cpuJitFetch(env->cpu, va & ~3u, w);
        }
    };
    // A store the commit can make without a refusal: a writable page table entry, a read-only one whose store word
    // mask leaves the word clear, a page the host TLB takes stores to, or any other memory page the MMU allows the store to
    // (RAM holding code, say: it goes through Write as the guest's would, dropping any code it meets).
    bool TwGfxStoreReady(uint32_t va) {
        const uint32_t page = Mva(va) >> 12;
        uint8_t *const e = (*pages)[page];
        if (e && !(uintptr_t(e) & 1)) return true;
        if (e && writeWords && !memoryCost) {
            const uint64_t *const words = (*writeWords)[page];
            const uint32_t w = (va & 0xfffu) >> 2;
            if (words && !((words[w >> 6] >> (w & 63)) & 1)) return true;
        }
        if (cpuJitWritePage(cpu, va)) return true;
        uint32_t word, pa;
        return cpuArm920WriteAllowed(cpu, va) && cpuArm920PeekWord(cpu, va, &word, &pa);
    }
    void TwGfxStore(uint32_t va, uint32_t v, unsigned size) {
        if (size == 4) {
            HleStore(va, v);
            return;
        }
        const uint32_t page = Mva(va) >> 12;
        uint8_t *const e = (*pages)[page];
        const uint8_t b = uint8_t(v);
        if (e && !(uintptr_t(e) & 1)) {
            e[va & 0xfffu] = b;
            return;
        }
        if (e && writeWords && !memoryCost) {
            const uint64_t *const words = (*writeWords)[page];
            const uint32_t w = (va & 0xfffu) >> 2;
            if (words && !((words[w >> 6] >> (w & 63)) & 1)) {
                ((uint8_t *)(uintptr_t(e) & ~uintptr_t(1)))[va & 0xfffu] = b;
                return;
            }
        }
        Write<uint8_t>(va, b);
    }
    uint32_t twgfxPid = 0;  // the FCSE PID for TwGfxRead, taken at each call
    bool TwGfxHle(uint32_t pc) {
        using namespace twgfxhle;
        twgfxPid = mva ? cpuGetPid(cpu) : 0;
        const int entry = EntryAt(pc);
        if (entry < 0 || (jit->Cpsr() & 0x20)) return false;
        Hook &h = hook;
        if (!h.pages) h.pages = PagesMatch(&Env::TwGfxRead, this) ? 1 : -1;
        if (h.pages < 0) {
            // Another ROM: new blocks stop ending at these addresses.
            h.armed = false;
            return TwGfxDecline(pc);
        }
        if (h.countOnly) {
            h.declined[entry]++;
            return TwGfxDecline(pc);
        }
        auto &r = jit->Regs();
        r[15] = pc;
        Journal<TwGfxReader> j(TwGfxReader{this});
        Result o;
        // A path no sample measured has no charge: the guest runs it.
        const bool ran = Run(entry, r.data(), j, o) && twgfxcharge::Fitted(entry, o);
        if (!ran) {
            h.declined[entry]++;
            return TwGfxDecline(pc);
        }
        // Every store's page first, so the commit can't stop half way: chip stores get their PA, stores to a
        // writable page table entry their host address, the rest go through TwGfxStore.
        constexpr unsigned kMax = Journal<TwGfxReader>::kMax;
        uint32_t pas[kMax];
        uint8_t *hosts[kMax];
        struct Seen {
            uint32_t page = 1, pa = 0;
            uint8_t *host = nullptr;
            bool chip = false;
        } seen[4];
        unsigned next = 0;
        for (unsigned i = 0; i < j.count; i++) {
            const twgfxhle::Write &w = j.writes[i];
            const uint32_t page = w.va & ~0xfffu;
            Seen *k = nullptr;
            for (Seen &x : seen)
                if (x.page == page) k = &x;
            if (!k) {
                k = &seen[next++ & 3];
                *k = Seen{};
                // A writable page table entry: the guest's store goes straight to it, as generated code's would.
                uint8_t *const e = (*pages)[(page < 0x02000000u ? page | twgfxPid : page) >> 12];
                if (e && !(uintptr_t(e) & 1)) {
                    k->page = page;
                    k->host = e;
                }
                uint32_t pa;
                if (!k->host && !cpuArm920PeekWord(cpu, w.va, nullptr, &pa)) {
                    h.declined[entry]++;
                    return TwGfxDecline(pc);
                }
                if (!k->host) {
                    k->page = page;
                    k->pa = pa & ~0xfffu;
                    k->chip = pa >= 0x16000000u && pa < 0x17000000u;
                    if (!k->chip && !TwGfxStoreReady(w.va)) {
                        h.declined[entry]++;
                        return TwGfxDecline(pc);
                    }
                }
            }
            if (k->chip && w.size != 4) {
                h.declined[entry]++;
                return TwGfxDecline(pc);
            }
            pas[i] = k->chip ? k->pa | (w.va & 0xfffu) : 0;
            hosts[i] = k->host ? k->host + (w.va & 0xfffu) : nullptr;
        }
        Live();
        const int64_t before = live.ticks ? *live.ticks : 0;
        const double cycles = twgfxcharge::Cycles(entry, o);  // a fit can go below 0 on a rare path
        const uint64_t clocks = cycles > 0 ? uint64_t(cycles + 0.5) : 0;
        h.charged += double(clocks);
        if (live.ticks && clocks) *live.ticks -= int64_t((clocks << model.shift) | 1);
        // The chip stores: ring words, then the producer write. Ring words past the producer are free words the
        // chip doesn't read, so a refusal before the producer write leaves nothing the guest code won't write again.
        bool chip = false;
        const uint32_t ranNow = RanNow();  // the run's ticks don't move in the loop
        for (unsigned i = 0; i < j.count; i++) {
            if (!pas[i]) continue;
            const twgfxhle::Write &w = j.writes[i];
            if (pas[i] >= 0x16080000 && pas[i] < 0x160c0000) {
                unsigned n = 1;
                while (i + n < j.count && pas[i + n] == pas[i] + 4 * n) ++n;
                if (n > 1 && WriteRing(cpu, pas[i], &w, n, ranNow)) {
                    i += n - 1;
                    chip = true;
                    continue;
                }
            }
            if (!cpuJitHleDeviceWrite(cpu, pas[i], w.value, w.pc ? w.pc : pc, ranNow, h.write)) {
                if (live.ticks) *live.ticks = before;
                if (chip) h.late++;
                h.declined[entry]++;
                CheckGen();
                AfterFill();
                AfterIo();
                return TwGfxDecline(pc);
            }
            chip = true;
        }
        for (unsigned i = 0; i < j.count; i++) {
            if (pas[i]) continue;
            const twgfxhle::Write &w = j.writes[i];
            if (hosts[i]) std::memcpy(hosts[i], &w.value, w.size);
            else TwGfxStore(w.va, w.value, w.size);
        }
        if (chip) {
            CheckGen();
            AfterFill();
            AfterIo();
        }
        h.taken[entry]++;
        r[0] = o.r0;
        const uint32_t to = r[14];
        r[15] = to & ~1u;
        jit->SetCpsr((jit->Cpsr() & ~0x20u) | ((to & 1) << 5));
        if (live.ticks && *live.ticks <= 0) jit->HaltExecution(kInterpret);
        return true;
    }
    // The entry's first instruction as guest code (push, str lr or cmp r0, #0), then the run goes on at the next.
    // False where it can't (the stack page isn't one the commit could store to): the interpreter runs it.
    bool TwGfxDecline(uint32_t pc) {
        uint32_t word;
        if (!HleLoad(pc, word)) return false;
        auto &r = jit->Regs();
        if (word == 0xe3500000u) {
            const uint32_t n = r[0] >> 31, z = r[0] == 0;
            jit->SetCpsr((jit->Cpsr() & 0x0fffffffu) | n << 31 | z << 30 | 1u << 29);
        } else if ((word & 0xffff0000u) == 0xe92d0000u && !(word & 0xa000u)) {
            const uint32_t list = word & 0xffffu, count = __builtin_popcount(list);
            const uint32_t sp = r[13] - 4 * count;
            if (!TwGfxStoreReady(sp) || !TwGfxStoreReady(r[13] - 4)) return false;
            uint32_t at = sp;
            for (unsigned i = 0; i < 16; i++)
                if (list & (1u << i)) {
                    HleStore(at, r[i]);
                    at += 4;
                }
            r[13] = sp;
        } else if (word == 0xe52de004u) {
            // str lr, [sp, #-4]! (WriteSurface and ReadSurface)
            if (!TwGfxStoreReady(r[13] - 4)) return false;
            HleStore(r[13] - 4, r[14]);
            r[13] -= 4;
        } else {
            return false;
        }
        r[15] = pc + 4;
        Live();
        if (live.ticks) {
            *live.ticks -= int64_t(TicksAt(pc, false));
            if (*live.ticks <= 0) jit->HaltExecution(kInterpret);
        }
        return true;
    }

    // A GLES HLE export's entry (gles_hle.h, cpuJitPlain left it out of the block): the HLE runs the call and the
    // run goes on at the return address, its clocks taken from the budget (a late charge past it, then the run
    // ends). A call it passes on goes to the interpreter step, which runs the guest's instruction.
    // The ticks of one instruction where every one costs the same (no cost model), 0 elsewhere.
    uint64_t PlainTick() const { return model.on || memoryCost ? 0 : model.Ticks(false, 0xe1a00000u); }

    // The LZX decoder's memory, a page at a time: what generated code reads and writes without a callback.
    struct LzxHost {
        Env *e;
        const uint8_t *read(uint32_t va) {
            return (const uint8_t *)(uintptr_t((*e->pages)[e->Mva(va) >> 12]) & ~uintptr_t(1));
        }
        uint8_t *write(uint32_t va) {
            uint8_t *const p = (*e->pages)[e->Mva(va) >> 12];
            return uintptr_t(p) & 1 ? nullptr : p;
        }
        uint32_t mva(uint32_t va) { return e->Mva(va); }
    };
    // One of the LZX decoder's loops from its head (wince_lzx_hle.h).
    bool LzxHle(uint32_t pc) {
        const uint64_t tick = PlainTick();
        const uint32_t cpsr = jit->Cpsr();
        Live();
        const int64_t left = live.ticks ? *live.ticks - int64_t(hleHeld) : 0;
        if (!tick || left <= 0 || !cpuLzxHleOn() || !cpuArm920JitFcseMva(cpu) || (cpsr & 0x20) || *cpuJitWaitingWord(cpu) ||
            cpuArm920CodeHookAt(cpu, pc) || !HleCode(wincelzx::kRanges, wincelzx::kRangeCount, 3)) {
            stats.lzxFallbacks++;
            return false;
        }
        LzxHost host{this};
        auto &r = jit->Regs();
        r[15] = pc;
        wincelzx::Decoder<LzxHost> decoder(host, r.data(), uint64_t(left) / tick, cpsr & 0xf0000000u);
        if (!decoder.run(wincelzx::loopAt(pc))) {
            stats.lzxFallbacks++;
            return false;
        }
        HleCharge(decoder.ran * tick);
        jit->SetCpsr((cpsr & 0x0fffffffu) | decoder.nzcv);
        stats.lzxCalls++;
        stats.lzxInstructions += decoder.ran;
        return true;
    }

    bool GlesHle(uint32_t pc) {
        const int index = gleshle::EntryAt(cpu, pc, false);
        if (index < 0) return false;
        auto &r = jit->Regs();
        r[15] = pc;
        uint64_t clocks = 0;
        if (!gleshle::Call(cpu, index, r.data(), jit->Cpsr(), &clocks)) {
            gleshle::Pass(pc);
            return false;
        }
        const uint32_t to = r[15];
        r[15] = to & ~1u;
        jit->SetCpsr((jit->Cpsr() & ~0x20u) | ((to & 1) << 5));
        Live();
        if (live.ticks && clocks) {
            *live.ticks -= int64_t((clocks << model.shift) | 1);
            if (*live.ticks <= 0) jit->HaltExecution(kInterpret);
        }
        return true;
    }

    // An in-place MSR CPSR that couldn't run in place (psrInterpret set, to its field mask << 1 | 1) has had its
    // tick counted, so it's taken back for the interpreter's. psrValue is the value it would write.
    uint32_t psrInterpret = 0, psrValue = 0;
    uint32_t arm1136InterpretedClocks = 0;
    void InterpreterFallback(A32::VAddr pc, size_t) override {
        FROND_COST_CALL(kCostJitCall, kCountJitCalls);
        if (arm926RunExits && !psrInterpret && !(pc & 3) && !(jit->Cpsr() & 32) &&
            pc == jit->Regs()[15] && TicksLeft() > 0 &&
            cpuArm926JitResume(cpu, pc, jit->Regs().data(), jit->Cpsr())) {
            --*live.ticks;
            if (stats.on) ++stats.arm926Resumed;
            return;
        }
        if (arm920 && spinTrapPc(pc) && !psrInterpret && TrapAbort(pc)) return;
        if (arm920 && wincehle::anyHeadAt(pc) && !psrInterpret && Hle(pc))
            return;
        if (arm920 && !psrInterpret && fcse && wincelzx::loopAt(pc) && LzxHle(pc)) return;
        if (!psrInterpret && gleshle::Armed() && GlesHle(pc)) return;
        if (arm920 && !psrInterpret && twgfxhle::Armed() && TwGfxHle(pc)) return;
        if (psrInterpret) {
            const uint32_t mask = psrInterpret >> 1;
            psrInterpret = 0;
            if (PsrInPlace(pc, mask, psrValue)) return;
            stats.psrInterpret++;
            psrInterprets.fetch_add(1, std::memory_order_relaxed);
            undo = arm1136 && !model.on ? 1 : TicksAt(pc, jit->Cpsr() & 0x20);
            jit->HaltExecution(kInterpret);
            return;
        }
        if (arm1136 && !model.on && !(pc & 3) && TicksLeft() > 0) {
            uint32_t word;
            if (cpuArm1136JitWord(cpu, pc, word)) {
                const uint32_t old = jit->Cpsr();
                uint32_t cpsr = old;
                uint32_t clocks = 0;
                if (word == arm1136CrcWords[0] && Arm1136CrcOn())
                    clocks = cpuArm1136JitCrc(cpu, jit->Regs().data(), cpsr, static_cast<uint32_t>(TicksLeft()));
                if (!clocks) clocks = cpuArm1136JitKernelStep(cpu, jit->Regs().data(), cpsr, word);
                if (clocks) {
                    *live.ticks -= clocks;
                    arm1136InterpretedClocks += clocks;
                    if (cpsr != old) jit->SetCpsr(cpsr);
                    AfterPsr();
                    if (cpsr & 0x200) jit->HaltExecution(kSlowPath);
                    return;
                }
            }
        }
        if (stats.on) {
            uint32_t w = 0;
            cpuJitFetch(cpu, pc & ~3u, &w);
            const bool thumb = jit->Cpsr() & 0x20;
            if (!stats.interpPc[pc]++) stats.interpWord[pc] = thumb ? ((pc & 2) ? w >> 16 : w & 0xffff) : w;
            if (!thumb && (w & 0x0c000000) == 0x0c000000 && (w & 0x0f000000) != 0x0f000000 && ((w >> 8) & 14) == 0) {
                if ((w >> 28) == 15) stats.interpWmmx[4]++;
                else if ((w & 0x0f000010) == 0x0e000000) stats.interpWmmx[0]++;
                else if ((w & 0x0f000000) == 0x0e000000) stats.interpWmmx[1]++;
                else if ((w & 0x0fe00000) == 0x0c400000) stats.interpWmmx[2]++;
                else stats.interpWmmx[3]++;
            }
        }
        // Its block didn't count it (the fork's frond_interpreted); the interpreter charges it.
        jit->HaltExecution(kInterpret);
    }
    // ARM920T kernel words (cpuJitKernelOps), and the XScale's in its FCSE mode (cpuSetJitXscaleKernelOps): an MSR
    // CPSR the in-place check turned down (a mode change, or an interrupt waiting) runs through cpuJitSetCpsr as
    // SetCpsr does, with its tick (or its cost) already counted. The run goes on at the next instruction unless the
    // privilege changed or an interrupt is now unmasked (AfterPsr).
    bool KernelOps() const { return arm920 ? cpuJitKernelOps(cpu) : xscaleFcse && cpuJitXscaleKernelOps(cpu); }
    bool PsrInPlace(uint32_t pc, uint32_t mask, uint32_t value) {
        if ((jit->Cpsr() & 0x20) || !KernelOps()) return false;
        stats.psr++;
        stats.psrInPlace++;
        stats.xscaleMsr += !arm920;
        const uint32_t cpsr = cpuJitSetCpsr(cpu, jit->Regs().data(), jit->Cpsr(), mask, value);
        jit->Regs()[15] = pc + 4;
        jit->SetCpsr(cpsr);
        AfterPsr();
        return true;
    }

    // SWI (not the semihosting ones, cpuJitPlain): PC is past it. The run ends at the
    // vector, so the next one starts there in the right privilege level's JIT with the
    // budget and slow path checked, as after an interpreted SWI. An ARM920T SWI from a
    // privileged mode with budget left goes on at the vector in this run: the block returns
    // to the dispatcher, which takes the new PC and ARM state, with what is left of the
    // budget (AddTicks has the cycles so far, GetTicksRemaining gives the rest).
    void CallSVC(std::uint32_t) override {
        FROND_COST_CALL(kCostJitCall, kCountJitCalls);
        stats.swi++;
        jit->SetCpsr(cpuJitSwi(cpu, jit->Regs().data(), jit->Cpsr()));
        // The board looks at the state at the vector (cpuArm920SetJitSwiHalt); regs[14] is the return address.
        if (arm920 && cpuJitSwiHalts(cpu, jit->Regs()[14])) {
            ClearSetChange();
            jit->HaltExecution(kSwi);
            return;
        }
        if (cpuJitPrivileged(cpu) != privileged) stats.privSwitches++;
        else if (arm920 && ran < budget && (ClearSetChange(), !cpuJitSlowPath(cpu))) return;
        jit->HaltExecution(kSwi);
    }
    // The interpreter's ARM/Thumb switch flag: generated code follows the Thumb bit by
    // itself, so on the ARM920T a switch alone doesn't end the run.
    void ClearSetChange() {
        if (arm920) cpuClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);
    }

    // Undefined, unpredictable and no-execute: PC is past the instruction and its tick
    // is counted, so step back and let the interpreter run it.
    void ExceptionRaised(A32::VAddr pc, A32::Exception exception) override {
        FROND_COST_CALL(kCostJitCall, kCountJitCalls);
        jit->Regs()[15] = pc;
        // A fetch that failed counted 1 (dynarmic's default).
        undo = exception == A32::Exception::NoExecuteFault ? 1 : TicksAt(pc, jit->Cpsr() & 0x20);
        jit->HaltExecution(kInterpret);
    }

    // MSR CPSR with more than the flags, but not one psr_inline_interrupt_mask runs in place
    // (only I and F changed, nothing waiting). The fork ends the block after this call, so the
    // banked registers and CPSR can change under it. A set slow path (an unmasked pending
    // interrupt, a Thumb switch) ends the run there, and so does a privilege change, with
    // nothing run or checked at the new privilege in this JIT.
    static std::uint64_t SetCpsr(void *arg, std::uint32_t value, std::uint32_t mask) {
        Env &e = *static_cast<Env *>(arg);
        stats.psr++;
        stats.psrCallback++;
        const uint32_t cpsr = cpuJitSetCpsr(e.cpu, e.jit->Regs().data(), e.jit->Cpsr(), mask, value);
        e.jit->SetCpsr(cpsr);
        e.AfterPsr();
        return 0;
    }

    void AfterPsr() {
        if (cpuJitPrivileged(cpu) != privileged) {
            stats.privSwitches++;
            jit->HaltExecution(kPrivilege);
        } else {
            CheckGen();
        }
        // Back in a software blit's row after an interrupt: its host version takes it up from the run's end.
        if (cpuJitAtBlit(cpu, jit->Regs()[15])) jit->HaltExecution(kPrivilege);
        ClearSetChange();
        AfterIo();
    }

    // MOVS PC or SUBS PC. The fork returns to the dispatcher after this call, which picks up
    // the new PC and Thumb state.
    static std::uint64_t ExceptionReturn(void *arg, std::uint32_t target, std::uint32_t) {
        Env &e = *static_cast<Env *>(arg);
        stats.psr++;
        const uint32_t cpsr = cpuJitExceptionReturn(e.cpu, e.jit->Regs().data(), e.jit->Cpsr(), target);
        e.jit->SetCpsr(cpsr);
        e.AfterPsr();
        return 0;
    }

    // LDM with PC and the S bit (frond_PSR). With an SPSR: CPSR = SPSR, then the loaded PC loses bit 0 in Thumb
    // and bits 1:0 in ARM, as the interpreter does. In USR and SYS mode the S bit means nothing there, so it is a
    // plain LDM: on the ARM920T (ARMv4T) bits 1:0 cleared, on the XScale (ARMv5) bit 0 picks Thumb, CPSR left as it
    // was otherwise. cpuJitPlain admits these on the ARM920T (cpuJitKernelOps) and the XScale in its FCSE mode
    // (cpuSetJitXscaleKernelOps).
    static std::uint64_t LdmReturn(void *arg, std::uint32_t target, std::uint32_t) {
        Env &e = *static_cast<Env *>(arg);
        const uint32_t mode = e.jit->Cpsr() & 0x1f;
        stats.xscaleLdm += !e.arm920;
        if (mode == 0x10 || mode == 0x1f) {
            if (e.arm920) {
                e.jit->Regs()[15] = target & ~3u;
            } else {
                e.jit->Regs()[15] = target & ~1u;
                if (target & 1) e.jit->SetCpsr(e.jit->Cpsr() | 0x20);
            }
            return 0;
        }
        stats.psr++;
        const uint32_t cpsr = cpuJitExceptionReturn(e.cpu, e.jit->Regs().data(), e.jit->Cpsr(), target);
        e.jit->Regs()[15] = target & ((cpsr & 0x20) ? ~1u : ~3u);
        e.jit->SetCpsr(cpsr);
        e.AfterPsr();
        return 0;
    }

    struct Cp15Op {
        Env *env;
        uint32_t pc, rd, word;
    };
    // By pc and word, kept for the process. Added to by whichever thread compiles; generated
    // code holds pointers to the entries, which don't move. An entry is written only when it is
    // added, since generated code on the guest thread may be reading it.
    std::unordered_map<uint64_t, Cp15Op> cp15Ops;
    std::mutex cp15Mutex;

    Cp15Op *Cp15Current() {
        std::lock_guard lock{cp15Mutex};
        return &cp15Ops.try_emplace((uint64_t(cp15Word) << 32) | cp15Pc, Cp15Op{this, cp15Pc, cp15Rd, cp15Word})
                    .first->second;
    }

    static std::uint64_t Cp15Read(void *arg, std::uint32_t, std::uint32_t) {
        const Cp15Op &op = *static_cast<Cp15Op *>(arg);
        Env &e = *op.env;
        stats.cp15++;
        if (!cpuJitPrivileged(e.cpu)) {
            e.Cp15User(op.pc);
            return e.jit->Regs()[op.rd];
        }
        domainCalls.fetch_add(1, std::memory_order_relaxed);
        return cpuJitGetDomain(e.cpu);
    }

    // A domain change flushes the host TLB; the page table drops the pages in changed domains.
    static std::uint64_t Cp15Write(void *arg, std::uint32_t value, std::uint32_t) {
        const Cp15Op &op = *static_cast<Cp15Op *>(arg);
        Env &e = *op.env;
        stats.cp15++;
        if (!cpuJitPrivileged(e.cpu)) {
            e.Cp15User(op.pc);
            return 0;
        }
        domainCalls.fetch_add(1, std::memory_order_relaxed);
        cpuJitSetDomain(e.cpu, value);
        e.CheckGen();
        e.AfterIo();
        return 0;
    }

    // FCSE PID write or TLB invalidate (jitCp15KernelWord920) through the interpreter's coprocessor handler, on the
    // ARM920T and the XScale in its FCSE mode (cpuSetJitXscaleKernelOps). Where PidInRun or TlbFlushInRun can't take
    // the change in the run (every XScale PID write), it ends after this block (kStepped), so the next one picks up
    // the PID tag and mappings.
    static std::uint64_t Cp15Kernel(void *arg, std::uint32_t value, std::uint32_t) {
        const Cp15Op &op = *static_cast<Cp15Op *>(arg);
        Env &e = *op.env;
        stats.cp15++;
        stats.cp15Kernel++;
        if (!cpuJitPrivileged(e.cpu) || !cpuJitCp15Xfer(e.cpu, op.word, &value)) {
            e.Cp15User(op.pc);
            return 0;
        }
        if (e.mvaPid) *e.mvaPid = cpuGetPid(e.cpu);
        if ((op.word & 0x0fff0fff) == 0x0e0d0f10 ? e.PidInRun(op.pc) : e.TlbFlushInRun()) return 0;
        e.jit->HaltExecution(kStepped);
        return 0;
    }

    // After an ARM920T FCSE TLB flush in kernel code, the run goes on with the mapping checks the next run would
    // start with (jitPrvRun). A check that drops code ends the run through the cache invalidation. Off with
    // FROND_WINCE_HLE=0.
    bool TlbFlushInRun() {
        if (!arm920) return XscaleTlbFlushInRun();
        if (!cpuWinceHleOn() || !fcse || lineBound || ttbTags || !cpuJitPrivileged(cpu)) return false;
        CheckGen();
        AfterFill();
        if (const uint32_t g = cpuJitMapGen(cpu); g != mapGen) {
            mapGen = g;
            if (!code.empty()) CheckMappings();
        } else if (watchTables && TablesMoved()) {
            stats.tableMoves++;
            CheckMappings();
        }
        CheckGen();
        stats.tlbInRun++;
        return true;
    }

    // An FCSE PID write from kernel code (FROND blocks there run the same under any tag) whose PID already has a
    // tag: the run goes on under it, as the next run would start. Off with FROND_WINCE_HLE=0, for measuring. Its block ends with a dispatcher lookup, which
    // takes the new tag. The page table gens and parked pages are taken as jitPrvRun takes them.
    bool PidInRun(uint32_t pc) {
        if (!arm920) return false;
        if (!cpuWinceHleOn() || !fcse || lineBound || pc < 0x80000000u) return false;
        const uint32_t slot = cpuGetPid(cpu) >> 25;
        const uint8_t t = pidTags[slot];
        if (slot && !t) return false;
        CheckGen();
        AfterFill();
        // The mapping checks jitPrvRun starts a run with: a table edit since the last check can move a code page.
        bool check = CheckHidden(slot, true);
        if (const uint32_t g = cpuJitMapGen(cpu); g != mapGen) {
            mapGen = g;
            check = check || !code.empty();
        } else if (watchTables && TablesMoved()) {
            stats.tableMoves++;
            check = true;
        }
        if (check) CheckMappings();
        if (slot != lastSlot) {
            lastSlot = slot;
            if (!parkedSlot[slot].empty()) ResumeSlot(slot);
        }
        CheckGen();
        if (t != tag) {
            tag = t;
            jit->SetFpscr(jitPrvTagFpscr(t));
        }
        if (lowTag) *lowTag = jitPrvTagFpscr(t);
        stats.pidInRun++;
        return true;
    }

    // XScale in its FCSE mode with cpuSetJitXscaleKernelOps, privileged: after a TLB invalidate in the run, the checks
    // jitPrvRun starts a run with, for the PID's slot: the page gen and fills, the hidden words of the slot (gated
    // while still clear, CheckHidden), and the mappings when the map gen moved or a table line changed. A check that
    // drops code ends the run through the cache invalidation. Its PID writes end the run (PidInRun).
    bool XscaleInRunOn() const {
        return xscaleFcse && fcse && !lineBound && !ttbTags && cpuJitXscaleKernelOps(cpu) && cpuJitPrivileged(cpu);
    }
    void XscaleRunStartChecks(uint32_t slot) {
        CheckGen();
        AfterFill();
        if (stats.on) NoteSlotReturn(slot);
        CheckHidden(slot, true);  // sets TablesMoved
        if (const uint32_t g = cpuJitMapGen(cpu); g != mapGen) {
            mapGen = g;
#ifdef FROND_PXA270_CONTEXT_HEAT
            if (!contextHeat.empty()) heatTtb = cpuJitTtb(cpu);
#endif
            if (!code.empty()) CheckMappings();
        } else if (watchTables && TablesMoved()) {
            stats.tableMoves++;
            CheckMappings();
        }
        CheckGen();  // a check may have marked new table words' pages (cpuJitWatchTableWord)
    }
    bool XscaleTlbFlushInRun() {
        if (!XscaleInRunOn()) return false;
        XscaleRunStartChecks(cpuGetPid(cpu) >> 25);
        stats.tlbInRun++;
        return true;
    }

    // MCR p15 c15 c1 (CPAR) through the interpreter's handler. A change to the iWMMXt bits (1:0) ends the run after
    // this block, so the next run starts with code for the new permissions (jitPrvRun).
    static std::uint64_t Cp15Cpar(void *arg, std::uint32_t value, std::uint32_t) {
        const Cp15Op &op = *static_cast<Cp15Op *>(arg);
        Env &e = *op.env;
        stats.cp15++;
        const uint16_t before = cpuGetCPAR(e.cpu);
        if (!cpuJitPrivileged(e.cpu) || !cpuJitCp15Xfer(e.cpu, op.word, &value)) {
            e.Cp15User(op.pc);
            return 0;
        }
        stats.xscaleCe++;
        if (((before ^ cpuGetCPAR(e.cpu)) & 3) && cpuJitWmmx(e.cpu)) e.jit->HaltExecution(kStepped);
        return 0;
    }

    // MRC p7 c4 (PSFS) through the interpreter's coprocessor 7 handler. With CPAR bit 7 clear the interpreter takes
    // it (undefined), as for a user mode p15 word.
    static std::uint64_t Cp7Read(void *arg, std::uint32_t, std::uint32_t) {
        const Cp15Op &op = *static_cast<Cp15Op *>(arg);
        Env &e = *op.env;
        stats.cp15++;
        uint32_t value = 0;
        if (!cpuJitCp7Xfer(e.cpu, op.word, &value)) {
            e.Cp15User(op.pc);
            return e.jit->Regs()[op.rd];
        }
        stats.xscaleCe++;
        return value;
    }

    // The privileged PXA270 line operations only update the data-cache model.
    template <unsigned crm>
    static std::uint64_t Cp15DataLine(void *arg, std::uint32_t value, std::uint32_t) {
        Env &e = *static_cast<Env *>(arg);
        stats.cp15++;
        cpuCostCacheOp(e.cpu, crm, 1, value);
        if (e.memoryCost) e.Charged();
        return 0;
    }

    // The other p15 slot instructions, through the interpreter's coprocessor handler: the
    // result for an MRC, ignored for an MCR.
    static std::uint64_t Cp15Xfer(void *arg, std::uint32_t value, std::uint32_t) {
        const Cp15Op &op = *static_cast<Cp15Op *>(arg);
        Env &e = *op.env;
        stats.cp15++;
        if (!cpuJitPrivileged(e.cpu) || !cpuJitCp15Xfer(e.cpu, op.word, &value)) {
            e.Cp15User(op.pc);
            return e.jit->Regs()[op.rd];
        }
        if (e.memoryCost) e.Charged();  // a clean's write-backs
        stats.xscaleCe += !e.arm920 && jitCpSlotWordXscaleCe(op.word);
        return value;
    }

    // MCR p15 c7 c5 1: the interpreter's I-cache line invalidate, which also drops the code
    // of unwatched pages in that line from both JITs (jitInvalidate). If that drops the
    // running block, dynarmic finishes it first; the block ends after this instruction.
    static std::uint64_t Cp15InvalLine(void *arg, std::uint32_t value, std::uint32_t) {
        const Cp15Op &op = *static_cast<Cp15Op *>(arg);
        Env &e = *op.env;
        stats.cp15++;
        // The ARM920T refuses an address with SBZ bits 4:0 set; the interpreter takes that one.
        if (!cpuJitPrivileged(e.cpu) || (e.arm920 && (value & 31))) {
            e.Cp15User(op.pc);
            return 0;
        }
        stats.icacheLine++;
        if (stats.on && stats.profileInvalLine) {
            auto &profile = stats.invalLinePc[op.pc];
            const uint32_t line = value & ~31u;
            if (profile.calls && line == profile.lastLine) ++profile.sameLine;
            profile.lastLine = line;
            ++profile.calls;
            if (!--profile.untilSample) {
                profile.random = profile.random * 1664525u + 1013904223u;
                profile.untilSample = 128 + (profile.random >> 24);
                using Clock = std::chrono::steady_clock;
                using Nanoseconds = std::chrono::nanoseconds;
                const auto start = Clock::now();
                cpuJitIcacheInvalLine(e.cpu, value);
                const auto finish = Clock::now();
                const auto controlStart = Clock::now();
                const auto controlFinish = Clock::now();
                const auto ns = std::chrono::duration_cast<Nanoseconds>(finish - start).count();
                profile.ns += ns;
                profile.clockNs += std::chrono::duration_cast<Nanoseconds>(controlFinish - controlStart).count();
                ++profile.buckets[ns < 100 ? 0 : ns < 250 ? 1 : ns < 1000 ? 2 : ns < 10000 ? 3 : 4];
                ++profile.samples;
                return 0;
            }
        }
        cpuJitIcacheInvalLine(e.cpu, value);
        return 0;
    }

    // iWMMXt instructions, by encoding without the condition and core registers: the
    // fields for pxa270_WMMX's cores. Kept for the process like cp15Ops.
    struct WmmxOp {
        Pxa270wmmx *w;
        bool cp1;
        uint8_t op1, a, b, c, op2;  // CDP: CRd, CRn, CRm; MCR/MRC: CRn, CRm; MCRR/MRRC: CRm
    };
    std::unordered_map<uint32_t, WmmxOp> wmmxOps;
    std::mutex wmmxMutex;

    WmmxOp *Wmmx(uint32_t key, WmmxOp op) {
        std::lock_guard lock{wmmxMutex};
        return &wmmxOps.try_emplace(key, op).first->second;
    }

    // None of these can fail: the plain check let only encodings in that
    // pxa270wmmxJitValid accepts, and a false return depends only on the encoding.
    static std::uint64_t WmmxCdp(void *arg, std::uint32_t, std::uint32_t) {
        const WmmxOp &op = *static_cast<WmmxOp *>(arg);
        stats.wmmx++;
        pxa270wmmxCdp(op.w, op.cp1, op.op1, op.a, op.b, op.c, op.op2);
        return 0;
    }
    static std::uint64_t WmmxTmia(void* arg, std::uint32_t vm, std::uint32_t vs) {
        const WmmxOp& op = *static_cast<WmmxOp*>(arg);
        stats.wmmx++;
        pxa270wmmxTmia(op.w, op.cp1, op.a, op.op2, vm, vs);
        return 0;
    }
    static std::uint64_t WmmxMcr(void *arg, std::uint32_t value, std::uint32_t) {
        const WmmxOp &op = *static_cast<WmmxOp *>(arg);
        stats.wmmx++;
        pxa270wmmxMcr(op.w, op.cp1, op.op1, op.a, op.b, op.op2, value);
        return 0;
    }
    static std::uint64_t WmmxMrc(void *arg, std::uint32_t, std::uint32_t) {
        const WmmxOp &op = *static_cast<WmmxOp *>(arg);
        stats.wmmx++;
        uint32_t value = 0;
        pxa270wmmxMrc(op.w, op.cp1, op.op1, op.a, op.b, op.op2, &value);
        return value;
    }
    static std::uint64_t WmmxMcrr(void *arg, std::uint32_t lo, std::uint32_t hi) {
        const WmmxOp &op = *static_cast<WmmxOp *>(arg);
        stats.wmmx++;
        pxa270wmmxMcrr(op.w, op.cp1, op.op1, op.c, lo, hi);
        return 0;
    }
    static std::uint64_t WmmxMrrc(void *arg, std::uint32_t, std::uint32_t) {
        const WmmxOp &op = *static_cast<WmmxOp *>(arg);
        stats.wmmx++;
        uint64_t value = 0;
        pxa270wmmxMrrc(op.w, op.cp1, op.op1, op.c, &value);
        return value;
    }

    // WLDR and WSTR, by coprocessor, size (N), direction and wR; arg0 is the address
    // dynarmic worked out (cp0 offsets unscaled). The access is the interpreter's, so a
    // failed one ends the run on the instruction with the base not written back (the
    // dynarmic patch checks right after the call) and the fault kept in dataAbort: jitRun
    // reports FROND_JIT_ABORT and the CPU takes the data abort there as Exact does, without
    // running the instruction again, since a WLDRD or WSTRD whose second word failed has
    // already done the first word's access and a device would see it twice.
    struct Abort {
        bool set = false;
        FrondJitAbort fault{};
    } dataAbort;
    // The first access the run refused without a fault status (the ARM920T's lean path), for jitLastRefused.
    Abort refused;
    struct WmmxXfer {
        Env *env;
        bool cp1, N, store;
        uint8_t wR;
    };
    static std::uint64_t WmmxTransfer(void *arg, std::uint32_t ea, std::uint32_t) {
        const WmmxXfer &x = *static_cast<WmmxXfer *>(arg);
        Env &e = *x.env;
        stats.wmmx++;
        stats.wmmxXfer++;
        if (e.lateCharged) cpuLateWmmx(e.cpu);
        Pxa270wmmxFault f;
        if (!pxa270wmmxTransfer(cpuJitWmmx(e.cpu), e.cpu, x.cp1, x.N, x.store, x.wR, ea, &f)) {
            stats.wmmxFaults++;
            e.dataAbort = Abort{true, {f.addr, f.fsr, f.size, f.write}};
            e.Fault();
            return 0;
        }
        e.CheckGen();
        e.AfterIo();
        return 0;
    }

    void AddTicks(std::uint64_t ticks) override { ran += ticks; }
    std::uint64_t GetTicksForCode(bool thumb, A32::VAddr, std::uint32_t instruction) override {
        return model.Ticks(thumb, instruction);
    }
    std::uint64_t GetTicksForConditionFailed() override { return model.Failed(); }
    // Called at the start of a run and again after a CallSVC that doesn't halt, once AddTicks has taken the cycles so
    // far: the rest of the run's budget, so a run that goes on past a SWI still ends on time.
    std::uint64_t GetTicksRemaining() override { return budget > ran ? budget - ran : 0; }

    // The ticks of an instruction the run counted and the interpreter runs again, taken off at the end.
    uint64_t undo = 0;
    TickModel model;

    // What translation counted for the instruction at pc, read as dynarmic reads it.
    uint64_t TicksAt(uint32_t pc, bool thumb) {
        uint32_t w;
        if (!cpuJitFetch(cpu, pc & ~3u, &w)) return 1;
        if (!thumb) return model.Ticks(false, w);
        uint32_t i = (pc & 2) ? w >> 16 : w & 0xffff;
        if (i >= 0xe800) {
            const uint32_t next = pc + 2;
            if (!cpuJitFetch(cpu, next & ~3u, &w)) return 1;
            i = (i << 16) | ((next & 2) ? w >> 16 : w & 0xffff);
        }
        return model.Ticks(true, i);
    }
};


struct PsrCoprocessor final : public A32::Coprocessor {
    Env *env;
    std::uint32_t ignored = 0;  // MSR SPSR's field mask
    explicit PsrCoprocessor(Env *e) : env(e) {}

    std::optional<Callback> CompileInternalOperation(bool, unsigned, A32::CoprocReg, A32::CoprocReg,
                                                     A32::CoprocReg, unsigned) override {
        return std::nullopt;
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool, unsigned opc, A32::CoprocReg, A32::CoprocReg, unsigned) override {
        if (opc == 2) return cpuJitInterruptMaskWord(env->cpu);
        if (opc == 3) return cpuJitAccessPcSlot(env->cpu);
        return std::monostate{};
    }
    // opc 0: MSR CPSR, opc 1: MSR SPSR (written whole, mask ignored), opc 2: MOVS PC, opc 3: LDM^ with PC,
    // opc 5: an in-place MSR CPSR's interpreter flag and value (psrInterpret).
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned opc, A32::CoprocReg) override {
        if (opc == 0) return Callback{&Env::SetCpsr, env};
        if (opc == 2) return Callback{&Env::ExceptionReturn, env};
        if (opc == 3) return Callback{&Env::LdmReturn, env};
        if (opc == 5) return std::array<std::uint32_t *, 2>{&env->psrInterpret, &env->psrValue};
        return std::array<std::uint32_t *, 2>{cpuJitSpsr(env->cpu), &ignored};
    }
    // opc1 0: MRS SPSR. 1 and 2: the waiting interrupts and the I and F bytes, for an
    // in-place MSR CPSR (psr_inline_interrupt_mask).
    CallbackOrAccessOneWord CompileGetOneWord(bool, unsigned opc, A32::CoprocReg, A32::CoprocReg, unsigned) override {
        if (opc == 1) return cpuJitWaitingWord(env->cpu);
        if (opc == 2) return cpuJitInterruptMaskWord(env->cpu);
        return cpuJitSpsr(env->cpu);
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, A32::CoprocReg) override { return std::monostate{}; }
    std::optional<Callback> CompileLoadWords(bool, bool, A32::CoprocReg, std::optional<std::uint8_t>) override {
        return std::nullopt;
    }
    std::optional<Callback> CompileStoreWords(bool, bool, A32::CoprocReg, std::optional<std::uint8_t>) override {
        return std::nullopt;
    }
};

// p15 slot: cpuJitPlain admits the words in jitCp15SlotWord. Domain access and I-cache line
// invalidation have their own callbacks, as do the privileged PXA270 D-cache line operations.
struct Cp15Coprocessor final : public A32::Coprocessor {
    Env *env;
    std::uint32_t ignored = 0;  // the ARM925T's quiet words' operand
    explicit Cp15Coprocessor(Env *e) : env(e) {}

    std::optional<Callback> CompileInternalOperation(bool, unsigned, A32::CoprocReg, A32::CoprocReg,
                                                     A32::CoprocReg, unsigned) override {
        return std::nullopt;
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned opc1, A32::CoprocReg crn, A32::CoprocReg crm,
                                               unsigned opc2) override {
        if (!two && !opc1 && env->quiet925 && crn == A32::CoprocReg::C7 &&
            jitCp15QuietWord925(0x0e070f10 | uint32_t(crm) | opc2 << 5))
            return &ignored;
        if (two || cp15Pc == ~0u) return std::monostate{};
        if (cpuGetModel(env->cpu) == ArmCpuModel::pxa310 &&
            (jitCp15SlotWord310(cp15Word) ||
             (crn == A32::CoprocReg::C7 && crm == A32::CoprocReg::C5 && opc2 == 1)))
            return Callback{&Env::Cp15Xfer, env->Cp15Current()};
        if (opc1) return std::monostate{};
        if (crn == A32::CoprocReg::C3) return Callback{&Env::Cp15Write, env->Cp15Current()};
        // CPAR (jitCpSlotWordXscaleCe; cpuJitPlain admits it only under cpuSetJitXscaleKernelOps).
        if (!env->arm920 && crn == A32::CoprocReg::C15) return Callback{&Env::Cp15Cpar, env->Cp15Current()};
        if ((env->arm920 || env->xscaleFcse) && jitCp15KernelWord920(cp15Word))
            return Callback{&Env::Cp15Kernel, env->Cp15Current()};
        if (crn == A32::CoprocReg::C7 && crm == A32::CoprocReg::C5 && opc2 == 1)
            return Callback{&Env::Cp15InvalLine, env->Cp15Current()};
        if (crn == A32::CoprocReg::C7) {
            if (opc2 == 1 && env->privileged && cpuJitWmmx(env->cpu)) {
                if (crm == A32::CoprocReg::C6) return Callback{&Env::Cp15DataLine<6>, env};
                if (crm == A32::CoprocReg::C10) return Callback{&Env::Cp15DataLine<10>, env};
            }
            return Callback{&Env::Cp15Xfer, env->Cp15Current()};
        }
        return std::monostate{};
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, A32::CoprocReg) override { return std::monostate{}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned opc1, A32::CoprocReg crn, A32::CoprocReg,
                                              unsigned) override {
        if (two || opc1 || cp15Pc == ~0u) return std::monostate{};
        if (crn == A32::CoprocReg::C3) return Callback{&Env::Cp15Read, env->Cp15Current()};
        return Callback{&Env::Cp15Xfer, env->Cp15Current()};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, A32::CoprocReg) override { return std::monostate{}; }
    std::optional<Callback> CompileLoadWords(bool, bool, A32::CoprocReg, std::optional<std::uint8_t>) override {
        return std::nullopt;
    }
    std::optional<Callback> CompileStoreWords(bool, bool, A32::CoprocReg, std::optional<std::uint8_t>) override {
        return std::nullopt;
    }
};

// XScale coprocessor 7: MRC p7 c4, the PSFS read in WinCE's abort handler (jitCpSlotWordXscaleCe). Nothing else
// reaches it.
struct Cp7Coprocessor final : public A32::Coprocessor {
    Env *env;
    explicit Cp7Coprocessor(Env *e) : env(e) {}

    std::optional<Callback> CompileInternalOperation(bool, unsigned, A32::CoprocReg, A32::CoprocReg,
                                                     A32::CoprocReg, unsigned) override {
        return std::nullopt;
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool, unsigned, A32::CoprocReg, A32::CoprocReg, unsigned) override {
        return std::monostate{};
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, A32::CoprocReg) override { return std::monostate{}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned opc1, A32::CoprocReg crn, A32::CoprocReg,
                                              unsigned opc2) override {
        if (two || opc1 || opc2 || crn != A32::CoprocReg::C4 || cp15Pc == ~0u) return std::monostate{};
        return Callback{&Env::Cp7Read, env->Cp15Current()};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, A32::CoprocReg) override { return std::monostate{}; }
    std::optional<Callback> CompileLoadWords(bool, bool, A32::CoprocReg, std::optional<std::uint8_t>) override {
        return std::nullopt;
    }
    std::optional<Callback> CompileStoreWords(bool, bool, A32::CoprocReg, std::optional<std::uint8_t>) override {
        return std::nullopt;
    }
};

// iWMMXt slots, coprocessors 0 and 1. Only encodings pxa270wmmxJitValid accepts get here
// (cpuJitPlain), so each Compile* rebuilds the word, with Rt r0 and Rt2 r1 standing for
// the core registers dynarmic already checked, and asks it again: an encoding that got
// here and isn't valid would be a bug in the plain check, and dynarmic asserts on it.
// For LDC and STC the word is the pre-indexed form with base r0; every addressing mode the
// plain check lets in is valid alike.
struct WmmxCoprocessor final : public A32::Coprocessor {
    Env *env;
    bool cp1;
    std::array<Env::WmmxXfer, 64> xfers;  // by N, store and wR; filled here, then read only
    WmmxCoprocessor(Env *e, bool c) : env(e), cp1(c) {
        for (unsigned i = 0; i < xfers.size(); i++)
            xfers[i] = Env::WmmxXfer{e, c, bool(i & 32), bool(i & 16), uint8_t(i & 15)};
    }

    std::optional<Callback> Transfer(bool store, bool two, bool N, A32::CoprocReg CRd,
                                     std::optional<std::uint8_t> option) {
        const uint32_t w = Word((store ? 0x0d800000 : 0x0d900000) | (N ? 1u << 22 : 0) | (R(CRd) << 12));
        if (two || option || !cpuJitWmmx(env->cpu) || !pxa270wmmxJitValid(w)) return std::nullopt;
        return Callback{&Env::WmmxTransfer, &xfers[(N ? 32 : 0) | (store ? 16 : 0) | R(CRd)]};
    }

    static uint8_t R(A32::CoprocReg r) { return uint8_t(r); }
    uint32_t Word(uint32_t bits) const { return 0xe0000000 | bits | (cp1 ? 0x100 : 0); }
    Env::WmmxOp *Op(uint32_t word, unsigned op1, unsigned a, unsigned b, unsigned c, unsigned op2) {
        return env->Wmmx(word, Env::WmmxOp{cpuJitWmmx(env->cpu), cp1, uint8_t(op1), uint8_t(a), uint8_t(b),
                                           uint8_t(c), uint8_t(op2)});
    }

    std::optional<Callback> CompileInternalOperation(bool two, unsigned opc1, A32::CoprocReg CRd, A32::CoprocReg CRn,
                                                     A32::CoprocReg CRm, unsigned opc2) override {
        const uint32_t w = Word(0x0e000000 | (opc1 << 20) | (R(CRn) << 16) | (R(CRd) << 12) | (opc2 << 5) | R(CRm));
        const bool valid = cpuGetModel(env->cpu) == ArmCpuModel::pxa310 ?
            pxa3xxWmmxJitValid(w) : pxa270wmmxJitValid(w);
        if (two || !cpuJitWmmx(env->cpu) || !valid) return std::nullopt;
        return Callback{&Env::WmmxCdp, Op(w, opc1, R(CRd), R(CRn), R(CRm), opc2)};
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned opc1, A32::CoprocReg CRn, A32::CoprocReg CRm,
                                               unsigned opc2) override {
        const uint32_t w = Word(0x0e000010 | (opc1 << 21) | (R(CRn) << 16) | (opc2 << 5) | R(CRm));
        if (two || !cpuJitWmmx(env->cpu) || !pxa270wmmxJitValid(w)) return std::monostate{};
        return Callback{&Env::WmmxMcr, Op(w, opc1, R(CRn), R(CRm), 0, opc2)};
    }
    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned opc1, A32::CoprocReg CRn, A32::CoprocReg CRm,
                                              unsigned opc2) override {
        const uint32_t w = Word(0x0e100010 | (opc1 << 21) | (R(CRn) << 16) | (opc2 << 5) | R(CRm));
        if (two || !cpuJitWmmx(env->cpu) || !pxa270wmmxJitValid(w)) return std::monostate{};
        return Callback{&Env::WmmxMrc, Op(w, opc1, R(CRn), R(CRm), 0, opc2)};
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool two, unsigned opc, A32::CoprocReg CRm) override {
        if (two || !cpuJitWmmx(env->cpu)) return std::monostate{};
        if (opc >= A32::iwmmxt_accumulate_opcode_base) {
            const unsigned kind = opc - A32::iwmmxt_accumulate_opcode_base;
            const unsigned op2 = R(CRm);
            if (kind >= 16 || op2 >= 8) return std::monostate{};
            const uint32_t w = Word(0x0e200010 | (kind << 16) | (op2 << 5));
            if (!pxa270wmmxJitValid(w)) return std::monostate{};
            return Callback{&Env::WmmxTmia, Op(w, 1, kind, 0, 0, op2)};
        }
        const uint32_t w = Word(0x0c410000 | (opc << 4) | R(CRm));
        if (!pxa270wmmxJitValid(w)) return std::monostate{};
        return Callback{&Env::WmmxMcrr, Op(w, opc, 0, 0, R(CRm), 0)};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool two, unsigned opc, A32::CoprocReg CRm) override {
        const uint32_t w = Word(0x0c510000 | (opc << 4) | R(CRm));
        if (two || !cpuJitWmmx(env->cpu) || !pxa270wmmxJitValid(w)) return std::monostate{};
        return Callback{&Env::WmmxMrrc, Op(w, opc, 0, 0, R(CRm), 0)};
    }
    std::optional<Callback> CompileLoadWords(bool two, bool N, A32::CoprocReg CRd,
                                             std::optional<std::uint8_t> option) override {
        return Transfer(false, two, N, CRd, option);
    }
    std::optional<Callback> CompileStoreWords(bool two, bool N, A32::CoprocReg CRd,
                                              std::optional<std::uint8_t> option) override {
        return Transfer(true, two, N, CRd, option);
    }
};

}  // namespace

// One privilege level's JIT. The page table is calloc'd, so only the entries used take
// memory.
struct Level {
    Env env;
    PageTable *pages = nullptr;
    WordTable *writeWords = nullptr;
    WordTable *hintWords = nullptr;
#ifdef __aarch64__
    PageTable *readPages = nullptr, *writePages = nullptr;
#endif
    std::unique_ptr<A32::Jit> jit;
    std::shared_ptr<WmmxCoprocessor> wmmx[2];
    ~Level() {
        jit.reset();
        free(pages);
        free(writeWords);
        free(hintWords);
#ifdef __aarch64__
        free(readPages);
        free(writePages);
#endif
    }
};

#include "cortex_a8_fast.ipp"

struct FrondJit {
    ArmCpu *cpu = nullptr;
    std::unique_ptr<CortexA8Jit> cortexA8;
    // [0] user, [1] privileged. Both are made by jitCreate.
    std::unique_ptr<Level> level[2];
    uint32_t maxUnchecked = 0, hot = 1;
    unsigned queuedBranches = 1;
    bool singleStep = false;  // ARM920T probe diagnostic: one instruction per check, blocks end at each line
    bool arm926Blocks = false;
    uint32_t arm926Tlb = 0, arm926Perm = 0, arm926Pid = 0, arm926DataControl = 0;
    uint32_t arm1136FetchKey = 0;
    bool ttbTags = false;  // jitSetTtbTags, for the user level
    bool xscaleFcse = false;
    uint8_t fcseCpar = 0;
    std::unordered_map<uint32_t, std::array<uint32_t, 8>> arm926Lines;
    A32::Jit::CompileThread mode{};
    unsigned ahead = 0;
    FrondJitAbort abort{};  // the last run's, for FROND_JIT_ABORT
    FrondJitAbort refused{};  // the last run's refused access, size 0 for none (jitLastRefused)
    const Env *running = nullptr;  // the level jitRun is in, for jitRanNow
    // Pages a store dropped code from, whose line flags are worked out again before the next run
    // (jitPrvRemask): physical pages (ARM920T Fast blocks) and host pages.
    std::vector<uint32_t> remaskPa;
    std::vector<uint8_t *> remaskHost;
    uint32_t lastInstructions = 0;  // the last run's (jitLastInstructions)
    bool lastSwitched = false;  // the last run ended at a privilege change (jitLastSwitched)
    // ARM920T FCSE tags by PID >> 25 (Env::pidTags): 0 for PID 0 and PIDs not seen since the last
    // reassignment, then 1 to kPidTags - 1 in the order PIDs first run.
    uint8_t pidTags[128] = {};
    uint8_t nextTag = 1;
    uint64_t tagRestarts = 0;
    // ARM920T Fast blocks: the code pages of both levels by MVA page (Env::fillWatch), for the MMU's fill watch.
    std::unique_ptr<uint8_t[]> fillWatch;
};




const FrondJitAbort &jitLastAbort(const FrondJit *j) { return j->abort; }

const FrondJitAbort *jitLastRefused(const FrondJit *j) { return j->refused.size ? &j->refused : nullptr; }

template <typename F>
void jitPrvEach(FrondJit *j, F f) {
    for (auto &l : j->level)
        if (l) f(l->env);
}

// Instructions between budget checks in generated code. It bounds how far a run can pass
// its budget, which audio admission reserves for. 64, 128 and 256 ran Bike and FrondBench
// equally fast, so the smallest. FROND_JIT_MAX_UNCHECKED overrides it for measuring, 0 for
// no limit.
static constexpr uint32_t kMaxUnchecked = 64;

// Times a block's start is reached before it's compiled. FROND_JIT_HOT overrides it for
// measuring and tests, 1 compiles everything at once.
static constexpr uint32_t kHot = 4;

static uint32_t jitPrvHot() {
    const char *v = getenv("FROND_JIT_HOT");
    if (v && *v) return std::max<uint32_t>(1, uint32_t(strtoul(v, nullptr, 10)));
    return kHot;
}

void jitSetHot(FrondJit *j, uint32_t hot) {
    const char *v = getenv("FROND_JIT_HOT");
    if ((v && *v) || j->singleStep || j->hot == 1 || !hot) return;
    j->hot = hot;
    jitPrvEach(j, [&](Env &e) { e.hot = hot; });
}

// Compile thread: on, unless FROND_JIT_THREAD=0 (compiles in place, as before). Sync mode
// (FROND_JIT_SYNC=1 or jitSetSync) waits for each compile where it was asked for, so runs
// stop at the same places every time; tests and replays use it.
static bool jitPrvSync = false;

void jitSetSync(bool sync) { jitPrvSync = sync; }

// The user level only: kernel code is mapped the same in every TTB. The single-step JIT and the ARM920T
// (FCSE PID tags) are left as they are.
static Level *jitPrvMakeLevel(FrondJit *j, bool privileged);

void jitSetTtbTags(FrondJit *j, bool on) {
    const char *v = getenv("FROND_JIT_TTB_TAGS");
    if (v && *v) on = strcmp(v, "0") != 0;
    j->ttbTags = on;
    Level *l = j->level[0].get();
    if (!l || l->env.arm920 || l->env.fcse || j->singleStep || l->env.ttbTags == on) return;
    jitPrvEach(j, [](Env &e) { e.ClearCode(); });
    // The user level is made again: its page guard is part of its dynarmic config.
    if (stats.on) {
        std::lock_guard<std::mutex> lock(stats.jitsMutex);
        stats.AddCompiled(*l->jit);
        std::erase(stats.jits, l->jit.get());
    }
    j->level[0].reset();
    jitPrvMakeLevel(j, false);
}

static A32::Jit::CompileThread jitPrvCompileThread() {
    const char *t = getenv("FROND_JIT_THREAD");
    if (t && *t && !strcmp(t, "0")) return A32::Jit::CompileThread::Off;
    const char *v = getenv("FROND_JIT_SYNC");
    if (v && *v) return strcmp(v, "0") ? A32::Jit::CompileThread::Sync : A32::Jit::CompileThread::On;
    return jitPrvSync ? A32::Jit::CompileThread::Sync : A32::Jit::CompileThread::On;
}

// Compiling ahead on the compile thread: blocks reached but not hot yet, and blocks up to
// kAhead links on from one asked for (FROND_JIT_AHEAD sets it, 0 is off). Off by default:
// about half of what it compiles is never used, and the guest thread pays for the snapshots,
// so it costs more CPU than it saves (TG50 and E2 on arm64). Off in sync mode unless set; it
// gives the same results there.
static constexpr unsigned kAhead = 0;

static unsigned jitPrvAhead(A32::Jit::CompileThread mode) {
    const char *v = getenv("FROND_JIT_AHEAD");
    if (v && *v) return unsigned(strtoul(v, nullptr, 10));
    return mode == A32::Jit::CompileThread::On ? kAhead : 0;
}

// FROND_JIT_PSR_IMMEDIATE=0 keeps WinCE's immediate MSR CPSRs on the in-place path (A32 psr_immediate_callback).
static bool jitPrvPsrImmediateCallback() {
    static const bool on = Env::KeepEnv("FROND_JIT_PSR_IMMEDIATE", true);
    return on;
}

static uint32_t jitPrvMaxUnchecked(const ArmCpu* cpu) {
    const char *v = getenv("FROND_JIT_MAX_UNCHECKED");
    if (v && *v) return uint32_t(strtoul(v, nullptr, 10));
    if (const auto limit = cpuJitTreoBlockLimit(cpu)) return limit;
    const uint32_t cap = cpuArm920JitBlockCap(cpu);
    return cap ? cap : kMaxUnchecked;
}

// Code cache per JIT, address space reserved up front and used as code is written. The user level's is smaller on
// Android, except with TTB tags: there it holds every process's blocks and would keep filling up.
static constexpr size_t kCodeCache = 64 << 20;
#ifdef __ANDROID__
static constexpr size_t kUserCodeCache = 16 << 20;
#else
static constexpr size_t kUserCodeCache = kCodeCache;
#endif

static size_t jitPrvCodeCache = 0;
static bool jitPrvCostHint = true;

void jitSetCostHint(bool on) { jitPrvCostHint = on; }

void jitSetCodeCacheSize(size_t bytes) { jitPrvCodeCache = bytes; }

static Level *jitPrvMakeLevel(FrondJit *j, bool privileged) {
    auto l = std::make_unique<Level>();
    l->pages = static_cast<PageTable *>(calloc(1, sizeof(PageTable)));
    if (!l->pages) abort();
#ifdef __aarch64__
    l->readPages = static_cast<PageTable *>(calloc(1, sizeof(PageTable)));
    l->writePages = static_cast<PageTable *>(calloc(1, sizeof(PageTable)));
    if (!l->readPages || !l->writePages) abort();
#endif
    Env &e = l->env;
    e.owner = j;
    e.cpu = j->cpu;
    e.pendingCharge = cpuJitPendingChargeSlot(j->cpu);
    e.slowPath = cpuJitSlowPathSlot(j->cpu);
    e.pages = l->pages;
    const auto model = cpuGetModel(j->cpu);
#ifdef FROND_GUEST_MEMORY_PLATFORM
    // ARM1136 tracks direct pages by TLB slot, outside the arena's fill list.
    e.verifyArena = model != ArmCpuModel::arm1136jfs && GuestMemory::verifyJitArena();
    bool reserveArena = e.verifyArena;
#ifdef __aarch64__
    reserveArena |= model != ArmCpuModel::arm1136jfs && GuestMemory::fastmemEnabled();
#endif
    if (reserveArena) e.arena = std::make_unique<JitFastmemArena>(stats.arena);
#endif
#ifdef __aarch64__
    e.readPages = l->readPages;
    e.writePages = l->writePages;
#endif
    e.pidTags = j->pidTags;
    e.privileged = privileged;
    e.hot = j->hot;
#ifdef FROND_PXA270_CONTEXT_HEAT
    static const bool pxaUserContextHeat = [] {
        const char *value = std::getenv("FROND_PXA270_TTB_HEAT");
        return value && std::strcmp(value, "1") == 0;
    }();
    const bool async = j->mode == A32::Jit::CompileThread::On;
    const bool boardHeat = async && !j->singleStep && !getenv("FROND_JIT_HOT");
    e.chooseKernelHeat = boardHeat && privileged;
    e.chooseContextHeat = !privileged && async && (pxaUserContextHeat || (boardHeat && j->ttbTags));
#endif
    A32::UserConfig conf;
    conf.callbacks = &e;
    const bool strongArm = model == ArmCpuModel::sa1100;
    e.arm920 = jitPrvFastBlocksModel(j->cpu);
    e.fcse = model == ArmCpuModel::arm920t || strongArm || j->xscaleFcse;
    e.xscaleFcse = j->xscaleFcse;
    e.retryUnmappedEntry = j->xscaleFcse && j->mode == A32::Jit::CompileThread::On;
    e.arm926 = model == ArmCpuModel::arm926ejs;
    e.arm926Blocks = j->arm926Blocks;
    e.arm1136 = model == ArmCpuModel::arm1136jfs;
    if (e.arm1136) e.direct = std::make_unique<Env::DirectPages>();
    if (e.GuardsInstructionLines()) {
        e.arm926Guard = std::make_unique<uint32_t[]>(e.InstructionGuardCount());
        conf.frond_instruction_line_guard = e.arm926Guard.get();
    }
    if (e.arm926Blocks) {
        e.arm926CodeMemo = std::make_unique<std::array<Env::DirectPages::Code, 1024>>();
        const char* lineFetch = std::getenv("FROND_NOKIA770_JIT_LINE_FETCH");
        e.arm926LineFetch = lineFetch && std::strcmp(lineFetch, "1") == 0;
        const char* refetch = std::getenv("FROND_NOKIA770_JIT_FETCH_RETRY");
        e.arm926RunExits = cpuArm926JitRunExits();
        e.arm926RefetchInRun = refetch && std::strcmp(refetch, "2") == 0;
        e.arm926Refetch = e.arm926RefetchInRun || (refetch && std::strcmp(refetch, "1") == 0);
        e.arm926ReadLines = std::make_unique<FrondArm926ReadLine[]>(FrondArm926ReadLine::count);
#ifdef __aarch64__
        const char* nativeRead = std::getenv("FROND_NOKIA770_JIT_NATIVE_READ");
        if (nativeRead && std::strcmp(nativeRead, "1") == 0) conf.frond_arm926_read_lines = e.arm926ReadLines.get();
        if (cpuArm926JitCacheRuns()) {
            e.arm926WriteLines = std::make_unique<FrondArm926ReadLine[]>(FrondArm926ReadLine::count);
            conf.frond_arm926_read_lines = e.arm926ReadLines.get();
            conf.frond_arm926_write_lines = e.arm926WriteLines.get();
        }
#endif
    }
    e.lineBound = (e.arm926 && !e.arm926Blocks) || (e.arm920 && j->singleStep);
    // StrongARM with late charges translates data accesses, whose blocks log their fetch lines.
    e.saLate = strongArm && cpuSa1100Late(j->cpu);
    const bool strongArmLines = strongArm && !e.saLate;
    e.codeBoundaryShift = e.lineBound || strongArmLines ? 5 : model == ArmCpuModel::arm7100 ? 12 : 0;
    e.keepCompare = !e.lineBound && cpuJitKeepsTables(j->cpu);
    e.keepOn = (e.arm920 || e.fcse || e.keepCompare) && !e.lineBound && !getenv("FROND_JIT_NO_KEEP");
    e.watchTables = j->xscaleFcse;
    static const bool noStoreWords = [] {
        const char *v = getenv("FROND_JIT_NO_STORE_WORDS");
        return v && *v && std::strcmp(v, "0");
    }();
    // StrongARM blocks without late charges make no data accesses, so they have no store word masks.
    if (e.arm920 && !strongArmLines && !e.lineBound && !noStoreWords) {
        l->writeWords = static_cast<WordTable *>(calloc(1, sizeof(WordTable)));
        if (!l->writeWords) abort();
        e.writeWords = l->writeWords;
        conf.frond_write_words = l->writeWords->data();
    }
    const bool arm925 = model == ArmCpuModel::arm925t;
    e.arm925 = arm925;
    e.quiet925 = arm925 && privileged;
    conf.arch_version = strongArm ? A32::ArchVersion::v4
                                 : e.arm1136 ? A32::ArchVersion::v6K
                                 : e.arm920 || arm925 ? A32::ArchVersion::v4T : A32::ArchVersion::v5TE;
    const bool arm7100 = e.arm7100 = cpuGetModel(j->cpu) == ArmCpuModel::arm7100;
    // The ARM710A accounts for the fetches after one block.
    if (e.lineBound || arm7100)
        conf.optimizations &= ~(OptimizationFlag::BlockLinking | OptimizationFlag::ReturnStackBuffer |
                                OptimizationFlag::FastDispatch);
    conf.page_table = l->pages;
#ifdef __aarch64__
    conf.frond_read_page_table = l->readPages;
    conf.frond_write_page_table = l->writePages;
#endif
    conf.page_table_writes_via_callbacks = false;
    conf.page_table_write_protect_bit = true;
#if defined(FROND_GUEST_MEMORY_PLATFORM) && defined(__aarch64__)
    if (!e.GuardsInstructionLines() && GuestMemory::fastmemEnabled() && e.arena && e.arena->base()) {
        e.fastmemConfigured = true;
        conf.fastmem_pointer = reinterpret_cast<uintptr_t>(e.arena->base());
        conf.recompile_on_fastmem_failure = false;
        conf.frond_fastmem_defer_faults = true;
    }
#endif
    e.hinted = jitPrvCostHint && !arm925 && !e.GuardsInstructionLines();
    // Without the hint every access comes to the callbacks; the hint's charge and block position fields
    // still serve the deadline checks.
    conf.frond_cost_hint = cpuJitCostHint(j->cpu);
    conf.frond_cost_set_bits = cpuJitCostSetBits(j->cpu);
    conf.frond_cost_hint_entries = e.hinted && !e.saLate;
    // OMAP uses instruction clocks and needs the same exact deadlines for its MMIO.
    static constexpr bool preciseTiming = true;
    conf.frond_cost_hint_on = arm925 || e.GuardsInstructionLines() || e.saLate ? &preciseTiming : &e.memoryCost;
    conf.frond_cost_lite = &e.costLite;
    // Late charges: generated code logs its accesses in place of the hint check.
    conf.frond_late_log = (cpuLateAsked(j->cpu) && !e.arm920 && !arm925) || e.saLate;
#if defined(__linux__) && (defined(__aarch64__) || (defined(__x86_64__) && !defined(__ANDROID__)))
    conf.frond_learn_loops = cpuJitXscale(j->cpu) && !e.fcse && !conf.frond_late_log &&
        !j->singleStep && j->mode == A32::Jit::CompileThread::On && Env::KeepEnv("FROND_JIT_LEARN_LOOPS", false);
    if (conf.frond_learn_loops && Env::KeepEnv("FROND_JIT_LOOP_STATS", false))
        conf.frond_loop_passes = &e.loopPasses;
#endif
    conf.frond_subcc = cpuJitXscale(j->cpu) && (!conf.frond_late_log || !j->xscaleFcse);
    // StrongARM: ticks are clocks << 32 | instructions, and each line's first fetch is logged too.
    conf.frond_late_high_ticks = e.saLate;
    conf.frond_late_fetch_lines = e.saLate;
    // XScale store word masks for pages of 1 KB subpages, behind the hint (Env::hintWords). The PXA310 takes them
    // too: WinCE's kernel stack (KData), vector page and first-level table get them there.
    static const bool noHintWords = [] {
        const char *v = getenv("FROND_JIT_NO_HINT_WORDS");
        return v && *v && std::strcmp(v, "0");
    }();
    if (e.hinted && !e.arm920 && (model == ArmCpuModel::armv5te || model == ArmCpuModel::pxa310) && !e.lineBound && !noHintWords && !conf.fastmem_pointer) {
        l->hintWords = static_cast<WordTable *>(calloc(1, sizeof(WordTable)));
        if (!l->hintWords) abort();
        e.hintWords = l->hintWords;
        e.hintRefused.assign(A32::UserConfig::NUM_PAGE_TABLE_ENTRIES, 0);
        conf.frond_hint_write_words = l->hintWords->data();
    }
    conf.page_table_pointer_mask_bits = e.arm1136 && cpuArm1136BusPages() ? 2 : 1;
    // The ARM1136 callbacks refuse MMIO and stop at the memory operation itself.
    conf.check_halt_on_link = !e.arm1136;
    conf.check_halt_on_memory_access = true;
    if (!e.arm920) {
        conf.frond_deadline_halt = static_cast<uint32_t>(kDeadline);
        conf.frond_deadline_check = e.arm1136 ? 0 : static_cast<uint32_t>(kDeadline);
        // A block that doesn't fit the cycles left runs its checked version (FROND_JIT_COMPILED_TAILS=0: the interpreter).
        static const bool compiledTails = [] {
            const char *v = std::getenv("FROND_JIT_COMPILED_TAILS");
            return !v || std::strcmp(v, "0") != 0;
        }();
        // The ARM1136 issue model packs clocks and instruction counts. Checked tails use 32-bit immediates on x64.
        conf.frond_compiled_tails = compiledTails && !e.arm1136;
    }
    conf.max_unchecked_instructions = j->maxUnchecked;
    conf.frond_mixed_block_keys = j->ttbTags || e.arm1136 || j->xscaleFcse || (e.arm920 && cpuArm920JitMixedBlockKeys(j->cpu));
    if ((e.arm920 || e.fcse) && !e.lineBound) {
        if (!j->fillWatch) {
            j->fillWatch = std::make_unique<uint8_t[]>(size_t(1) << 20);
            cpuJitSetFillWatch(j->cpu, j->fillWatch.get());
        }
        e.fillWatch = j->fillWatch.get();
        e.watchBit = privileged ? 2 : 1;
        const uint32_t *ring;
        e.seenFills = cpuJitWatchedFills(j->cpu, &ring);
        e.guard.resize(kGuardTags * e.guardPages);
        e.guardBase = e.guard.data();
    }
    // The Zaurus user level (jitSetTtbTags). FROND_JIT_TTB_GUARD=0 drops unmapped pages instead.
    e.ttbTags = !privileged && j->ttbTags && !e.arm920 && !e.fcse && !j->singleStep;
    static const bool ttbGuardOn = [] {
        const char *v = getenv("FROND_JIT_TTB_GUARD");
        return !v || strcmp(v, "0") != 0;
    }();
    if (e.ttbTags && ttbGuardOn) {
        e.guardEnd = Env::ttbGuardEnd;
        e.guardPages = e.guardEnd >> 12;
        e.ttbGuard.reset(static_cast<uint8_t *>(calloc(size_t(kGuardTags) * e.guardPages, 1)));
        if (!e.ttbGuard) abort();
        e.guardBase = e.ttbGuard.get();
        e.deferPages = j->mode == A32::Jit::CompileThread::On && Env::KeepEnv("FROND_JIT_TTB_LAZY", true);
    }
    // ARM920T Fast blocks and XScale ones in FCSE mode, for a guest that uses FCSE PIDs (cpuArm920SetJitFcseMva),
    // keep the page table by MVA (FROND_JIT_NO_MVA=1: by VA, dropping the low entries at each PID change). On the
    // XScale the cost hint's entries are MVAs, so generated code compares those too. Not with fastmem, whose arena
    // is by VA.
    static const bool noMva = [] {
        const char *v = getenv("FROND_JIT_NO_MVA");
        return v && *v && std::strcmp(v, "0");
    }();
    bool fastmemOn = false;
#if defined(FROND_GUEST_MEMORY_PLATFORM) && defined(__aarch64__)
    fastmemOn = e.fastmemConfigured;
#endif
    e.mva = ((e.arm920 && cpuGetModel(j->cpu) == ArmCpuModel::arm920t) || j->xscaleFcse) &&
            cpuArm920JitFcseMva(j->cpu) && !e.lineBound && !fastmemOn && !noMva;
    conf.frond_fcse_mva = e.mva;
#if defined(__x86_64__)
    const char *calls = getenv("FROND_JIT_FIXED_POINT");
    // The whole divide and reciprocal skip long chains of conditional blocks.
    // The short multiply keeps its inline path unless explicitly requested.
    conf.frond_fixed_multiply = calls && !strcmp(calls, "1");
    bool whole = conf.frond_fixed_multiply;
#if defined(__linux__) && !defined(__ANDROID__)
    if (!calls) whole = true;
#endif
    e.fixedPoint = conf.frond_fixed_point = j->xscaleFcse && e.mva && conf.frond_late_log && whole;
#endif
    // ARM920T WinCE: an LDM or STM in one page looks the page up once (FROND_JIT_MEMORY_RUNS=0: once a word).
    static const bool memoryRuns = [] {
        const char *v = getenv("FROND_JIT_MEMORY_RUNS");
        return !v || std::strcmp(v, "0") != 0;
    }();
    conf.frond_memory_runs = memoryRuns && (e.arm1136 || conf.frond_arm926_write_lines ||
        (e.mva && e.arm920 && cpuGetModel(j->cpu) == ArmCpuModel::arm920t));
#if defined(__x86_64__) || (defined(__linux__) && defined(__aarch64__))
    // XScale late charges can log a single-page transfer in one record.
    if (memoryRuns && e.mva && j->xscaleFcse && conf.frond_late_log) conf.frond_memory_runs = true;
#endif
#if defined(__linux__) && (defined(__aarch64__) || (defined(__x86_64__) && !defined(__ANDROID__)))
    // Learned calls replay grouped transfers through the XScale memory worker.
    const char *learn = getenv("FROND_JIT_LEARN_CALLS");
    conf.frond_learn_calls = j->xscaleFcse && e.mva && conf.frond_late_log && conf.frond_memory_runs &&
                             (!learn || strcmp(learn, "0") != 0);
#endif
    // ARM920T WinCE: data aborts taken in the run need the accessing instruction's pc (Env::AbortInRun).
    const bool abortPc = Env::AbortInRunOn() && cpuWinceHleOn() && e.mva && e.arm920 && cpuGetModel(j->cpu) == ArmCpuModel::arm920t;
    conf.frond_access_pc = abortPc || cpuGetModel(j->cpu) == ArmCpuModel::pxa310;
    // WinCE on the ARM920T: code from 32 MB up (kernel, shared DLLs, the process slots' own MVAs) reads the same
    // under every PID, so its blocks are kept once under the tag no PID gets (kAbsentTag) and linked from every
    // PID's code. FROND_JIT_SHARED_HIGH=0 or FROND_WINCE_HLE=0 keep a copy per tag, for measuring.
    const bool sharedHighOn = SharedHighOn();
    e.sharedHigh = e.mva && e.arm920 && e.guardBase && cpuGetModel(j->cpu) == ArmCpuModel::arm920t && sharedHighOn &&
                   cpuWinceHleOn();
    if (e.sharedHigh) {
        conf.frond_shared_from = 0x02000000u;
        conf.frond_tag_mask = jitPrvTagFpscr(kPidTags - 1);
        conf.frond_shared_tag = jitPrvTagFpscr(kAbsentTag);
    }
    if (e.guardBase) {
        conf.frond_page_guard = e.guardBase;
        conf.frond_page_guard_end = e.guardEnd;
        conf.frond_page_guard_fpscr = jitPrvTagFpscr(kPidTags - 1);  // tag 0 (PID 0) runs are never guarded
    }
    // Unaligned accesses go through the callbacks, which fault on them.
    conf.detect_misaligned_access_via_page_table = 16 | 32 | 64;
    conf.only_detect_misalignment_via_page_table_on_page_boundary = false;
    conf.always_little_endian = true;
    conf.code_cache_size = jitPrvCodeCache ? jitPrvCodeCache : privileged || e.ttbTags ? kCodeCache : kUserCodeCache;
#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
    // Keep frequently used XScale translations across larger working sets. Synchronous
    // runs keep their fixed cache size so recorded slice boundaries stay reproducible.
    if (!jitPrvCodeCache && j->mode == A32::Jit::CompileThread::On && j->xscaleFcse &&
        e.mva && conf.frond_late_log && conf.frond_memory_runs)
        conf.code_cache_size = 96u << 20;
#endif
    conf.coprocessors[kPsrCoprocessor] = std::make_shared<PsrCoprocessor>(&e);
    conf.psr_coprocessor = kPsrCoprocessor;
    // An MSR CPSR that only masks or unmasks interrupts, with none waiting, runs in place.
    // User mode can't write the control byte, so its MSRs all take the callback.
    conf.psr_inline_interrupt_mask = privileged;
    // WinCE on the ARM920T switches modes with immediate MSRs (twice a kernel call, once an API trap): those take
    // the callback and link on, without the Interpret exit and dispatcher lookup of the in-place path.
    conf.psr_immediate_callback = privileged && e.arm920 && cpuArm920JitFcseMva(j->cpu) && jitPrvPsrImmediateCallback();
    // The ARM710 cores have no Q flag.
    conf.no_q_flag = strongArm || arm925 || arm7100 || model == ArmCpuModel::arm710t;
    conf.coprocessors[15] = std::make_shared<Cp15Coprocessor>(&e);
    if (j->xscaleFcse && cpuJitXscaleKernelOps(j->cpu)) conf.coprocessors[7] = std::make_shared<Cp7Coprocessor>(&e);
    l->wmmx[0] = std::make_shared<WmmxCoprocessor>(&e, false);
    l->wmmx[1] = std::make_shared<WmmxCoprocessor>(&e, true);
    conf.coprocessors[0] = l->wmmx[0];
    conf.coprocessors[1] = l->wmmx[1];
    conf.coprocessor_unscaled_offsets = 1;  // iWMMXt WLDRB/H and WSTRB/H offsets are in bytes
    conf.iwmmxt_multiply_accumulate = true;
    l->jit = std::make_unique<A32::Jit>(conf);
    e.jit = l->jit.get();
    if (e.mva) e.mvaPid = e.jit->FrondFcsePidSlot();
    if (e.sharedHigh) e.lowTag = e.jit->FrondLowTagSlot();
    if (abortPc) e.accessPc = e.jit->FrondAccessPcSlot();
    else if (conf.frond_access_pc) e.delayPc = e.jit->FrondAccessPcSlot();
    e.maxInstructions = j->maxUnchecked;
    e.model = jitPrvTickModel(j->cpu);
#if defined(__x86_64__) && defined(__linux__)
    constexpr bool arm1136Thread = true;
#else
    constexpr bool arm1136Thread = false;
#endif
    const bool synchronous = (e.arm1136 && !arm1136Thread) || e.arm926 || e.lineBound;
    l->jit->SetCompileThread(synchronous ? A32::Jit::CompileThread::Off : j->mode);
    l->jit->SetCompileAhead(synchronous || e.arm1136 ? 0 : j->ahead);
    if (Level *o = j->level[!privileged].get()) {
        e.other = &o->env;
        o->env.other = &e;
    }
    if (stats.on) {
        std::lock_guard<std::mutex> lock(stats.jitsMutex);
        stats.jits.push_back(l->jit.get());
    }
    j->level[privileged] = std::move(l);
    return j->level[privileged].get();
}

FrondJit *jitCreate(ArmCpu *cpu, bool singleStep) { return jitCreate(cpu, singleStep, false); }

FrondJit *jitCreate(ArmCpu *cpu, bool singleStep, bool arm926Blocks) {
    auto *j = new FrondJit;
    j->cpu = cpu;
    j->singleStep = singleStep;
    j->arm926Blocks = arm926Blocks;
    const auto model = cpuGetModel(cpu);
    if (model == ArmCpuModel::cortexA8) {
        j->cortexA8 = std::make_unique<CortexA8Jit>(cpu);
        return j;
    }
    // StrongARM keeps short blocks so an uncached fetch cannot run past a hardware event.
    j->maxUnchecked = singleStep ? 1 : model == ArmCpuModel::sa1100 && !cpuSa1100Late(cpu) ? 8
                                      : model == ArmCpuModel::arm7100 ? arm7100JitMaxInstructions
                                                                     : jitPrvMaxUnchecked(cpu);
    const char *branches = getenv("FROND_QUEUED_BRANCHES");
    if (branches && (strcmp(branches, "2") == 0 || strcmp(branches, "4") == 0))
        j->queuedBranches = unsigned(branches[0] - '0');
    j->hot = jitPrvFastBlocksModel(cpu) && singleStep ? 1 : jitPrvHot();
    j->mode = jitPrvCompileThread();
    j->ahead = (model == ArmCpuModel::arm7100 || (model == ArmCpuModel::sa1100 && !cpuSa1100Late(cpu))) ? 0
                                                                                              : jitPrvAhead(j->mode);
    jitPrvMakeLevel(j, true);
    // The user level too, though some guests never run in user mode: making a JIT takes
    // 5-10 ms (its prelude and memory fallbacks), which here falls in session loading
    // rather than in the slice that first enters user mode.
    jitPrvMakeLevel(j, false);
    return j;
}

void jitDestroy(FrondJit *j) {
    for (const auto& level : j->level)
        if (level && level->env.loopPasses)
            fprintf(stderr, "Native loop iterations %llu\n", (unsigned long long)level->env.loopPasses);
    if (j->fillWatch) cpuJitSetFillWatch(j->cpu, nullptr);
    if (stats.on) {
        std::lock_guard<std::mutex> lock(stats.jitsMutex);
        for (auto &l : j->level) {
            if (!l) continue;
            stats.AddCompiled(*l->jit);
            std::erase(stats.jits, l->jit.get());
        }
    }
    delete j;
}

uint32_t jitMaxUnchecked(const FrondJit *j) { return j->maxUnchecked; }

uint64_t cpuJitDelaySkips() { return delaySkips.load(std::memory_order_relaxed); }

uint64_t jitDomainCalls() { return domainCalls.load(std::memory_order_relaxed); }

uint64_t jitPsrInterprets() { return psrInterprets.load(std::memory_order_relaxed); }

uint32_t jitRanNow(const FrondJit *j) {
    const Env *e = j->running;
    if (!e) return 0;
    const int64_t ran = (int64_t(e->budget) - e->TicksLeft()) >> e->model.shift;
    return ran <= 0 ? 0 : uint32_t(std::min<int64_t>(ran, UINT32_MAX));
}

uint32_t jitRanThroughNow(const FrondJit *j) {
    const Env *e = j->running;
    if (!e) return 0;
    // StrongARM late charges note clocks in the block (frond_late_high_ticks), not ticks.
    const int64_t ran = e->saLate ? ((int64_t(e->budget) - e->TicksLeft()) >> e->model.shift) + e->CyclesInBlock()
                                  : (int64_t(e->budget) - e->TicksLeft() + e->CyclesInBlock()) >> e->model.shift;
    return ran <= 0 ? 0 : uint32_t(std::min<int64_t>(ran, UINT32_MAX));
}

uint32_t jitRanInstructionsNow(const FrondJit *j) {
    const Env *e = j->running;
    if (!e || !e->model.shift) return jitRanNow(j);
    const int64_t ran = int64_t(e->budget) - e->jit->TicksRemainingNow();
    return ran <= 0 ? 0 : uint32_t(ran);
}

bool jitCortexA8Run(FrondJit* j, uint32_t& elapsed, uint32_t budget) {
    return j->cortexA8->run(elapsed, budget);
}

void jitExecutionCounts(const FrondJit *j, uint64_t *blocks, uint64_t *instructions) {
    if (j->cortexA8) {
        *blocks = j->cortexA8->blocks;
        *instructions = j->cortexA8->instructions;
        return;
    }
    *blocks = *instructions = 0;
    for (const auto &l : j->level) {
        if (!l) continue;
        *blocks += l->env.blocks;
        *instructions += l->env.instructions;
    }
}

// The counts go to the privileged level, the user level's start again.
void jitSetExecutionCounts(FrondJit *j, uint64_t blocks, uint64_t instructions) {
    if (j->cortexA8) {
        j->cortexA8->blocks = blocks;
        j->cortexA8->instructions = instructions;
        return;
    }
    jitPrvEach(j, [](Env &e) { e.blocks = e.instructions = 0; });
    j->level[1]->env.blocks = blocks;
    j->level[1]->env.instructions = instructions;
}

void jitCompileCounts(const FrondJit *j, uint64_t *stale, uint64_t *aheadCompiled, uint64_t *aheadUsed) {
    *stale = *aheadCompiled = *aheadUsed = 0;
    for (const auto &l : j->level) {
        if (!l) continue;
        const A32::Jit::CompileStats c = l->jit->GetCompileStats();
        *stale += c.stale;
        *aheadCompiled += c.ahead_compiled;
        *aheadUsed += c.ahead_used;
    }
}

uint64_t jitCacheClears(const FrondJit *j) {
    if (j->cortexA8) return j->cortexA8->clears();
    uint64_t clears = 0;
    for (const auto &l : j->level) {
        if (l) clears += l->jit->GetCompileStats().cache_clears;
    }
    return clears;
}

void jitInvalidate(FrondJit *j, uint32_t va, uint32_t size) {
    stats.invalRange++;
    jitPrvEach(j, [&](Env &e) {
        if (e.GuardsInstructionLines()) {
            e.jit->InvalidateCacheRange(va, size);
            const uint32_t pid = j->arm926Pid;
            if (pid && (va & 0xfe000000u) == pid)
                e.jit->InvalidateCacheRange(va & 0x01ffffffu, size);
        } else if (e.lineBound) {
            // va is an MVA (I-cache lines are by MVA). Blocks run at VAs, so a tagged slot's code below
            // 32 MB goes too.
            e.jit->InvalidateCacheRange(va, size);
            if (e.arm920 && va >= 0x02000000u && j->pidTags[va >> 25]) {
                if ((va ^ (va + size - 1)) >> 25) e.jit->ClearCache();
                else e.jit->InvalidateCacheRange(va & 0x01ffffffu, size);
            }
        } else if (!e.arm920 && !e.unwatched.empty()) {
            e.DropUnwatched(va >> 12, uint32_t((uint64_t(va) + size - 1) >> 12));
        }
    });
}

void jitGuestInvalidateAll(FrondJit *j, uint32_t pc) {
    stats.invalAll++;
    if (stats.on) {
        auto &st = stats.invalAllPc[pc];
        if (!st.first++) {
            uint32_t va = pc & ~3u;
            if (cpuGetModel(j->cpu) == ArmCpuModel::pxa310) {
                // A PID write can leave this PC in the old context. Inspect it without filling the TLB.
                if (va < 0x02000000u && mmuIsOn(cpuGetMMU(j->cpu))) va |= cpuGetPid(j->cpu);
                cpuInspectRead(j->cpu, va, &st.second, sizeof(st.second));
            } else {
                cpuJitFetch(j->cpu, va, &st.second);
            }
        }
    }
    jitPrvEach(j, [](Env &e) {
        if (e.lineBound || e.GuardsInstructionLines()) e.jit->ClearCache();
        else if (!e.arm920 && !e.unwatched.empty()) e.DropUnwatched(0, ~0u);
    });
}

void jitArm926GuestInvalidate(FrondJit* j, uint32_t mva, uint32_t size) {
    if (!size) {
        jitPrvEach(j, [](Env& e) { e.CloseInstructionLines(); });
        return;
    }
    const uint32_t pid = j->arm926Pid;
    jitPrvEach(j, [&](Env& e) {
        const uint32_t first = mva & ~31u;
        for (uint64_t line = first; line < uint64_t(mva) + size; line += 32) {
            const uint32_t address = uint32_t(line);
            e.CloseArm926Line(address);
            if (pid && (address & 0xfe000000u) == pid) e.CloseArm926Line(address & 0x01ffffffu);
        }
    });
}

void jitArm926ForgetDataLines(FrondJit* j) {
    jitPrvEach(j, [](Env& e) {
        std::fill_n(e.arm926ReadLines.get(), FrondArm926ReadLine::count, FrondArm926ReadLine{});
        if (e.arm926WriteLines)
            std::fill_n(e.arm926WriteLines.get(), FrondArm926ReadLine::count, FrondArm926ReadLine{});
    });
}

void jitArm926ForgetDataLine(FrondJit* j, uint32_t mva) {
    const auto close = [](FrondArm926ReadLine* lines, uint32_t va) {
        if (!lines) return;
        auto& line = lines[FrondArm926ReadLine::index(va)];
        if (line.key == (va >> 5)) line.key = ~uint64_t{0};
    };
    const uint32_t pid = j->arm926Pid;
    jitPrvEach(j, [&](Env& e) {
        close(e.arm926ReadLines.get(), mva);
        close(e.arm926WriteLines.get(), mva);
        if (pid && (mva & 0xfe000000u) == pid) {
            close(e.arm926ReadLines.get(), mva & 0x01ffffffu);
            close(e.arm926WriteLines.get(), mva & 0x01ffffffu);
        }
    });
}

void jitArm926Context(FrondJit* j, uint32_t tlbWrites, uint32_t permGen, uint32_t pid, uint32_t dataControl) {
    const bool sameCode = j->arm926Tlb == tlbWrites && j->arm926Perm == permGen && j->arm926Pid == pid;
    if (sameCode && j->arm926DataControl == dataControl) return;
    j->arm926Tlb = tlbWrites;
    j->arm926Perm = permGen;
    j->arm926Pid = pid;
    j->arm926DataControl = dataControl;
    if (!sameCode) jitPrvEach(j, [](Env& e) { e.CloseInstructionLines(); });
    jitArm926ForgetDataLines(j);
}

void jitArm1136DropSlot(void* jit, unsigned slot) {
    jitPrvEach(static_cast<FrondJit*>(jit), [slot](Env& e) { e.DropArm1136Slot(slot); });
}

void jitArm1136Context(FrondJit* jit, uint32_t fetchKey) {
    // Privilege levels have separate guards and RAM maps. A fetch with a
    // different key already closes the displaced line in both levels.
    fetchKey >>= 1;
    if (jit->arm1136FetchKey == fetchKey) return;
    jit->arm1136FetchKey = fetchKey;
    jitPrvEach(jit, [](Env& e) { e.CloseInstructionLines(); });
}

// Both levels clear together: a clear forgets the CPU's RAM code flags, which the other
// level's code relies on too.
bool jitXscaleFcse(const FrondJit *j) { return j->xscaleFcse; }

void jitClear(FrondJit *j) {
    if (j->cortexA8) {
        j->cortexA8->clear();
        return;
    }
    j->arm926Lines.clear();
    jitPrvEach(j, [](Env& e) {
        if (e.GuardsInstructionLines()) {
            e.CloseInstructionLines();
            if (e.arm926ReadLines)
                std::fill_n(e.arm926ReadLines.get(), FrondArm926ReadLine::count, FrondArm926ReadLine{});
            if (e.arm926WriteLines)
                std::fill_n(e.arm926WriteLines.get(), FrondArm926ReadLine::count, FrondArm926ReadLine{});
            if (e.arm1136) e.direct->code.fill({});
            if (e.arm926CodeMemo) e.arm926CodeMemo->fill({});
            e.arm926Code.clear();
        }
        e.Clear();
    });
    if (j->xscaleFcse) cpuJitForgetTableLines(j->cpu);
}

void jitCparWritten(bool changed) {
    stats.cparWrites++;
    stats.cparChanges += changed;
}

// Fields as dynarmic's decoder takes them from an ARM word with a condition other than NV.
bool jitWmmxCompiles(FrondJit *j, uint32_t w) {
    const unsigned cp = (w >> 8) & 15;
    if (cp > 1 || (w >> 28) == 15) return false;
    WmmxCoprocessor &c = *j->level[1]->wmmx[cp];
    const auto reg = [&](unsigned shift) { return A32::CoprocReg((w >> shift) & 15); };
    const auto isCallback = [](const auto &v) { return std::holds_alternative<A32::Coprocessor::Callback>(v); };
    if ((w & 0x0f000010) == 0x0e000000)
        return c.CompileInternalOperation(false, (w >> 20) & 15, reg(12), reg(16), reg(0), (w >> 5) & 7).has_value();
    if ((w & 0x0f100010) == 0x0e000010) {
        const unsigned op1 = (w >> 21) & 7, op2 = (w >> 5) & 7;
        if (op1 == 1)
            return pxa270wmmxJitValid(w) &&
                   isCallback(c.CompileSendTwoWords(false, A32::iwmmxt_accumulate_opcode_base | ((w >> 16) & 15),
                                                    A32::CoprocReg(op2)));
        return isCallback(c.CompileSendOneWord(false, op1, reg(16), reg(0), op2));
    }
    if ((w & 0x0f100010) == 0x0e100010)
        return isCallback(c.CompileGetOneWord(false, (w >> 21) & 7, reg(16), reg(0), (w >> 5) & 7));
    if ((w & 0x0ff00000) == 0x0c400000) return isCallback(c.CompileSendTwoWords(false, (w >> 4) & 15, reg(0)));
    if ((w & 0x0ff00000) == 0x0c500000) return isCallback(c.CompileGetTwoWords(false, (w >> 4) & 15, reg(0)));
    if ((w & 0x0e000000) == 0x0c000000) {  // LDC, STC; P = U = D = W = 0 is undefined
        const bool p = w & (1 << 24), u = w & (1 << 23), d = w & (1 << 22), wb = w & (1 << 21);
        if (!p && !u && !d && !wb) return false;
        std::optional<std::uint8_t> option;
        if (!p && !wb && u) option = uint8_t(w);
        return (w & (1 << 20)) ? c.CompileLoadWords(false, d, reg(12), option).has_value()
                               : c.CompileStoreWords(false, d, reg(12), option).has_value();
    }
    return false;
}

bool jitCodeWritten(FrondJit *j, uint8_t *hostPage, uint32_t offset, uint32_t size) {
    bool known = false, dropped = false;
    jitPrvEach(j, [&](Env &e) { dropped |= e.CodeWritten(hostPage, offset, size, known); });
    if (dropped && std::find(j->remaskHost.begin(), j->remaskHost.end(), hostPage) == j->remaskHost.end())
        j->remaskHost.push_back(hostPage);
    return known;
}

void jitTableWordsWritten(FrondJit *j, uint32_t pa, uint32_t size, const void *data) {
    if (!j->xscaleFcse) return;
    // The stored word only on machines with word hide (the h4350); the others see every table store as a change.
    if (!cpuJitWordHide(j->cpu)) data = nullptr;
    jitPrvEach(j, [&](Env &e) {
        e.TableWordsWritten(pa >> 12, pa & 0xfffu, size, data);
        e.KeepWordsWritten(pa >> 12, pa & 0xfffu, size, data);
        if (e.inRun && e.TablesMoved()) e.jit->HaltExecution(kCold);
    });
}

uint64_t jitKeepStoreDrops() { return stats.keepStoreDrops; }
uint64_t jitMapDrops() { return stats.mapChanged; }
uint64_t jitTtbEvicts() { return stats.ttbEvicts; }
uint64_t jitPageResumes() { return stats.resumes; }
JitWordHideStats jitWordHideStats() {
    return {stats.wordHidden, stats.wordShown, stats.codeHides, stats.codeHideBacks, stats.codeHideSyncs,
            stats.hideGates, stats.fillResumes};
}
void jitPageGuardStats(uint64_t *guardExits, uint64_t *parkedResumes) {
    *guardExits = stats.guardExits;
    *parkedResumes = stats.fillResumes + stats.slotResumes + stats.codeHideBacks;
}

void jitCodeWrittenPa(FrondJit *j, uint32_t pa, uint32_t size, const void *data) {
    bool dropped = false;
    jitPrvEach(j, [&](Env &e) { dropped |= e.CodeWrittenPa(pa >> 12, pa & 0xfffu, size, data); });
    if (dropped && std::find(j->remaskPa.begin(), j->remaskPa.end(), pa >> 12) == j->remaskPa.end())
        j->remaskPa.push_back(pa >> 12);
}

// Between runs: the code marks of each page a store dropped code from become the words (ARM920T Fast
// blocks) or lines both levels' live blocks still hold code from. Until then they keep every line flagged before, so no store to code is
// missed. A page left with no code is forgotten, so its stores go the fast way again.
static void jitPrvRemask(FrondJit *j) {
    for (uint32_t pa : j->remaskPa) {
        uint64_t words[16] = {}, any = 0;
        jitPrvEach(j, [&](Env &e) { e.CodeWordsPa(pa, words); });
        for (uint64_t w : words) any |= w;
        stats.remasks++;
        if (!any) {
            stats.remaskFreed++;
            jitPrvEach(j, [&](Env &e) { e.ForgetPa(pa); });
        }
        cpuJitSetArm920CodeWords(j->cpu, pa << 12, words);
    }
    j->remaskPa.clear();
    for (uint8_t *host : j->remaskHost) {
        uint64_t words[16] = {}, lines = 0;
        uint8_t *flags = nullptr;
        jitPrvEach(j, [&](Env &e) {
            e.CodeWordsHost(host, words);
            if (const auto it = e.byHost.find(host); it != e.byHost.end())
                for (uint32_t page : it->second)
                    if (const auto c = e.code.find(page); c != e.code.end() && c->second.host == host && c->second.lines)
                        flags = c->second.lines;
        });
        for (unsigned line = 0; line < 64; line++)
            if ((words[line >> 2] >> ((line & 3) * 16)) & 0xffff) lines |= uint64_t(1) << line;
        stats.remasks++;
        if (!lines) {
            stats.remaskFreed++;
            jitPrvEach(j, [&](Env &e) { e.ForgetHost(host); });
        }
        if (flags) cpuJitSetCodeLines(j->cpu, host, flags, lines);
    }
    j->remaskHost.clear();
}

void jitArm1136ReservePage(FrondJit* jit, uint8_t* host) {
    jitPrvEach(jit, [&](Env& e) {
        std::erase_if(e.direct->WritableBucket(host), [&](uint32_t page) {
            if ((*e.pages)[page] != host) return false;
            e.SetPage(page, Env::ReadOnly(host));
            return true;
        });
    });
}

void jitWriteProtect(FrondJit *j, const uint8_t *host, uint32_t size) {
    jitPrvEach(j, [&](Env &e) {
        if (e.arm1136) {
            e.ClearArm1136Pages();
        } else if (!e.writable.empty() || !e.hintPages.empty()) e.Protect(host, size);
    });
}

void jitHintWordWatched(FrondJit *j, uint8_t *hostPage, uint32_t offset) {
    if (j) jitPrvEach(j, [&](Env &e) { e.HintWordWatched(hostPage, offset); });
}

void jitTableWatchedWords(FrondJit *j, uint32_t pa, uint64_t *words) {
    if (j) jitPrvEach(j, [&](Env &e) { e.HintTableWords(pa >> 12, words); });
}

static void jitPrvTableLineDirty(FrondJit *j, const uint8_t *lineHost, uint32_t pa) {
    if (j) jitPrvEach(j, [&](Env &e) { e.HintLineWhole(lineHost - (pa & 0xfff), (pa & 0xfff) >> 6); });
}

// The masks are made again at the next store with the line's words alone.
// RAM host pages aren't 4 KB aligned: the page start comes from the line's address.
static void jitPrvTableLineClean(FrondJit *j, const uint8_t *lineHost, uint32_t pa) {
    const uint8_t *const host = lineHost - (pa & 0xfff);
    if (j) jitPrvEach(j, [&](Env &e) { e.DropHintWords(host); });
}

void jitWriteProtectPage(FrondJit *j, uint8_t *hostPage) {
    jitPrvEach(j, [&](Env &e) { e.ProtectHost(hostPage); });
}

// The CPU's PID tag, so its blocks are found and linked only under that PID.
// The PID only changes between runs (an ARM920T PID write in a run goes on only under a PID that already has a tag,
// Env::PidInRun). Once every tag is taken, both levels drop their code and tags start over.
static uint8_t jitPrvPidTag(FrondJit *j) {
    const uint32_t index = cpuGetPid(j->cpu) >> 25;
    uint8_t tag = j->pidTags[index];
    if (index && !tag) {
        if (j->nextTag == kAbsentTag) {
            std::fill(std::begin(j->pidTags), std::end(j->pidTags), 0);
            j->nextTag = 1;
            j->tagRestarts++;
            jitPrvEach(j, [](Env &level) { level.ClearCode(); });
            if (j->xscaleFcse) cpuJitForgetTableLines(j->cpu);
        }
        tag = j->pidTags[index] = j->nextTag++;
    }
    return tag;
}

// The tag into the JIT's FPSCR.
static void jitPrvSetTag(Env &e, A32::Jit &jit, uint8_t tag) {
    if (e.lowTag) *e.lowTag = jitPrvTagFpscr(tag);  // a Reset clears it
    if (tag == e.tag) return;
    e.tag = tag;
    jit.SetFpscr(jitPrvTagFpscr(tag));
}

void jitRemakeLevels(FrondJit *j) {
    uint64_t blocks, instructions;
    jitExecutionCounts(j, &blocks, &instructions);
    jitClear(j);
    if (stats.on) {
        std::lock_guard<std::mutex> lock(stats.jitsMutex);
        for (auto &l : j->level) {
            if (!l) continue;
            stats.AddCompiled(*l->jit);
            std::erase(stats.jits, l->jit.get());
        }
    }
    for (auto &l : j->level) l.reset();
    jitPrvMakeLevel(j, true);
    jitSetExecutionCounts(j, blocks, instructions);
}

// XScale guests that use FCSE switch to PID-tagged blocks at their first nonzero PID.
static void jitPrvEnableXscaleFcse(FrondJit *j) {
    j->xscaleFcse = true;
    jitRemakeLevels(j);
}

// Runs the JIT for the CPU's current privilege level. A privilege change in generated code
// ends the run as if the budget ran out, and the next run goes to the other level.
static uint32_t jitPrvRun(FrondJit *j, uint32_t *regs, uint32_t &cpsr, uint32_t cycles, int &stop, bool &retry) {
    if (!j->xscaleFcse && cpuGetPid(j->cpu) && cpuJitXscale(j->cpu)) jitPrvEnableXscaleFcse(j);
    if (j->xscaleFcse && cpuJitWmmx(j->cpu)) {
        const uint8_t cpar = cpuGetCPAR(j->cpu) & 3;
        if (cpar != j->fcseCpar) {
            jitPrvEach(j, [](Env &level) { level.ClearCode(); });
            cpuJitForgetTableLines(j->cpu);
            j->fcseCpar = cpar;
        }
    }
    const bool privileged = cpuJitPrivileged(j->cpu);
    Level *l = j->level[privileged].get();
    if (!l) l = jitPrvMakeLevel(j, privileged);
    Env &e = l->env;
#ifdef FROND_PXA270_CONTEXT_HEAT
    // The Zaurus shares kernel code across processes. Compile it after two visits.
    if (e.chooseKernelHeat) {
        e.chooseKernelHeat = false;
        if (j->ttbTags && cpuJitWmmx(j->cpu)) e.hot = 2;
    }
    if (e.chooseContextHeat) {
        e.chooseContextHeat = false;
        // The PXA270 coprocessor is attached after the JIT is created.
        if (cpuJitWmmx(j->cpu)) {
            e.hot = 16;
            e.contextHeat.resize(size_t(1) << Env::kHeatBits);
            e.heatTtb = cpuJitTtb(j->cpu);
        }
    }
#endif
    A32::Jit &jit = *l->jit;
    if (e.resetState) {
        e.resetState = false;
        jit.Reset();
        jit.ClearCache();  // Reset drops the pending cache clear's halt flag
        e.tag = 0;  // Reset sets FPSCR to 0
    }
    if (e.arm1136) {
        e.CheckGen();
    } else {
        // CPAR changes between runs. Blocks compiled with iWMMXt enabled can only
        // be reached with the same permissions.
        uint8_t tag = 0;
        if (e.fcse) tag = jitPrvPidTag(j);
        else if (e.ttbTags) tag = e.TtbTag(cpuJitTtb(j->cpu), cpuJitWmmx(j->cpu) ? cpuGetCPAR(j->cpu) & 3 : 0);
        else if (cpuJitWmmx(j->cpu)) tag = cpuGetCPAR(j->cpu) & 3;
        e.codeKey = e.ttbTags ? uint32_t(tag) << 20 : 0;
        e.CheckGen();
        e.AfterFill();
        if (e.fcse && (e.arm920 || e.xscaleFcse)) {
            if (stats.on) e.NoteSlotReturn(cpuGetPid(j->cpu) >> 25);
            const uint32_t slot = cpuGetPid(j->cpu) >> 25;
            if (!e.codeHiddenAt[slot & 127].empty()) e.CheckHidden(slot, true);  // sets TablesMoved
        }
        const uint32_t g = cpuJitMapGen(e.cpu);
        bool check = g != e.mapGen;
        if (check) {
            e.mapGen = g;
#ifdef FROND_PXA270_CONTEXT_HEAT
            if (!e.contextHeat.empty()) e.heatTtb = cpuJitTtb(e.cpu);
#endif
        }
        if (e.ttbTags) {
            // Only this tag's pages, when the mappings may have moved since its last check.
            Env::TtbTagSlot &slot = e.ttbSlots[tag];
            check = !slot.checked || slot.checkedGen != g;
            slot.checked = true;
            slot.checkedGen = g;
            if (check) stats.ttbChecks++;
        }
        if (check) {
            if (!e.code.empty()) e.CheckMappings(regs[15] >> 12);
        } else if (e.watchTables && e.TablesMoved()) {
            stats.tableMoves++;
            e.CheckMappings();
        }
        if (e.arm7100) e.CheckArm710RomEntry(regs[15]);
        if (e.fcse && e.arm920) {
            // Pages parked while this PID was away come back if their entries are as they were.
            const uint32_t slot = cpuGetPid(j->cpu) >> 25;
            if (slot != e.lastSlot) {
                e.lastSlot = slot;
                if (!e.parkedSlot[slot].empty()) e.ResumeSlot(slot);
            }
        }
        e.CheckGen();  // a check may have marked new table words' pages (cpuJitWatchTableWord)
        jitPrvSetTag(e, jit, tag);
        if (!j->remaskPa.empty() || !j->remaskHost.empty()) jitPrvRemask(j);
    }
    std::memcpy(jit.Regs().data(), regs, 16 * sizeof(uint32_t));
    jit.SetCpsr(cpsr);
    const auto ticks = jitPrvTickModel(j->cpu);
    if (e.arm1136 && ticks.shift != e.model.shift) jit.ClearCache();
    e.model = ticks;
    const bool lite = cpuJitCostLite(j->cpu);
    if (const bool m = cpuJitMemoryCost(j->cpu); m != e.memoryCost || lite != e.costLite) {
        // Code compiled before has the hint check and its thunk calls, or not, for the old settings.
        e.memoryCost = m;
        e.costLite = lite;
        e.ClearPages();
        if (!e.code.empty()) jit.ClearCache();
    }
    // ARM920T ticks hold the clocks above bit 32 (TickModel); dynarmic's tick count is signed.
    e.budget = e.model.shift ? std::min<uint64_t>(cycles, INT32_MAX) << e.model.shift : cycles;
    // Late records read the clocks left from the high word: a full low word keeps the instruction counts from
    // borrowing from it.
    if (e.saLate) e.budget |= 0xffffffffu;
    if (e.memoryCost) cpuJitCostRunStart(j->cpu, cycles, !e.model.shift);
    e.ran = 0;
    e.arm1136InterpretedClocks = 0;
    e.undo = 0;
    e.dataAbort.set = false;
    e.refused.set = false;
    e.abortEnded = false;
    e.guardExitPage = ~0u;
    j->running = &e;
    e.queuedExit = false;
    e.inRun = true;
    e.delay.again = false;
    e.live.ticks = nullptr;
    if (e.mvaPid) *e.mvaPid = cpuGetPid(j->cpu);
    // Late charges: the run's log records go through the JIT state's pointer.
    uint8_t **const lateSlot = jit.FrondLateLogSlot();
    uint8_t **const latePrevious = e.memoryCost || e.saLate ? cpuLateEnterRun(j->cpu, lateSlot) : nullptr;
    e.lateCharged = latePrevious != nullptr;
    const HaltReason hr = jit.Run();
    if (latePrevious) cpuLateLeaveRun(j->cpu, lateSlot, latePrevious);
    e.inRun = false;
    e.live.ticks = nullptr;
    j->running = nullptr;
#ifdef FROND_GUEST_MEMORY_PLATFORM
    if (e.verifyArena) jitPrvEach(j, [](Env &level) { level.VerifyArena(); });
#endif
    jit.ClearHalt(kInterpret | kSlowPath | kFault | kCold | kPrivilege | kSwi | kDeadline | kStepped);
    if (e.rewindPc != ~0u) {
        jit.Regs()[15] = e.rewindPc;
        e.rewindPc = ~0u;
    }
    std::memcpy(regs, jit.Regs().data(), 16 * sizeof(uint32_t));
    cpsr = jit.Cpsr();
    uint64_t ran = e.ran;
    ran -= std::min(ran, e.undo);
    const uint32_t clocks = uint32_t(ran >> e.model.shift);
    // PXA ticks are clocks: instructions counts them there.
    j->lastInstructions = e.model.shift ? uint32_t(ran) : clocks;
    e.instructions += j->lastInstructions - e.arm1136InterpretedClocks;
    stats.runs++;
    if (stats.on) stats.ek.NoteRun();
    stats.ran += j->lastInstructions;
    const bool abortEnded = std::exchange(e.abortEnded, false);
    if (Has(hr, kFault) && !abortEnded) {
        stats.fault++;
        if (stats.on && !stats.faultPc[regs[15]]++) {
            uint32_t w = 0;
            cpuJitFetch(j->cpu, regs[15] & ~3u, &w);
            stats.faultWord[regs[15]] = w;
        }
    }
    if (Has(hr, kInterpret)) stats.interpret++;
    if (Has(hr, kSlowPath)) stats.halt++;
    j->refused = e.refused.set && !e.dataAbort.set && !abortEnded ? e.refused.fault : FrondJitAbort{};
    e.refused.set = false;
    if (abortEnded) {
        stop = FROND_JIT_BUDGET;
    } else if (e.dataAbort.set) {
        j->abort = e.dataAbort.fault;
        e.dataAbort.set = false;
        stop = FROND_JIT_ABORT;
    } else if (Has(hr, kFault) || Has(hr, kInterpret))
        stop = FROND_JIT_INTERPRET;
    else if (Has(hr, kSlowPath))
        stop = FROND_JIT_HALT;
    else if (Has(hr, kDeadline))
        stop = FROND_JIT_TAIL;
    else if (Has(hr, kCold)) {
        const bool revalidated = e.guardExitPage != ~0u && e.RevalidateGuard(e.guardExitPage, clocks < cycles);
        // Charge completed instructions before retrying. An entry exit can retry here.
        retry = revalidated && !j->lastInstructions;
        stop = revalidated ? FROND_JIT_BUDGET
             : e.queuedExit && j->queuedBranches > 1 && cpuJitWmmx(e.cpu) ? FROND_JIT_QUEUED : FROND_JIT_COLD;
    } else
        stop = FROND_JIT_BUDGET;
    j->lastSwitched = stop == FROND_JIT_BUDGET && cpuJitPrivileged(j->cpu) != privileged;
    if (latePrevious || __builtin_expect(cpuExitStatsOn, 0)) {
        const unsigned cause = abortEnded ? 6
                             : stop == FROND_JIT_ABORT ? 5
                             : Has(hr, kFault) ? 4
                             : Has(hr, kInterpret) ? 3
                             : Has(hr, kSlowPath) ? 2
                             : Has(hr, kDeadline) ? 1
                             : Has(hr, kCold) ? (stop == FROND_JIT_BUDGET ? 8 : 7)
                             : Has(hr, kPrivilege) ? 9
                             : Has(hr, kSwi) ? 10
                             : Has(hr, kStepped) ? 11
                             : 0;
        if (__builtin_expect(cpuExitStatsOn, 0)) {
            uint32_t word = 0;
            if (cause == 3) cpuJitFetch(j->cpu, regs[15] & ~3u, &word);
            else if (cause == 5) word = (j->abort.addr & 0xfff00000u) | j->abort.fsr;
            cpuExitStatsNote(cause, regs[15], word, clocks, cycles);
        }
        // Late charges: every exit but a budget end settles (cpuLateRunExit).
        if (latePrevious) cpuLateRunExit(j->cpu, cause, clocks);
    }
    return clocks;
}

void jitEndRun(FrondJit *j) {
    if (j->running && j->running->inRun) j->running->jit->HaltExecution(kStepped);
}

unsigned jitQueuedBranches(const FrondJit *j) { return j->queuedBranches; }

uint32_t jitRun(FrondJit *j, uint32_t *regs, uint32_t &cpsr, uint32_t cycles, int &stop) {
    FROND_COST_CALL(kCostJit, kCountJitRuns);
    bool retry;
    uint32_t clocks;
    do {
        retry = false;
        clocks = jitPrvRun(j, regs, cpsr, cycles, stop, retry);
    } while (retry);
#ifdef FROND_COST_SPLIT
    if (!clocks) FROND_COST_COUNT(kCountJitZero);
#endif
    return clocks;
}

// These blocks contain register instructions only. A changed I-cache line must
// drop both privilege levels' translations, even if the backing RAM didn't change.
uint32_t jitArm926Run(FrondJit* j, uint32_t* regs, uint32_t& cpsr, uint32_t cycles,
                      uint32_t line, const uint32_t* words) {
    if (j->arm926Lines.size() >= 16384 && !j->arm926Lines.count(line)) jitClear(j);
    auto [it, inserted] = j->arm926Lines.try_emplace(line);
    if (inserted || !std::equal(it->second.begin(), it->second.end(), words)) {
        if (!inserted) jitInvalidate(j, line, 32);
        std::copy_n(words, it->second.size(), it->second.begin());
    }
    auto& env = j->level[cpuJitPrivileged(j->cpu)]->env;
    env.arm926Line = line;
    env.arm926Words = words;
    int stop;
    const uint32_t ran = jitRun(j, regs, cpsr, cycles, stop);
    env.arm926Words = nullptr;
    return ran;
}

uint32_t jitLastInstructions(const FrondJit *j) { return j->lastInstructions; }

bool jitLastSwitched(const FrondJit *j) { return j->lastSwitched; }

unsigned jitPidTags(const FrondJit *j, uint64_t *restarts) {
    if (restarts) *restarts = j->tagRestarts;
    return j->nextTag - 1u;
}

uint64_t jitFaultExits() { return stats.fault; }

bool jitKernelStatsOn() { return stats.on; }
void jitKernelNoteClocks(uint64_t clocks, uint32_t coreKHz) { stats.ek.NoteClocks(clocks, coreKHz); }
int jitKernelNoteWord(const JitKernelNote &before, const JitKernelNote &after, bool waiting, bool first) {
    return stats.ek.NoteWord(before, after, waiting, first);
}
void jitKernelNoteOutcome(int cls, int outcome) { stats.ek.NoteOutcome(cls, JitKernelStats::Outcome(outcome)); }
void jitNoteAbortTaken(bool fetch) { (fetch ? stats.abortFetch : stats.abortData)++; }

void jitAbortsTaken(uint64_t *data, uint64_t *fetch) {
    *data = stats.abortData;
    *fetch = stats.abortFetch;
}

uint64_t jitHintWordMaps() { return stats.hintWordMaps; }

void jitHintDropStats(uint64_t *walks, uint64_t *skips, uint64_t *refusals, uint64_t *refusalSkips) {
    *walks = stats.hintDropWalks;
    *skips = stats.hintDropSkips;
    *refusals = stats.hintWordRefusals;
    *refusalSkips = stats.hintWordRefusalSkips;
}

void jitStoreWordStats(uint64_t *maps, uint64_t *writes, uint64_t *codeDrops) {
    *maps = stats.wordMaps;
    *writes = stats.writes;
    *codeDrops = stats.pagesWritten;
}

uint64_t jitXscaleCeCalls() { return stats.xscaleCe; }
uint64_t jitXscaleMsrCalls() { return stats.xscaleMsr; }
uint64_t jitXscaleLdmCalls() { return stats.xscaleLdm; }
uint64_t jitPidWritesInRun() { return stats.pidInRun; }
uint64_t jitTlbFlushesInRun() { return stats.tlbInRun; }

void jitKernelCalls(uint64_t *psr, uint64_t *cp15) {
    *psr = stats.psrInPlace + stats.psrCallback;
    *cp15 = stats.cp15Kernel;
}

uint64_t jitTranslated() { return stats.translated.load(); }
uint64_t jitHighTranslated() { return stats.highAll.load(); }
bool jitSetSharedHigh(bool on) {
    const bool was = SharedHighOn();
    gSharedHigh = on ? 1 : 0;
    return was;
}

void jitWinceSlotCache(uint64_t *stashed, uint64_t *unstashed, uint64_t *misses) {
    *stashed = stats.slotStashed;
    *unstashed = stats.slotUnstashed;
    *misses = stats.slotStashMisses;
}

uint64_t jitWinceHleAborts() { return stats.hleAborts; }
void jitLzxHleCalls(uint64_t *calls, uint64_t *instructions, uint64_t *fallbacks) {
    *calls = stats.lzxCalls;
    *instructions = stats.lzxInstructions;
    *fallbacks = stats.lzxFallbacks;
}
uint64_t jitWinceTrapAborts() { return stats.trapAborts; }
void jitWinceDataAbortsInRun(uint64_t *taken, uint64_t *restored, uint64_t *ended) {
    *taken = stats.dataAbortsInRun;
    *restored = stats.dataAbortRestores;
    *ended = stats.dataAbortEnds;
}

void jitWinceSlotGates(uint64_t *gated, uint64_t *resumed, uint64_t *misses) {
    *gated = stats.slotGated;
    *resumed = stats.slotGateResumes;
    *misses = stats.slotGateMisses;
}

void jitWinceHleCalls(uint64_t *clears, uint64_t *empty, uint64_t *restores, uint64_t *fallbacks) {
    *clears = stats.hleClears;
    *empty = stats.hleClearsEmpty;
    *restores = stats.hleRestores;
    *fallbacks = stats.hleFallbacks;
}

uint64_t jitMemoryCallbacks() { return stats.reads + stats.writes; }
