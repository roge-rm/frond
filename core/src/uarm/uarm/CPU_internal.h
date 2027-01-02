//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The CPU files' private header: struct ArmCpu, the inline helpers the interpreter copies share and the
// declarations of what one CPU file gives the others. CPU.cpp, CPU_cost.cpp, CPU_jit.cpp and the
// interpreter copies (CPU_exec_*.cpp, through CPU_exec.inc) include it.
#ifndef _CPU_INTERNAL_H_
#define _CPU_INTERNAL_H_

#include <type_traits>
#include <utility>
#include "CPU.h"
#include "cost_split.h"
#include "arm920_state.h"
#include "cpu_diagnostics.h"
#ifdef FROND_DYNARMIC
#include "jit_dynarmic.h"
#include "idle_loops.h"
#include "delay_loops.h"
#include "poll_loops.h"
#include "wince_hle.h"
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <iostream>
#include <memory>
#include <unordered_map>

#include "CPEndian.h"
#include "MMU.h"
#include "MMU_internal.h"
#include "arm1136_tlb.h"
#include "MPU.h"
#include "cp15mmu.h"
#include "cp15mpu.h"
#include "cpu_observer.h"
#include "cputil.h"
#include "gdbstub.h"
#include "icache.h"
#include "icache_internal.h"
#include "mem_internal.h"
#include "mem.h"
#include "ROM.h"
#include "memcpy.h"
#include "pace.h"
#include "patch68k.h"
#include "patch_dispatch.h"
#include "peephole.h"
#include <algorithm>
#include "xscale_cost.h"
#include "dcache_cost.h"
#include "arm710_cost.h"
#include "sa1100_cost.h"
#include "peephole_cost.h"
#include "pxa270_WMMX.h"
#include "pxa3xx_WMMX.h"
#include "savestate/savestateAll.h"
#include "system_state.h"
#include "vfpv2.h"
#include "cortex_a8_cache.h"

#pragma GCC diagnostic ignored "-Wunused-but-set-parameter"

// Hidden: calls between the CPU files and their table loads stay direct in the Android library.
#ifdef _WIN32
#define CPU_HIDDEN
#else
#define CPU_HIDDEN __attribute__((visibility("hidden")))
#endif

// Each file uses some of the static helpers below.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"

#define xstr(s) str(s)
#define str(s) #s

#define unlikely(x) __builtin_expect((x), 0)
#define likely(x) __builtin_expect((x), 1)

#define NO_STRICT_CPU
#define NO_TRACE_PACE

#define ARM_MODE_2_REG 0x0F
#define ARM_MODE_2_WORD 0x10
#define ARM_MODE_2_LOAD 0x20
#define ARM_MODE_2_T 0x40
#define ARM_MODE_2_INV 0x80
#define ARM_MODE_2_SYSCALL 0x01

#define ARM_MODE_3_TYPE 0x30  // flag for the below 4 types
#define ARM_MODE_3_H 0x00
#define ARM_MODE_3_SH 0x10
#define ARM_MODE_3_SB 0x20
#define ARM_MODE_3_D 0x30
#define ARM_MODE_3_LOAD 0x40
#define ARM_MODE_3_INV 0x80
#define ARM_MDOE_3_PCREL 0x01

#define ARM_MODE_4_REG 0x0F
#define ARM_MODE_4_INC 0x10  // incr or decr
#define ARM_MODE_4_BFR 0x20  // before or after
#define ARM_MODE_4_WBK 0x40  // writeback?
#define ARM_MODE_4_S 0x80    // S bit set?

#define ARM_MODE_5_REG 0x0F
#define ARM_MODE_5_IS_OPTION 0x10  // is value option (as opposed to offset)
#define ARM_MODE_5_RR 0x20         // MCRR or MRCC instrs

#define REG_NO_SP 13
#define REG_NO_LR 14
#define REG_NO_PC 15

#define INJECTED_CALL_LR_MAGIC 0xfffffffc

#define EXEC_FN_PREFIX_VALUE 0x53ae0000

#define SAVESTATE_VERSION 3

    #define PREFIX_EXEC_FN(...) (__VA_ARGS__)
    #define ATTR_EMCC_NOINLINE

#define cpuPrvGetRegNotPC(cpu, reg) (cpu->regs[reg])

typedef void (*ExecFn)(struct ArmCpu *cpu, uint32_t instr);

/*

        coprocessors:

                                0    - DSP (pxa only)
                                0, 1 - WMMX (pxa only)
                                11   - VFP (arm standard)
                                15   - system control (arm standard)
*/

struct ArmBankedRegs {
    uint32_t R13, R14;
    uint32_t SPSR;  // usr mode doesn't have an SPSR

    template <typename T>
    void DoSaveLoad(T &chunkHelper) {
        chunkHelper.Do32(R13).Do32(R14).Do32(SPSR);
    }
};

using M68kTrapHandlerMap = std::unordered_map<uint32_t, M68kTrapHandler>;

// ARM920T Fast: the RAM pages code was decoded or translated from (a bit per 4 KiB page over the 4 GiB
// physical map), and in each page the 64-byte lines it came from (decoded code) or the 4-byte words
// (translated code). A store drops code only when it lands on a marked line or word, so data sharing a
// page with code leaves the code alone; translated code loses only the blocks the store overlaps. A
// marked page has no write entries in the host TLB, so every store to it comes through
// cpuPrvArm920Stored. Line and word masks are kept per group of 64 pages and allocated when a group is
// first used.
struct Arm920CodeMap {
    static constexpr uint32_t kGroups = 1u << 14;
    uint64_t pages[kGroups] = {};
    uint64_t *lines[kGroups] = {};
    // Fast blocks: a bit per 4-byte word of each page instead (16 per page), with stores checked by word.
    uint64_t *words[kGroups] = {};
    std::vector<uint16_t> groups;  // groups with page bits set since the last clear, each once
    uint64_t listed[kGroups / 64] = {};
    // The JIT's map only: each page's store word mask for generated code (cpuJitStoreWords), these words and the
    // lean map's lines as words. A group's masks are made when one of its pages is first asked for and kept up to
    // date from then on (cpuPrvStoreWordsSync).
    uint64_t *store[kGroups] = {};
    // Store word masks for pages with subpages that take no stores (cpuJitStoreWords), the page's store mask with
    // those subpages' words set too. One per physical page and set of allowed subpages, kept until the map goes.
    struct Subpaged { uint32_t pa, allowed; uint64_t mask[16]; };
    std::vector<std::unique_ptr<Subpaged>> subpaged;

    ~Arm920CodeMap() {
        for (uint64_t *l : lines) delete[] l;
        for (uint64_t *w : words) delete[] w;
        for (uint64_t *m : store) delete[] m;
    }
    bool page(uint32_t pa) const { return (pages[pa >> 18] >> ((pa >> 12) & 63)) & 1; }
    // Marks the line holding pa in a marked page.
    void noteLine(uint32_t pa) { lines[pa >> 18][(pa >> 12) & 63] |= uint64_t(1) << ((pa >> 6) & 63); }
    uint64_t *pageWords(uint32_t pa) {
        uint64_t *&w = words[pa >> 18];
        if (!w) w = new uint64_t[64 * 16]();
        return w + ((pa >> 12) & 63) * 16;
    }
    // Marks the word holding pa in a marked page.
    void noteWord(uint32_t pa) { pageWords(pa)[(pa >> 8) & 15] |= uint64_t(1) << ((pa >> 2) & 63); }
    void setWords(uint32_t pa, const uint64_t *mask) { std::memcpy(pageWords(pa), mask, 16 * sizeof(uint64_t)); }
    // Marks the line holding pa, or only its page; true if the page wasn't marked before.
    bool note(uint32_t pa, bool line = true) {
        const uint32_t g = pa >> 18;
        const uint64_t bit = uint64_t(1) << ((pa >> 12) & 63);
        if (!lines[g]) lines[g] = new uint64_t[64]();
        if (line) noteLine(pa);
        if (pages[g] & bit) return false;
        pages[g] |= bit;
        if (!(listed[g >> 6] & (uint64_t(1) << (g & 63)))) {
            listed[g >> 6] |= uint64_t(1) << (g & 63);
            groups.push_back(uint16_t(g));
        }
        return true;
    }
    // Whether [pa, pa + size), inside one page, touches a marked line. The page must be marked.
    bool hit(uint32_t pa, uint32_t size) const {
        const uint32_t first = (pa >> 6) & 63, last = ((pa + size - 1) >> 6) & 63;
        const uint64_t upTo = last == 63 ? ~uint64_t(0) : (uint64_t(1) << (last + 1)) - 1;
        return lines[pa >> 18][(pa >> 12) & 63] & upTo & ~((uint64_t(1) << first) - 1);
    }
    // The same by word. The page must be marked.
    bool hitWords(uint32_t pa, uint32_t size) const {
        const uint64_t *w = words[pa >> 18];
        if (!w) return false;
        w += ((pa >> 12) & 63) * 16;
        for (uint32_t i = (pa >> 2) & 1023, last = ((pa + size - 1) >> 2) & 1023; i <= last; i++)
            if ((w[i >> 6] >> (i & 63)) & 1) return true;
        return false;
    }
    // hit and hitWords for the line and the word holding pa. The page must be marked.
    bool hitLine(uint32_t pa) const { return (lines[pa >> 18][(pa >> 12) & 63] >> ((pa >> 6) & 63)) & 1; }
    bool hitWord(uint32_t pa) const {
        const uint64_t *w = words[pa >> 18];
        return w && ((w[((pa >> 12) & 63) * 16 + ((pa >> 8) & 15)] >> ((pa >> 2) & 63)) & 1);
    }
    void clearPage(uint32_t pa) {
        pages[pa >> 18] &= ~(uint64_t(1) << ((pa >> 12) & 63));
        lines[pa >> 18][(pa >> 12) & 63] = 0;
        if (uint64_t *w = words[pa >> 18]) std::memset(w + ((pa >> 12) & 63) * 16, 0, 16 * sizeof(uint64_t));
    }
    void clear() {
        for (uint16_t g : groups) {
            pages[g] = 0;
            std::memset(lines[g], 0, 64 * sizeof(uint64_t));
            if (words[g]) std::memset(words[g], 0, 64 * 16 * sizeof(uint64_t));
            listed[g >> 6] &= ~(uint64_t(1) << (g & 63));
        }
        groups.clear();
    }
};

// Fast's data cache hint, in the layout generated code reads (A32::UserConfig::frond_cost_hint).
// join[VA[14:4]] is va & ~15 when a store there goes to the write buffer (a buffered or write-through
// page, or a write-back one without the line) and a write buffer slot holds its block; joinStart is the
// latest such slot's drain start. The store joins it, at no charge and with no change, when that start
// is at or after the store's clock, runBase - ticks left + pending + the block's cycles through the store's
// instruction (as cpuPrvCostAccess's now, with runBase the run's base clock plus its budget), so generated
// code checks that too, with the ticks left at most budget. halted is set once a callback has ended the run for its charges (at the next link):
// from then on hits needn't go to the callbacks for that.
// page[VA[21:12]] is the page (va & ~0xfff) with its policy in bits 0-1 (1 buffered, 2 write-through, 3
// write-back) and its write buffer drain in bits 2-11 when an XScale store there went to the write buffer: the
// generated store thunk then runs cpuPrvBufferedStore itself for stores that touch no line and don't stall.
// Policy 0 is an uncached page with the store's bus time in bits 2-11: the thunk charges it as fillStall does,
// from the cycles left, when the run goes on past the block's guard.
// state, lines and index point at the data cache model (DataCacheState, its line array and CacheWayIndex,
// null without one).
struct CostJitHint {
    uint32_t load[1024];
    uint32_t store[2048];
    uint32_t pending;
    uint32_t pad;  // 0: generated code reads pending as a 64-bit word
    uint32_t halted;
    uint32_t inBlock;  // ARM64 generated code: the block's cycles through the access in a memory callback (FrondCyclesInBlockNow)
    int64_t runBase;
    int64_t budget;
    uint32_t join[2048];
    uint64_t joinStart[2048];
    uint32_t page[1024];
    cost::DataCacheState *state;
    const cost::CacheWayIndex *index;
    uint64_t thunkHits;  // stores the thunk took, never reset (cpuJitStoreThunkHits)
    // The lite model (A32::UserConfig::frond_cost_lite): set while it's on with the hint; the load thunk's pages
    // (va & ~0xfff, policy, an uncached or buffered load's charge << 2); loads the load thunk took, never reset.
    uint32_t lite;
    uint32_t pad2;
    uint32_t loadPage[1024];
    uint64_t loadThunkHits;
};
static_assert(offsetof(CostJitHint, store) == 1024 * 4 && offsetof(CostJitHint, pending) == 3072 * 4 &&
              offsetof(CostJitHint, halted) == 12296 && offsetof(CostJitHint, inBlock) == 12300 &&
              offsetof(CostJitHint, runBase) == 12304 &&
              offsetof(CostJitHint, budget) == 12312 && offsetof(CostJitHint, join) == 12320 &&
              offsetof(CostJitHint, joinStart) == 20512 && offsetof(CostJitHint, page) == 36896 &&
              offsetof(CostJitHint, state) == 40992 && offsetof(CostJitHint, index) == 41000 &&
              offsetof(CostJitHint, thunkHits) == 41008 && offsetof(CostJitHint, lite) == 41016 &&
              offsetof(CostJitHint, loadPage) == 41024 && offsetof(CostJitHint, loadThunkHits) == 45120);
// The data cache model fields the store thunk reads and writes (A32::UserConfig::frond_cost_hint).
static_assert(offsetof(cost::DataCacheState, line) == 0 && offsetof(cost::DataCacheState, bufferNext) == 4132 &&
              offsetof(cost::DataCacheState, busFreeAt) == 4136 && offsetof(cost::DataCacheState, bufferBlock) == 4144 &&
              offsetof(cost::DataCacheState, bufferStart) == 4176 && cost::DataCacheState::kLines == 1024 && cost::kWriteBufferSlots == 8 &&
              offsetof(cost::CacheWayIndex, candidates) == 0 && cost::CacheWayIndex::kBuckets == 1024);
static_assert(uint8_t(cost::Policy::buffered) == 1 && uint8_t(cost::Policy::writeThrough) == 2 &&
              uint8_t(cost::Policy::writeBack) == 3);

// The data cache way index (cost::CacheWayIndex) on the hosts where it pays: x86-64 Linux and Android arm64.
// FROND_WAY_INDEX adds it on arm64 Linux, for the arm64 jit-differential build (the JIT thunks need it).
#if (defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)) || \
    (defined(__aarch64__) && (defined(__ANDROID__) || defined(FROND_WAY_INDEX)))
#define FROND_CACHE_WAY_INDEX 1
#endif

struct ArmCpu {
    struct ArmObserver* observer;  // The guest tools', null with them off. Not saved
    uint64_t exceptionSequence;
    ArmCpuModel model;
    M68kSyscallHandler m68kSyscallHandler;
    void* m68kSyscallContext;
    uint32_t regs[16];  // current active regs as per current mode
    uint32_t SPSR;
    uint32_t flags;
    bool Q, T, I, F;
    uint8_t M;
    bool privileged;

    uint32_t curInstrPC;
    const uint32_t* cyclesInProgress;

    // Cost model (xscale_cost.h, dcache_cost.h). The I-cache charges costCore's table per instruction when
    // its costOn is set (1 per instruction otherwise); costMemory adds the region and data cache charges
    // of loads and stores (XScale). jitHint.pending holds the running instruction's memory charges until its
    // loop adds them to the count; costClock is every finished batch's clocks, the base of the data cache
    // model's bus time. regionCharge and cacheCosts are in core clocks at costClocks. paceCost is a 68k op.
    bool costMemory;
    bool costMemoryAsked;  // cpuSetCostModel's memory
    // The lite memory model (cpuSetCostLite): asked for by the machine, asked for without the JIT too (tests),
    // and charging now (with costMemory).
    bool costLiteAsked, costLiteExact, costLite;
    bool costJitMemory;    // Fast charges memory too (Original speed, cpuSetJitMemoryCost)
    bool costInJitRun;     // a JIT run is in progress: the data cache model's time adds jitRanNow
    uint8_t costCore;
    uint32_t paceCost;
    uint64_t costClock;
    cost::Clocks costClocks;
    bool costSdram16;  // the SDRAM bus is 16 bits wide (MDCNFG DWID0), from the memory controller; not saved
    uint32_t regionCharge[cost::regionCount][2];
    cost::CacheCosts cacheCosts[3];
    uint32_t liteFlashLoad;  // the lite model's uncached flash load, bus wait included (cost::liteFlashLoadWait)
    cost::DataCacheState dcache;
    bool arm710Cost;
#ifdef FROND_CACHE_WAY_INDEX
    cost::CacheWayIndex dcacheIndex;
#endif
    uint8_t dcacheHint[256];  // the way each set hit last, looked at first; not saved
    // Fast's data cache hint, checked by generated loads and stores before the page table
    // (A32::UserConfig::frond_cost_hint), always a subset of dcache: load[VA[14:5]] is va & ~31 when that
    // line is in the model and its page is cached, store[VA[14:4]] is va & ~15 when the line is in the
    // model, its page write-back and that half dirty, so those accesses cost nothing and change nothing.
    // Kept only while costJitHint is set; not saved (a load or reset empties it). pending is the running
    // instruction's memory charges (pendingCharge), which generated code compares with the cycles left.
    CostJitHint jitHint;
    bool costJitHint;  // Fast with memory charges: jitHint is kept
    // Late charges (cpuSetLateCharges, CPU_cost.cpp): Fast's cached-region accesses go to a log that a model
    // thread charges; charges handed over at a SoC Run call's end come off the next batches as lateDebt. lateOn
    // follows costMemory and the JIT; late is made at the first use and kept until the JIT goes.
    struct LateCost *late;
    bool lateAsked, lateOn;
    uint64_t lateDebt;
    uint32_t lateStepUs;  // the largest clock step they may make
    uint64_t lateMost;    // the most they can come to before the guest takes them (cpuPrvLateBound)
    uint32_t lateClock[2], lateAccess;  // the most a run's clock adds (without, with write-allocate pages), and an access
    bool lateCut;            // the current JIT run's budget is cpuLateRunBudget's, not the batch's
    // For the hint's page drop (cpuJitCostHintDropPage): per MVA page (2^20), the policies the hint noted lines,
    // store halves, joins or page entries under since the page's last drop, as hintEpoch << 5 | a bit per
    // cost::Policy; an entry of an older epoch is empty. cpuPrvHintClear bumps the epoch. Allocated with the hint.
    uint16_t *hintPolicies;
    uint16_t hintEpoch;
    // The hint's tables and policies hold nothing since the last cpuPrvHintClear (false after the CPU's memset),
    // so the next clear can leave them. Every C++ note clears it; the thunks only note behind a page entry C++ wrote.
    bool hintClean;
    // The last charged access's MVA page and policy (costLastPage ~0 when none), for the drop at the fill after it.
    uint32_t costLastPage;
    uint8_t costLastPolicy;
    // Per host TLB entry, written with it: the page's C (bit 0), B (1) and X (2) bits and its region (4-6).
    uint8_t hostTlbInfo[2][HOST_TLB_SIZE];
    uint32_t saHostTlbPa[2][HOST_TLB_SIZE];  // raw PA of each StrongARM lean entry

    struct ArmBankedRegs bank_usr;  // usr regs when in another mode
    struct ArmBankedRegs bank_svc;  // svc regs when in another mode
    struct ArmBankedRegs bank_abt;  // abt regs when in another mode
    struct ArmBankedRegs bank_und;  // und regs when in another mode
    struct ArmBankedRegs bank_irq;  // irq regs when in another mode
    struct ArmBankedRegs bank_fiq;  // fiq regs when in another mode
    uint32_t extra_regs[5];  // fiq regs when not in fiq mode, usr regs when in fiq mode. R8-12

    uint16_t waitingIrqs;
    uint16_t waitingFiqs;
    uint16_t waitingEventsTotal;
    uint16_t CPAR;

    struct ArmCoprocessor coproc[16];  // coprocessors
    struct Pxa270wmmx *wmmx;            // iWMMXt on coprocessors 0 and 1, or null

    bool separateIrqMask;  // check IRQ and FIQ against their respective CPSR masks

    // various other cpu config options
    uint32_t vectorBase;  // address of vector base

    bool xscale;
    uint32_t pid;  // for FCSE

    // Undefined instruction exceptions taken, and the last one's pc and instruction, for machines that
    // stop on them (cpuUndefinedTaken).
    uint64_t undefinedCount;
    uint32_t undefinedPc, undefinedInstr;
    // Called on each one as it's taken, or null (cpuSetUndefinedHook).
    void (*undefinedHook)(void *context, uint32_t pc, uint32_t instr);
    void *undefinedHookContext;
    // Failed data accesses are logged only for the first 16 and then every power of two (cpuSetAbortLogLimit).
    bool abortLogLimited;

    uint8_t memorySystemKind;
    union {
        struct ArmMmu *mmu;
        struct ArmMpu *mpu;
    } memorySystem;

    struct icache *ic;
    // MMU kinds: the CP15's data cache model and control register, fixed once the CP15 is made. Null otherwise.
    Arm920DataCache *arm920DataCache;
    const uint32_t *cp15ControlWord;
    struct ArmMem *mem;

    union {
        struct ArmCP15MMU *cp15mmu;
        struct ArmCP15MPU *cp15mpu;
    } cp15;

    struct PacePatch *pacePatch;
    uint32_t paceOffset;
    bool modePace;
    // Idle loop heads cpuJitPlain left to the interpreter (Fast idle skip), 0 for none.
    uint32_t idleHeads[2];
    // Fast: where a run cut inside a block left off (jitResume set). The next request interprets from there
    // to the next taken branch rather than start the JIT mid-block (a new block, often cold).
    uint32_t jitResumePc;
    bool jitResume;
    // The idle loops matched at those heads and their pass costs (cpuPrvIdleLoopAt). Host only, never saved.
    struct IdleMatch {
        uint32_t pc;  // 0: empty
        const struct IdleLoop *loop;
        uint8_t *pages[4];  // RAM pages holding the loop and window, their lines flagged as code
        uint32_t pageCount;
        uint32_t mapGen;
        uint64_t permContext;
        bool privileged;
        uint32_t costKey;  // costOn and costCore the costs are for, plus 1; 0 for none
        uint32_t cost[3];  // per head form (idleHeadVariant), 0 until worked out
        const struct DelayLoop *delay;  // delayMatch only: the delay loop, in place of loop
        const struct PollLoop *poll;    // pollMatch only: the poll loop, in place of loop
    } idleMatch[2];
    // The same for the OSCR delay loops (delay_loops.h, cpuPrvDelaySkip). cost[0] and cost[1] are the pass
    // and load costs for costKey. Two heads and two matches are live, or eight of each with delayWide
    // (cpuSetDelayWide): WinCE has the h4350 driver loop in several modules, each at its own head, and a head that
    // drops out of delayHeads ends its runs with no skip until its block is made again.
    static constexpr uint32_t kDelayHeads = 8, kDelayMatches = 8;
    uint32_t delayHeads[kDelayHeads];
    IdleMatch delayMatch[kDelayMatches];
    bool delayWide;  // cpuSetDelayWide
    uint32_t delayLive() const { return delayWide ? kDelayHeads : 2; }
    // The OS timer for the delay skip (cpuSetDelayTimer): OSCR's physical address, and what a load of it
    // would give with that many cycles in progress, without changing anything. False when such a load
    // would reach a match. Host binding, never saved.
    uint32_t delayOscrPa;
    CpuDelayProfile delayProfile;
    bool (*delayPeek)(void *, uint32_t, uint32_t *);
    void *delayPeekContext;
    // The same for the GPIO level polls (poll_loops.h, cpuPrvPollSkip), and the level peek (cpuSetPollPeek).
    uint32_t pollHeads[2];
    // Keep both Zaurus VSYNC waits when the audio driver starts polling.
    uint32_t vsyncHeads[2];
    IdleMatch pollMatch[2];
    bool (*pollPeek)(void *, uint32_t, uint32_t *);
    void *pollPeekContext;
    // The SL-C3000 VSYNC wait's span for the poll skip (cpuSetVsyncWait). Host binding, never saved.
    uint32_t (*vsyncWait)(void *, uint32_t, bool, uint32_t, uint32_t);
    void *vsyncWaitContext;
    bool sleeping;
    bool arm920WaitEnabled, arm920Waiting;

    struct stub *debugStub;
    struct PatchDispatch *patchDispatch;
    bool epocKernel;  // cpuSetEpocKernel
    struct SystemState *systemState;

    uint32_t slowPath;
    void (*earlyAudioHook)(ArmCpu*,void*,uint32_t,uint32_t) = nullptr;
    void* earlyAudioContext = nullptr;
    uint32_t earlyAudioFrom[2]{};
    uint16_t breakPaceSyscall;
    uint32_t nativePc[2];
    bool jitNativePcBreak;
    struct { uint32_t address; NativeCallback callback; void* context; } nativeCallbacks[8];
    uint8_t nativeCallDepth;
    bool nativeSessionActive;
    uint32_t nativeStackLower, nativeStackUpper;
    uint32_t nativeStackOwnerAddress, nativeStackOwnerValue;
    uint32_t nativeScratchBase, nativeScratchSize;
    uint8_t* nativeScratchData;

    M68kTrapHandlerMap *m68kTrap0Handlers;
    // ARM920T Fast engine, not saved. leanRun is set only inside cpuArm920RunLean; leanExit asks it to stop
    // before the current instruction.
    bool leanRun, leanExit;
    uint32_t leanBlNext;
    // The last page mmuPageWhollyAllowed refused for the lean path's host TLB fill: VA page, privilege and
    // write in the low bits, the host TLB gen above.
    uint64_t leanWholeRefused;
    Arm920LeanPage leanPage;
    Arm920LeanGuard leanGuard;
    void* leanContext;
    Sa1100ArrayPage saArrayPage;
    // The RAM pages and lines the decode cache holds code from, and the data accesses this lean run made
    // that the step would count as bus accesses.
    Arm920CodeMap* leanCode;
    uint64_t leanBus, leanCodeDrops;
    // Cost model clocks of the instructions this lean run has finished (leanRetired the instructions), the
    // running one's charge, and the probe's answer for reads of pages that aren't plain.
    uint32_t leanDone, leanRetired, leanCharge;
    Arm920LeanRead leanRead;
    // The probe's answer for single stores to pages that aren't plain, the instruction the lean loop is running
    // and the run's budget, which such a store can shrink.
    Arm920LeanWrite leanWrite;
    uint32_t leanInstr, leanBudget;
    // Fast: RAM repeated through [mirrorBase, mirrorEnd) every mirrorSize bytes (a power of two, 0 for none). The code
    // maps and the JIT key RAM by the first copy's address (cpuPrvArm920FoldPa). Not saved.
    uint32_t mirrorBase, mirrorEnd, mirrorSize, mirrorBankSpan;
    // Fast blocks: virtual pages whose stores went to leanWrite (not plain, not cacheable or bufferable), keyed as
    // the host TLB is (cpuJitLeanDeviceWrite). pa is the page's physical address with bit 0 set when in use.
    // Fast blocks: the pc of the last access-pc instruction generated code ran (cpuArm920SetJitAccessPcs), taken by
    // the lean read callback for the access it makes, then cleared.
    uint32_t jitAccessPc;
    // Fast blocks: cycles of this run the board has charged already (cpuArm920JitCharge), taken off the hooks' ran.
    uint32_t jitCharged;
    // ARM710T: the unified cache and write buffer charges (arm710_cost.h), kept while arm710Cost is set
    // (Exact with memory charges). Not saved: a load or reset starts it empty. Last, so it doesn't move the
    // hot fields above.
    cost::Arm710Cache arm710Cache;
    Sa1100WriteBuffer sa1100WriteBuffer;
    bool sa1100ClockSwitch, sa1100FullClock, sa1100ReadBufferActive, sa1100ExactBlocks;
    // StrongARM Fast with late charges (cpuSa1100SetLate): data accesses and I-cache line fetches go to the late
    // charge log, the SA-1100 cache and write buffer model runs on the model thread. saLateLine is the MVA line the
    // last logged lean or interpreted fetch was in (~0 after a JIT run, an I-cache flush or an uncached fetch).
    bool saLate;
    bool jitTtbTags;  // a Linux Zaurus (cpuSetJitTtbTags), set before anything runs
    uint32_t saLateLine;
    // Issue clocks per tick of the running JIT run (cpuSa1100JitIssueScale): its code counts full rate clocks.
    uint32_t saLateScale;
    // The pc a late JIT part last refused at its start (the uncached SWI vector): a part that ends there runs it lean.
    uint32_t saLateRefused;
    // Local mode interpreter step (cpuSa1100LateStepCap): the clocks it may take, issue and charges together, and
    // the charges taken in it so far. Cap 0 is off.
    uint32_t saStepCap, saStepCharges;
    Sa1100ReadCf sa1100ReadCf;
    void* sa1100CfContext;
    const uint32_t *jitAccessPcs;
    uint32_t jitAccessPcCount;
    // Fast blocks: an SWI returning to this address ends the JIT run at the vector (cpuArm920SetJitSwiHalt), 0 for none.
    uint32_t jitSwiHalt;
    bool jitAccessPcsStartBlocks;  // each access pc starts its block (cpuArm920SetJitAccessPcs)
    bool jitMixedBlockKeys;  // cpuArm920SetJitMixedBlockKeys
    uint32_t jitBlockCap;  // cpuArm920SetJitBlockCap
    bool jitFcseMva;  // cpuArm920SetJitFcseMva
    bool jitWordHide;  // cpuSetJitWordHide
    bool jitXscaleKernelOps;  // cpuSetJitXscaleKernelOps
    // Fast: code hooks (cpuArm920SetCodeHooks). The lean path and translated code stop before these pcs and leave
    // them to the step. Host only, never saved.
    uint32_t codeHooks[ARM920_MAX_CODE_HOOKS];
    uint32_t codeHookCount;
    // Exact: pcs the interpreter call ends before, after the call's first instruction (cpuArm920SetExactStops).
    // Host only, never saved.
    uint32_t exactStops[ARM920_MAX_CODE_HOOKS];
    uint32_t exactStopCount;
    // Most instructions this lean run may retire (cpuArm920RunLeanFor), and whether the JIT's callbacks are
    // using the lean memory path (no read or write answers from the probe there).
    uint32_t leanCount;
    bool leanJit;
#ifdef FROND_DYNARMIC
    struct FrondJit *jit;
    struct SpinSkip *spin;  // the idle loop skip (spin_skip.h), or null
    // The software blit's host version (blit_hle.h), or null, and its loop's address at a pixel's start, 0 until seen.
    struct BlitHle *blit;
    // cpuSetDelayCounter
    uint32_t delayCounter;
    uint64_t (*delayClocks)(void *, uint32_t);
    void *delayContext;
    uint32_t blitHead;
    // cpuJitMemoryOnly: code fetches outside RAM and ROM fail, and are noted.
    bool jitMemoryOnly, jitRefused;
    bool jitFetchNoFill;  // cpuJitFetchNoFill
    // ARM920T Fast blocks (cpuArm920SetJit): the JIT is run only by cpuArm920RunJit, never by cpuCycle
    // (jitLoopOnly), and while jitBlocks is on it reads code and data from the lean pages. jitCode has the
    // RAM pages and lines it has translated code from, as leanCode.
    bool jitLoopOnly, jitBlocks, jitArm926Blocks;
    Arm920CodeMap *jitCode;
    // Fast blocks: RAM pages holding code whose stores came through the lean slow path, keyed as the host TLB
    // is, with their host page and physical page (cpuJitCodePageWrite). A store there that meets no code goes
    // straight to the page. The epoch too, as a wrapped generation empties the host TLB but not these.
    // info is the page's C | B << 1 for StrongARM late charges.
    struct { uint64_t key; uint8_t *host; uint32_t pa, epoch; bool counted; uint8_t info; } jitCodeWrite[16];
    // Fast blocks: RAM pages whose 1 KB subpages don't all take stores in this mode (WinCE's KData page), keyed
    // as jitCodeWrite, with the subpages that do (bit q for subpage q). cpuJitStoreWords gives these a mask too.
    struct { uint64_t key; uint8_t *host; uint32_t pa, epoch, allowed; } jitSubpageWrite[16];
#endif

    uint32_t armv6Status;
    // Cortex-A8 Thumb: set by an exception return, whose SPSR gives the IT state, so the step
    // doesn't advance it. Only valid for the instruction being run; not saved.
    bool a8ItRestored;
    struct {
        std::array<uint64_t, 16> neon;
        uint64_t issueClock;
        uint32_t nextPc, debt;
        uint16_t write;
        uint8_t head, count;
    } a8Timing;
    CortexA8L1Cache a8Icache, a8Dcache;
    struct {
        ExecFn execute;
        uint32_t word;
        uint16_t read, write;
        bool sequential;
    } a8ArmDecode[1024];
    uint64_t a8DelayClocks;
    bool a8FoldDelay;
    CortexA8SecureCall a8SecureCall;
    void* a8SecureContext;
    uint32_t armv6ExclusiveAddress;
    uint8_t armv6ExclusiveSize;
    bool armv6k;
    bool arm1136ExactOptimisations;
    bool arm1136ExactRam;
    uint32_t arm1136CallStop;  // With the Thumb bit, 0 for none.
    ArmVfpV2 vfpV2;

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version);
};

// Inline copies of cpuSetSlowPath and cpuClearSlowPath (CPU.h) for the CPU files.
static FORCE_INLINE void cpuPrvSetSlowPath(struct ArmCpu *cpu, uint32_t reason) { cpu->slowPath |= reason; }
static FORCE_INLINE void cpuPrvClearSlowPath(struct ArmCpu *cpu, uint32_t reason) { cpu->slowPath &= ~reason; }

// Whether cpuProcessPendingInterrupts would take an interrupt, so the interpreter only calls it then.
static FORCE_INLINE bool cpuPrvInterruptDue(const struct ArmCpu *cpu) {
    return !cpu->arm920Waiting && ((cpu->waitingFiqs && !cpu->F) || (cpu->waitingIrqs && !cpu->I));
}

// Drops the idle, delay and poll loop matches (cpuPrvIdleLoopAt, cpuPrvDelayLoopAt, cpuPrvPollLoopAt): those with a line in the RAM
// page at host, or all of them for null.
static void cpuPrvIdleForget(ArmCpu *cpu, const uint8_t *host = nullptr) {
    auto forget = [&](ArmCpu::IdleMatch &m) {
        if (!m.pc) return;
        bool drop = !host;
        for (uint32_t i = 0; i < m.pageCount && !drop; i++) drop = m.pages[i] == host;
        if (drop) m.pc = 0;
    };
    for (auto &m : cpu->idleMatch) forget(m);
    for (auto &m : cpu->delayMatch) forget(m);
    for (auto &m : cpu->pollMatch) forget(m);
}

enum ImmShiftType {
    shiftTypeNoop,
    shiftTypeZero,
    shiftTypeLSL,
    shiftTypeLSR,
    shiftTypeASR,
    shiftTypeROR,
    shiftTypeRRX,
};

struct ImmShift {
    ImmShiftType type;
    uint32_t coBit;
    uint8_t shift;
};

// Filled by initStatic (CPU.cpp).
CPU_HIDDEN extern uint32_t *table_thumb2arm;
CPU_HIDDEN extern bool table_conditions[256];
CPU_HIDDEN extern ImmShift table_immShiftReg[1024];
CPU_HIDDEN extern ImmShift table_immShiftImm[128];

// AL (0xE) always passes, so it skips the flags and table lookup.
static FORCE_INLINE bool cpuPrvConditionFails(const struct ArmCpu *cpu, uint32_t instr) {
    if ((instr >> 28) == 0x0e) return false;
    return table_conditions[((cpu->flags & 0xf0000000UL) >> 24) | (instr >> 28)];
}

// What an instruction costs from its charge slot (icacheCostSlot): its cost, or 1 when its condition fails.
template <bool strongArm = false>
static FORCE_INLINE uint32_t cpuPrvSlotCharge(const struct ArmCpu *cpu, uint32_t slot) {
    const uint32_t cond = slot >> 8;
    const uint32_t charge = likely(cond == 14) || !table_conditions[((cpu->flags & 0xf0000000UL) >> 24) | cond]
        ? slot & 0xff : 1;
    return (strongArm || cpuModelIsStrongArm(cpu->model)) && cpu->ic->costOn && !cpu->sa1100FullClock
               ? 2 * charge : charge;
}

// Adds the memory charges of the instruction that just ran to the loop's count and to what peripherals see.
static FORCE_INLINE void cpuPrvTakeCharge(struct ArmCpu *cpu, uint32_t &acc, uint32_t &shown) {
    if (unlikely(cpu->jitHint.pending)) {
        acc += cpu->jitHint.pending;
        cpu->jitHint.pending = 0;
        shown = acc;
    }
}

static FORCE_INLINE cost::Region cpuPrvPxaRegion(const struct ArmCpu *cpu, uint32_t pa) {
    return cost::pxaRegion(pa, cpu->model == ArmCpuModel::pxa310);
}

static FORCE_INLINE uint8_t cpuPrvCostInfo(bool c, bool b, bool x, cost::Region region) {
    return uint8_t((c ? 1 : 0) | (b ? 2 : 0) | (x ? 4 : 0) | (unsigned(region) << 4));
}

// The data cache and write buffer charges (CPU_cost.cpp).
CPU_HIDDEN void cpuPrvCostAccess(struct ArmCpu *cpu, uint32_t va, uint8_t info, bool write);
CPU_HIDDEN void cpuPrvArm710CostAccess(struct ArmCpu *cpu, uint32_t va, uint8_t info, bool write);

static FORCE_INLINE void cpuPrvChargeAccess(struct ArmCpu *cpu, uint32_t va, uint8_t info, bool write) {
    if (unlikely(cpu->observer != nullptr)) cpuObserveAccess(cpu, va, info, write);
    else cpuPrvCostAccess(cpu, va, info, write);
}

// A host TLB hit's charge, from the page's info stored when the entry was filled.
template <int size, bool write>
static FORCE_INLINE void cpuPrvCostHostHit(struct ArmCpu *cpu, uint32_t va, uint32_t mva) {
    const uint8_t info = cpu->hostTlbInfo[write][(va >> 12) & (HOST_TLB_SIZE - 1)];
    cpuPrvChargeAccess(cpu, mva, info, write);
    if constexpr (size == 8) cpuPrvChargeAccess(cpu, mva + 4, info, write);
}


static FORCE_INLINE uint32_t cpuPrvClz(uint32_t val) {
    if (!val) return 32;

    if (sizeof(int) == sizeof(uint32_t)) return __builtin_clz(val);

    if (sizeof(long) == sizeof(uint32_t)) return __builtin_clzl(val);

    if (sizeof(long long) == sizeof(uint32_t)) return __builtin_clzll(val);

    ERR("CLZ undefined");
}

static FORCE_INLINE uint32_t cpuPrvROR(uint32_t val, uint_fast8_t ror) {
    return (val >> (ror & 31)) | (val << ((32u - ror) & 31));
}

// Whether cpu is an ARM920T: fixed by an interpreter copy's kind, looked up for ARM_KIND_ANY, which the
// cold paths outside the copies use.
#define ARM_KIND_ANY -1
static FORCE_INLINE bool cpuModelHasSplitCache(ArmCpuModel model);
template <int kind>
static FORCE_INLINE bool cpuPrvArm920(const struct ArmCpu *cpu) {
    if constexpr (kind == ARM_KIND_ANY)
        return cpuModelHasSplitCache(cpu->model);
    else
        return armKindIsArm920(kind);
}

template <int kind>
static FORCE_INLINE bool cpuPrvArm926(const struct ArmCpu* cpu) {
    if constexpr (kind == ARM_KIND_ANY) return cpu->model == ArmCpuModel::arm926ejs;
    else return armKindIsArm926(kind);
}

template <int kind>
static FORCE_INLINE bool cpuPrvArm1136(const ArmCpu* cpu) {
    if constexpr (kind == ARM_KIND_ANY) return cpuModelIsArmV6OrA8(cpu->model);
    return armKindIsArm1136(kind);
}

static FORCE_INLINE bool cpuModelHasSplitCache(ArmCpuModel model) {
    return model == ArmCpuModel::arm920t || cpuModelIsStrongArm(model);
}

static FORCE_INLINE bool cpuModelIsArm710(ArmCpuModel model) {
    return model == ArmCpuModel::arm710t || model == ArmCpuModel::arm7100 || model == ArmCpuModel::arm610;
}

template <int kind>
static FORCE_INLINE bool cpuPrvArmOnly(const ArmCpu* cpu) {
    if constexpr (kind == ARM_KIND_ANY || armKindIsArm710(kind) || armKindIsArm920(kind))
        return cpu->model == ArmCpuModel::arm7100 || cpu->model == ArmCpuModel::arm610 ||
               cpuModelIsStrongArm(cpu->model);
    return false;
}

// Whether cpu uses the ARM710 interpreter.
template <int kind>
static FORCE_INLINE bool cpuPrvArm710(const struct ArmCpu *cpu) {
    if constexpr (kind == ARM_KIND_ANY)
        return cpuModelIsArm710(cpu->model);
    else
        return armKindIsArm710(kind);
}

// Whether the CPU uses ARMv4T decode.
template <int kind>
static FORCE_INLINE bool cpuPrvV4T(const struct ArmCpu *cpu) {
    if constexpr (kind == ARM_KIND_ANY)
        return cpuModelHasSplitCache(cpu->model) || cpuModelIsArm710(cpu->model) || cpu->model == ArmCpuModel::arm925t;
    else
        return armKindIsV4T(kind);
}

// The models with Fast blocks. FCSE and the ARM920T's cache and fetch models stay ARM920T only.
// Whether the ARM920T-family Fast blocks are on (cpuArm920SetJit); never without the JIT.
static FORCE_INLINE bool cpuPrvJitBlocks(const struct ArmCpu *cpu) {
#ifdef FROND_DYNARMIC
    return cpu->jitBlocks;
#else
    (void)cpu;
    return false;
#endif
}

static FORCE_INLINE bool cpuPrvFastBlocksModel(const struct ArmCpu *cpu) {
    return cpu->model == ArmCpuModel::arm920t || cpu->model == ArmCpuModel::sa1100 ||
           cpu->model == ArmCpuModel::arm710t || cpu->model == ArmCpuModel::arm7100;
}

static FORCE_INLINE bool cpuPrvArm610LegacyMode(const ArmCpu* cpu) {
    return cpu->M < 4 && cpu->model == ArmCpuModel::arm610;
}

static FORCE_INLINE uint32_t cpuPrvArm610PcStatus(const ArmCpu* cpu, uint32_t address) {
    return (address & 0x03fffffcu) | cpu->flags | (uint32_t(cpu->I) << 27) |
           (uint32_t(cpu->F) << 26) | cpu->M;
}

template <int kind = ARM_KIND_ANY>
static FORCE_INLINE void cpuPrvSetPC(struct ArmCpu *cpu, uint32_t pc)  // with interworking
{
    if (cpuPrvArm920<kind>(cpu) || cpuPrvArm926<kind>(cpu)) icacheArm920BranchInline(cpu->ic);
    const bool wasT = cpu->T;

    const bool armOnly = cpuPrvArmOnly<kind>(cpu);
    if constexpr (kind == ARM_KIND_ANY || armKindIsArm710(kind)) {
        if (unlikely(cpuPrvArm610LegacyMode(cpu))) pc &= 0x03fffffcu;
    }
    cpu->regs[REG_NO_PC] = pc & ((armOnly || (cpuPrvArm1136<kind>(cpu) && !(pc & 1))) ? ~3u : ~1u);
    cpu->T = !armOnly && (pc & 1);

    if (cpu->T != wasT) cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);
}

template <bool wasT>
static FORCE_INLINE uint32_t cpuPrvGetReg(struct ArmCpu *cpu, uint_fast8_t reg) {
    uint32_t ret;

    ret = cpu->regs[reg];
    if (reg == REG_NO_PC) ret += wasT ? 2 : 4;

    return ret;
}

template <bool wasT, bool pc>
static FORCE_INLINE uint32_t cpuPrvGetReg(struct ArmCpu *cpu, uint_fast8_t reg) {
    if constexpr (pc)
        return cpu->regs[REG_NO_PC] + (wasT ? 2 : 4);
    else
        return cpu->regs[reg];
}

static FORCE_INLINE void cpuPrvSetRegNotPC(struct ArmCpu *cpu, uint_fast8_t reg, uint32_t val) {
    cpu->regs[reg] = val;
}

template <int kind>
static FORCE_INLINE uint32_t cpuPrvLoadedPc(const ArmCpu* cpu, uint32_t value) {
    if constexpr (armKindIsArm926(kind) || armKindIsArm1136(kind))
        if (*cpu->cp15ControlWord & 0x8000)
            return (value & (cpu->T ? ~1u : ~3u)) | uint32_t(cpu->T);
    return value;
}

template <int kind>
static FORCE_INLINE void cpuPrvSetRegK(struct ArmCpu *cpu, uint_fast8_t reg, uint32_t val) {
    if (reg == REG_NO_PC) {
        if (cpuPrvV4T<kind>(cpu)) val = (val & (cpu->T ? ~1u : ~3u)) | uint32_t(cpu->T);
        cpuPrvSetPC<kind>(cpu, val);
    } else
        cpuPrvSetRegNotPC(cpu, reg, val);
}

static FORCE_INLINE void cpuPrvSetReg(struct ArmCpu *cpu, uint_fast8_t reg, uint32_t val) {
    cpuPrvSetRegK<ARM_KIND_ANY>(cpu, reg, val);
}

template <bool pc, int kind = ARM_KIND_ANY>
static FORCE_INLINE void cpuPrvSetReg(struct ArmCpu *cpu, uint_fast8_t reg, uint32_t val) {
    if constexpr (pc) {
        if (cpuPrvV4T<kind>(cpu)) val = (val & (cpu->T ? ~1u : ~3u)) | uint32_t(cpu->T);
        cpuPrvSetPC<kind>(cpu, val);
    } else
        cpuPrvSetRegNotPC(cpu, reg, val);
}

static FORCE_INLINE struct ArmBankedRegs *cpuPrvModeToBankedRegsPtr(struct ArmCpu *cpu,
                                                                    uint_fast8_t mode) {
    switch (mode) {
        case ARM_SR_MODE_USR:
        case ARM_SR_MODE_SYS:
            return &cpu->bank_usr;

        case ARM_SR_MODE_FIQ:
            return &cpu->bank_fiq;

        case ARM_SR_MODE_IRQ:
            return &cpu->bank_irq;

        case ARM_SR_MODE_SVC:
            return &cpu->bank_svc;

        case ARM_SR_MODE_ABT:
            return &cpu->bank_abt;

        case ARM_SR_MODE_UND:
            return &cpu->bank_und;

        default:
            // ARM920T: garbage that writes no real mode, as movs pc in user mode with nothing in SPSR.
            // UNPREDICTABLE, and the mode stays as it is here.
            if (cpu->model == ArmCpuModel::arm920t) return NULL;
            ERR("Invalid mode passed to cpuPrvModeToBankedRegsPtr()");
            return NULL;
    }
}

template <int kind = ARM_KIND_ANY>
static FORCE_INLINE void cpuUpdateSlowPath(struct ArmCpu *cpu) {
    const bool separateMasks = cpuPrvV4T<kind>(cpu) || cpuPrvArm926<kind>(cpu) || cpuPrvArm1136<kind>(cpu) || cpu->separateIrqMask;
    if (separateMasks ? (cpu->waitingFiqs && !cpu->F) || (cpu->waitingIrqs && !cpu->I)
                      : cpu->waitingEventsTotal && !cpu->F) {
        cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_EVENTS);
    } else {
        cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_EVENTS);
    }

    if (cpu->sleeping) {
        cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_SLEEP);
    } else {
        cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_SLEEP);
    }
}

static FORCE_INLINE void cpuPrvSwitchToMode(struct ArmCpu *cpu, uint_fast8_t newMode) {
    struct ArmBankedRegs *saveTo, *getFrom;
    uint_fast8_t i, curMode;
    uint32_t tmp;

    curMode = cpu->M;
    if (curMode == newMode) return;
    const auto currentBank = curMode < 4 && cpu->model == ArmCpuModel::arm610 ? curMode | 0x10 : curMode;
    const auto targetBank = newMode < 4 && cpu->model == ArmCpuModel::arm610 ? newMode | 0x10 : newMode;

    saveTo = cpuPrvModeToBankedRegsPtr(cpu, currentBank);
    getFrom = cpuPrvModeToBankedRegsPtr(cpu, targetBank);
    if (unlikely(!getFrom)) return;

    if ((currentBank == ARM_SR_MODE_FIQ) != (targetBank == ARM_SR_MODE_FIQ)) {  // bank/unbank the fiq regs

        for (i = 0; i < 5; i++) {
            tmp = cpu->extra_regs[i];
            cpu->extra_regs[i] = cpu->regs[i + 8];
            cpu->regs[i + 8] = tmp;
        }
    }

    if (saveTo != getFrom) {
        saveTo->R13 = cpu->regs[REG_NO_SP];
        saveTo->R14 = cpu->regs[REG_NO_LR];
        saveTo->SPSR = cpu->SPSR;

        cpu->regs[REG_NO_SP] = getFrom->R13;
        cpu->regs[REG_NO_LR] = getFrom->R14;
        cpu->SPSR = getFrom->SPSR;
    }
    // User and system share a bank, but still change mode and privilege.

    cpu->M = newMode;
    const bool privileged = targetBank != ARM_SR_MODE_USR;
    // Fetches are checked for the mode: the I-cache fast paths check their line again.
    if (privileged != cpu->privileged && cpu->ic) cpu->ic->epoch++;
    cpu->privileged = privileged;
}

template <int kind = ARM_KIND_ANY>
static FORCE_INLINE void cpuPrvSetPSRlo8(struct ArmCpu *cpu, uint_fast8_t val) {
    const bool wasT = cpu->T;

    cpuPrvSwitchToMode(cpu, val & ARM_SR_M);
    cpu->T = (val & ARM_SR_T) && !cpuPrvArmOnly<kind>(cpu);
    cpu->F = !!(val & ARM_SR_F);
    cpu->I = !!(val & ARM_SR_I);

    cpuUpdateSlowPath<kind>(cpu);
    if (cpu->T != wasT) cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);
}

static FORCE_INLINE void cpuPrvSetPSRhi8(struct ArmCpu *cpu, uint32_t val) {
    cpu->flags = val & 0xf0000000UL;
    // ARMv4T has no Q flag; only the ARM710T leaves it out, so the ARM920T stays as it was.
    cpu->Q = !!(val & ARM_SR_Q) && !cpuModelIsArm710(cpu->model) && !cpuModelIsStrongArm(cpu->model) &&
             cpu->model != ArmCpuModel::arm925t;
}

template <int kind = ARM_KIND_ANY>
static FORCE_INLINE void cpuPrvRestoreCpsr(ArmCpu* cpu, uint32_t status) {
    cpuPrvSetPSRlo8<kind>(cpu, status);
    cpuPrvSetPSRhi8(cpu, status);
    if (cpuPrvArm1136<kind>(cpu)) {
        const uint32_t it = cpu->model == ArmCpuModel::cortexA8 ? 0x0600fc00u : 0;
        cpu->armv6Status = status & (ARM_SR_GE | ARM_SR_E | ARM_SR_A | it);
    }
}

static FORCE_INLINE uint32_t cpuPrvMaterializeCPSR(struct ArmCpu *cpu) {
    uint32_t ret = cpu->flags;

    if (cpu->Q) ret |= ARM_SR_Q;
    if (cpu->T) ret |= ARM_SR_T;
    if (cpu->I) ret |= ARM_SR_I;
    if (cpu->F) ret |= ARM_SR_F;
    ret |= cpu->M | cpu->armv6Status;

    return ret;
}

#define cpuSetReg _DO_NOT_USE_cpuSetReg_IN_CPU_C_

template <int kind = ARM_KIND_ANY>
static void cpuPrvException(struct ArmCpu *cpu, uint32_t vector_pc, uint32_t lr,
                            uint_fast8_t newLowBits)  // enters arm mode
{
    ++cpu->exceptionSequence;
    if (cpu->model == ArmCpuModel::cortexA8) cpu->a8Timing.write = 0;
    if (cpuPrvArm920<kind>(cpu) || cpuPrvArm926<kind>(cpu)) icacheArm920BranchInline(cpu->ic);
    if (cpu->nativeCallDepth && ((newLowBits & 0x1f) == ARM_SR_MODE_ABT ||
                                  (newLowBits & 0x1f) == ARM_SR_MODE_UND))
        cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_NATIVE_FAULT);
    if (cpu->modePace) {
#ifdef TRACE_PACE
        fprintf(stderr, "exception in PACE %#010x %#010x\n", lr,
                cpu->paceOffset + cpu->pacePatch->enterPace);
#endif

        if (!paceSave68kState()) {
            uint32_t addr;
            bool wasWrite;
            uint_fast8_t fsr;

            paceGetMemeryFault(&addr, &wasWrite, &fsr);

            fprintf(stderr,
                    "ignoreing memory fault in PACE during save68kState: %s, addr=%#010x, "
                    "fsr=%#04x\n",
                    wasWrite ? "write" : "read", addr, fsr);
        }

        cpu->modePace = false;
        cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);
    }

    uint32_t spsr = cpuPrvMaterializeCPSR(cpu);

    // ARM DDI0100I A2.6: only Reset and FIQ force F; other exceptions preserve it. Only on the
    // ARM920T and ARM710T, so the other cores' timing and results stay as they were.
    uint32_t entry = newLowBits;
    if (cpuPrvV4T<kind>(cpu) || cpuPrvArm926<kind>(cpu) || cpuPrvArm1136<kind>(cpu))
        entry |= spsr & ARM_SR_F;
    if (cpu->model == ArmCpuModel::cortexA8 && (*cpu->cp15ControlWord & (1u << 30)))
        entry |= ARM_SR_T;
    cpuPrvSetPSRlo8<kind>(cpu, entry);
    if (cpuPrvArm1136<kind>(cpu)) {
        cpu->armv6ExclusiveSize = 0;
        cpu->armv6Status &= ARM_SR_GE | ARM_SR_A;
        if (*cpu->cp15ControlWord & (1u << 25)) cpu->armv6Status |= ARM_SR_E;
        const unsigned mode = newLowBits & ARM_SR_M;
        if (mode == ARM_SR_MODE_ABT || mode == ARM_SR_MODE_IRQ || mode == ARM_SR_MODE_FIQ)
            cpu->armv6Status |= ARM_SR_A;
    }
    cpu->SPSR = spsr;
    cpu->regs[REG_NO_LR] = lr;
    cpu->regs[REG_NO_PC] = vector_pc;
}

// FCSE moves a VA below 32 MB to VA | PID, the MVA the caches, TLB and FAR use.
static FORCE_INLINE uint32_t cpuPrvMva(const struct ArmCpu *cpu, uint32_t va) {
    return va < 0x02000000u ? va | cpu->pid : va;
}

static FORCE_INLINE uint32_t cpuPrvXscaleMva(const ArmCpu *cpu, uint32_t va) {
    return cpu->xscale ? cpuPrvMva(cpu, va) : va;
}

// The MVA and page info (cpuPrvCostInfo) of a peephole's access for cpuPrvCostAccess, or false where it faults.
static FORCE_INLINE bool cpuPrvPeepholeCostInfo(struct ArmCpu *cpu, uint32_t va, bool store, uint32_t *mva,
                                                uint8_t *info) {
    *mva = cpuPrvXscaleMva(cpu, va);
    const MMUTranslateResult r = store ? mmuTranslateCached<true, true>(cpu->memorySystem.mmu, *mva, cpu->privileged)
                                       : mmuTranslateCached<false, true>(cpu->memorySystem.mmu, *mva, cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    *info = cpuPrvCostInfo(MMU_TRANSLATE_RESULT_CACHEABLE(r), MMU_TRANSLATE_RESULT_BUFFERABLE(r),
                           MMU_TRANSLATE_RESULT_XSCALE_X(r), cpuPrvPxaRegion(cpu, MMU_TRANSLATE_RESULT_PA(r)));
    return true;
}

// A memcpy peephole's block loop (peephole.h, words from PEEPHOLE_MEMCPY_LOOP): the same charges and cache state as
// running it access by access, for every pass but the last. regs are the routine's r0-r15 at the loop's head, with
// r2 the bytes left after the pass; they move on by the passes taken. False turns it off, for tests.
CPU_HIDDEN void cpuPrvCostCopyLoop(struct ArmCpu *cpu, const uint32_t *words, uint32_t *regs);
CPU_HIDDEN extern bool cpuPrvCopyLoopOn;

static FORCE_INLINE bool cpuPrvHasFcse(const ArmCpu *cpu) {
    return cpu->xscale || cpuModelHasSplitCache(cpu->model) || cpu->model == ArmCpuModel::arm926ejs ||
           cpu->model == ArmCpuModel::arm1136jfs;
}

// input addr is VA not MVA
template <int kind = ARM_KIND_ANY>
static void cpuPrvHandleMemErr(struct ArmCpu *cpu, uint32_t addr, bool write, bool instrFetch,
                               uint_fast8_t fsr) {
    // A lean access that stops the lean run takes no abort: the guarded step runs the instruction again.
    if (unlikely(cpu->leanExit)) return;
    if ((cpuPrvArm920<kind>(cpu) || cpuPrvArm926<kind>(cpu)) &&
        cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->guard.active) {
        // An unmodelled cache/buffer target is a diagnostic trap, with FSR/FAR retained.
        ++cpu->undefinedCount;
        cpu->undefinedPc = cpu->curInstrPC;
        cpu->undefinedInstr = 0;
        if (cpu->undefinedHook) cpu->undefinedHook(cpu->undefinedHookContext, cpu->curInstrPC, 0);
        cpuPrvException<kind>(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_UND, cpu->curInstrPC + (cpu->T ? 2 : 4),
                        ARM_SR_MODE_UND | ARM_SR_I);
        return;
    }
    if (cpuPrvArm920<kind>(cpu) || cpuPrvArm926<kind>(cpu)) addr = cpuPrvMva(cpu, addr);
    else addr = cpuPrvXscaleMva(cpu, addr);

    // The ARM710T keeps FSR and FAR for data aborts only.
    if (cpu->memorySystemKind == ARM_MEMORY_SYSTEM_MMU &&
        !(instrFetch && (cpuPrvV4T<kind>(cpu) || cpuPrvArm926<kind>(cpu) || cpuPrvArm1136<kind>(cpu)))) {
        cp15MMUSetFaultStatus(cpu->cp15.cp15mmu, addr, fsr, write);
    } else if (instrFetch && ((cpuPrvArm920<kind>(cpu) && !cpuModelIsStrongArm(cpu->model)) ||
                              cpuPrvArm926<kind>(cpu) || cpuPrvArm1136<kind>(cpu))) {
        // The ARM920T keeps a prefetch abort's status in its own FSR and leaves FSR and FAR as they were.
        cp15MMUSetInstructionFaultStatus(cpu->cp15.cp15mmu, addr, fsr);
    }

    if (instrFetch) {
        // handle prefetch abort (LR is addr of aborted instr + 4)
        cpuPrvException<kind>(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_P_ABT, cpu->curInstrPC + 4,
                        ARM_SR_MODE_ABT | ARM_SR_I);
    } else {
        // handle data abort (LR is addr of aborted instr + 8)
        cpuPrvException<kind>(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_D_ABT, cpu->curInstrPC + 8,
                        ARM_SR_MODE_ABT | ARM_SR_I);
    }
}

template <bool wasT>
static FORCE_INLINE uint32_t cpuPrvArmAdrMode_1(struct ArmCpu *cpu, uint32_t instr,
                                                bool *carryOutP, uint32_t pcExtra = 0) {
    uint_fast8_t v, a;
    bool co = cpu->flags & ARM_SR_C;  // be default carry out = C flag
    uint32_t ret;
    struct ImmShift *shift;

    if (instr & 0x02000000UL) {  // immed

        v = (instr >> 7) & 0x1E;
        ret = cpuPrvROR(instr & 0xFF, v);
        if (v) co = !!(ret & 0x80000000UL);
    } else if ((instr & 0x00000FF0UL) == 0) {  // Rm, LSL #0: Rm as it is, carry unchanged
        ret = cpuPrvGetReg<wasT>(cpu, instr & 0x0F);
        if constexpr (!wasT) {
            if ((instr & 15) == REG_NO_PC && unlikely(cpuPrvArm610LegacyMode(cpu)))
                ret = cpuPrvArm610PcStatus(cpu, ret);
        }
    } else {
        v = (instr >> 5) & 3;                         // get shift type
        ret = cpuPrvGetReg<wasT>(cpu, instr & 0x0F);  // get Rm

        if (instr & 0x00000010UL) {
            if ((instr & 0x0F) == REG_NO_PC) ret += pcExtra;  // ARM710T: PC reads +12 with a register shift
            a = cpuPrvGetRegNotPC(cpu, (instr >> 8) & 0x0F);
            shift = table_immShiftReg + ((v << 8) | (a & 0xff));

        } else {
            a = (instr >> 7) & 0x1F;
            shift = table_immShiftImm + ((v << 5) | a);
        }

        if constexpr (!wasT) {
            if ((instr & 15) == REG_NO_PC && unlikely(cpuPrvArm610LegacyMode(cpu)))
                ret = cpuPrvArm610PcStatus(cpu, ret);
        }

        switch (shift->type) {  // perform shifts
            case shiftTypeNoop:
                break;

            case shiftTypeLSL:  // LSL
                co = ret & shift->coBit;
                ret <<= shift->shift;
                break;

            case shiftTypeLSR:  // LSR
                co = ret & shift->coBit;
                ret >>= shift->shift;
                break;

            case shiftTypeASR:  // ASR
                co = ret & shift->coBit;
                ret = (int32_t)ret >> shift->shift;
                break;

            case shiftTypeROR:  // ROR
                co = ret & shift->coBit;
                ret = cpuPrvROR(ret, shift->shift);
                break;

            case shiftTypeZero:
                co = ret & shift->coBit;
                ret = 0;
                break;

            case shiftTypeRRX:
                a = co;
                co = ret & 1;
                ret = ret >> 1;
                if (a) ret |= 0x80000000UL;
                break;
        }
    }

    *carryOutP = co;
    return ret;
}

/*
idea:

addbefore is what to add to add to base reg before addressing, addafter is what to add after. we
ALWAYS do writeback, but if not requested by instr, it will be zero

for [Rx, 5]   baseReg = x addbefore = 5 addafter = -5
for [Rx, 5]!  baseReg = x addBefore = 0 addafter = 0
for [Rx], 5   baseReg = x addBefore = 0 addAfter = 5

t = T bit (LDR vs LDRT)

baseReg is returned in return val along with flags:

ARM_MODE_2_REG	is mask for reg
ARM_MODE_2_WORD	is flag for word access
ARM_MODE_2_LOAD	is flag for load
ARM_MODE_2_INV	is flag for invalid instructions
ARM_MODE_2_T	is flag for T

*/
static uint_fast8_t cpuPrvArmAdrModeDecode_2(uint32_t instr) {
    uint_fast8_t mode = 0;

    if (!(instr & 0x00400000UL)) mode |= ARM_MODE_2_WORD;
    if (instr & 0x00100000UL) mode |= ARM_MODE_2_LOAD;
    if (!(instr & 0x01000000UL)) {
        if (instr & 0x00200000UL) mode |= ARM_MODE_2_T;
    }

    return mode;
}

/*
same comments as for addr mode 2 apply

#define ARM_MODE_3_REG	0x0F	//flag for actual reg number used
#define ARM_MODE_3_TYPE	0x30	//flag for the below 4 types
#define ARM_MODE_3_H	0x00
#define ARM_MODE_3_SH	0x10
#define ARM_MODE_3_SB	0x20
#define ARM_MODE_3_D	0x30
#define ARM_MODE_3_LOAD	0x40
#define ARM_MODE_3_INV	0x80
*/
static uint_fast8_t cpuPrvArmAdrModeDecode_3(uint32_t instr) {
    uint_fast8_t reg = 0;

    reg = (instr >> 16) & 0x0F;

    if (!(instr & 0x00400000UL) && (instr & 0x00000F00UL))
        reg |= ARM_MODE_3_INV;  // bits 8-11 must be 1 always

    switch (((instr >> 5) & 0x3) | ((instr >> 18) & 0x04)) {
        case 0x7:  // S && H && L
            reg |= ARM_MODE_3_SH;
            reg |= ARM_MODE_3_LOAD;
            break;

        case 0x3:  // S && H && !L
            reg |= ARM_MODE_3_D;
            break;

        case 0x6:  // S && !H && L
            reg |= ARM_MODE_3_SB;
            reg |= ARM_MODE_3_LOAD;
            break;

        case 0x2:  // S && !H && !L
            reg |= ARM_MODE_3_D;
            reg |= ARM_MODE_3_LOAD;
            break;

        case 0x5:  // !S && H && L
            reg |= ARM_MODE_3_LOAD;
            break;

        case 0x1:  // !S && H && !L
            break;

        case 0x0:  // !S && !H && !L
            reg |= ARM_MODE_3_INV;
            break;
    }

#ifdef STRICT_CPU
    if ((instr & 0x00000090UL) != 0x00000090UL)
        reg |= ARM_MODE_3_INV;  // bits 4 and 7 must be 1 always

    if (!(instr & 0x01000000UL) && (instr & 0x00200000UL)) {
        if (instr & 0x00200000UL)
            reg |= ARM_MODE_3_INV;  // W must be 0 in this case, else unpredictable (in this case -
                                    // invalid instr)
    }
#endif
    return reg;
}

/*
        #define ARM_MODE_4_REG	0x0F
        #define ARM_MODE_4_INC	0x10	//incr or decr
        #define ARM_MODE_4_BFR	0x20	//after or before
        #define ARM_MODE_4_WBK	0x40	//writeback?
        #define ARM_MODE_4_S	0x80	//S bit set?
*/

static uint_fast8_t cpuPrvArmAdrModeDecode_4(uint32_t instr) {
    uint_fast8_t mode = 0;

    if (instr & 0x00200000UL) mode |= ARM_MODE_4_WBK;
    if (instr & 0x00800000UL) mode |= ARM_MODE_4_INC;
    if (instr & 0x01000000UL) mode |= ARM_MODE_4_BFR;

    return mode;
}

/*
#define ARM_MODE_5_REG		0x0F
#define ARM_MODE_5_IS_OPTION	0x10	//is value option (as opposed to offset)
#define ARM_MODE_5_RR		0x20	//MCRR or MRCC instrs
*/
static FORCE_INLINE uint_fast8_t cpuPrvArmAdrMode_5(struct ArmCpu *cpu, uint32_t instr,
                                                    uint32_t *addBeforeP, uint32_t *addAfterP,
                                                    uint8_t *optionValP) {
    uint_fast8_t reg;
    uint32_t val;

    val = instr & 0xFF;
    reg = (instr >> 16) & 0x0F;

    *addBeforeP = 0;
    *addAfterP = 0;
    *optionValP = 0;

    if (!(instr & 0x01000000UL)) {  // unindexed or postindexed

        if (instr & 0x00200000UL)  // postindexed
            *addAfterP = val;
        else {  // unindexed
            if (!(instr & 0x00800000UL))
                reg |= ARM_MODE_5_RR;  // U must be 1 for unindexed, else it is MCRR/MRCC
            *optionValP = val;
        }
    } else {  // offset or preindexed

        *addBeforeP = val;

        if (instr & 0x00200000UL)  // preindexed
            *addAfterP = val;
    }

    if (!(reg & ARM_MODE_5_IS_OPTION)) {
        if (!(instr & 0x00800000UL)) {
            *addBeforeP = -*addBeforeP;
            *addAfterP = -*addAfterP;
        }
    }
    return reg;
}

template <bool spsr, int kind = ARM_KIND_ANY>
static FORCE_INLINE void cpuPrvSetPSR(struct ArmCpu *cpu, uint_fast8_t mask, uint32_t val) {
    if (cpuPrvArm1136<kind>(cpu)) {
        if constexpr (spsr) {
            const uint32_t bytes = ((mask & 1) ? 0xffu : 0) | ((mask & 2) ? 0xff00u : 0) |
                                   ((mask & 4) ? 0xff0000u : 0) | ((mask & 8) ? 0xff000000u : 0);
            if (cpu->M != ARM_SR_MODE_SYS && cpu->privileged)
                cpu->SPSR = (cpu->SPSR & ~bytes) | (val & bytes);
        } else {
            if (mask & 4) cpu->armv6Status = (cpu->armv6Status & ~ARM_SR_GE) | (val & ARM_SR_GE);
            if (cpu->privileged && (mask & 2))
                cpu->armv6Status = (cpu->armv6Status & ~(ARM_SR_E | ARM_SR_A)) | (val & (ARM_SR_E | ARM_SR_A));
            if (cpu->privileged && (mask & 1))
                cpuPrvSetPSRlo8<kind>(cpu, (val & ~ARM_SR_T) | (cpu->T ? ARM_SR_T : 0));
            if (mask & 8) cpuPrvSetPSRhi8(cpu, val);
        }
        return;
    }
    if constexpr (spsr)  // setting SPSR in sys or usr mode is no harm since they arent used, so
                         // just do it without any checks
        cpu->SPSR = val;
    else {
        if (cpu->privileged && (mask & 1)) cpuPrvSetPSRlo8<kind>(cpu, val);

        if (mask & 8) cpuPrvSetPSRhi8(cpu, val);
    }
}

static FORCE_INLINE bool cpuPrvSignedAdditionOverflows(int32_t a, int32_t b, int32_t sum) {
    int32_t c;

    return __builtin_add_overflow_i32(a, b, &c);
}

static FORCE_INLINE bool cpuPrvSignedSubtractionOverflows(int32_t a, int32_t b,
                                                          int32_t diff)  // diff = a - b
{
    int32_t c;

    return __builtin_sub_overflow_i32(a, b, &c);
}

static FORCE_INLINE int32_t cpuPrvMedia_signedSaturate32(int32_t sign) {
    return (sign < 0) ? -0x80000000L : 0x7fffffffl;
}

// The read half of ramAccessInline, for RAM and ROM (which reads the same way).
template <int size>
static FORCE_INLINE void cpuPrvHostRead(const uint8_t *addr, void *bufP) {
    switch (size) {
        case 1:
            *(uint8_t *)bufP = *addr;
            break;
        case 2:
            *(uint16_t *)bufP = le16toh(*((const uint16_t *)addr));
            break;
        case 4:
            *(uint32_t *)bufP = le32toh(*((const uint32_t *)addr));
            break;
        case 8:
            ((uint64_t *)bufP)[0] = le64toh(*((const uint64_t *)addr));
            break;
    }
}

// After an access that went through the MMU to primary RAM or ROM, cache the page's
// host address. Only for pages the MMU TLB holds now, so a hit gives what
// mmuTranslateCached would. Writes are RAM only. Both are keyed by privilege, since the
// permission check passed for that privilege and the current domains, S and R.
template <bool write>
static __attribute__((noinline)) void cpuPrvHostTlbFill(struct ArmCpu *cpu, uint32_t va, uint32_t pa,
                                            bool privileged, uint8_t info) {
    const struct ArmMmu *mmu = cpu->memorySystem.mmu;
    if (mmu->transTablPA != MMU_DISABLED_TTP) {
        if (mmu->tlb[cpuPrvXscaleMva(cpu, va) >> 12].gen != mmu->gen) return;
    } else if (mmu->staleOn) {
        return;  // the stale D-cache window: every access goes through mmuStaleTranslate
    }
    struct ArmMem *mem = cpu->mem;
    struct HostTlb &hostTlb = mem->hostTlb;
    const uint32_t vpage = va & ~0xfffu, ppage = pa & ~0xfffu;
    const auto holds = [&](const struct ArmMemRegion &r) {
        return r.ub && r.pa <= ppage && uint64_t(ppage) + 0x1000 <= r.ub;
    };
    const struct ArmMemRegion &ram = mem->regions[REGION_RAM];
    const struct ArmMemRegion &rom = mem->regions[REGION_ROM];
    if constexpr (write) {
        if (!holds(ram)) return;
        hostTlb.ram = (struct ArmRam *)ram.uD;
        hostTlb.write[(va >> 12) & (HOST_TLB_SIZE - 1)] = {
            hostTlbKey(hostTlb.gen, va, privileged), uintptr_t(uint32_t(ppage - vpage))};
        cpu->hostTlbInfo[1][(va >> 12) & (HOST_TLB_SIZE - 1)] = info;
    } else {
        uint8_t *host;
        if (holds(ram)) {
            const struct ArmRam *r = (const struct ArmRam *)ram.uD;
            host = (uint8_t *)r->buf.buffer + (ppage - r->adr);
        } else if (holds(rom)) {
            host = (uint8_t *)romResolveAddress((struct ArmRom *)rom.uD, ppage, 0x1000);
            if (!host) return;
        } else {
            return;
        }
        hostTlb.read[(va >> 12) & (HOST_TLB_SIZE - 1)] = {hostTlbKey(hostTlb.gen, va, privileged),
                                                          uintptr_t(host) - vpage};
        cpu->hostTlbInfo[0][(va >> 12) & (HOST_TLB_SIZE - 1)] = info;
    }
}

#ifdef FROND_DYNARMIC
// The Fast engine's fill after an access through the MMU: RAM and ROM pages go to the host
// TLB as above, and a page of a device region to the device page table, under the same
// rules (the MMU TLB holds the page now, keyed by gen and privilege), with the region the
// access went to. Regions don't overlap, so an address inside it reaches that handler.
template <bool write>
static __attribute__((noinline)) void cpuPrvJitFill(struct ArmCpu *cpu, uint32_t va, uint32_t pa,
                                                   bool privileged, uint8_t info) {
    const struct ArmMmu *mmu = cpu->memorySystem.mmu;
    if (mmu->transTablPA != MMU_DISABLED_TTP) {
        if (mmu->tlb[cpuPrvXscaleMva(cpu, va) >> 12].gen != mmu->gen) return;
    } else if (mmu->staleOn) {
        return;
    }
    struct ArmMem *mem = cpu->mem;
    const uint32_t ppage = pa & ~0xfffu;
    const auto meets = [&](const struct ArmMemRegion &r) {
        return r.ub && r.pa < uint64_t(ppage) + 0x1000 && ppage < r.ub;
    };
    if (meets(mem->regions[REGION_RAM]) || meets(mem->regions[REGION_ROM])) {
        cpuPrvHostTlbFill<write>(cpu, va, pa, privileged, info);
        return;
    }
    for (unsigned i = REGION_BASE; i < NUM_MEM_REGIONS; i++) {
        const struct ArmMemRegion &r = mem->regions[i];
        if (!r.ub || r.pa > pa || r.ub <= pa) continue;
        struct HostTlb &t = mem->hostTlb;
        struct HostTlbIoEntry &e = (write ? t.ioWrite : t.ioRead)[hostTlbIoIndex(va)];
        e.key = hostTlbKey(t.gen, va, privileged);
        e.delta = pa - va;
        e.pa = r.pa;
        e.ub = r.ub;
        e.info = info;
        e.aF = r.aF;
        e.uD = r.uD;
        return;
    }
}
#endif

// ARM920T Fast data accesses, only inside cpuArm920RunLean. The host TLB arrays hold host page addresses
// (host - va) for reads and writes alike, filled only for pages the lean page callback calls plain and the
// MMU TLB holds now, keyed by privilege; mem->hostTlb.gen moves on every TLB, domain, S, R, TTB and
// control change. Anything else sets leanExit, so the guarded step runs the instruction again.
// The lean loop's current instruction has a single data access, a store: ARM STR, STRB, STRH, Thumb STR,
// STRB, STRH in all their forms. In Thumb, leanInstr holds the table_thumb2arm translation where there is one
// (always above 0xffff, as its condition is AL) and the Thumb halfword where there isn't.
static bool cpuPrvLeanSingleStore(const struct ArmCpu *cpu) {
    const uint32_t i = cpu->leanInstr;
    if (cpu->T && i <= 0xffff) {
        const uint32_t top = i & 0xf800;
        return top == 0x6000 || top == 0x7000 || top == 0x8000 || top == 0x9000 ||
               (i & 0xfe00) == 0x5000 || (i & 0xfe00) == 0x5200 || (i & 0xfe00) == 0x5400;
    }
    return (i & 0x0c100000) == 0x04000000 || (i & 0x0e1000f0) == 0x000000b0;
}

// The lean loop's current instruction has a single data access, a load: ARM LDR, LDRB, LDRH, LDRSB, LDRSH,
// Thumb LDR, LDRB, LDRH, LDRSB, LDRSH in all their forms, translated or not.
static bool cpuPrvLeanSingleLoad(const struct ArmCpu *cpu) {
    const uint32_t i = cpu->leanInstr;
    if (cpu->T && i <= 0xffff) {
        const uint32_t top = i & 0xf800;
        const uint32_t reg = i & 0xfe00;
        return top == 0x6800 || top == 0x4800 || top == 0x9800 || top == 0x7800 || top == 0x8800 ||
               reg == 0x5800 || reg == 0x5600 || reg == 0x5a00 || reg == 0x5c00 || reg == 0x5e00;
    }
    return (i & 0x0c100000) == 0x04100000 || ((i & 0x0e100090) == 0x00100090 && (i & 0x60));
}

// The address the code maps and the JIT use for RAM at pa: its first copy where the RAM repeats.
static inline uint32_t cpuPrvArm920FoldPa(const ArmCpu *cpu, uint32_t pa) {
    if (cpu->mirrorSize && pa >= cpu->mirrorBase && pa < cpu->mirrorEnd) {
        const uint32_t offset = pa - cpu->mirrorBase;
        const uint32_t bank = cpu->mirrorBankSpan ? offset & ~(cpu->mirrorBankSpan - 1) : 0;
        return cpu->mirrorBase + bank + (offset & (cpu->mirrorSize - 1));
    }
    return pa;
}

#ifdef FROND_DYNARMIC
// The store word mask of the page at pa (folded) worked out again from both code maps, where its group has masks.
static void cpuPrvStoreWordsOf(const ArmCpu *cpu, uint32_t pa, uint64_t *m) {
    const Arm920CodeMap *const j = cpu->jitCode;
    const uint32_t at = ((pa >> 12) & 63) * 16;
    const uint64_t *const w = j->page(pa) ? j->words[pa >> 18] : nullptr;
    for (unsigned i = 0; i < 16; i++) m[i] = w ? w[at + i] : 0;
    const Arm920CodeMap *const l = cpu->leanCode;
    if (!l || !l->page(pa)) return;
    for (uint64_t lines = l->lines[pa >> 18][(pa >> 12) & 63]; lines; lines &= lines - 1) {
        const unsigned line = unsigned(__builtin_ctzll(lines));
        m[line >> 2] |= uint64_t(0xffff) << ((line & 3) * 16);
    }
}

static void cpuPrvSubpagedSync(const ArmCpu *cpu, Arm920CodeMap::Subpaged &s) {
    cpuPrvStoreWordsOf(cpu, s.pa, s.mask);
    for (uint32_t q = 0; q < 4; q++)
        if (!(s.allowed & (1u << q))) for (uint32_t i = 0; i < 4; i++) s.mask[q * 4 + i] = ~uint64_t(0);
}

static void cpuPrvStoreWordsSync(ArmCpu *cpu, uint32_t pa) {
    Arm920CodeMap *const j = cpu->jitCode;
    if (!j) return;
    for (auto &s : j->subpaged)
        if ((s->pa ^ pa) < 0x1000) cpuPrvSubpagedSync(cpu, *s);
    if (!j->store[pa >> 18]) return;
    cpuPrvStoreWordsOf(cpu, pa, j->store[pa >> 18] + ((pa >> 12) & 63) * 16);
}

// The same for every page of the groups in list.
static void cpuPrvStoreWordsSyncGroups(ArmCpu *cpu, const std::vector<uint16_t> &list) {
    for (uint16_t g : list)
        for (uint32_t p = 0; p < 64; p++) cpuPrvStoreWordsSync(cpu, (uint32_t(g) << 18) | (p << 12));
}

// A word newly marked in the JIT's map at pa (folded).
static void cpuPrvStoreWordsNote(ArmCpu *cpu, uint32_t pa) {
    if (uint64_t *m = cpu->jitCode->store[pa >> 18]) m[((pa >> 12) & 63) * 16 + ((pa >> 8) & 15)] |= uint64_t(1) << ((pa >> 2) & 63);
    for (auto &s : cpu->jitCode->subpaged)
        if ((s->pa ^ pa) < 0x1000) s->mask[(pa >> 8) & 15] |= uint64_t(1) << ((pa >> 2) & 63);
}
#endif

// Empties a code map (CPU.cpp).
CPU_HIDDEN void cpuPrvCodeMapClear(ArmCpu *cpu, Arm920CodeMap *map);

// A store to [pa, pa + size), inside one page. Translated code is dropped by block: those whose code the
// store overlaps, in the virtual pages translated from pa. Decoded code isn't tied to the physical pages
// it came from, so a store to any of its lines drops it all. A store to other lines of those pages drops
// nothing.
// data: the bytes being stored, before the page holds them (null if it already does or they aren't known).
static void cpuPrvArm920Stored(ArmCpu *cpu, uint32_t pa, uint32_t size, const void *data = nullptr) {
    pa = cpuPrvArm920FoldPa(cpu, pa);
#ifdef FROND_DYNARMIC
    // The word marks stay until jitRun works them out again from the blocks left.
    if (cpu->jitCode && unlikely(cpu->jitCode->page(pa)) && cpu->jitCode->hitWords(pa, size))
        jitCodeWrittenPa(cpu->jit, pa, size, data);
#endif
    if (!cpu->leanCode || likely(!cpu->leanCode->page(pa)) || !cpu->leanCode->hit(pa, size)) return;
    cpuPrvCodeMapClear(cpu, cpu->leanCode);
    icacheArm920DropDecoded(cpu->ic);
    ++cpu->leanCodeDrops;
}

// Whether a store to the page at pa has to come through cpuPrvArm920Stored (it holds code).
static bool cpuPrvArm920CodePage(const ArmCpu *cpu, uint32_t pa) {
    pa = cpuPrvArm920FoldPa(cpu, pa);
#ifdef FROND_DYNARMIC
    if (cpu->jitCode && cpu->jitCode->page(pa)) return true;
#endif
    return cpu->leanCode && cpu->leanCode->page(pa);
}

#ifdef FROND_DYNARMIC
// The cycles of the blocks this JIT run has finished that the board hasn't charged yet.
static uint32_t cpuPrvJitRanUncharged(const ArmCpu *cpu) {
    const uint32_t ran = jitRanNow(cpu->jit);
    return ran > cpu->jitCharged ? ran - cpu->jitCharged : 0;
}
#endif

// StrongARM late charges: a data access for the model (cpuSa1100SetLate), info the page's C | B << 1.
static __attribute__((noinline)) void cpuPrvSaLateData(struct ArmCpu *cpu, uint32_t va, uint8_t info, bool write) {
    // In a lean run the access is inside the instruction, after its issue clocks, as the step's.
    const uint64_t now = cpuSa1100LateNow(cpu) + (cpu->leanRun && !cpu->leanJit ? cpu->leanCharge : 0);
    cpuSa1100LateAccess(cpu, cpuPrvMva(cpu, va), write, info & 1, info & 2, now);
}

static FORCE_INLINE uint8_t cpuPrvSaLateInfo(MMUTranslateResult r) {
    return (MMU_TRANSLATE_RESULT_CACHEABLE(r) ? 1 : 0) | (MMU_TRANSLATE_RESULT_BUFFERABLE(r) ? 2 : 0);
}

// The same after a translation, which goes to the model first (cpuSa1100LateMap).
static __attribute__((noinline)) void cpuPrvSaLateDataAt(struct ArmCpu *cpu, uint32_t va, MMUTranslateResult r,
                                                         bool write) {
    cpuSa1100LateMap(cpu, cpuPrvMva(cpu, va), MMU_TRANSLATE_RESULT_PA(r));
    cpuPrvSaLateData(cpu, va, cpuPrvSaLateInfo(r), write);
}

static bool cpuPrvLeanWholePage(struct ArmCpu *cpu, uint32_t va, uint32_t mva, bool privileged, bool write) {
    const uint64_t key = (va & ~0xfffu) | (privileged ? 2u : 0u) | (write ? 1u : 0u) |
                         (uint64_t(cpu->mem->hostTlb.gen) << 32);
    if (cpu->leanWholeRefused == key) return false;
    if (mmuPageWhollyAllowed(cpu->memorySystem.mmu, mva, privileged, write)) return true;
    cpu->leanWholeRefused = key;
    return false;
}

template <int size, bool write>
static __attribute__((noinline)) bool cpuPrvLeanMemOpSlow(struct ArmCpu *cpu, void *buf, uint32_t va,
                                                         bool privileged) {
    if (va & (size - 1)) {
        cpu->leanExit = true;
        return false;
    }
    struct ArmMmu *mmu = cpu->memorySystem.mmu;
    // The FCSE: the MMU sees the MVA. The host TLB stays keyed by VA, as cpuSetPid flushes it on a PID change.
    const uint32_t mva = cpuPrvMva(cpu, va);
    const MMUTranslateResult r = mmuTranslateCached<write, false, write>(mmu, mva, privileged);
    bool counted = false;
    uint8_t *page = MMU_TRANSLATE_RESULT_OK(r) && cpu->leanPage
                        ? cpu->leanPage(cpu->leanContext, MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu, write, &counted)
                        : nullptr;
    if (!page) {
        // Only where the step's D-cache model would bypass: a cacheable or bufferable access stops there.
        const bool cached = ((cp15MMUArm920Control(cpu->cp15.cp15mmu) & 4) && MMU_TRANSLATE_RESULT_CACHEABLE(r)) ||
                            MMU_TRANSLATE_RESULT_BUFFERABLE(r);
        if constexpr (!write) {
            uint32_t value, cost = 0;
            // Fast blocks answer reads the same way, with ran the cycles of the blocks the run has finished (its
            // time is charged at its end). An access there that a later one in the same instruction leaves to the
            // step is taken again by the step, which changes nothing for the reads and writes these callbacks answer.
            uint32_t ran = cpu->leanDone, charge = cpu->leanCharge;
#ifdef FROND_DYNARMIC
            if (cpu->leanJit) ran = cpuPrvJitRanUncharged(cpu), charge = 1;
#endif
            const uint32_t left = ran + charge < cpu->leanBudget ? cpu->leanBudget - ran - charge : 0;
            if (size <= 4 && MMU_TRANSLATE_RESULT_OK(r) && !cached && cpu->leanRead &&
                cpu->leanRead(cpu->leanContext, MMU_TRANSLATE_RESULT_PA(r), size,
                              cpu->leanJit ? std::exchange(cpu->jitAccessPc, 0) : cpu->curInstrPC, ran, left,
                              cpu->leanJit || cpuPrvLeanSingleLoad(cpu), &value, &cost)) {
                memcpy(buf, &value, size);
                cpu->leanBudget -= cost;
                ++cpu->leanBus;
                if (unlikely(cpu->saLate)) cpuPrvSaLateDataAt(cpu, va, r, false);
                return true;
            }
        } else if (size <= 4 && MMU_TRANSLATE_RESULT_OK(r) && !cached && cpu->leanWrite &&
                   (cpu->leanJit || cpuPrvLeanSingleStore(cpu))) {
            uint32_t value = 0, cost = 0;
            memcpy(&value, buf, size);
            // ran as for reads: in Fast blocks the cycles of the blocks the run has finished.
            uint32_t ran = cpu->leanDone, charge = cpu->leanCharge;
#ifdef FROND_DYNARMIC
            const uint32_t gen = cpu->mem->hostTlb.gen;
            if (cpu->leanJit) ran = cpuPrvJitRanUncharged(cpu), charge = 1;
#endif
            const uint32_t left = ran + charge < cpu->leanBudget ? cpu->leanBudget - ran - charge : 0;
            if (cpu->leanWrite(cpu->leanContext, MMU_TRANSLATE_RESULT_PA(r), size, value, ran, left, &cost)) {
                cpu->leanBudget -= cost;
                ++cpu->leanBus;
                if (unlikely(cpu->saLate)) cpuPrvSaLateDataAt(cpu, va, r, true);
#ifdef FROND_DYNARMIC
                // The next stores to this page from generated code skip the translation (cpuJitLeanDeviceWrite),
                // while the MMU TLB entry it came from holds.
                if (cpu->leanJit &&
                    (mmu->transTablPA == MMU_DISABLED_TTP || mmu->tlb[mva >> 12].gen == mmu->gen)) {
                    auto &e = cpu->mem->hostTlb.leanDeviceWrite[(va >> 12) & 15];
                    e.key = hostTlbKey(gen, va, privileged);
                    e.pa = (MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu) | 1;
                }
#endif
                return true;
            }
        }
        cpu->leanExit = true;
        return false;
    }
    // A page holding code keeps no write entry, so each store to it is checked against the code's lines.
    bool codePage = false;
    if constexpr (write) {
        cpuPrvArm920Stored(cpu, MMU_TRANSLATE_RESULT_PA(r), size, buf);
        codePage = cpuPrvArm920CodePage(cpu, MMU_TRANSLATE_RESULT_PA(r));
    }
    uint8_t *host = page + (MMU_TRANSLATE_RESULT_PA(r) & 0xfffu);
    if constexpr (write) memcpy(host, buf, size); else memcpy(buf, host, size);
    cpu->leanBus += counted;
    if (unlikely(cpu->saLate)) cpuPrvSaLateDataAt(cpu, va, r, write);
    // Bit 0 of the addend marks a counted page; host pages are at least 2-byte aligned. A page the TLB
    // doesn't hold, as its 1 KB subpages have different APs (WinCE's KData page), is filled too when the
    // access is allowed on all of it; the host TLB is flushed with every TLB flush, TTB and domain change.
    if ((mmu->transTablPA == MMU_DISABLED_TTP || mmu->tlb[mva >> 12].gen == mmu->gen ||
         cpuPrvLeanWholePage(cpu, va, mva, privileged, write)) &&
        !(uintptr_t(page) & 1)) {
        struct HostTlb &t = cpu->mem->hostTlb;
        if (!codePage) {
            struct HostTlbEntry &e = (write ? t.write : t.read)[(va >> 12) & (HOST_TLB_SIZE - 1)];
            e.key = hostTlbKey(t.gen, va, privileged);
            e.addend = (uintptr_t(page) - (va & ~0xfffu)) | uintptr_t(counted);
            if (cpu->saLate) {
                const auto slot = (va >> 12) & (HOST_TLB_SIZE - 1);
                cpu->hostTlbInfo[write][slot] = cpuPrvSaLateInfo(r);
                cpu->saHostTlbPa[write][slot] = MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu;
            }
        }
#ifdef FROND_DYNARMIC
        else if (write && cpu->leanJit) {
            auto &e = cpu->jitCodeWrite[(va >> 12) & 15];
            e.key = hostTlbKey(t.gen, va, privileged);
            e.host = page;
            e.pa = MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu;
            e.epoch = t.epoch;
            e.counted = counted;
            e.info = cpuPrvSaLateInfo(r);
        }
#endif
    }
#ifdef FROND_DYNARMIC
    // A page the TLB doesn't hold whose subpages don't all take stores gets its stores noted with the subpages
    // that do, so generated code can store to those words directly (cpuJitStoreWords).
    else if (write && cpu->leanJit && !(uintptr_t(page) & 1) && mmu->transTablPA != MMU_DISABLED_TTP &&
             mmu->tlb[mva >> 12].gen != mmu->gen) {
        const struct HostTlb &t = cpu->mem->hostTlb;
        auto &e = cpu->jitSubpageWrite[(va >> 12) & 15];
        const uint64_t key = hostTlbKey(t.gen, va, privileged);
        if (e.key != key || e.epoch != t.epoch || e.host != page) {
            e.key = key;
            e.host = page;
            e.pa = MMU_TRANSLATE_RESULT_PA(r) & ~0xfffu;
            e.epoch = t.epoch;
            e.allowed = mmuPageWriteSubpages(mmu, mva, privileged, e.pa);
        }
    }
#endif
    return true;
}

template <int size, bool write>
static FORCE_INLINE bool cpuPrvLeanMemOp(struct ArmCpu *cpu, void *buf, uint32_t va, bool privileged) {
    const struct HostTlb &t = cpu->mem->hostTlb;
    const struct HostTlbEntry &e = (write ? t.write : t.read)[(va >> 12) & (HOST_TLB_SIZE - 1)];
    if (likely(!(va & (size - 1)) && e.key == hostTlbKey(t.gen, va, privileged))) {
        uint8_t *host = (uint8_t *)((e.addend & ~uintptr_t(1)) + va);
        if constexpr (write) memcpy(host, buf, size); else memcpy(buf, host, size);
        cpu->leanBus += e.addend & 1;
        if (unlikely(cpu->saLate)) cpuPrvSaLateData(cpu, va, cpu->hostTlbInfo[write][(va >> 12) & (HOST_TLB_SIZE - 1)], write);
        return true;
    }
    return cpuPrvLeanMemOpSlow<size, write>(cpu, buf, va, privileged);
}

// The boards register each installed bank as RAM. Copies of a bank can still take the bus path.
static FORCE_INLINE bool cpuPrvSa1100DirectRamLine(const ArmCpu* cpu, uint32_t pa) {
    const auto& first = cpu->mem->regions[REGION_RAM];
    if (!first.ub) return false;
    if (pa >= first.pa && uint64_t(pa) + 32 <= first.ub) return true;
    if (!cpu->mirrorBankSpan || pa < cpu->mirrorBase || pa >= cpu->mirrorEnd) return false;
    const uint32_t offset = (pa - cpu->mirrorBase) & (cpu->mirrorBankSpan - 1);
    return offset + 32 <= cpu->mirrorSize;
}

template <int size>
static FORCE_INLINE void cpuPrvWriteCachedWord(Arm920DataCache::Line& line, unsigned offset, const void* data) {
    auto& word = line.words[offset / 4];
    if constexpr (size == 4) {
        word = *static_cast<const uint32_t*>(data);
    } else {
        const uint32_t value = size == 1 ? *static_cast<const uint8_t*>(data) : *static_cast<const uint16_t*>(data);
        const unsigned shift = (offset & 3) * 8;
        const uint32_t mask = ((1u << (size * 8)) - 1) << shift;
        word = (word & ~mask) | (value << shift);
    }
    line.dirty |= uint8_t(1u << (offset / 16));
}

template <int size>
static FORCE_INLINE bool cpuPrvArm926WriteRecent(Arm920DataCache* cache, uint32_t va, MMUTranslateResult translation,
                                                const ArmMemRegion& ram, const void* data) {
    if (!cache->ramSupported || cache->guard.active || !cache->usesLines() ||
        !MMU_TRANSLATE_RESULT_CACHEABLE(translation) || !MMU_TRANSLATE_RESULT_BUFFERABLE(translation))
        return false;
    const unsigned set = armCacheSet<true>(va), offset = va & 31;
    const unsigned way = cache->recent[set][0] & 3;
    auto& line = cache->lines[set & 7][armCacheWayBase<true>(set) + way];
    if (!line.valid || line.va != (va & ~31u) || !line.bufferable || !ram.ub) return false;
    // A write-back hit keeps the physical address that filled the line.
    const uint32_t pa = line.pa + offset;
    if (pa < ram.pa || uint64_t(pa) + size > ram.ub) return false;
    cpuPrvWriteCachedWord<size>(line, offset, data);
    return true;
}

static FORCE_INLINE bool cpuPrvSa1100WritableLine(const ArmCpu* cpu, const Arm920DataCache* cache, uint32_t pa) {
    if (!cache->check) return cpuPrvSa1100DirectRamLine(cpu, pa);
    return cpu->sa1100ExactBlocks && cache->check(cache->context, pa, 32, true);
}

template <int size>
static FORCE_INLINE bool cpuPrvSa1100WriteRecent(ArmCpu* cpu, Arm920DataCache* cache, uint32_t va,
                                                uint32_t pa, const void* data) {
    if (cache->guard.active || !cache->usesLines()) return false;
    const unsigned segment = (va >> 5) & 7, offset = va & 31;
    const unsigned way = cache->recent[segment][0] & 63;
    auto& line = cache->lines[segment][way];
    if (!line.valid || line.va != (va & ~31u) || pa != line.pa + offset ||
        !cpuPrvSa1100WritableLine(cpu, cache, line.pa))
        return false;
    cpuPrvWriteCachedWord<size>(line, offset, data);
    if (way >= 32) cache->saMiniVictim[segment] = uint8_t((way & 1) ^ 1);
    return true;
}

// arm920 and arm710 are the interpreter kind's model, from cpuPrvMemOpEx. jit: the Fast engine's
// callbacks, which also note device pages (cpuPrvJitFill).
template <int memorySystemKind, int size, bool write, bool arm920, bool jit = false, bool arm710 = false, bool arm926 = false>
static FORCE_INLINE bool cpuPrvMemOpExModel(struct ArmCpu *cpu, void *buf, uint32_t vaddr,
                                            bool priviledged, uint_fast8_t *fsrP) {
    if (unlikely(cpu->nativeCallDepth && cpu->nativeScratchData &&
                 vaddr >= cpu->nativeScratchBase &&
                 uint64_t(vaddr) + size <= uint64_t(cpu->nativeScratchBase) + cpu->nativeScratchSize)) {
        auto* scratch = cpu->nativeScratchData + vaddr - cpu->nativeScratchBase;
        if constexpr (write) memcpy(scratch, buf, size); else memcpy(buf, scratch, size);
        return true;
    }
    if constexpr ((arm920 || arm710) && armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU && size <= 4) {
        if (unlikely(cpu->leanRun)) {
            const bool ok = cpuPrvLeanMemOp<size, write>(cpu, buf, vaddr, priviledged);
            // A lean exit retries the instruction without reporting a fault.
            if (!ok && fsrP) *fsrP = 0;
            return ok;
        }
    }

    if constexpr (size > 1) {
        if (vaddr & (size - 1)) {
            if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU && size == 4) {
                if (!cp15MMUAlignmentEnabled(cpu->cp15.cp15mmu)) {
                    vaddr &= ~3u;
                } else {
                    if (fsrP) *fsrP = 1;
                    return false;
                }
            } else {
                if (fsrP) *fsrP = 1;  // alignment fault;
                return false;
            }
        }
    }

    // BE-32 changes subword lanes within a word, before either RAM or MMIO sees the access.
    if constexpr ((arm710 || arm920) && size < 4)
        if (unlikely(*cpu->cp15ControlWord & 0x80)) vaddr ^= 4 - size;

    // The host TLB stays keyed by VA. The guest TLB and cache model see the MVA.
    uint32_t mva = vaddr;
    if constexpr (arm920 || arm926) mva = cpuPrvMva(cpu, vaddr);
    else if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU && !arm710)
        mva = cpuPrvXscaleMva(cpu, vaddr);

    if constexpr (arm920 && !write && size <= 4) {
        if (cpu->sa1100ReadBufferActive) {
            uint_fast8_t fsr;
            if (cp15MmuSa1100ReadBuffer(cpu->cp15.cp15mmu, mva, size, buf, fsr)) {
                if (fsrP) *fsrP = fsr;
                return fsr == 0;
            }
        }
    }

    // Only the ARM710T's Fast engine shares the host TLB with the lean data path.
    if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU && size <= 8) {
      if (!arm710 || likely(!cpu->leanPage) || cpu->model == ArmCpuModel::arm7100) {
      if constexpr (!arm920 && !arm926) {
        struct HostTlb &hostTlb = cpu->mem->hostTlb;
        if constexpr (write) {
            const struct HostTlbEntry &e = hostTlb.write[(vaddr >> 12) & (HOST_TLB_SIZE - 1)];
            if (likely(e.key == hostTlbKey(hostTlb.gen, vaddr, priviledged))) {
                if (cpu->costMemory) cpuPrvCostHostHit<size, true>(cpu, vaddr, mva);
                if constexpr (arm710)
                    if (cpu->arm710Cost)
                        cpuPrvArm710CostAccess(cpu, vaddr, cpu->hostTlbInfo[1][(vaddr >> 12) & (HOST_TLB_SIZE - 1)], true);
                return ramAccessInline<size, true>(hostTlb.ram, vaddr + uint32_t(e.addend), buf);
            }
        } else {
            const struct HostTlbEntry &e = hostTlb.read[(vaddr >> 12) & (HOST_TLB_SIZE - 1)];
            if (likely(e.key == hostTlbKey(hostTlb.gen, vaddr, priviledged))) {
                if (cpu->costMemory) cpuPrvCostHostHit<size, false>(cpu, vaddr, mva);
                if constexpr (arm710)
                    if (cpu->arm710Cost)
                        cpuPrvArm710CostAccess(cpu, vaddr, cpu->hostTlbInfo[0][(vaddr >> 12) & (HOST_TLB_SIZE - 1)], false);
                cpuPrvHostRead<size>((const uint8_t *)(e.addend + vaddr), buf);
                return true;
            }
        }
      }
      }
    }

    uint32_t pa;
    uint8_t costInfo = 0;
    if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU) {
        // ARM926 blocks leave a TLB miss or MMIO to the interpreter at the accessing instruction.
        if constexpr (arm926 && jit) {
            auto* mmu = cpu->memorySystem.mmu;
            if (mmu->transTablPA != MMU_DISABLED_TTP && mmu->tlb[mva >> 12].gen != mmu->gen) return false;
        }
        auto* mmu = cpu->memorySystem.mmu;
        MMUTranslateResult translateResult;
        bool checkedResident = false;
        if constexpr (arm926 && !jit && !write && size <= 4) {
            auto* dc = cpu->arm920DataCache;
            if (dc->arm926ResidentRead && !cpu->costMemory && mmu->transTablPA != MMU_DISABLED_TTP) {
                const auto& entry = mmu->tlb[mva >> 12];
                if (entry.gen == mmu->gen && mmuArm926Allows(mmu, entry, priviledged, false)) {
                    if (entry.c && (*cpu->cp15ControlWord & 4) && dc->readArm926Resident<size>(mva, entry.b, buf))
                        return true;
                    translateResult = mmuTlbResult(entry, mva);
                    checkedResident = true;
                }
            }
        }
        if (!checkedResident)
            translateResult = mmuTranslateCached<write, true, false, arm926 && !jit>(mmu, mva, priviledged);

        if (!MMU_TRANSLATE_RESULT_OK(translateResult)) {
            if (fsrP) *fsrP = MMU_TRANSLATE_RESULT_FSR(translateResult);
            return false;
        }
        // StrongARM late charges: the step's accesses go to the model, as the lean path's do.
        if constexpr (arm920 && !jit)
            if (unlikely(cpu->saLate)) {
                cpuSa1100LateMap(cpu, mva, MMU_TRANSLATE_RESULT_PA(translateResult));
                cpuSa1100LateAccess(cpu, mva, write, MMU_TRANSLATE_RESULT_CACHEABLE(translateResult),
                                    MMU_TRANSLATE_RESULT_BUFFERABLE(translateResult), cpuSa1100LateNow(cpu));
            }

        pa = MMU_TRANSLATE_RESULT_PA(translateResult);
        if constexpr (arm926 && jit) {
            const auto& ram = cpu->mem->regions[REGION_RAM];
            if (pa < ram.pa || uint64_t(pa) + size > ram.ub) return false;
        }
        costInfo = cpuPrvCostInfo(MMU_TRANSLATE_RESULT_CACHEABLE(translateResult),
                                  MMU_TRANSLATE_RESULT_BUFFERABLE(translateResult),
                                  MMU_TRANSLATE_RESULT_XSCALE_X(translateResult), cpuPrvPxaRegion(cpu, pa));
        // Before the access, so a device read sees its own charge.
        if constexpr (!arm920 && !arm926) {
            if (cpu->costMemory) {
                cpuPrvChargeAccess(cpu, mva, costInfo, write);
                if constexpr (size == 8) cpuPrvChargeAccess(cpu, mva + 4, costInfo, write);
            }
        }
        if constexpr (arm710) {
            if (cpu->arm710Cost) cpuPrvArm710CostAccess(cpu, vaddr, costInfo, write);
            // Fast: the step's stores drop translated code as the lean path's do (cpuPrvArm920Stored).
            if constexpr (write && size <= 4)
                if (unlikely(cpu->leanPage != nullptr)) cpuPrvArm920Stored(cpu, pa, size, buf);
        }
        if constexpr (arm920 || arm926) {
            // Fast: the guarded step's stores drop translated and decoded code and the JIT's table watches, as the
            // lean path's do. Only while Fast is on (leanPage), so Exact never gets here.
            if constexpr (write && size <= 4)
                if (unlikely(cpu->leanPage != nullptr)) cpuPrvArm920Stored(cpu, pa, size, buf);
            auto* dc = cpu->arm920DataCache;
            dc->mem = cpu->mem;
            // Coherent data in RAM: access would pass its checks (no guard, check true for the access and its
            // line) and read or write RAM, which memAccessRamInline below does the same way.
            const auto& ram = cpu->mem->regions[REGION_RAM];
            if constexpr (write && size <= 4) {
                if (cpu->model == ArmCpuModel::sa1100 && (cpuPrvJitBlocks(cpu) || cpu->sa1100ExactBlocks) &&
                    cpuPrvSa1100WriteRecent<size>(cpu, dc, mva, pa, buf))
                    return true;
            }
            const uint32_t line = pa & ~31u;
            if (!(size <= 8 && dc->coherent && dc->ramSupported && !dc->guard.active && ram.ub && ram.pa <= line &&
                  uint64_t(line) + 32 <= uint64_t(ram.ub))) {
                const auto ctl = *cpu->cp15ControlWord;
                if constexpr (size <= 4) {
                    if constexpr (!write) {
                        if (!checkedResident && (ctl & 4) &&
                            dc->readRecent<size, arm926>(mva, translateResult, buf))
                            return true;
                    } else if constexpr (arm926) {
                        if ((ctl & 4) && cpuPrvArm926WriteRecent<size>(dc, mva, translateResult, ram, buf)) return true;
                    }
                }
                const auto result = [&] {
                    if constexpr (size == 4)
                        if (dc->sa1100)
                            return dc->accessSa1100Word<write>(mva, translateResult, buf, ctl & 4, ctl & 8);
                    return dc->access<arm926>(mva, translateResult, size, write, buf, ctl & 4, ctl & 0x4000, ctl & 8);
                }();
                if (result == Arm920DataResult::ok) return true;
                if (result == Arm920DataResult::unsupported) { if (fsrP) *fsrP = 0; return false; }
            }
        }
    } else {
        if (!MPU_TEST_RESULT_OK(mpuTestAddress(cpu->memorySystem.mpu, vaddr, priviledged, write))) {
            if (fsrP) *fsrP = 1;
            return false;
        }

        pa = vaddr;
    }

    bool ok = memAccessRamInline<size, write>(cpu->mem, pa, buf);

    if (!ok) {
        if (fsrP) *fsrP = 10;  // external abort on non-linefetch

        return false;
    }

    if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU && size <= 8 && !arm920 && !arm926) {
#ifdef FROND_DYNARMIC
        if constexpr (jit) {
            cpuPrvJitFill<write>(cpu, vaddr, pa, priviledged, costInfo);
            return true;
        }
#endif
        if (!arm710 || likely(!cpu->leanPage) ||
            (cpu->model == ArmCpuModel::arm7100 && (!write || !cpuPrvArm920CodePage(cpu, pa))))
            cpuPrvHostTlbFill<write>(cpu, vaddr, pa, priviledged, costInfo);
    }

    return true;
}

CPU_HIDDEN bool cpuCortexA8DataAccess(ArmCpu*, uint64_t translation, void*, unsigned length, bool write, bool allocate);

static inline const Arm1136TlbEntry* cpuPrvArm1136DataEntry(const Arm1136Mmu& state, uint32_t mva, uint8_t& slot) {
    slot = state.recent[0];
    const auto* entry = &state.tlb[slot];
    if (arm1136TlbMatches(*entry, mva, state.asid)) return entry;

    slot = state.pageHint[(mva >> 12) & 1023];
    entry = &state.tlb[slot];
    return arm1136TlbMatches(*entry, mva, state.asid) ? entry : nullptr;
}

// The ARM920T's lean run, data cache model and missing host TLB are only in its own kind's copy, and the
// ARM710T's cache charges in its own.
template <int size, bool write, bool allowUnaligned, bool allocate = true, bool ramOnly = false>
static bool cpuPrvArm1136MemOp(ArmCpu* cpu, void* buf, uint32_t va, bool privileged, uint_fast8_t* fsr) {
    static_assert(!ramOnly || !allowUnaligned);
    const auto fail = [&](unsigned status) {
        if (fsr) *fsr = status;
        return false;
    };
    const auto translate = [&](uint32_t address) {
        auto* mmu = cpu->memorySystem.mmu;
        return mmuTranslate(mmu, mmuIsOn(mmu) ? cpuPrvMva(cpu, address) : address, privileged, write);
    };
    const auto touched = [&](uint32_t pa, unsigned length) {
        if constexpr (write) {
            const auto exclusive = cpu->armv6ExclusiveAddress;
            if (cpu->armv6ExclusiveSize && uint64_t(pa) + length > exclusive &&
                pa < uint64_t(exclusive) + cpu->armv6ExclusiveSize)
                cpu->armv6ExclusiveSize = 0;
        }
    };

    if constexpr (!ramOnly && size <= 4) {
        auto* mmu = cpu->memorySystem.mmu;
        if (cpu->arm1136ExactRam && mmu->transTablPA != MMU_DISABLED_TTP &&
            !(va & (size - 1)) && !(cpu->armv6Status & ARM_SR_E)) {
            const uint32_t mva = cpuPrvMva(cpu, va);
            auto& state = mmu->arm1136;
            auto& recent = state.recent[0];
            uint8_t slot;
            if (const auto* entry = cpuPrvArm1136DataEntry(state, mva, slot)) {
                const auto translation = arm1136Result(mmu, *entry, mva, privileged, write, false, true);
                const auto pa = MMU_TRANSLATE_RESULT_PA(translation);
                const auto& ram = cpu->mem->regions[REGION_RAM];
                if (MMU_TRANSLATE_RESULT_OK(translation) && ram.pa <= pa && uint64_t(pa) + size <= ram.ub) {
                    if (recent != slot) recent = slot;
                    using Value = std::conditional_t<size == 1, uint8_t,
                        std::conditional_t<size == 2, uint16_t, uint32_t>>;
                    Value value;
                    if constexpr (write) std::memcpy(&value, buf, size);
                    if (!ramAccessInline<size, write>(ram.uD, pa, &value)) return fail(8);
                    if constexpr (!write) std::memcpy(buf, &value, size);
                    touched(pa, size);
                    return true;
                }
            }
        }
    }

    const uint32_t control = *cpu->cp15ControlWord;
    const bool big = cpu->armv6Status & ARM_SR_E;
    const auto byteAccess = [&](uint64_t translation, uint8_t& value) {
        if (cpu->model == ArmCpuModel::cortexA8 && (control & 4) && MMU_TRANSLATE_RESULT_CACHEABLE(translation))
            return cpuCortexA8DataAccess(cpu, translation, &value, 1, write, allocate);
        return memAccessRamInline<1, write>(cpu->mem, MMU_TRANSLATE_RESULT_PA(translation), &value);
    };
    if (va & (size - 1)) {
        if (control & 2) return fail(1);
        if (control & (1u << 22)) {
            if constexpr (!allowUnaligned) {
                return fail(1);
            } else if constexpr (size == 8) {
                if ((va & 3) || !mmuIsOn(cpu->memorySystem.mmu)) return fail(1);
                for (uint32_t address : {va, va + 4}) {
                    const auto translation = translate(address);
                    if (!MMU_TRANSLATE_RESULT_OK(translation)) return fail(MMU_TRANSLATE_RESULT_FSR(translation));
                    // ARM1136 LDRD and STRD use two aligned word accesses with U set.
                    if (MMU_TRANSLATE_RESULT_DEVICE(translation) && cpu->model != ArmCpuModel::arm1136jfs)
                        return fail(1);
                }
                uint32_t words[2];
                if constexpr (write) std::memcpy(words, buf, size);
                for (unsigned i = 0; i < 2; ++i)
                    if (!cpuPrvArm1136MemOp<4, write, false, allocate>(cpu, &words[i], va + 4 * i, privileged, fsr)) return false;
                if constexpr (!write) std::memcpy(buf, words, size);
                return true;
            } else {
                if (!mmuIsOn(cpu->memorySystem.mmu)) return fail(1);
                uint64_t addresses[size];
                for (unsigned i = 0; i < size; ++i) {
                    const auto translation = translate(va + i);
                    if (!MMU_TRANSLATE_RESULT_OK(translation)) return fail(MMU_TRANSLATE_RESULT_FSR(translation));
                    if (MMU_TRANSLATE_RESULT_DEVICE(translation)) return fail(1);
                    addresses[i] = translation;
                }
                using Value = std::conditional_t<size == 4, uint32_t, uint16_t>;
                Value value = 0;
                if constexpr (write) std::memcpy(&value, buf, size);
                for (unsigned i = 0; i < size; ++i) {
                    const unsigned shift = 8 * (big ? size - 1 - i : i);
                    uint8_t byte = value >> shift;
                    if (!byteAccess(addresses[i], byte)) return fail(8);
                    if constexpr (write) touched(MMU_TRANSLATE_RESULT_PA(addresses[i]), 1);
                    else value |= Value(byte) << shift;
                }
                if constexpr (!write) std::memcpy(buf, &value, size);
                return true;
            }
        }
        if constexpr (size == 4) va &= ~3u;
        else return fail(1);
    }
    const auto translation = translate(va);
    if (!MMU_TRANSLATE_RESULT_OK(translation)) return fail(MMU_TRANSLATE_RESULT_FSR(translation));
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation);
    if constexpr (ramOnly)
        if (!memIsBufferRange(cpu->mem, pa, size, write)) return false;
    const auto physicalAccess = [&](void* bytes) {
        if (cpu->model == ArmCpuModel::cortexA8 && (control & 4) && MMU_TRANSLATE_RESULT_CACHEABLE(translation))
            return cpuCortexA8DataAccess(cpu, translation, bytes, size, write, allocate);
        return memAccessRamInline<size, write>(cpu->mem, pa, bytes);
    };
    if constexpr (size == 1) {
        if (!physicalAccess(buf)) return fail(8);
    } else {
        using Value = std::conditional_t<size == 2, uint16_t, uint32_t>;
        Value values[size / sizeof(Value)];
        const auto swap = [&] {
            for (auto& value : values) {
                if constexpr (size == 2) value = __builtin_bswap16(value);
                else value = __builtin_bswap32(value);
            }
        };
        if constexpr (write) {
            std::memcpy(values, buf, size);
            if (big) swap();
        }
        if constexpr (size == 8) {
            uint64_t packed;
            if constexpr (write) packed = (uint64_t(values[1]) << 32) | values[0];
            if (!physicalAccess(&packed)) return fail(8);
            if constexpr (!write) {
                values[0] = packed;
                values[1] = packed >> 32;
            }
        } else {
            if (!physicalAccess(values)) return fail(8);
        }
        if constexpr (!write) {
            if (big) swap();
            std::memcpy(buf, values, size);
        }
    }
    touched(pa, size);
    return true;
}

template <int memorySystemKind, int size, bool write, bool jit = false, bool allowUnaligned = false>
static FORCE_INLINE bool cpuPrvMemOpEx(struct ArmCpu *cpu, void *buf, uint32_t vaddr,
                                       bool priviledged, uint_fast8_t *fsrP) {
    if constexpr (armKindIsArm1136(memorySystemKind))
        return cpuPrvArm1136MemOp<size, write, allowUnaligned>(cpu, buf, vaddr, priviledged, fsrP);
    return cpuPrvMemOpExModel<armMemorySystemOf(memorySystemKind), size, write, armKindIsArm920(memorySystemKind),
                              jit, armKindIsArm710(memorySystemKind), armKindIsArm926(memorySystemKind)>(cpu, buf, vaddr, priviledged, fsrP);
}

template <int size, bool write>
static FORCE_INLINE bool cpuPrvMemOpExGeneric(struct ArmCpu *cpu, void *buf, uint32_t vaddr,
                                              bool priviledged, uint_fast8_t *fsrP) {
    if (cpuModelHasSplitCache(cpu->model))
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM920T, size, write>(cpu, buf, vaddr, priviledged, fsrP);
    if (cpuModelIsArm710(cpu->model))
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM710T, size, write>(cpu, buf, vaddr, priviledged, fsrP);
    if (cpu->model == ArmCpuModel::arm926ejs)
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM926EJS, size, write>(cpu, buf, vaddr, priviledged, fsrP);
    if (cpuModelIsArmV6OrA8(cpu->model))
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_ARM1136JFS, size, write>(cpu, buf, vaddr, priviledged, fsrP);
    if (cpu->memorySystemKind == ARM_MEMORY_SYSTEM_MMU) {
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_MMU, size, write>(cpu, buf, vaddr, priviledged,
                                                                 fsrP);
    } else {
        return cpuPrvMemOpEx<ARM_MEMORY_SYSTEM_MPU, size, write>(cpu, buf, vaddr, priviledged,
                                                                 fsrP);
    }
}

// Logs a failed data access (CPU.cpp).
CPU_HIDDEN void cpuPrvLogAbort(struct ArmCpu *cpu, bool write, unsigned size, uint32_t vaddr, unsigned fsr);

// for internal use
template <int memorySystemKind, int size, bool write, bool allowUnaligned = false>
static FORCE_INLINE bool cpuPrvMemOp(struct ArmCpu *cpu, void *buf, uint32_t vaddr,
                                     bool priviledged, uint_fast8_t *fsrP) {
    if (cpuPrvMemOpEx<memorySystemKind, size, write, false, allowUnaligned>(cpu, buf, vaddr, priviledged, fsrP))
        return true;
    if (cpu->leanExit) return false;

    cpuPrvLogAbort(cpu, write, unsigned(size), vaddr, fsrP ? unsigned(*fsrP) : 0);

    gdbStubDebugBreakRequested(cpu->debugStub);

    return false;
}

// for internal use
template <int size, bool write>
static FORCE_INLINE bool cpuPrvMemOpGeneric(struct ArmCpu *cpu, void *buf, uint32_t vaddr,
                                            bool priviledged, uint_fast8_t *fsrP) {
    if (cpuPrvMemOpExGeneric<size, write>(cpu, buf, vaddr, priviledged, fsrP)) return true;

    cpuPrvLogAbort(cpu, write, unsigned(size), vaddr, fsrP ? unsigned(*fsrP) : 0);

    gdbStubDebugBreakRequested(cpu->debugStub);

    return false;
}

// A failed data access of the instruction at curInstrPC: logged as cpuPrvMemOp logs the
// interpreter's own, then the data abort.
static void cpuPrvDataAbort(struct ArmCpu *cpu, uint32_t vaddr, unsigned size, bool write, uint_fast8_t fsr) {
    cpuPrvLogAbort(cpu, write, size, vaddr, unsigned(fsr));
    gdbStubDebugBreakRequested(cpu->debugStub);
    cpuPrvHandleMemErr(cpu, vaddr, write, false, fsr);
}

static FORCE_INLINE uint64_t cpuPrv64FromHalves(uint64_t hi, uint32_t lo) {
    // better than shifting in almost all compilers
    union {
        struct {
#if __BYTE_ORDER == __LITTLE_ENDIAN
            uint32_t lo;
            uint32_t hi;
#elif __BYTE_ORDER == __BIG_ENDIAN
            uint32_t hi;
            uint32_t lo;
#else
    #error "endianness undefined"
#endif
        };
        uint64_t val;
    } t;

    t.hi = hi;
    t.lo = lo;

    return t.val;
}

static FORCE_INLINE bool cpuPrvSignedSubtractionWithPossibleCarryOverflows(
    uint32_t a, uint32_t b,
    uint32_t diff)  // diff = a - b
{
    return ((a ^ b) & (a ^ diff)) >> 31;
}

static FORCE_INLINE bool cpuPrvSignedAdditionWithPossibleCarryOverflows(uint32_t a, uint32_t b,
                                                                        uint32_t sum) {
    return ((a ^ b ^ 0x80000000UL) & (a ^ sum)) >> 31;
}

// CPU.cpp
CPU_HIDDEN void cpuPrvHandlePaceMemoryFault(struct ArmCpu *cpu, const char* origin, uint32_t instructionPc = 0,
                                            const PaceDebugState* before = nullptr);

// Expose progress only while a CPU batch is on the stack. Peripheral reads can
// observe the current instruction's time without forcing a batch every clock tick.
struct CycleProgress {
    ArmCpu* cpu;
    const uint32_t* previous;
    CycleProgress(ArmCpu* cpu, const uint32_t* count) : cpu(cpu), previous(cpu->cyclesInProgress) {
        cpu->cyclesInProgress = count;
    }
    ~CycleProgress() { cpu->cyclesInProgress = previous; }
};

// ARM920T Fast engine: the interpreter over the decode cache (ic->cache, which the ARM920T Exact path never
// uses) and host pages, with no I- or D-cache contents. Each instruction is classed when it is decoded:
// plain forms run as they are; forms the probe guard decides from registers go through a check first; the
// rest stop the run before them (leanExit), so the guarded step takes them with Exact's checks and stops.
enum class LeanClass { plain, check, exit, thumbBx, blPrefix, blSuffix };

// The probe guard's encoding-only answers (imx1_boot_probe.cpp bootstrapInstruction). Misaligned accesses
// stop the run in the memory path, which covers the guard's alignment checks. SWI, CP15, MSR of the
// control field, S-bit LDM/STM and exception returns always go to the step.
static LeanClass cpuPrvLeanClassArm(uint32_t i) {
    if (i >> 28 == 15 || (i & 0x0f000000) == 0x0f000000) return LeanClass::exit;
    if ((i & 0x0ffffff0) == 0x012fff10) return LeanClass::plain;  // BX
    if ((i & 0x0e000000) == 0x0a000000) return LeanClass::plain;  // B, BL
    if ((i & 0x0fbf0fff) == 0x010f0000) return LeanClass::plain;  // MRS
    if ((i & 0x0fb0fff0) == 0x0120f000 || (i & 0x0fb0f000) == 0x0320f000)  // MSR: SPSR, or CPSR flags only
        return (i & 0x00400000) || ((i >> 16) & 15) == 8 ? LeanClass::plain : LeanClass::exit;
    if ((i & 0x0f000f10) == 0x0e000f10) return LeanClass::exit;  // CP15
    if ((i & 0x0e000000) == 0x08000000) {
        const unsigned base = (i >> 16) & 15;
        if (i & 0x00400000) return LeanClass::exit;
        return (i & 0xffff) && base != 15 && (!(i & 0x00200000) || !(i & (1u << base))) ?
               LeanClass::plain : LeanClass::exit;
    }
    if ((i & 0x0c000000) == 0x04000000) {
        const bool pc = ((i >> 12) & 15) == 15;
        if (pc && !(i & 0x00100000)) {
            const bool pre = i & 0x01000000, immediate = !(i & 0x02000000);
            const bool writeback = !pre || (i & 0x00200000);
            if ((i & 0x00400000) || (!pre && (i & 0x00200000)) ||
                (writeback && ((i >> 16) & 15) == 15) || (!immediate && (i & 15) == 15)) return LeanClass::exit;
        }
        return (!pc || !(i & 0x00400000)) && !((i & 0x02000010) == 0x02000010) ? LeanClass::plain : LeanClass::exit;
    }
    if ((i & 0x0c000000) != 0) return LeanClass::exit;
    if ((i & 0x0fc000f0) == 0x00000090) {
        const unsigned dest = (i >> 16) & 15, add = (i >> 12) & 15, rs = (i >> 8) & 15, rm = i & 15;
        return dest != 15 && rs != 15 && rm != 15 && ((i & 0x00200000) ? add != 15 : add == 0) ?
               LeanClass::plain : LeanClass::exit;
    }
    if ((i & 0x0f8000f0) == 0x00800090) {
        const unsigned hi = (i >> 16) & 15, lo = (i >> 12) & 15, rs = (i >> 8) & 15, rm = i & 15;
        return hi != 15 && lo != 15 && rs != 15 && rm != 15 && hi != lo && hi != rm && lo != rm ?
               LeanClass::plain : LeanClass::exit;
    }
    if ((i & 0x0e000090) == 0x00000090 && (i & 0x60)) {
        const bool load = i & 0x00100000, pre = i & 0x01000000;
        const bool immediate = i & 0x00400000, writeback = !pre || (i & 0x00200000);
        const unsigned base = (i >> 16) & 15, dest = (i >> 12) & 15, rm = i & 15;
        if ((!load && (i & 0x60) != 0x20) || dest == 15 || (!pre && (i & 0x00200000)) ||
            (writeback && (base == 15 || base == dest || (!immediate && base == rm))) ||
            (!immediate && ((i & 0xf00) || rm == 15))) return LeanClass::exit;
        return LeanClass::plain;
    }
    if (((i >> 12) & 15) == 15) {
        if ((i & 0x0ffffff0) == 0x01b0f000 || (i & 0x0fffffff) == 0x025ef004) return LeanClass::exit;
        if ((i & 0x0fff0ff0) == 0x01a00000) return LeanClass::plain;  // MOV pc, Rm
        return LeanClass::check;
    }
    const unsigned opcode = (i >> 21) & 15;
    if (opcode >= 8 && opcode <= 11 && !(i & 0x00100000)) return LeanClass::exit;
    return (i & 0x02000000) || !(i & 0x10) || !(i & 0x80) ? LeanClass::plain : LeanClass::exit;
}

// bootstrapThumb's encoding-only answers, as for ARM.
static LeanClass cpuPrvLeanClassThumb(uint16_t i) {
    if (i < 0x4000) return LeanClass::plain;
    if ((i & 0xfc00) == 0x4000)
        return ((i >> 6) & 15) != 13 || (i & 7) != ((i >> 3) & 7) ? LeanClass::plain : LeanClass::exit;
    if ((i & 0xfc00) == 0x4400) {
        const unsigned op = (i >> 8) & 3, source = (i >> 3) & 15, dest = (i & 7) | ((i >> 4) & 8);
        if (op == 3) return !(i & 0x87) ? LeanClass::thumbBx : LeanClass::exit;
        if (op == 1 && (source == 15 || dest == 15)) return LeanClass::exit;
        return op != 0 || dest != 15 || source != 15 ? LeanClass::plain : LeanClass::exit;
    }
    if ((i & 0xf800) == 0x4800 || (i & 0xf000) == 0x5000 || (i & 0xe000) == 0x6000 ||
        (i & 0xf000) == 0x8000 || (i & 0xf000) == 0x9000 || (i & 0xf000) == 0xa000 || (i & 0xff00) == 0xb000)
        return LeanClass::plain;
    if ((i & 0xf600) == 0xb400) return (i & 0x1ff) ? LeanClass::plain : LeanClass::exit;
    if ((i & 0xf000) == 0xc000) {
        const unsigned base = (i >> 8) & 7;
        return (i & 0xff) && ((i & 0x0800) || !(i & (1u << base))) ? LeanClass::plain : LeanClass::exit;
    }
    if ((i & 0xff00) == 0xdf00) return LeanClass::exit;  // SWI
    if ((i & 0xf000) == 0xd000) return (i & 0xf00) < 0xe00 ? LeanClass::plain : LeanClass::exit;
    if ((i & 0xf800) == 0xe000) return LeanClass::plain;
    if ((i & 0xf800) == 0xf000) return LeanClass::blPrefix;
    if ((i & 0xf800) == 0xf800) return LeanClass::blSuffix;
    return LeanClass::exit;
}

// A data processing instruction with a register-specified shift and PC as Rm or Rn, which reads PC+12 on the
// ARM710T (the ARM920T's interpreter copy and the JIT read PC+8). The misc space (BX and the like: TST to CMN
// with S clear) isn't one.
static bool cpuPrvArm710PcShift(uint32_t instr) {
    return (instr & 0x0e000090) == 0x00000010 && (instr & 0x01900000) != 0x01000000 &&
           ((instr & 15) == 15 || ((instr >> 16) & 15) == 15);
}

static FORCE_INLINE bool cpuPrvCodeHookAt(const struct ArmCpu *cpu, uint32_t pc) {
    for (uint32_t i = 0; i < cpu->codeHookCount; ++i)
        if (cpu->codeHooks[i] == pc) return true;
    return false;
}

// The TLB's answer for mva if it holds a live entry for it (or the MMU is off), as mmuTranslate would give it
// with no walk or fill.
static bool cpuPrvExactTranslate(ArmCpu *cpu, uint32_t mva, MMUTranslateResult &r) {
    ArmMmu *const mmu = cpu->memorySystem.mmu;
    if (mmu->transTablPA == MMU_DISABLED_TTP) {
        if (mmu->staleOn) return false;
        r = mva;
        return true;
    }
    if (mmu->tlb[mva >> 12].gen != mmu->gen) return false;
    r = mmuTranslateCached<false>(mmu, mva, cpu->privileged);
    return MMU_TRANSLATE_RESULT_OK(r);
}

// A batch's clocks, with any memory charge left over from outside the loops, go into costClock.
static FORCE_INLINE uint32_t cpuPrvEndBatch(struct ArmCpu *cpu, uint32_t ran) {
    ran += cpu->jitHint.pending;
    cpu->jitHint.pending = 0;
    cpu->costClock += ran;
    return ran;
}

// Handler pointers are offsets from execFn_noop<ARM_MEMORY_SYSTEM_MMU, true>: every copy uses the one
// CPU_exec_mmu.cpp instantiates.
template <int memorySystemKind, bool wasT>
CPU_HIDDEN void execFn_noop(struct ArmCpu *cpu, uint32_t instr);
extern template void execFn_noop<ARM_MEMORY_SYSTEM_MMU, true>(struct ArmCpu *cpu, uint32_t instr);

static uint32_t cpuPrvCompressExecFn(ExecFn execFn) {
    return (int32_t)((uint8_t *)execFn - (uint8_t *)execFn_noop<ARM_MEMORY_SYSTEM_MMU, true>);
}

static ExecFn cpuPrvDecompressExecFn(uint32_t compressed) {
    return (ExecFn)((uint8_t *)execFn_noop<ARM_MEMORY_SYSTEM_MMU, true> + (int32_t)compressed);
}

// CPU.cpp
CPU_HIDDEN ATTR_EMCC_NOINLINE uint32_t cpuCyclePace(struct ArmCpu *cpu, uint32_t cycles);
CPU_HIDDEN bool nativeHook(ArmCpu* cpu, bool injected);

// CPU_exec_arm920t.cpp
CPU_HIDDEN bool cpuPrvLeanStepWord(void *ctx, uint32_t va, unsigned size, bool privileged, uint32_t *word);

// One instruction, for cpuCyclePure: each CPU_exec_*.cpp instantiates it for its own kinds.
template <int memorySystemKind, bool thumb>
CPU_HIDDEN uint32_t cpuPrvCycleOne(struct ArmCpu *cpu);

CPU_HIDDEN uint32_t cpuCycleCortexA8(ArmCpu* cpu, uint32_t cycles, bool singleStep);

// CPU_cost.cpp, for the savestate types cpuSave and cpuLoad use.
template <typename T>
void cpuCostSave(const struct ArmCpu *cpu, T &savestate);
template <typename T>
void cpuCostLoad(struct ArmCpu *cpu, T &loader);

#ifdef FROND_DYNARMIC
// CPU_exec_mmu.cpp: whether the MMU copy's decoder takes an ARM word (or translated Thumb one) as undefined.
CPU_HIDDEN bool cpuPrvMmuDecodesInvalid(uint32_t instr, bool thumb);

// CPU_jit.cpp
CPU_HIDDEN bool cpuPrvJitWanted(ArmCpuModel model, bool allowEnvironment);
CPU_HIDDEN void cpuPrvJitInval(void *ctx, uint32_t va, uint32_t size, bool guest);
CPU_HIDDEN const uint8_t *cpuPrvJitWatchFetch(void *ctx, uint32_t pa);
// Instantiated there for all six kinds.
template <int memorySystemKind>
CPU_HIDDEN uint32_t cpuPrvCycleJit(struct ArmCpu *cpu, uint32_t cycles);
CPU_HIDDEN uint32_t cpuPrvCycleArm1136Jit(ArmCpu* cpu, uint32_t cycles);
#endif

#pragma GCC diagnostic pop

#endif
