//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The cost model's non-inline parts: data cache and write buffer charges, the JIT's cost hints, the
// SA-1100 bus charges and the cost setters.
// The late charge headers come first: CPU_internal.h defines macros that break libc++'s <thread>.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#if defined(FROND_DYNARMIC) && defined(__linux__) && (defined(__aarch64__) || (defined(__x86_64__) && !defined(__ANDROID__)))
#include "dynarmic/interface/A32/frond_call_log.h"
#endif

#include "CPU_internal.h"
#include "guest_memory.h"
#include "arm920_state.h"
#include "spin_skip.h"
#include "MMU.h"

// Late charges (cpuSetLateCharges). The log is one mapping the guest thread fills from its base; slots ahead of
// it are zero and no record's second word is. Generated code writes 8-byte records (A32::UserConfig::
// frond_late_log), the guest thread 16-byte ones with a kind in the second word's top byte, the payload stored
// first. The model thread reads while a run is still writing: it takes a cache line's records once the writer is
// past the line, and zeroes what it has read. To settle, the guest thread writes an end or sync record, gives the
// model thread the position (settleEnd, settleSeq) and waits for doneSeq; past the rewind threshold it starts again at the
// base then, and returns the pages past kTrimAt it touched. Settles happen at fixed points of the guest's run (JIT run exits other than budget ends, the end of
// each SoC Run call, snapshots and model changes), so results don't depend on the model thread's timing. Nor do the
// marks between them: a mark has the model thread note its charges so far, and the guest thread takes those at the
// next mark and writes a take record with them, from which on the model counts them as part of the guest's clock.
// Memory order: the guest thread changes the model's state only right after a settle (cpuPrvLateQuiet). Records
// written in C++ are release stores; before a JIT run's plain stores, a release fence publishes such a change
// (publish), and the model thread takes an acquire fence once it sees a record outside a settle.
enum class SaMap : unsigned { data, fetch, userFetch, privilegedFetch, userData, privilegedData, count };

// StrongARM late charges (cpuSa1100SetLate): the SA-1100 caches as tags only, with Exact's victims and charges
// (Arm920DataCache::accessImpl, icachePrvArm920Fetch): a D-cache of 8 segments of 32 main ways and 2 mini ways, an
// I-cache of 8 segments of 64 ways filled round robin in 16 halves, and the write buffer. Model thread.
struct SaLateModel {
    uint32_t dTag[8][34];  // line MVA, 1 when empty
    uint8_t dDirty[8][34];
    uint8_t dVictim[8], dMini[8];
    uint32_t iTag[8][64];
    uint8_t iVictim[16];
    // What a save needs of each line (cpuSa1100LateCapture), kept as the line is filled: its PA (1 when the fill's
    // page had no map record), and the D-cache's bufferable bit. I-cache lines taken
    // from Exact's (cpuSa1100LateTake) keep Exact's words instead, until the way is filled again.
    uint32_t dPa[8][34];
    uint8_t dBufferable[8][34];
    uint32_t iPa[8][64];
    bool iTaken[8][64];
    uint32_t iTakenWords[8][64][8];
    static constexpr size_t kPages = size_t(1) << 20;
    // Each JIT level keeps the PAs of its code and direct data entries while other paths can see
    // a different mapping. Callbacks, lean and the interpreter record their own translations.
    uint32_t *paPages = static_cast<uint32_t *>(calloc(kPages * unsigned(SaMap::count), sizeof(uint32_t)));
    const uint32_t *jitFetchPages = nullptr, *jitDataPages = nullptr;
    Sa1100WriteBuffer wb;
    uint32_t pid = 0;   // the running JIT run's FCSE PID
    uint32_t ctl = 0;   // and its control bits: 1 D-cache, 2 write buffer, 4 I-cache
    unsigned scaleShift = 0;  // its ticks to clocks: 1 at half rate issue (ArmCpu::saLateScale 2)
    bool busRead = false;  // a read or fill went to the bus: a waiting clock switch takes effect (cpuSa1100BusCharge)
    // The way a line with bits 15:5 of its address was last found or filled at, checked against the tag before the
    // segment is searched. A segment never holds a line twice, so this finds what the search would.
    uint8_t dHint[2048] = {}, iHint[2048] = {};

    SaLateModel() {
        if (!paPages) ERR("cannot alloc the late model's page maps");
        jitFetchPages = pages(SaMap::privilegedFetch);
        jitDataPages = pages(SaMap::privilegedData);
    }
    ~SaLateModel() { free(paPages); }
    SaLateModel(const SaLateModel &) = delete;
    SaLateModel &operator=(const SaLateModel &) = delete;

    uint32_t *pages(SaMap map) { return paPages + unsigned(map) * kPages; }

    // The PA of the line, or 1 before the page's first map record.
    static uint32_t linePa(const uint32_t *pages, uint32_t mva) {
        const uint32_t page = pages[mva >> 12];
        return page ? (page & ~1u) | (mva & 0xfe0u) : 1;
    }

    void reset() {
        for (auto &s : dTag) for (auto &t : s) t = 1;
        for (auto &s : iTag) for (auto &t : s) t = 1;
        std::memset(iTaken, 0, sizeof iTaken);
        std::memset(dDirty, 0, sizeof dDirty);
        std::memset(dVictim, 0, sizeof dVictim);
        std::memset(dMini, 0, sizeof dMini);
        std::memset(iVictim, 0, sizeof iVictim);
    }

    // A load or store: its charge at now. c and b are the page's, dc and w the control register's.
    uint32_t access(uint32_t mva, bool write, bool c, bool b, bool dc, bool w, uint64_t now, const uint32_t *map) {
        const unsigned set = (mva >> 5) & 7;
        const uint32_t base = mva & ~31u;
        uint32_t *tag = dTag[set];
        uint8_t &hint = dHint[(mva >> 5) & 2047];
        unsigned found = hint;
        if (tag[found] != base) {
            found = 34;
            for (unsigned i = 0; i < 34; ++i)
                if (tag[i] == base) {
                    found = i;
                    break;
                }
        }
        if (found != 34) {
            hint = uint8_t(found);
            if (found >= 32) dMini[set] = uint8_t((found & 1) ^ 1);
            if (write) dDirty[set][found] |= uint8_t(1u << ((mva & 31) / 16));
            return 0;
        }
        if (write) return wb.charge(w && b ? Sa1100Bus::bufferedWrite : Sa1100Bus::write, now);
        busRead = true;
        if (!(dc && c)) return wb.charge(Sa1100Bus::read, now);
        const unsigned index = b ? (dVictim[set] & 31) : 32 + dMini[set];
        uint32_t charge = 0;
        if (tag[index] != 1)
            for (unsigned half = 0; half < 2; ++half)
                if (dDirty[set][index] & (1u << half)) charge += wb.charge(Sa1100Bus::writeback, now + charge);
        tag[index] = base;
        hint = uint8_t(index);
        dDirty[set][index] = 0;
        dPa[set][index] = linePa(map, mva);
        dBufferable[set][index] = b;
        if (b) ++dVictim[set];
        else dMini[set] ^= 1;
        return charge + wb.charge(Sa1100Bus::fill, now + charge);
    }

    // An instruction fetch from a line not fetched just before: a hit anywhere in its segment, cached or not.
    uint32_t fetch(uint32_t mva, bool cached, uint64_t now, const uint32_t *map) {
        const unsigned set = (mva >> 5) & 7;
        const uint32_t base = mva & ~31u;
        uint32_t *tag = iTag[set];
        uint8_t &hint = iHint[(mva >> 5) & 2047];
        if (tag[hint] == base) return 0;
        for (unsigned i = 0; i < 64; ++i)
            if (tag[i] == base) {
                hint = uint8_t(i);
                return 0;
            }
        busRead = true;
        if (!cached) return wb.charge(Sa1100Bus::read, now);
        const unsigned half = (mva >> 5) & 15;
        const unsigned way = (iVictim[half]++ & 31) | ((half & 8) << 2);
        tag[way] = base;
        hint = uint8_t(way);
        iPa[set][way] = linePa(map, mva);
        iTaken[set][way] = false;
        return wb.charge(Sa1100Bus::fill, now);
    }

    uint32_t op(Sa1100LateOp o, uint32_t mva, uint64_t now) {
        const unsigned set = (mva >> 5) & 7;
        uint32_t charge = 0;
        switch (o) {
            case Sa1100LateOp::flushData:
                for (auto &s : dTag) for (auto &t : s) t = 1;
                std::memset(dDirty, 0, sizeof dDirty);
                break;
            case Sa1100LateOp::flushInstruction:
                for (auto &s : iTag) for (auto &t : s) t = 1;
                break;
            case Sa1100LateOp::flushDataEntry:
            case Sa1100LateOp::cleanDataEntry:
                for (unsigned i = 0; i < 34; ++i) {
                    if (dTag[set][i] != (mva & ~31u)) continue;
                    if (o == Sa1100LateOp::cleanDataEntry) {
                        for (unsigned half = 0; half < 2; ++half)
                            if (dDirty[set][i] & (1u << half)) charge += wb.charge(Sa1100Bus::writeback, now + charge);
                        dDirty[set][i] = 0;
                    } else {
                        dTag[set][i] = 1;
                        dDirty[set][i] = 0;
                    }
                }
                break;
            case Sa1100LateOp::drain:
                charge = wb.charge(Sa1100Bus::drain, now);
                break;
        }
        return charge;
    }
};

struct LateCost {
    static constexpr size_t kBytes = size_t(1) << 30;     // reserved; only what the ring uses is touched
    static constexpr size_t kRunAt = size_t(1) << 28;     // a JIT run starting past this settles first
    static constexpr size_t kSyncAt = size_t(1) << 29;    // so does a callback record past this
    // Reuse a small part of the log on XScale to keep the records in cache between settles.
    static constexpr size_t kXscaleRingBytes = size_t(32) << 10;
    static constexpr size_t kSaRingBytes = size_t(4) << 20;
    static constexpr size_t kTrimAt = size_t(16) << 20;   // a rewind returns the pages touched past this
#if defined(_WIN32)
    static constexpr size_t kCommitStep = size_t(1) << 20;  // Windows commits the log in steps as it's written
#endif
    static constexpr size_t kLocalAt = size_t(1) << 28;   // the guest thread's own records (cpuSa1100LateLocal)
    static constexpr unsigned kSpins = 200000;           // idle polls before the model thread sleeps
    static constexpr unsigned kAhead = 4;                 // lines the writer is ahead before the model reads
    static constexpr size_t kMarkBytes = 2 * kAhead * 64;  // the log between two marks at least
    static constexpr uint32_t kPaceAccess = 1u << 6;  // kAccess with the cost included in the PACE op
    enum : uint32_t { kAccess = 1, kRun = 2, kEnd = 3, kSync = 4, kFetch = 5, kOp = 6, kMap = 7 };
    enum : uint32_t { kMark = 6, kTake = 7 };  // XScale only (cpuPrvLateMark)
    ArmCpu *cpu = nullptr;
    // Guest thread.
    uint8_t *base = nullptr, *cursor = nullptr;
    uint8_t **where = nullptr;  // the write pointer: cursor, or the running JIT's slot
    uint64_t settles = 0, exitSettles = 0, slices = 0, debt = 0;
    alignas(64) std::atomic<uint64_t> settleSeq{0};
    uint8_t *settleEnd = nullptr;  // written before settleSeq, with settleRewind and stop
    bool settleRewind = false, stop = false;
    bool publish = false;  // the guest thread changed the model's state since the last JIT run started
    const uint8_t *runFrom = nullptr;   // the running JIT run's records start here,
    size_t runBefore = 0;               // plus this much before the log last went back to its base
    const uint8_t *markFrom = nullptr;  // the log since the last mark or end record starts here,
    size_t markBefore = 0;              // plus this much before the log last went back to its base
    bool marked = false;                // a mark's charges aren't taken yet
    bool allocates = false;             // a write-allocate page is in page
    uint64_t run = 0;                   // the same for all of the running JIT run
    uint64_t before = 0, open = 0;      // the most the log up to that mark and since it can charge (cpuPrvLateBound)
    uint32_t markSeq = 0;
    alignas(64) std::atomic<uint64_t> doneSeq{0};
    uint64_t handed = 0;  // the charges up to the last end record, written before doneSeq
    uint64_t markCharges = 0;  // the charges not handed over at the last mark, written before markDone
    std::atomic<uint32_t> markDone{0};
    std::atomic<bool> nudge{false};  // wakes the model thread without a settle
    alignas(64) std::atomic<uint32_t> sleeping{0};
    // The model thread sleeps on these when idle. Kept with the log, which a process can leave behind at exit
    // with the thread asleep.
    std::mutex sleepMutex;
    std::condition_variable sleepWake;
    std::thread thread;
    // Model thread; the guest thread reads and changes these only between a settle and its next record.
    alignas(64) uint64_t runBase = 0;  // the running JIT run's base clock + budget + 1 << 21
    bool runCharged = false;
    uint64_t sliceCharges = 0;  // charges made since the last end record: the model's clock runs ahead by them
    uint8_t *page = nullptr;    // per MVA page: 0x80 | cache costs index << 3 | policy, from the guest's records
    // StrongARM (sa): the model, and page holds 0x80 | B << 1 | C by VA page, from the guest's records.
    bool sa = false;
    uint8_t *settledAt = nullptr;  // the write pointer after the last StrongARM settle
    uint8_t *localFrom = nullptr;  // in local mode, the log's write pointer to go back to
    uint64_t localCharges = 0;     // in local mode, the charges since cpuSa1100LateLocal last handed them over
    SaLateModel *saModel = nullptr;
    // Recent data and fetch map records from the guest thread, indexed by MVA page.
    uint64_t saMaps[unsigned(SaMap::count)][64] = {};  // MVA page << 32 | PA page | 1
    uint64_t inlineRecords = 0, guestRecords = 0, wide = 0, charges = 0, unknownPages = 0, skipped = 0;
    uint64_t learnedCalls = 0, learnedPrefixes = 0, learnedAccesses = 0;
    // FROND_EXIT_STATS: where the model thread has read to, after each pass.
    std::atomic<const uint8_t *> readAt{nullptr};
    // Second choice when two active lines share a set. Check the full tag even after a reset or remap.
    alignas(64) uint8_t alternateWay[4096]{};
};

// FROND_EXIT_STATS: settle waits by reason (exit cause 0-11, 12 slice end, 13 the rest), with log2 buckets of the
// wait in ns, the log bytes still unread when the settle starts and the bytes since the last settle.
namespace {
struct LateWaits {
    static constexpr unsigned kReasons = 14, kBuckets = 26;
    uint64_t count[kReasons] = {}, ns[kReasons] = {}, unread[kReasons] = {}, since[kReasons] = {};
    uint64_t hist[kReasons][kBuckets] = {}, unreadHist[kBuckets] = {};
    unsigned reason = 13;
    const uint8_t *last = nullptr;
};
LateWaits &cpuPrvLateWaits() {
    static LateWaits w;
    return w;
}
}  // namespace

void cpuLateWaitsReport(bool reset) {
    LateWaits &w = cpuPrvLateWaits();
    if (reset) {
        const unsigned reason = w.reason;
        const uint8_t *last = w.last;
        w = LateWaits();
        w.reason = reason;
        w.last = last;
        return;
    }
    static const char *const names[LateWaits::kReasons] = {
        "budget end", "deadline", "slow path", "interpret", "fault", "data abort", "abort ended",
        "cold", "revalidated", "privilege", "swi", "stepped", "slice end", "other"};
    uint64_t all = 0, allNs = 0;
    for (unsigned i = 0; i < LateWaits::kReasons; i++) {
        if (!w.count[i]) continue;
        all += w.count[i];
        allNs += w.ns[i];
        fprintf(stderr, "late settles, %s: %llu, wait ns %llu (mean %.0f), unread bytes mean %.0f, bytes since last mean %.0f\n",
                names[i], (unsigned long long)w.count[i], (unsigned long long)w.ns[i], double(w.ns[i]) / w.count[i],
                double(w.unread[i]) / w.count[i], double(w.since[i]) / w.count[i]);
        fprintf(stderr, "late wait hist, %s:", names[i]);
        for (unsigned b = 0; b < LateWaits::kBuckets; b++)
            if (w.hist[i][b]) fprintf(stderr, " <%llu:%llu", 1ull << b, (unsigned long long)w.hist[i][b]);
        fprintf(stderr, "\n");
    }
    fprintf(stderr, "late settles: %llu, wait ns %llu\nlate unread bytes hist:", (unsigned long long)all,
            (unsigned long long)allNs);
    for (unsigned b = 0; b < LateWaits::kBuckets; b++)
        if (w.unreadHist[b]) fprintf(stderr, " <%llu:%llu", 1ull << b, (unsigned long long)w.unreadHist[b]);
    fprintf(stderr, "\n");
}
static FORCE_INLINE unsigned cpuPrvLog2Bucket(uint64_t v) {
    const unsigned b = v ? 64 - unsigned(__builtin_clzll(v)) : 0;
    return b < LateWaits::kBuckets ? b : LateWaits::kBuckets - 1;
}
// A record's first eight bytes, stored after its payload.
static FORCE_INLINE void cpuPrvLateRecord(uint8_t *c, uint32_t first, uint32_t second) {
    __atomic_store_n(reinterpret_cast<uint64_t *>(c), uint64_t(second) << 32 | first, __ATOMIC_RELEASE);
}
static void cpuPrvLateSync(struct ArmCpu *cpu, uint32_t kind = LateCost::kSync);
// Before the guest thread reads or changes the data cache model, its costs or the model thread's state: the
// model thread finishes first, and the next JIT run publishes the change.
static void cpuPrvLateQuiet(const struct ArmCpu *cpu);

// Zero belongs to slot 0. Give that slot the address of slot 1 so no lookup hits.
template <size_t N>
static void cpuPrvEmptyHint(uint32_t (&slots)[N], uint32_t stride) {
    std::memset(slots, 0, sizeof slots);
    slots[0] = stride;
}

static void cpuPrvJoinClear(struct ArmCpu *cpu) { cpuPrvEmptyHint(cpu->jitHint.join, 16); }

static void cpuPrvHintPagesClear(struct ArmCpu *cpu) {
    cpuPrvEmptyHint(cpu->jitHint.page, 4096);
    cpuPrvEmptyHint(cpu->jitHint.loadPage, 4096);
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
        cpuPrvEmptyHint(cpu->jitHint.load, 32);
        cpuPrvHintPagesClear(cpu);
        cpuPrvEmptyHint(cpu->jitHint.store, 16);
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
    return cost::coreIsXscale(core) ? &cpu->dcacheIndex : nullptr;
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
    const cost::Region region = cpuPrvPxaRegion(cpu, MMU_TRANSLATE_RESULT_PA(r));
    if (!cost::regionCached(region)) return -1;
    return int(cost::policyOf(cost::Core(cpu->costCore), mmu->transTablPA != MMU_DISABLED_TTP, mmu->dcOn,
                              MMU_TRANSLATE_RESULT_CACHEABLE(r), MMU_TRANSLATE_RESULT_BUFFERABLE(r),
                              MMU_TRANSLATE_RESULT_XSCALE_X(r)));
}

const uint32_t *cpuJitCostHint(struct ArmCpu *cpu) { return cpu->jitHint.load; }

unsigned cpuJitCostSetBits(const struct ArmCpu *cpu) {
    const unsigned bits = cost::cacheGeometry(cost::Core(cpu->costCore)).setBits;
    return bits > 5 ? bits : 5;
}

uint32_t cpuJitTreoBlockLimit(const ArmCpu *cpu) {
    if (cpu->delayProfile == CpuDelayProfile::treo680) return 8;
    return cpu->delayProfile == CpuDelayProfile::treo650 ? 1 : 0;
}

void cpuJitCostRunStart(struct ArmCpu *cpu, uint32_t budget, bool joins) {
    cpu->jitHint.halted = 0;
    // Without a batch the callbacks leave the model alone, and outside cpuPrvCycleJit their clock leaves
    // out jitRanNow; an impossible base sends every such store to them, as does a run counting in
    // fractions of a clock (!joins).
    cpu->jitHint.runBase = joins && cpu->cyclesInProgress && cpu->costInJitRun
                               ? int64_t(cpu->costClock + *cpu->cyclesInProgress + budget)
                               : INT64_MAX / 2;
    cpu->jitHint.budget = budget;
    if (cpu->lateOn) {
        // The run's base for its records' time field; a run outside a batch isn't charged.
        LateCost *L = cpu->late;
        if (unlikely(size_t(*L->where - L->base) > LateCost::kRunAt)) cpuPrvLateSync(cpu);
        const bool charged = cpu->cyclesInProgress && cpu->costInJitRun;
        const uint32_t word = LateCost::kRun << 24 | (charged ? 1 : 0);
        const uint64_t base = charged ? cpu->costClock + *cpu->cyclesInProgress + budget + (1u << 21) : 0;
        uint8_t *&c = *L->where;
        std::memcpy(c + 8, &base, 8);
        cpuPrvLateRecord(c, budget, word);
        c += 16;
        L->runFrom = c;
        L->runBefore = 0;
    }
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
template <class Now>
static FORCE_INLINE uint32_t cpuPrvBufferedStore(struct ArmCpu *cpu, cost::Core core, uint32_t va, cost::Policy p,
                                                 uint32_t drain, Now &&now) {
    cost::DataCacheState &s = cpu->dcache;
    // The store thunk's page entry (CostJitHint::page), XScale only (its write buffer is 8 deep).
    if (cpu->costJitHint && cost::coreIsXscale(core) && drain < 1024) {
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
    const cost::BufferedStore r = cost::writeBufferStore(s, core, va, now(), drain);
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

// An XScale store on an uncached page: notes the page for the store thunk (CostJitHint::page, policy 0) with the
// store's bus time, which the thunk charges as fillStall does.
static FORCE_INLINE void cpuPrvUncachedStorePage(struct ArmCpu *cpu, cost::Core core, uint32_t va, uint32_t fill) {
    if (!cpu->costJitHint || !cost::coreIsXscale(core) || fill >= 1024) return;
    const uint32_t entry = (va & ~0xfffu) | fill << 2;
    uint32_t &slot = cpu->jitHint.page[(va >> 12) & 1023];
    if (slot != entry) {
        cpu->hintClean = false;
        slot = entry;
        cpu->jitHint.state = &cpu->dcache;
        cpu->jitHint.index = cpuPrvCacheIndex(cpu);
    }
}

// A load on a cached page whose hinted way missed: dataCacheAccess and cpuPrvCacheStall as the general path
// runs them, without its branches. A line in another way is a hit; otherwise the set's victim is written back
// if dirty and the line filled. Returns the charge.
template <class Now>
static FORCE_INLINE uint32_t cpuPrvCachedLoad(struct ArmCpu *cpu, cost::Core core, uint32_t va, cost::Policy p,
                                              const cost::CacheCosts &k, Now &&now) {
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
    return cpuPrvCacheStall(cpu, core, e, k, now());
}

// Which of cacheCosts a cached region's pages take.
static FORCE_INLINE unsigned cpuPrvRegionCosts(cost::Region region) {
    return region == cost::sram ? 1 : region == cost::flash ? 2 : 0;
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
// costs is which cache costs the page's region takes (cpuPrvRegionCosts).
static void cpuPrvLiteAccess(struct ArmCpu *cpu, uint32_t va, cost::Policy p, unsigned costs, bool write) {
    const cost::Core core = cost::Core(cpu->costCore);
    if (cpu->costJitHint) cpuPrvNoteAccessPolicy(cpu, va, p);
    const cost::CacheCosts &k = cpu->cacheCosts[costs];
    uint32_t charge = 0;
    if (!cost::policyCached(p)) {
        charge = write ? (p == cost::Policy::buffered ? 0 : k.uncachedStore)
                       : costs == 2 ? cpu->liteFlashLoad : k.uncachedLoad;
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

// The full model: a loaded page's policy (write-allocate as write-back, which only stores tell apart) and which of the
// cache costs it takes, for cpuJitPlainLoad.
static FORCE_INLINE void cpuPrvFullLoadPage(struct ArmCpu *cpu, uint32_t va, cost::Policy p, unsigned costs) {
    if (!cpu->costJitHint) return;
    const uint32_t entry = (va & ~0xfffu) | costs << 2 | uint32_t(std::min(p, cost::Policy::writeBack));
    uint32_t &slot = cpu->jitHint.loadPage[(va >> 12) & 1023];
    if (slot == entry) return;
    cpu->hintClean = false;
    slot = entry;
}

// The full model's charge for a load or store at va on a cached region's page under policy p, with costs k
// and the model's clock from now(). The guest thread's accesses and the late charge model thread's alike.
template <class Now>
static FORCE_INLINE uint32_t cpuPrvFullAccess(struct ArmCpu *cpu, cost::Core core, uint32_t va, cost::Policy p,
                                              const cost::CacheCosts &k, bool write, Now &&now) {
    // A load hit or write-back store hit leaves the bus and write buffer alone.
    if (cost::policyCached(p) && (!write || p >= cost::Policy::writeBack)) {
        uint32_t &line = cpuPrvHintedLine(cpu, core, va);
        if (cpuPrvLineMatches(line, va)) {
            if (write) line |= (va & 16) ? cost::kLineDirtyHigh : cost::kLineDirtyLow;
            if (cpu->costJitHint) cpuPrvHintNote(cpu, va, p, line);
            return 0;
        }
    }
    // Everything but a write-allocate store miss takes a shorter path that gives the same results.
    if (!cost::policyCached(p)) {
        if (write && p == cost::Policy::buffered) return cpuPrvBufferedStore(cpu, core, va, p, k.buffered, now);
        if (write) cpuPrvUncachedStorePage(cpu, core, va, k.uncachedStore);
        return cost::fillStall(cpu->dcache.busFreeAt, now(), write ? k.uncachedStore : k.uncachedLoad);
    }
    if (!write || p != cost::Policy::writeBackAllocate)
        return write ? cpuPrvBufferedStore(cpu, core, va, p, k.buffered, now) : cpuPrvCachedLoad(cpu, core, va, p, k, now);
    const uint64_t at = now();
    const cost::CacheEvents e = cost::dataCacheAccessHinted(cpu->dcache, core, va, p, write, at, cpu->dcacheHint,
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
        return 0;
    }
    const uint32_t charge = cpuPrvCacheStall(cpu, core, e, k, at);
    if (buffer) cpuPrvJoinNote(cpu, core, va & ~15u, e.buffered);
    return charge;
}

// ---- Late charges ----

static FORCE_INLINE void cpuPrvLateRelax() {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__)
    __builtin_ia32_pause();
#endif
}

static FORCE_INLINE uint64_t cpuPrvLateLoad(const uint8_t *p) {
    return __atomic_load_n(reinterpret_cast<const uint64_t *>(p), __ATOMIC_RELAXED);
}

static FORCE_INLINE void cpuPrvLateClear(const uint8_t *p) {
    __atomic_store_n(reinterpret_cast<uint64_t *>(const_cast<uint8_t *>(p)), uint64_t(0), __ATOMIC_RELAXED);
}

// Runs the model over the records from p to end (a record that starts before end is taken whole) and zeroes
// them. Returns where it stopped. Model thread.
static const uint8_t *cpuPrvLateProcessSa(LateCost *L, const uint8_t *p, const uint8_t *end);

// Keep one copy of the full bus and cache path outside the loop over hits.
static __attribute__((noinline)) uint32_t cpuPrvLateFull(struct ArmCpu *cpu, uint32_t va, uint32_t info,
                                                        bool write, uint64_t at) {
    return cpuPrvFullAccess(cpu, cost::Core(cpu->costCore), va, cost::Policy(info & 7),
                            cpu->cacheCosts[(info >> 3) & 3], write, [=] { return at; });
}

// The set hint missed. A write-back page only needs another way, a buffered store or a line fill.
// Both XScale geometries have eight buffer slots. The page selects the actual region costs.
template <cost::Core geometry>
static __attribute__((noinline)) uint32_t cpuPrvLateMiss(ArmCpu *cpu, uint32_t va, uint8_t info, bool write, uint64_t at) {
    const auto policy = cost::Policy(info & 7);
    if (unlikely(policy != cost::Policy::writeBack || cpu->costJitHint))
        return cpuPrvLateFull(cpu, va, info, write, at);

    constexpr auto g = cost::cacheGeometry(geometry);
    const unsigned set = (va >> 5) & ((1u << g.setBits) - 1);
    auto &s = cpu->dcache;
    auto *index = cpuPrvCacheIndex(cpu);
    const int way = cost::detail::findWay(s, g, va, index);
    if (likely(way >= 0)) {
        cpu->dcacheHint[set] = uint8_t(way);
        if (write) s.line[set * g.ways + way] |= cost::kLineDirtyLow << ((va >> 4) & 1);
        return 0;
    }
    const auto &k = cpu->cacheCosts[(info >> 3) & 3];
    if (write) return cost::writeBufferStore(s, geometry, va, at, k.buffered).stall;
    cost::CacheEvents e;
    auto &line = cost::detail::allocate(s, g, va, true, e, index);
    cpu->dcacheHint[set] = uint8_t(&line - (s.line + set * g.ways));
    e.fills = 1;
    return cost::cacheStall(s, geometry, e, k, at);
}

template <cost::Core geometry, bool single = false>
static FORCE_INLINE void cpuPrvLateXscaleAccess(LateCost *L, ArmCpu *cpu, const uint8_t *page, uint32_t va,
                                                uint32_t t, uint64_t base, uint64_t &charges,
                                                uint64_t &inl, uint64_t &wide) {
    const uint8_t info = page[va >> 12];
    if (unlikely(!info)) {
        L->unknownPages++;
        return;
    }
    const bool write = t & (1u << 22);
    const auto hitPolicy = write ? cost::Policy::writeBack : cost::Policy::writeThrough;
    const bool cached = cost::Policy(info & 7) >= hitPolicy;
    // The top byte gives the run length in bytes. With no run, bit 23 adds one word.
    const unsigned extra = single ? 0 : (t >> 24) ? (t >> 24) / 4 - 1 : (t >> 23);
    wide += extra;
    for (unsigned i = 0; i <= extra;) {
        const uint32_t addr = va + i * 4;
        uint32_t &line = cpuPrvHintedLine(cpu, geometry, addr);
        // A read or a store to an already dirty half leaves the line alone. Late charges keep no JIT hints.
        static_assert(cost::kLineDirtyHigh == (cost::kLineDirtyLow << 1));
        uint32_t dirty = (uint32_t(write) * cost::kLineDirtyLow) << ((addr >> 4) & 1);
        if (likely(cached && cpuPrvLineMatches(line, addr))) {
            // A run of hits in one line leaves the same way selected. The first and last
            // words cover both dirty halves if the run crosses the midpoint.
            if (extra > i) {
                const unsigned n = std::min(extra - i, 7u - ((addr >> 2) & 7));
                i += n;
                dirty |= (uint32_t(write) * cost::kLineDirtyLow) << (((addr + 4 * n) >> 4) & 1);
            }
            if (unlikely(dirty & ~line)) line |= dirty;
        } else {
            constexpr auto g = cost::cacheGeometry(geometry);
            const unsigned set = (addr >> 5) & ((1u << g.setBits) - 1);
            const uint32_t tag = addr >> 5;
            auto &way = L->alternateWay[(tag ^ (tag >> 12)) & 4095];
            auto &found = cpu->dcache.line[set * g.ways + (way & (g.ways - 1))];
            if (cached && cpuPrvLineMatches(found, addr)) {
                cpu->dcacheHint[set] = way & (g.ways - 1);
                if (dirty & ~found) found |= dirty;
            } else {
                const uint64_t at = base - (t & 0x3fffffu) + charges;
                charges += cpuPrvLateMiss<geometry>(cpu, addr, info, write, at);
                way = cpu->dcacheHint[set];
            }
        }
        ++i;
    }
    ++inl;
}

#if defined(FROND_DYNARMIC) && defined(__linux__) && (defined(__aarch64__) || (defined(__x86_64__) && !defined(__ANDROID__)))
// Check every line before changing any. A miss needs the original access order
// for replacements, write buffers and the clock at each transfer.
template <cost::Core geometry>
static bool cpuPrvLateResident(ArmCpu *cpu, const uint8_t *page, const Dynarmic::FrondCall::Events &events,
                               uint32_t sp) {
    constexpr auto g = cost::cacheGeometry(geometry);
    const auto &lines = events.lines[(sp >> 2) & 7];
    unsigned slots[Dynarmic::FrondCall::Events::max_lines];
    if (lines.size() > Dynarmic::FrondCall::Events::max_lines || cpu->costJitHint) return false;

    auto &dc = cpu->dcache;
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto &line = lines[i];
        const uint32_t address = line.address + (line.stack ? sp : 0);
        const auto info = page[address >> 12];
        const auto policy = line.dirty ? cost::Policy::writeBack : cost::Policy::writeThrough;
        if (!info || cost::Policy(info & 7) < policy) return false;
        const unsigned set = (address >> 5) & ((1u << g.setBits) - 1);
        int way = cpu->dcacheHint[set] & (g.ways - 1);
        if (!cpuPrvLineMatches(dc.line[set * g.ways + way], address)) {
            way = cost::detail::findWay(dc, g, address, cpuPrvCacheIndex(cpu));
            if (way < 0) return false;
        }
        slots[i] = set * g.ways + way;
    }
    for (size_t i = 0; i < lines.size(); ++i) {
        const unsigned slot = slots[i];
        cpu->dcacheHint[slot / g.ways] = slot & (g.ways - 1);
        dc.line[slot] |= lines[i].dirty * cost::kLineDirtyLow;
    }
    return true;
}

template <cost::Core geometry>
static __attribute__((noinline)) uint64_t cpuPrvLateCall(LateCost *L, const Dynarmic::FrondCall::Events &events,
                                                        uint32_t sp, uint32_t ticks, uint64_t base, uint64_t charges) {
    if (cpuPrvLateResident<geometry>(L->cpu, L->page, events, sp)) {
        L->inlineRecords += events.count;
        L->wide += events.words - events.count;
    } else {
        uint64_t inl = 0, wide = 0;
        for (uint32_t n = 0; n < events.count; ++n) {
            const auto &row = events.pack->rows[n];
            const uint32_t va = row.address + (row.stack ? sp : 0);
            cpuPrvLateXscaleAccess<geometry>(L, L->cpu, L->page, va, row.tag + ticks, base, charges, inl, wide);
        }
        L->inlineRecords += inl;
        L->wide += wide;
    }
    return charges;
}
#endif

// Keep the loop over grouped transfers out of the single access path.
template <cost::Core geometry>
static __attribute__((noinline)) void cpuPrvLateRun(LateCost *L, uint32_t va, uint32_t t, uint64_t base,
                                                   uint64_t &charges, uint64_t &inl, uint64_t &wide) {
    cpuPrvLateXscaleAccess<geometry>(L, L->cpu, L->page, va, t, base, charges, inl, wide);
}

template <cost::Core geometry>
static const uint8_t *cpuPrvLateProcessXscale(LateCost *L, const uint8_t *p, const uint8_t *end) {
    struct ArmCpu *cpu = L->cpu;
    uint64_t charges = L->sliceCharges, base = L->runBase, inl = 0, wide = 0;
    bool charged = L->runCharged;
    uint8_t *const page = L->page;
    while (p < end) {
        // A record the writer is past shows up at once; one not there yet is on its way.
        uint64_t rec = cpuPrvLateLoad(p);
        while (unlikely(!(rec >> 32))) {
            cpuPrvLateRelax();
            rec = cpuPrvLateLoad(p);
        }
        const uint32_t va = uint32_t(rec), t = uint32_t(rec >> 32);
        if (likely(!(t >> 24) || t >= (8u << 24))) {
            // Generated code's record: the address, then the run's ticks left less the block's through the
            // access, plus 1 << 21, bit 22 for a store, bit 23 for 64 bits. The top byte
            // holds the byte count for an LDM or STM (8 to 64). Tags 1 to 7 are control records.
            cpuPrvLateClear(p);
            p += 8;
            if (unlikely(!charged)) {
                L->skipped++;
                continue;
            }
            if (likely(t < (1u << 23)))
                cpuPrvLateXscaleAccess<geometry, true>(L, cpu, page, va, t, base, charges, inl, wide);
            else
                cpuPrvLateRun<geometry>(L, va, t, base, charges, inl, wide);
            continue;
        }
        // The guest thread stores the first word last with a release: the payload is there after this load.
        (void)__atomic_load_n(reinterpret_cast<const uint64_t *>(p), __ATOMIC_ACQUIRE);
        cpuPrvLateClear(p);
        switch (t >> 24) {
#if defined(FROND_DYNARMIC) && defined(__linux__) && (defined(__aarch64__) || (defined(__x86_64__) && !defined(__ANDROID__)))
            case Dynarmic::FrondCall::record_kind: {
                const auto *events = reinterpret_cast<const Dynarmic::FrondCall::Events *>(cpuPrvLateLoad(p + 8));
                cpuPrvLateClear(p + 8);
                p += 16;
                if (charged)
                    charges = cpuPrvLateCall<geometry>(L, *events, va, t & 65535, base, charges);
                else
                    L->skipped += events->count;
                if (events == &events->pack->events.back()) ++L->learnedCalls;
                else ++L->learnedPrefixes;
                L->learnedAccesses += events->words;
                events->pack->drop();
                break;
            }
#endif
            case LateCost::kAccess: {
                const uint64_t now = cpuPrvLateLoad(p + 8);
                cpuPrvLateClear(p + 8);
                p += 16;
                const cost::Policy policy = cost::Policy((t >> 1) & 7);
                const unsigned costs = (t >> 4) & 3;
                page[va >> 12] = uint8_t(0x80 | costs << 3 | unsigned(policy));
                // PACE includes the access in its instruction cost. The cache and bus still see it.
                const auto charge = cpuPrvLateFull(cpu, va, page[va >> 12], t & 1, now + charges);
                if (!(t & LateCost::kPaceAccess)) charges += charge;
                L->guestRecords++;
                break;
            }
            case LateCost::kRun:
                base = cpuPrvLateLoad(p + 8);
                cpuPrvLateClear(p + 8);
                p += 16;
                charged = t & 1;
                break;
            case LateCost::kEnd:
                p += 8;
                L->handed = charges;
                L->charges += charges;
                charges = 0;
                break;
            case LateCost::kMark:
                p += 8;
                L->markCharges = charges;
                L->markDone.store(va, std::memory_order_release);
                break;
            case LateCost::kTake: {
                // The guest's clock has these from here on.
                const uint64_t taken = cpuPrvLateLoad(p + 8);
                cpuPrvLateClear(p + 8);
                p += 16;
                L->charges += taken;
                charges -= taken;
                break;
            }
            default:
                p += 8;
                break;
        }
    }
    L->sliceCharges = charges;
    L->runBase = base;
    L->runCharged = charged;
    L->inlineRecords += inl;
    L->wide += wide;
    return p;
}

static const uint8_t *cpuPrvLateProcess(LateCost *L, const uint8_t *p, const uint8_t *end) {
    if (L->sa) return cpuPrvLateProcessSa(L, p, end);
    if (cost::Core(L->cpu->costCore) == cost::Core::pxa310)
        return cpuPrvLateProcessXscale<cost::Core::pxa310>(L, p, end);
    // PXA25x and PXA27x both have 32 sets of 32 ways.
    return cpuPrvLateProcessXscale<cost::Core::pxa27x>(L, p, end);
}

// The StrongARM's records (cpuSa1100SetLate). Generated code's: a data access as the XScale's, or with bits 22
// and 23 both set the first fetch from a line (A32::UserConfig::frond_late_fetch_lines), both by VA, which the
// run's PID makes an MVA. The guest thread's, by MVA with the clock: kAccess (bit 0 store, 1 C, 2 B, 3 D-cache on,
// 4 write buffer on), kFetch (bit 0 cached), kOp (the Sa1100LateOp), and kRun (the base, PID >> 25 << 8 and the
// control bits of SaLateModel::ctl, with privilege in bit 4). kMap gives an MVA page's PA page in place of
// the clock, with the map in bits 2:0.
static const uint8_t *cpuPrvLateProcessSa(LateCost *L, const uint8_t *p, const uint8_t *end) {
    SaLateModel &m = *L->saModel;
    uint64_t charges = L->sliceCharges, base = L->runBase, inl = 0;
    uint8_t *const page = L->page;
    while (p < end) {
        uint64_t rec = cpuPrvLateLoad(p);
        while (unlikely(!(rec >> 32))) {
            cpuPrvLateRelax();
            rec = cpuPrvLateLoad(p);
        }
        const uint32_t va = uint32_t(rec), t = uint32_t(rec >> 32);
        if (likely(!(t >> 24))) {
            cpuPrvLateClear(p);
            p += 8;
            const uint64_t now = base - (uint64_t(t & 0x3fffffu) << m.scaleShift) + charges;
            const uint32_t mva = va < 0x02000000u ? va | m.pid : va;
            // Generated code runs only code its translation found cacheable (cpuPrvJitFetchMva).
            if ((t & (3u << 22)) == (3u << 22)) {
                // The record's clock is the instruction's start; the fetch sees its first clock (cpuCycleArm).
                charges += m.fetch(mva, m.ctl & 4, now + 1, m.jitFetchPages);
            } else {
                uint8_t info = page[mva >> 12];
                if (unlikely(!info)) {
                    // Not seen through the guest thread yet: RAM's usual cacheable, bufferable mapping.
                    L->unknownPages++;
                    info = 3;
                }
                charges += m.access(mva, t & (1u << 22), info & 1, info & 2, m.ctl & 1, m.ctl & 2, now, m.jitDataPages);
            }
            ++inl;
            continue;
        }
        (void)__atomic_load_n(reinterpret_cast<const uint64_t *>(p), __ATOMIC_ACQUIRE);
        cpuPrvLateClear(p);
        switch (t >> 24) {
            case LateCost::kAccess:
            case LateCost::kFetch:
            case LateCost::kOp: {
                const uint64_t now = cpuPrvLateLoad(p + 8) + charges;
                cpuPrvLateClear(p + 8);
                p += 16;
                L->guestRecords++;
                if (t >> 24 == LateCost::kAccess) {
                    page[va >> 12] = uint8_t(0x80 | (t >> 1 & 3));
                    charges += m.access(va, t & 1, t & 2, t & 4, t & 8, t & 16, now, m.pages(SaMap::data));
                } else if (t >> 24 == LateCost::kFetch) {
                    charges += m.fetch(va, t & 1, now, m.pages(SaMap::fetch));
                } else {
                    charges += m.op(Sa1100LateOp(t & 0xff), va, now);
                }
                break;
            }
            case LateCost::kMap: {
                const uint64_t pa = cpuPrvLateLoad(p + 8);
                cpuPrvLateClear(p + 8);
                p += 16;
                m.pages(SaMap(t & 7))[va >> 12] = uint32_t(pa) | 1;
                break;
            }
            case LateCost::kRun:
                base = cpuPrvLateLoad(p + 8);
                cpuPrvLateClear(p + 8);
                p += 16;
                m.pid = (t >> 8 & 0x3f) << 25;
                m.ctl = t & 7;
                m.scaleShift = (t >> 3) & 1;
                m.jitFetchPages = m.pages(t & 16 ? SaMap::privilegedFetch : SaMap::userFetch);
                m.jitDataPages = m.pages(t & 16 ? SaMap::privilegedData : SaMap::userData);
                break;
            case LateCost::kEnd: {
                p += 8;
                L->handed = charges;
                L->charges += charges;
                charges = 0;
                break;
            }
            default:
                p += 8;
                break;
        }
    }
    L->sliceCharges = charges;
    L->runBase = base;
    L->inlineRecords += inl;
    return p;
}

static void cpuPrvLateThread(LateCost *L) {
    const uint8_t *p = L->base;
    uint64_t done = 0;
    unsigned spins = 0;
    for (;;) {
        const uint64_t seq = L->settleSeq.load(std::memory_order_acquire);
        if (seq != done) {
            // Everything up to settleEnd is written.
            p = cpuPrvLateProcess(L, p, L->settleEnd);
            if (L->settleRewind) p = L->base;
            if (unlikely(cpuExitStatsOn)) L->readAt.store(p, std::memory_order_relaxed);
            const bool stop = L->stop;
            done = seq;
            L->doneSeq.store(done, std::memory_order_release);
            if (stop) return;
            spins = 0;
            continue;
        }
        // The writer is past the cache lines before one with a record. The model thread waits until it's
        // kAhead lines on: reading the line the writer is in takes it from the writer's core at every record.
        const uint8_t *const line =
            reinterpret_cast<const uint8_t *>((reinterpret_cast<uintptr_t>(p) | 63) + 1 + 64 * (LateCost::kAhead - 1));
        if (cpuPrvLateLoad(line) | cpuPrvLateLoad(line + 8)) {
            // Pairs with the guest thread's release before the record: its changes to the model are seen.
            std::atomic_thread_fence(std::memory_order_acquire);
            p = cpuPrvLateProcess(L, p, line);
            if (unlikely(cpuExitStatsOn)) L->readAt.store(p, std::memory_order_relaxed);
            spins = 0;
            continue;
        }
        if (++spins < LateCost::kSpins) {
            cpuPrvLateRelax();
            continue;
        }
        // Nothing for a while (a pause, an idle guest): sleep until the guest thread settles.
        std::unique_lock<std::mutex> lock(L->sleepMutex);
        L->sleeping.store(1, std::memory_order_seq_cst);
        L->sleepWake.wait(lock, [&] {
            return L->settleSeq.load(std::memory_order_seq_cst) != done || L->nudge.load(std::memory_order_relaxed);
        });
        L->nudge.store(false, std::memory_order_relaxed);
        L->sleeping.store(0, std::memory_order_seq_cst);
        spins = 0;
    }
}

#if defined(_WIN32)
// Windows reserves the log and commits it in steps from an exception handler as the writer reaches each one; the
// page after it is never committed, which stops a run that fills it. Logs are listed for the handler.
static constexpr unsigned kLateLogsMost = 16;
static std::atomic<uint8_t *> lateLogs[kLateLogsMost];

static LONG CALLBACK cpuPrvLateCommit(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *r = info->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *const at = reinterpret_cast<uint8_t *>(r->ExceptionInformation[1]);
    for (auto &slot : lateLogs) {
        uint8_t *const base = slot.load(std::memory_order_acquire);
        if (!base || at < base || at >= base + LateCost::kBytes) continue;
        uint8_t *const step = base + (size_t(at - base) & ~(LateCost::kCommitStep - 1));
        if (!VirtualAlloc(step, LateCost::kCommitStep, MEM_COMMIT, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static uint8_t *cpuPrvLateMap() {
    static std::once_flag once;
    std::call_once(once, [] {
        if (!AddVectoredExceptionHandler(1, cpuPrvLateCommit)) ERR("cannot add the late charge log handler");
    });
    auto *m = static_cast<uint8_t *>(VirtualAlloc(nullptr, LateCost::kBytes + 4096, MEM_RESERVE, PAGE_NOACCESS));
    if (!m) ERR("cannot reserve the late charge log");
    for (auto &slot : lateLogs) {
        uint8_t *none = nullptr;
        if (slot.compare_exchange_strong(none, m, std::memory_order_acq_rel)) return m;
    }
    ERR("too many late charge logs");
    return nullptr;
}

static void cpuPrvLateUnmap(uint8_t *m) {
    for (auto &slot : lateLogs) {
        uint8_t *mine = m;
        if (slot.compare_exchange_strong(mine, nullptr, std::memory_order_acq_rel)) break;
    }
    VirtualFree(m, 0, MEM_RELEASE);
}

// Returns the log's pages from at up to end; they read as zero when next committed.
static void cpuPrvLateTrim(uint8_t *at, uint8_t *end) { VirtualFree(at, size_t(end - at), MEM_DECOMMIT); }
#else
static uint8_t *cpuPrvLateMap() {
    // A guard page after the log stops a run that fills it.
    void *m = mmap(nullptr, LateCost::kBytes + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                   -1, 0);
    if (m == MAP_FAILED) ERR("cannot map the late charge log");
    mprotect(static_cast<uint8_t *>(m) + LateCost::kBytes, 4096, PROT_NONE);
    return static_cast<uint8_t *>(m);
}

static void cpuPrvLateUnmap(uint8_t *m) { munmap(m, LateCost::kBytes + 4096); }

// Returns the log's pages from at up to end; they read as zero after.
static void cpuPrvLateTrim(uint8_t *at, uint8_t *end) { madvise(at, size_t(end - at), MADV_DONTNEED); }
#endif

static void cpuPrvLateStart(struct ArmCpu *cpu) {
    LateCost *L = new LateCost;
    L->cpu = cpu;
    uint8_t *const m = cpuPrvLateMap();
    L->base = L->cursor = m;
    L->markFrom = m;
    L->where = &L->cursor;
    L->page = static_cast<uint8_t *>(calloc(size_t(1) << 20, 1));
    if (!L->page) ERR("cannot alloc late charge pages");
    cpu->late = L;
    L->thread = std::thread(cpuPrvLateThread, L);
}

// Settles: ends the log with a sync or end record and waits for the model thread to reach it. The model's
// state and counters are the guest thread's to read and change until it writes the next record. After an end
// record the charges since the last one are in handed.
static void cpuPrvLateSync(struct ArmCpu *cpu, uint32_t kind) {
    LateCost *L = cpu->late;
    uint8_t *&c = *L->where;
    cpuPrvLateRecord(c, 0, kind << 24);
    c += 8;
    const bool rewind = size_t(c - L->base) > (L->sa ? LateCost::kSaRingBytes : LateCost::kXscaleRingBytes);
    L->settleEnd = c;
    L->settleRewind = rewind;
    const uint64_t seq = ++L->settles;
    L->settleSeq.store(seq, std::memory_order_seq_cst);
    if (unlikely(L->sleeping.load(std::memory_order_seq_cst))) {
        // Taking the lock waits out a model thread between its check and its wait.
        { std::lock_guard<std::mutex> lock(L->sleepMutex); }
        L->sleepWake.notify_all();
    }
    if (unlikely(cpuExitStatsOn)) {
        LateWaits &w = cpuPrvLateWaits();
        const unsigned r = w.reason;
        w.reason = 13;
        const uint8_t *read = L->readAt.load(std::memory_order_relaxed);
        if (!read || read > c) read = L->base;
        const uint64_t unread = uint64_t(c - read);
        const uint8_t *from = w.last && w.last <= c ? w.last : L->base;
        const auto t0 = std::chrono::steady_clock::now();
        while (L->doneSeq.load(std::memory_order_acquire) != seq) cpuPrvLateRelax();
        const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - t0).count());
        w.count[r]++;
        w.ns[r] += ns;
        w.hist[r][cpuPrvLog2Bucket(ns)]++;
        w.unread[r] += unread;
        w.unreadHist[cpuPrvLog2Bucket(unread)]++;
        w.since[r] += uint64_t(c - from);
        w.last = rewind ? L->base : c;
    }
    while (L->doneSeq.load(std::memory_order_acquire) != seq) cpuPrvLateRelax();
    if (rewind) {
        // The model thread has read and zeroed the log up to c.
        if (size_t(c - L->base) > LateCost::kTrimAt) {
            uint8_t *const end = reinterpret_cast<uint8_t *>((reinterpret_cast<uintptr_t>(c) + 4095) & ~uintptr_t(4095));
            cpuPrvLateTrim(L->base + LateCost::kTrimAt, end);
        }
    }
    if (kind == LateCost::kEnd) {
        // Everything is handed over, a mark's charges with it.
        L->marked = false;
        L->before = L->open = 0;
        L->markBefore = 0;
        L->markFrom = c;
    } else {
        // A snapshot's sync doesn't move the next mark.
        L->markFrom += 8;
    }
    if (rewind) {
        L->markBefore += size_t(c - L->markFrom);
        L->runBefore += size_t(c - L->runFrom);
        L->markFrom = L->runFrom = c = L->base;
    }
}

// Late charges come due at once when the guest settles, so what the log can charge is kept under lateMost, the
// machine's largest clock step. Nothing here looks at the charges themselves: a run's clocks and records bound them
// (cpuPrvLateBound), and the next run is only as long as the rest of lateMost lasts at the dearest code there is.
static FORCE_INLINE uint32_t cpuPrvLateClock(const struct ArmCpu *cpu) { return cpu->lateClock[cpu->late->allocates]; }

// Takes everything now, between or inside instructions.
static void cpuPrvLateTakeAll(struct ArmCpu *cpu) {
    LateCost *L = cpu->late;
    cpuPrvLateSync(cpu, LateCost::kEnd);
    cpu->jitHint.pending += uint32_t(L->handed);
    L->exitSettles++;
}

// The next run's most clocks, up to want. cpuPrvLateMark and cpuPrvLateCount leave it a quarter of lateMost or more.
uint32_t cpuLateRunBudget(struct ArmCpu *cpu, uint32_t want) {
    LateCost *L = cpu->late;
    const uint64_t most = cpu->lateMost;
    // More can be outstanding than lateMost after it drops (cpuSetCostClocks).
    const uint64_t left = std::min(most - std::min(most, L->before + L->open),
                                   most / 4 * 3 - std::min(most / 4 * 3, L->open));
    const uint32_t clock = cpuPrvLateClock(cpu);
    want = std::min(want, cpuLateMaxBudget);
    if (uint64_t(want) * clock > left) want = uint32_t(std::max<uint64_t>(left / clock, 1));
    L->run = uint64_t(want) * clock;
    return want;
}

// A run of ran clocks ended at its budget. Once half of lateMost is used up, takes the charges up to the last mark and
// marks again. The model thread has usually passed the last mark by then, so this rarely waits. It only reads kAhead
// lines behind the writer, so with less log than that since the mark the run settles in full instead.
static void cpuPrvLateMark(struct ArmCpu *cpu, uint32_t ran) {
    LateCost *L = cpu->late;
    uint8_t *&c = *L->where;
    const size_t bytes = size_t(c - L->markFrom) + L->markBefore;
    uint64_t run = uint64_t(ran) * cpuPrvLateClock(cpu);
#ifdef FROND_DYNARMIC
    // Without FCSE a record is one access.
    const size_t logged = size_t(c - L->runFrom) + L->runBefore;
    if (!jitXscaleFcse(cpu->jit)) run = std::min(run, uint64_t(logged) / 8 * cpu->lateAccess);
#endif
    L->open += run;
    const uint64_t most = cpu->lateMost;
    if (L->before + L->open <= most / 2) return;
    if (bytes < LateCost::kMarkBytes && L->before + L->open <= most / 4 * 3 && L->open <= most / 2) return;
    if (bytes < LateCost::kMarkBytes || L->open > most / 4 * 3) {
        cpuPrvLateTakeAll(cpu);
        return;
    }
    if (L->marked) {
        while (L->markDone.load(std::memory_order_acquire) != L->markSeq) {
            if (unlikely(L->sleeping.load(std::memory_order_relaxed))) {
                { std::lock_guard<std::mutex> lock(L->sleepMutex); L->nudge.store(true, std::memory_order_relaxed); }
                L->sleepWake.notify_all();
            }
            cpuPrvLateRelax();
        }
        const uint64_t taken = L->markCharges;
        cpu->jitHint.pending += uint32_t(taken);
        std::memcpy(c + 8, &taken, 8);
        cpuPrvLateRecord(c, 0, LateCost::kTake << 24);
        c += 16;
    }
    cpuPrvLateRecord(c, ++L->markSeq, LateCost::kMark << 24);
    c += 8;
    L->marked = true;
    L->before = L->open;
    L->open = 0;
    L->markBefore = 0;
    L->markFrom = c;
}

// A StrongARM log left local between spans (runStrongArmLate) goes back to the model thread before a sync.
static void cpuPrvSaLocalOff(struct ArmCpu *cpu) {
    if (cpu->late && cpu->late->localFrom) cpuSa1100LateLocal(cpu, false);
}

static void cpuPrvLateQuiet(const struct ArmCpu *cpu) {
    if (!cpu->lateOn) return;
    cpuPrvSaLocalOff(const_cast<struct ArmCpu *>(cpu));
    cpuPrvLateSync(const_cast<struct ArmCpu *>(cpu));
    cpu->late->publish = true;
}

// Settles and moves the charges so far into the debt the next batches pay. Guest thread, outside a JIT run.
static void cpuPrvLateToDebt(struct ArmCpu *cpu) {
    cpuPrvSaLocalOff(cpu);
    LateCost *L = cpu->late;
    cpuPrvLateSync(cpu, LateCost::kEnd);
    cpu->lateDebt += L->handed;
    L->debt += L->handed;
}

// Stops the model thread and frees the log. Its charges not yet handed over are dropped.
static void cpuPrvLateStop(struct ArmCpu *cpu) {
    LateCost *L = cpu->late;
    if (!L) return;
    cpuPrvSaLocalOff(cpu);
    L->stop = true;
    cpuPrvLateSync(cpu);
    L->thread.join();
    cpuPrvLateUnmap(L->base);
    free(L->page);
    delete L->saModel;
    delete L;
    cpu->late = nullptr;
    cpu->lateOn = false;
    cpu->lateDebt = 0;
}

// A callback's access on a cached region's page: the record carries the policy, the costs and the clock.
// The first page whose store misses fill makes a run's clocks dearer: settles, and ends the run at the next link.
static __attribute__((noinline)) void cpuPrvLateAllocates(struct ArmCpu *cpu) {
    cpuPrvLateTakeAll(cpu);
    cpu->late->allocates = true;
#ifdef FROND_DYNARMIC
    if (cpu->costInJitRun) jitEndRun(cpu->jit);
#endif
}

// A run's clocks count its own accesses. The interpreter's are counted here, and settle on the way.
static FORCE_INLINE void cpuPrvLateCount(struct ArmCpu *cpu) {
    LateCost *L = cpu->late;
    L->open += cpu->lateAccess;
    if (likely(L->open <= cpu->lateMost / 2 && L->before + L->open <= cpu->lateMost / 4 * 3)) return;
    cpuPrvLateTakeAll(cpu);
    L->open = cpu->lateAccess;
}

static FORCE_INLINE void cpuPrvLateAccess(struct ArmCpu *cpu, uint32_t va, cost::Policy p, unsigned costs, bool write) {
    LateCost *L = cpu->late;
    if (unlikely(size_t(*L->where - L->base) > LateCost::kSyncAt)) cpuPrvLateSync(cpu);
    if (unlikely(p == cost::Policy::writeBackAllocate) && !L->allocates) cpuPrvLateAllocates(cpu);
    const bool pace = cpu->modePace;
    if (!pace && !cpu->costInJitRun) cpuPrvLateCount(cpu);
    uint8_t *&c = *L->where;
    const uint32_t word = LateCost::kAccess << 24 | costs << 4 | unsigned(p) << 1 | (write ? 1 : 0) |
                          (pace ? LateCost::kPaceAccess : 0);
    const uint64_t now = cpuPrvCostNow(cpu);
    std::memcpy(c + 8, &now, 8);
    cpuPrvLateRecord(c, va, word);
    c += 16;
}

uint8_t **cpuLateEnterRun(struct ArmCpu *cpu, uint8_t **slot) {
    if (!cpu->lateOn) return nullptr;
    LateCost *L = cpu->late;
    uint8_t **const previous = L->where;
    if (unlikely(L->publish)) {
        // The run's records are plain stores: the model thread sees the guest thread's changes before them.
        std::atomic_thread_fence(std::memory_order_release);
        L->publish = false;
    }
    *slot = *previous;
    L->where = slot;
    return previous;
}

void cpuLateLeaveRun(struct ArmCpu *cpu, uint8_t **slot, uint8_t **previous) {
    LateCost *L = cpu->late;
    *previous = *slot;
    L->where = previous;
}

void cpuLateRunExit(struct ArmCpu *cpu, unsigned cause, uint32_t ran) {
    if (!cpu->lateOn || cpu->saLate || !cpu->cyclesInProgress || !cpu->costInJitRun) return;
    LateCost *L = cpu->late;
    // Interpret exits and the kernel entries behind the others are where device.exe's mixer reads the clock
    // closely enough that a lagging one moves the guest; budget ends are most exits and don't. Those, and runs the
    // late charges' own budget cut short before a block (1), only keep the charges still to come small.
    if (cause == 0 || (cause == 1 && ran && cpu->lateCut)) {
        cpuPrvLateMark(cpu, ran);
        return;
    }
    if (unlikely(cpuExitStatsOn)) cpuPrvLateWaits().reason = cause < 12 ? cause : 13;
    cpuPrvLateSync(cpu, LateCost::kEnd);
    cpu->jitHint.pending += uint32_t(L->handed);
    L->exitSettles++;
}

void cpuLateWmmx(struct ArmCpu *cpu) {
    LateCost *L = cpu->late;
    if (!cpu->costInJitRun || cpu->modePace) return;
    if (L->before + L->open + L->run + cpu->lateAccess > cpu->lateMost) cpuPrvLateTakeAll(cpu);
    L->open += cpu->lateAccess;
}

uint32_t cpuLateSettle(struct ArmCpu *cpu) {
    LateCost *L = cpu->late;
    cpuPrvLateSync(cpu, LateCost::kEnd);
    L->exitSettles++;
    return uint32_t(L->handed);
}

bool cpuLateSettled(const struct ArmCpu *cpu) {
    const LateCost *L = cpu->late;
    const uint8_t *c = *L->where;
    return L->settles && (L->settleRewind ? c == L->base : c == L->settleEnd) && !L->sliceCharges;
}

void cpuLateShift(struct ArmCpu *cpu, uint64_t clocks) {
    cpuPrvLateQuiet(cpu);
    cpu->dcache.busFreeAt += clocks;
    for (uint64_t &start : cpu->dcache.bufferStart) start += clocks;
}

void cpuLateSliceEnd(struct ArmCpu *cpu) {
    if (!cpu->lateOn) return;
    if (unlikely(cpuExitStatsOn)) cpuPrvLateWaits().reason = 12;
    cpuPrvLateToDebt(cpu);
    cpu->late->slices++;
}

bool cpuLateStats(struct ArmCpu *cpu, struct CpuLateStats *out) {
    if (!cpu->lateOn) return false;
    cpuPrvSaLocalOff(cpu);
    LateCost *L = cpu->late;
    cpuPrvLateSync(cpu);
    *out = {L->inlineRecords + L->wide + L->guestRecords, L->inlineRecords, L->guestRecords,
            L->charges + L->sliceCharges, L->settles, L->exitSettles, L->slices, L->debt, L->unknownPages, L->skipped,
            L->learnedCalls, L->learnedPrefixes, L->learnedAccesses};
    return true;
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
    } else {
        const struct ArmMmu *mmu = cpu->memorySystem.mmu;
        const cost::Policy p = cost::policyOf(core, mmu->transTablPA != MMU_DISABLED_TTP, mmu->dcOn, info & 1,
                                              info & 2, info & 4);
        const unsigned costs = cpuPrvRegionCosts(region);
        if (cpu->costLite) {
            cpuPrvLiteAccess(cpu, va, p, costs, write);
            return;
        }
        if (cpu->lateOn) {
            // Late charges: the model thread charges it, with the clock it has here.
            cpuPrvLateAccess(cpu, va, p, costs, write);
            return;
        }
        if (cpu->costJitHint) cpuPrvNoteAccessPolicy(cpu, va, p);
        if (!write) cpuPrvFullLoadPage(cpu, va, p, costs);
        charge = cpuPrvFullAccess(cpu, core, va, p, cpu->cacheCosts[costs], write, [cpu] { return cpuPrvCostNow(cpu); });
    }
    if (!cpu->modePace) cpu->jitHint.pending += charge;
}

bool cpuPrvCopyLoopOn = true;
static uint64_t cpuPrvCopyLoopPasses = 0;
void cpuSetCopyLoop(bool on) { cpuPrvCopyLoopOn = on; }
uint64_t cpuCopyLoopPasses() { return cpuPrvCopyLoopPasses; }

void cpuPrvCostCopyLoop(struct ArmCpu *cpu, const uint32_t *words, uint32_t *regs) {
    const cost::Core core = cost::Core(cpu->costCore);
    const uint32_t passes = regs[2] / 32;
    const uint32_t load = cost::armCost(words[0], core), store = cost::armCost(words[1], core);
    const uint32_t end = cost::armCost(words[4], core) + cost::armCost(words[5], core);
    const struct ArmMmu *mmu = cpu->memorySystem.mmu;
    const bool mmuOn = mmu->transTablPA != MMU_DISABLED_TTP;
    struct Side {
        uint32_t page = ~0u, base = 0;
        uint8_t info = 0;
        bool ok = false, once = false;
    } sides[2];
    // One LDM's or STM's four words. On a cached page, or for a store that goes to the write buffer, only the
    // first word in each 16-byte block can change the model or be charged: the rest find its line, or join its
    // write buffer entry, which can't have started draining, as the words share a clock.
    const auto four = [&](uint32_t va, bool write) {
        Side &s = sides[write];
        uint32_t block = ~0u;
        for (const uint32_t last = va + 12;; va += 4) {
            if (va >> 10 != s.page) {
                s.page = va >> 10;
                uint32_t mva = va;
                s.ok = cpuPrvPeepholeCostInfo(cpu, va, write, &mva, &s.info);
                s.base = mva - va;
                const cost::Policy p = cost::policyOf(core, mmuOn, mmu->dcOn, s.info & 1, s.info & 2, s.info & 4);
                s.once = cost::regionCached(cost::Region(s.info >> 4)) &&
                         (cost::policyCached(p) || (write && p == cost::Policy::buffered));
            }
            if (s.ok && !(s.once && va >> 4 == block)) cpuPrvCostAccess(cpu, va + s.base, s.info, write);
            block = va >> 4;
            if (va == last) break;
        }
    };
    uint32_t from = regs[1], to = regs[0];
    for (uint32_t i = 0; i < passes; i++) {
        for (unsigned half = 0; half < 2; half++, from += 16, to += 16) {
            cpu->jitHint.pending += load;
            four(from, false);
            cpu->jitHint.pending += store;
            four(to, true);
        }
        cpu->jitHint.pending += end;
    }
    regs[0] = to;
    regs[1] = from;
    regs[2] -= 32 * passes;
    cpuPrvCopyLoopPasses += passes;
}

static FORCE_INLINE bool cpuPrvPlainAccess(const struct ArmCpu *cpu) {
    return cpu->costJitHint && cpu->cyclesInProgress && !cpu->modePace && !cpu->lateOn && !cpu->nativeCallDepth;
}

// The RAM offset of a host pointer, or false when it isn't in RAM.
static FORCE_INLINE bool cpuPrvPlainRam(const struct ArmCpu *cpu, const uint8_t *host, struct ArmRam *&ram,
                                        uintptr_t &offset) {
    ram = (struct ArmRam *)cpu->mem->regions[REGION_RAM].uD;
    offset = uintptr_t(host) - uintptr_t(ram ? ram->buf.buffer : nullptr);
    return ram && offset < ram->sz;
}

bool cpuJitPlainLoad(struct ArmCpu *cpu, uint32_t mva, const uint8_t *host) {
    const uint32_t slot = cpu->jitHint.loadPage[(mva >> 12) & 1023];
    if ((slot ^ mva) >> 12 || !cpuPrvPlainAccess(cpu)) return false;
    const cost::Policy p = cost::Policy(slot & 3);
    if (cpu->costLite) {
        // The slot has the charge where the full model's has the costs: the region says which.
        struct ArmRam *ram;
        uintptr_t offset;
        if (!cpuPrvPlainRam(cpu, host, ram, offset)) return false;
        const cost::Region region = cpuPrvPxaRegion(cpu, ram->adr + uint32_t(offset));
        if (!cost::regionCached(region)) return false;
        cpuPrvLiteAccess(cpu, mva, p, cpuPrvRegionCosts(region), false);
        return true;
    }
    cpuPrvNoteAccessPolicy(cpu, mva, p);
    cpu->jitHint.pending += cpuPrvFullAccess(cpu, cost::Core(cpu->costCore), mva, p, cpu->cacheCosts[(slot >> 2) & 3],
                                             false, [cpu] { return cpuPrvCostNow(cpu); });
    return true;
}

bool cpuJitPlainStore(struct ArmCpu *cpu, uint32_t mva, uint8_t *host, uint32_t value) {
    const uint32_t slot = cpu->jitHint.page[(mva >> 12) & 1023];
    if ((slot ^ mva) >> 12 || !cpuPrvPlainAccess(cpu)) return false;
    const cost::Policy p = cost::Policy(slot & 3);
    if (!cpu->costLite && p != cost::Policy::uncached) return false;
    struct ArmRam *ram;
    uintptr_t offset;
    if (!cpuPrvPlainRam(cpu, host, ram, offset)) return false;
    const uint32_t pa = ram->adr + uint32_t(offset);
    if (cpu->costLite) {
        const cost::Region region = cpuPrvPxaRegion(cpu, pa);
        if (!cost::regionCached(region)) return false;
        cpuPrvLiteAccess(cpu, mva, p, cpuPrvRegionCosts(region), true);
    } else {
        cpuPrvNoteAccessPolicy(cpu, mva, p);
        cpu->jitHint.pending += cost::fillStall(cpu->dcache.busFreeAt, cpuPrvCostNow(cpu), (slot >> 2) & 1023);
    }
    return ramAccessInline<4, true>(ram, pa, &value);
}

bool cpuJitCostHintKept(struct ArmCpu *cpu, uint32_t page) {
    if (!cpu->costJitHint) return true;
    const uint32_t slot = cpu->jitHint.loadPage[(page >> 12) & 1023];
    return !((slot ^ page) >> 12) &&
           cpu->hintPolicies[page >> 12] == uint16_t(cpu->hintEpoch << 5 | 1u << (slot & 3));
}

// The ARM710T's charge for a fetch, load or store at va: cacheable with the page's C (info bit 0) and the
// control register's C, bufferable with B (bit 1) and W. Only inside a batch, as cpuPrvCostAccess.
__attribute__((noinline)) void cpuPrvArm710CostAccess(struct ArmCpu *cpu, uint32_t va, uint8_t info, bool write) {
    if (!cpu->cyclesInProgress) return;
    const uint32_t ctl = *cpu->cp15ControlWord;
    const uint64_t issue = cpu->costClock + *cpu->cyclesInProgress;
    const uint64_t now = issue + cpu->jitHint.pending;
    const bool arm610 = cpu->model == ArmCpuModel::arm610;
    const auto& charges = cost::kArm710Charges;
    if (write) {
        const bool bufferable = (ctl & 8) && (info & 2);
        cpu->jitHint.pending += arm610 ? cpu->arm710Cache.arm610.write(va, bufferable, issue, now, charges.store)
                                      : cpu->arm710Cache.write(bufferable, now, charges);
    } else {
        const bool cacheable = (ctl & 4) && (info & 1);
        cpu->jitHint.pending += arm610 ? cpu->arm710Cache.readArm610(va, cacheable, now, charges)
                                      : cpu->arm710Cache.read(va, cacheable, now, charges);
    }
}

void cpuSa1100BusCharge(ArmCpu* cpu, Sa1100Bus op) {
    if (cpu->saLate || !cpu->ic->costOn || !cpu->costMemoryAsked || !cpu->cyclesInProgress) return;
    const uint64_t now = cpu->costClock + *cpu->cyclesInProgress + cpu->jitHint.pending;
    cpu->jitHint.pending += cpu->sa1100WriteBuffer.charge(op, now);
    if (op == Sa1100Bus::read || op == Sa1100Bus::fill) cpu->sa1100FullClock = cpu->sa1100ClockSwitch;
}

// ---- StrongARM late charges ----


bool cpuSa1100Late(const ArmCpu* cpu) { return cpu->saLate; }

uint64_t cpuSa1100LateSettles(const ArmCpu* cpu) { return cpu->late ? cpu->late->settles : 0; }

bool cpuSa1100ClockSwitchWaiting(const ArmCpu* cpu) { return cpu->sa1100FullClock != cpu->sa1100ClockSwitch; }

int cpuSa1100LateFindLine(const ArmCpu* cpu, uint32_t mva, bool data) {
    const LateCost* L = cpu->late;
    if (!cpu->saLate || *L->where != (L->localFrom ? L->base + LateCost::kLocalAt : L->settledAt)) return -2;
    const SaLateModel& m = *L->saModel;
    const unsigned set = (mva >> 5) & 7, ways = data ? 34 : 64;
    const uint32_t* tag = data ? m.dTag[set] : m.iTag[set];
    for (unsigned i = 0; i < ways; ++i)
        if (tag[i] == (mva & ~31u)) return int(i);
    return -1;
}

uint64_t cpuSa1100LateNow(const ArmCpu* cpu) {
    const uint64_t clock = cpu->costClock;
#ifdef FROND_DYNARMIC
    if (cpu->leanJit) return clock + uint64_t(jitRanThroughNow(cpu->jit)) * cpu->saLateScale;
#endif
    if (cpu->leanRun) return clock + cpu->leanDone;
    return cpu->cyclesInProgress ? clock + *cpu->cyclesInProgress : clock;
}

static void cpuPrvSaLateLocalTake(ArmCpu* cpu);

static FORCE_INLINE void cpuPrvSaLateRecord(ArmCpu* cpu, uint32_t va, uint32_t word, uint64_t payload) {
    LateCost* L = cpu->late;
    if (unlikely(size_t(*L->where - L->base) > LateCost::kSyncAt)) cpuPrvLateSync(cpu);
    uint8_t*& c = *L->where;
    std::memcpy(c + 8, &payload, 8);
    cpuPrvLateRecord(c, va, word);
    c += 16;
    if (unlikely(L->localFrom != nullptr)) cpuPrvSaLateLocalTake(cpu);
}

void cpuSa1100LateAccess(ArmCpu* cpu, uint32_t mva, bool write, bool c, bool b, uint64_t now) {
    const uint32_t ctl = *cpu->cp15ControlWord;
    const uint32_t word = LateCost::kAccess << 24 | (ctl & 8 ? 16u : 0u) | (ctl & 4 ? 8u : 0u) | (b ? 4u : 0u) |
                          (c ? 2u : 0u) | (write ? 1u : 0u);
    // A read on the bus takes up the clock switch setting, as cpuSa1100BusCharge's (fills only the model sees).
    if (!write && !((ctl & 4) && c)) cpu->sa1100FullClock = cpu->sa1100ClockSwitch;
    cpuPrvSaLateRecord(cpu, mva, word, now);
}

void cpuSa1100LateFetch(ArmCpu* cpu, uint32_t mva, bool cached, uint64_t now) {
    if (!cached) cpu->sa1100FullClock = cpu->sa1100ClockSwitch;
    cpuPrvSaLateRecord(cpu, mva, LateCost::kFetch << 24 | (cached ? 1u : 0u), now);
}

void cpuSa1100LateStepFetch(ArmCpu* cpu, uint32_t mva, uint32_t pa, bool cached) {
    if (cached && (mva | 31) == cpu->saLateLine) return;
    cpuSa1100LateMap(cpu, mva, pa, true);
    cpu->saLateLine = cached ? mva | 31 : ~0u;
    cpuSa1100LateFetch(cpu, mva, cached, cpuSa1100LateNow(cpu));
}

// Slow paths record the PA when they translate. The JIT records it when it notes or resumes a code page.
static void cpuPrvSaLateMap(ArmCpu* cpu, uint32_t mva, uint32_t pa, SaMap map) {
    LateCost* L = cpu->late;
    const uint32_t vaPage = mva & ~0xfffu, paPage = pa & ~0xfffu;
    const uint64_t entry = uint64_t(vaPage) << 32 | paPage | 1;
    auto& memo = L->saMaps[unsigned(map)][(mva >> 12) & 63];
    if (memo == entry) return;
    memo = entry;
    cpuPrvSaLateRecord(cpu, vaPage, LateCost::kMap << 24 | unsigned(map), paPage);
}

void cpuSa1100LateMap(ArmCpu* cpu, uint32_t mva, uint32_t pa, bool instruction) {
    cpuPrvSaLateMap(cpu, mva, pa, instruction ? SaMap::fetch : SaMap::data);
}

void cpuSa1100LateJitFetchMap(ArmCpu* cpu, uint32_t mva, uint32_t pa, bool privileged) {
    cpuPrvSaLateMap(cpu, mva, pa, privileged ? SaMap::privilegedFetch : SaMap::userFetch);
}

void cpuSa1100LateJitDataMap(ArmCpu* cpu, uint32_t mva, uint32_t pa, bool privileged) {
    cpuPrvSaLateMap(cpu, mva, pa, privileged ? SaMap::privilegedData : SaMap::userData);
}

void cpuSa1100SetArrayPage(ArmCpu* cpu, Sa1100ArrayPage page) { cpu->saArrayPage = page; }

void cpuSa1100LateOp(ArmCpu* cpu, Sa1100LateOp op, uint32_t mva) {
    if (!cpu->saLate) return;
    if (op == Sa1100LateOp::flushInstruction || op == Sa1100LateOp::flushData) cpu->saLateLine = ~0u;
    cpuPrvSaLateRecord(cpu, mva, LateCost::kOp << 24 | uint32_t(op), cpuSa1100LateNow(cpu));
}

void cpuSa1100LateRun(ArmCpu* cpu, uint32_t budget) {
    const uint32_t ctl = *cpu->cp15ControlWord;
    const uint32_t word = LateCost::kRun << 24 | (cpuGetPid(cpu) >> 25) << 8 | (cpu->saLateScale == 2 ? 8u : 0u) |
                          (cpu->privileged ? 16u : 0u) | (ctl & 0x1000 ? 4u : 0u) |
                          (ctl & 8 ? 2u : 0u) | (ctl & 4 ? 1u : 0u);
    cpuPrvSaLateRecord(cpu, 1, word, cpu->costClock + (budget + (uint64_t(1) << 21)) * cpu->saLateScale);
}

// Local mode: the guest thread works out its own records' charges, so a span can end on the clock an instruction
// reaches with its charges, as Exact's. The model thread is idle after the settle and the records go to a part of
// the log it never reads.
// Each record is taken as it's written: its charge goes on the clock at once, and off a lean run's budget, so the
// run ends where its clock with charges reaches the budget.
static void cpuPrvSaLateLocalTake(ArmCpu* cpu) {
    LateCost* L = cpu->late;
    uint8_t* const from = L->base + LateCost::kLocalAt;
    uint8_t*& c = *L->where;
    if (c == from) return;
    cpuPrvLateProcessSa(L, from, c);
    c = from;
    SaLateModel& m = *L->saModel;
    if (m.busRead) {
        m.busRead = false;
        cpu->sa1100FullClock = cpu->sa1100ClockSwitch;
    }
    const uint64_t charges = L->sliceCharges;
    if (!charges) return;
    L->sliceCharges = 0;
    L->charges += charges;
    L->localCharges += charges;
    cpu->costClock += charges;
    if (cpu->leanRun && !cpu->leanJit) {
        cpu->leanBudget = cpu->leanBudget > charges ? cpu->leanBudget - uint32_t(charges) : 0;
    } else if (cpu->saStepCap && cpu->cyclesInProgress) {
        // The interpreter stops after this instruction once its clock with charges reaches the cap.
        cpu->saStepCharges += uint32_t(std::min<uint64_t>(charges, UINT32_MAX / 2));
        if (uint64_t(*cpu->cyclesInProgress) + cpu->saStepCharges >= cpu->saStepCap)
            cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
    }
}

void cpuSa1100LateStepCap(ArmCpu* cpu, uint32_t cap) {
    cpu->saStepCap = cap;
    cpu->saStepCharges = 0;
}

static uint64_t cpuPrvSaLateLocalHand(ArmCpu* cpu) {
    LateCost* L = cpu->late;
    cpuPrvSaLateLocalTake(cpu);
    const uint64_t charges = L->localCharges;
    L->localCharges = 0;
    return charges;
}

uint64_t cpuSa1100LateLocal(ArmCpu* cpu, bool on) {
    LateCost* L = cpu->late;
    if (on == (L->localFrom != nullptr)) return on ? cpuPrvSaLateLocalHand(cpu) : 0;
    if (on) {
        const uint64_t charges = cpuSa1100LateSettle(cpu);
        L->localFrom = *L->where;
        *L->where = L->base + LateCost::kLocalAt;
        L->saModel->busRead = false;
        L->localCharges = 0;
        return charges;
    }
    const uint64_t charges = cpuPrvSaLateLocalHand(cpu);
    *L->where = L->localFrom;
    L->localFrom = nullptr;
    // The next JIT run's plain records come after the guest thread's changes to the model.
    L->publish = true;
    return charges;
}

uint64_t cpuSa1100LateSettle(ArmCpu* cpu) {
    LateCost* L = cpu->late;
    if (L->localFrom) return cpuPrvSaLateLocalHand(cpu);
    if (*L->where == L->settledAt) return 0;
    cpuPrvLateSync(cpu, LateCost::kEnd);
    L->settledAt = *L->where;
    L->exitSettles++;
    const uint64_t handed = L->handed;
    cpu->costClock += handed;
    return handed;
}

void cpuSa1100LateTake(ArmCpu* cpu) {
    if (!cpu->saLate) return;
    if (cpu->late->localFrom) cpuSa1100LateLocal(cpu, false);
    cpuSa1100LateSettle(cpu);
    SaLateModel& m = *cpu->late->saModel;
    m.reset();
    const auto* dc = cpu->arm920DataCache;
    for (unsigned set = 0; set < 8; ++set) {
        for (unsigned way = 0; way < 34; ++way) {
            const auto& line = dc->lines[set][way];
            if (!line.valid) continue;
            m.dTag[set][way] = line.va;
            m.dDirty[set][way] = line.dirty;
            m.dPa[set][way] = line.pa;
            m.dBufferable[set][way] = line.bufferable;
        }
        m.dVictim[set] = dc->victim[set];
        m.dMini[set] = dc->saMiniVictim[set];
    }
    const auto* ic = cpu->ic;
    for (unsigned set = 0; set < 8; ++set)
        for (unsigned way = 0; way < 64; ++way) {
            const auto& line = ic->arm920Lines[set][way];
            if (!line.valid) continue;
            m.iTag[set][way] = ic->arm920Tags[set][way];
            m.iTaken[set][way] = true;
            std::memcpy(m.iTakenWords[set][way], line.words, 32);
        }
    std::memcpy(m.iVictim, ic->sa1100Victim, sizeof m.iVictim);
    m.wb = cpu->sa1100WriteBuffer;
    cpu->late->publish = true;
    cpu->saLateLine = ~0u;
}

// The 32 bytes at pa from memory, which Fast keeps current, or from the flash array when the flash is out of
// array mode (the words a cache line filled before kept). False for anything else.
static bool cpuPrvSaLateWords(const ArmCpu* cpu, uint32_t pa, uint32_t* words) {
    if (!cpu->leanPage) return false;
    bool counted;
    const uint8_t* page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &counted);
    if (!page && cpu->saArrayPage) page = cpu->saArrayPage(cpu->leanContext, pa & ~0xfffu);
    if (!page) return false;
    std::memcpy(words, page + (pa & 0xfe0u), 32);
    return true;
}

// A line whose fill had no map record (the late model was taken over or turned on with the page's host TLB entry
// already there): its page as it maps now.
static bool cpuPrvSaLatePaNow(const ArmCpu* cpu, uint32_t mva, uint32_t& pa, bool* bufferable) {
    const MMUTranslateResult r = mmuTranslateWithoutFill(cpu->memorySystem.mmu, mva, true, false);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    pa = uint32_t(MMU_TRANSLATE_RESULT_PA(r)) & ~31u;
    if (bufferable) *bufferable = (r >> 61) & 1;
    return true;
}

void cpuSa1100LateCapture(const ArmCpu* cpu, Sa1100SavedState& s) {
    if (!cpu->saLate || !cpu->late || !cpu->late->saModel) return;
    const SaLateModel& m = *cpu->late->saModel;
    for (unsigned set = 0; set < 8; ++set) {
        for (unsigned way = 0; way < 64; ++way) {
            auto& line = s.dataLines[set][way];
            line = {};
            if (way >= 34 || m.dTag[set][way] == 1) continue;
            line.va = m.dTag[set][way];
            line.pa = m.dPa[set][way];
            line.bufferable = m.dBufferable[set][way];
            line.valid = (line.pa != 1 || cpuPrvSaLatePaNow(cpu, line.va, line.pa, &line.bufferable)) &&
                         cpuPrvSaLateWords(cpu, line.pa, line.words);
            line.dirty = line.valid ? m.dDirty[set][way] : 0;
        }
        s.dcacheVictim[set] = m.dVictim[set];
        s.miniVictims[set] = m.dMini[set];
        for (unsigned way = 0; way < 64; ++way) {
            auto& line = s.instructionLines[set][way];
            line = {};
            if (m.iTag[set][way] == 1) continue;
            line.base = m.iTag[set][way];
            if (m.iTaken[set][way]) {
                std::memcpy(line.words, m.iTakenWords[set][way], 32);
                line.valid = true;
                continue;
            }
            uint32_t pa = m.iPa[set][way];
            line.valid = (pa != 1 || cpuPrvSaLatePaNow(cpu, line.base, pa, nullptr)) &&
                         cpuPrvSaLateWords(cpu, pa, line.words);
        }
    }
    std::memcpy(s.instructionVictims, m.iVictim, sizeof s.instructionVictims);
}

void cpuSa1100LateSync(ArmCpu* cpu) {
    if (!cpu->saLate) return;
    if (cpu->late->localFrom) cpuSa1100LateLocal(cpu, false);
    cpuSa1100LateSettle(cpu);
    cpu->sa1100WriteBuffer = cpu->late->saModel->wb;
}

void cpuSa1100SetLate(ArmCpu* cpu, bool on) {
    if (on == cpu->saLate) return;
    if (on) {
        if (cpu->lateOn) return;  // the XScale's late charges never meet a StrongARM
        if (!cpu->late) cpuPrvLateStart(cpu);
        LateCost* L = cpu->late;
        L->sa = true;
        if (!L->saModel) L->saModel = new SaLateModel;
        L->saModel->reset();
        L->saModel->wb = cpu->sa1100WriteBuffer;
        L->publish = true;
        L->settledAt = *L->where;
        cpu->lateOn = true;
        cpu->saLate = true;
        cpu->ic->sa1100Late = true;
        cpu->saLateLine = ~0u;
        cpu->saLateScale = 1;
        cpu->sa1100FullClock = cpu->sa1100ClockSwitch;
        return;
    }
    cpuSa1100LateSync(cpu);
    cpu->saLate = false;
    cpu->ic->sa1100Late = false;
    cpuPrvLateStop(cpu);
}

uint32_t cpuSa1100FetchClocks(const ArmCpu* cpu) {
    return cpuModelIsStrongArm(cpu->model) && cpu->ic->costOn && cpu->costMemoryAsked && !cpu->saLate
        ? Sa1100WriteBuffer::firstWord : 0;
}

uint32_t cpuSa1100LateReadClocks() { return Sa1100WriteBuffer::firstWord; }

uint32_t cpuSa1100JitIssueScale(const ArmCpu* cpu) {
    if (cpu->model != ArmCpuModel::sa1100 || !cpu->ic->costOn) return 1;
    return (cpu->costMemoryAsked ? cpu->sa1100ClockSwitch : cpu->sa1100FullClock) ? 1 : 2;
}

void cpuSa1100SetClockSwitch(ArmCpu* cpu, bool enabled) {
#ifdef FROND_DYNARMIC
    // Late charges' code counts full rate ticks, which each run scales (cpuArm920RunJit), so it stays.
    if (cpu->jit && !cpu->saLate && cpu->sa1100ClockSwitch != enabled) jitClear(cpu->jit);
#endif
    cpu->sa1100ClockSwitch = enabled;
    if (enabled) cpu->sa1100FullClock = true;
}

void cpuSa1100EnableZeroBankBurst(ArmCpu* cpu) {
    if (cpu->model == ArmCpuModel::sa1100) cpu->arm920DataCache->sa1100BurstZeroBank = true;
}

void cpuSa1100EnableExactBlocks(ArmCpu* cpu) {
    if (cpu->model == ArmCpuModel::sa1100) cpu->sa1100ExactBlocks = true;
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
        cpu->sa1100FullClock != cpu->sa1100ClockSwitch)
        return false;
    // With late charges the write buffer is the model's, settled by now (runStrongArmLate ends settled).
    const Sa1100WriteBuffer &wb = cpu->saLate ? cpu->late->saModel->wb : cpu->sa1100WriteBuffer;
    if (wb.drainedAt(cpu->costClock) != cpu->costClock) return false;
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

// Works out the most the model can charge for a clock of a JIT run and for one access, and how much may be outstanding.
// The model only stalls for bus time that accesses add, so their bus times bound its charges. Generated code has no
// WMMX loads or stores, whose two words in a clock cost the most (cpuLateWmmx).
static void cpuPrvLateBound(struct ArmCpu *cpu) {
    const cost::Core core = cost::Core(cpu->costCore);
    const cost::Table &t = cost::tableFor(core);
    cost::CacheCosts k = {};
    for (const cost::CacheCosts &region : cpu->cacheCosts) {
        k.fill = std::max(k.fill, region.fill);
        k.writeback = std::max(k.writeback, region.writeback);
        k.buffered = std::max(k.buffered, region.buffered);
        k.uncachedLoad = std::max(k.uncachedLoad, region.uncachedLoad);
        k.uncachedStore = std::max(k.uncachedStore, region.uncachedStore);
    }
    const auto per = [](uint32_t charge, uint32_t clocks) { return (charge + clocks - 1) / clocks; };
    const uint32_t word = std::max({k.uncachedLoad, k.uncachedStore, k.buffered});
    const cost::CacheGeometry &g = cost::cacheGeometry(core);
    const uint64_t halves = (uint64_t(g.ways) << g.setBits) * 2;
    const uint64_t step = uint64_t(cpu->costClocks.core) * cpu->lateStepUs / 1000;
    const uint64_t queued = uint64_t(cost::writeBufferDepth(core)) * std::max(k.writeback, k.buffered);
    // A fill can write back two dirty halves, each dirtied by a store or already in the cache. Any part of a half's
    // write-back can be counted when it's dirtied (early) and the rest at the fill: takes the part that allows the
    // longest runs. With no room at all, every run settles and is a clock long.
    cpu->lateMost = 0;
    cpu->lateClock[0] = cpu->lateClock[1] = cpu->lateAccess = 1;
    for (uint32_t early = 0; early <= k.writeback; early++) {
        const uint64_t off = queued + halves * early;
        if (step <= off) break;
        const uint32_t fill = k.fill + 2 * (k.writeback - early), both = fill + early;
        // An LDM or STM makes an access a word and fills at most a line for every two clocks.
        const uint32_t clock = std::max({1u, per(fill, t.cls[cost::load]), per(early, t.cls[cost::store]),
                                         per(std::max(k.uncachedStore, k.buffered), t.cls[cost::store]),
                                         per(16 * word, t.cls[cost::ldm] + 16 * t.ldmWord),
                                         per(2 * word, t.cls[cost::loadDouble])});
        if (cpu->lateMost && (step - off) * cpu->lateClock[0] <= cpu->lateMost * clock) continue;
        cpu->lateMost = step - off;
        cpu->lateClock[0] = clock;
        cpu->lateClock[1] = std::max(clock, per(both, t.cls[cost::store]));  // write-allocate pages
        cpu->lateAccess = std::max({1u, both, 2 * word});
    }
}

void cpuSetCostClocks(struct ArmCpu *cpu, uint32_t coreKHz, uint32_t busKHz, uint32_t memoryKHz) {
    const cost::Clocks c = {coreKHz, busKHz, memoryKHz};
    const cost::Core core = cost::Core(cpu->costCore);
    cpuPrvLateQuiet(cpu);
    cpu->costClocks = c;
    for (unsigned r = 0; r < cost::regionCount; r++)
        for (unsigned w = 0; w < 2; w++) cpu->regionCharge[r][w] = cost::regionCost(core, cost::Region(r), w, c);
    cpu->cacheCosts[0] = cost::cacheCosts(core, cost::sdram, c, cpu->costSdram16);
    cpu->cacheCosts[1] = cost::cacheCosts(core, cost::sram, c);
    cpu->cacheCosts[2] = cost::cacheCosts(core, cost::flash, c);
    cpu->liteFlashLoad = cpu->cacheCosts[2].uncachedLoad + cost::liteFlashLoadWait(c);
    cpuPrvLateBound(cpu);
    // The store thunk's pages hold the drains.
    if (cpu->costJitHint) cpuPrvHintPagesClear(cpu);
}

void cpuGetCostClocks(const struct ArmCpu *cpu, uint32_t *coreKHz, uint32_t *busKHz, uint32_t *memoryKHz) {
    *coreKHz = cpu->costClocks.core;
    *busKHz = cpu->costClocks.bus;
    *memoryKHz = cpu->costClocks.memory;
}

void cpuGetCostCharges(const struct ArmCpu *cpu, uint32_t *fill, uint32_t *deviceLoad) {
    *fill = cpu->cacheCosts[0].fill;
    *deviceLoad = cpu->regionCharge[cost::device][0];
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
    const cost::Core core = cost::Core(cpu->costCore);
    const bool lite = cpu->costMemory && cpu->costLiteAsked && (fast || cpu->costLiteExact) &&
                      cost::coreIsXscale(core);
    // Late charges (cpuSetLateCharges): Fast with the full XScale model only, on the model thread; generated code
    // logs and keeps no hint. Turning them off hands the charges so far to the debt.
    const bool late = cpu->saLate || (cpuLateAsked(cpu) && cpu->costMemory && fast);
    if (!cpu->saLate && late != cpu->lateOn) {
        if (cpu->lateOn) cpuPrvLateToDebt(cpu);
        if (late && !cpu->late) cpuPrvLateStart(cpu);
        // The model thread takes over a model the guest thread kept while late charges were off.
        if (late) cpu->late->publish = true;
        cpu->lateOn = late;
        cpuSpinForget(cpu);  // its passes had other charges
    }
    const bool hint = cpu->costMemory && fast && !late;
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

void cpuSetLateCharges(struct ArmCpu *cpu, bool on, uint32_t stepUs) {
    if (on && cpu->lateStepUs != stepUs) {
        if (cpu->lateOn) cpuPrvLateToDebt(cpu);
        cpu->lateStepUs = stepUs;
        cpuPrvLateBound(cpu);
    }
    if (on == cpu->lateAsked) return;
    cpu->lateAsked = on;
    cpuPrvSetCostMemory(cpu);
#ifdef FROND_DYNARMIC
    // Generated code logs or checks the hint as its level was made.
    if (cpu->jit) jitRemakeLevels(cpu->jit);
#endif
}

// Asked for and possible: with the JIT's memory charges on, late charges are on (cpuPrvSetCostMemory). Not with
// fastmem (FROND_JIT_FASTMEM=1, arm64 dev only), whose generated code keeps the hint check and logs nothing.
bool cpuLateAsked(const struct ArmCpu *cpu) {
    const cost::Core core = cost::Core(cpu->costCore);
#if defined(FROND_GUEST_MEMORY_PLATFORM) && defined(__aarch64__) && defined(FROND_DYNARMIC)
    if (GuestMemory::fastmemEnabled()) return false;
#endif
    return cpu->lateAsked && !cpu->costLiteAsked && cost::coreIsXscale(core);
}

void cpuLateStop(struct ArmCpu *cpu) {
    if (!cpu->late) return;
    if (cpu->lateOn) cpuPrvLateToDebt(cpu);
    const uint64_t debt = cpu->lateDebt;
    cpuPrvLateStop(cpu);
    cpu->lateDebt = debt;
}


bool cpuCostLiteAllowed() {
    static const bool allowed = [] {
        const char *v = getenv("FROND_PXA_LITE");
        return !(v && !strcmp(v, "0"));
    }();
    return allowed;
}

static void cpuPrvResetDataCache(struct ArmCpu* cpu) {
    cpuPrvLateQuiet(cpu);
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
    const unsigned setBits = cpuJitCostSetBits(cpu);
    cpu->costCore = core;
#ifdef FROND_DYNARMIC
    // The store thunk looks lines up in the cache's own shape.
    if (cpu->jit && cpuJitCostSetBits(cpu) != setBits) jitRemakeLevels(cpu->jit);
#endif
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
    cpuPrvLateQuiet(cpu);
    if ((crm == 7 || crm == 6) && op2 == 0) cost::dataCacheInvalidateAll(cpu->dcache, index);
    else if (crm == 6 && op2 == 1) e = cost::dataCacheLineOp(cpu->dcache, core, va, false, true, index);
    else if (crm == 10 && op2 == 1) e = cost::dataCacheLineOp(cpu->dcache, core, va, true, false, index);
    else if (crm == 14 && op2 == 1) e = cost::dataCacheLineOp(cpu->dcache, core, va, true, true, index);
    else if (crm == 2 && op2 == 5) e = cost::dataCacheAllocateLine(cpu->dcache, core, va, index);
    else if (crm == 10 && op2 == 4) cost::dataCacheDrain(cpu->dcache);
    // By set and way, which the older XScales don't have.
    else if (core == cost::Core::pxa310 && op2 == 2 && (crm == 6 || crm == 10 || crm == 14))
        e = cost::dataCacheIndexOp(cpu->dcache, core, va, crm != 6, crm != 10, index);
    else return;
    // The hint drops what the model lost: every line, the line, its dirty halves or the replaced line.
    // Join entries go with a drain (every slot emptied) and with the line an allocate takes.
    if (cpu->costJitHint) {
        if (op2 == 0) cpuPrvHintClear(cpu);
        else if (op2 == 2) {
            if (e.evicted) cpuPrvHintDrop(cpu, cpuPrvEvictedLine(e.evicted), crm != 10);
        } else if (crm == 6 || crm == 14) cpuPrvHintDrop(cpu, va & ~31u, true);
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
        // With late charges the model's clock is ahead by the charges it hasn't handed over.
        const uint64_t now = cpu->costClock + cpuCyclesInProgress(cpu) + (cpu->lateOn ? cpu->late->sliceCharges : 0);
        cpu->jitHint.pending += cpuPrvCacheStall(cpu, core, e, cpu->cacheCosts[0], now);
    }
}

template <typename T>
void cpuCostSave(const struct ArmCpu *cpu, T &savestate) {
    if (!cpu->costMemory) return;
    // The model thread finishes the log first; its charges not yet handed over stay with it, so a save
    // doesn't move the run.
    cpuPrvLateQuiet(cpu);
    // Version 2 adds the write buffer slots, version 3 (late charges on only) the late charge debt. Versions 4 and 5
    // are 2 and 3 with the XScale3's cache shape and its round-robin pointers.
    const bool sets = cost::cacheGeometry(cost::Core(cpu->costCore)).setBits > 5;
    auto chunk = savestate.GetChunk(ChunkType::costDataCache, (cpu->lateOn ? 3 : 2) + (sets ? 2 : 0));
    if (!chunk) ERR("unable to allocate chunk");
    uint8_t bytes[cost::kDataCacheSaveBytes];
    cost::dataCacheSaveBytes(cpu->dcache, bytes);
    SaveChunkHelper helper(*chunk);
    helper.Do64(cpu->costClock).DoBuffer(bytes, sizeof(bytes));
    if (cpu->lateOn) {
        uint64_t debt = cpu->lateDebt;
        helper.Do64(debt);
    }
    if (sets) {
        uint8_t victims[sizeof(cpu->dcache.setVictim)];
        std::memcpy(victims, cpu->dcache.setVictim, sizeof(victims));
        helper.DoBuffer(victims, sizeof(victims));
    }
}

// A session without the section starts with an empty cache: the first accesses miss.
template <typename T>
void cpuCostLoad(struct ArmCpu *cpu, T &loader) {
    cpuPrvResetDataCache(cpu);
    cpuCostHintClear(cpu);  // refilled from the loaded model by the accesses that follow
    cpu->costClock = 0;
    cpu->jitHint.pending = 0;
    // Late charges not yet handed over go as the pending charge does (a save between SoC Run calls has none
    // but the debt, which version 3 keeps); the page notes start again as the JIT's page table does.
    cpu->lateDebt = 0;
    if (cpu->lateOn) {
        cpuPrvLateQuiet(cpu);
        cpu->late->sliceCharges = 0;
        cpu->late->marked = false;
        cpu->late->allocates = false;
        cpu->late->before = cpu->late->open = 0;
        cpu->late->markBefore = 0;
        cpu->late->markFrom = *cpu->late->where;
        std::memset(cpu->late->page, 0, size_t(1) << 20);
    }
    if (!cpu->costMemory || !loader.HasChunk(ChunkType::costDataCache)) return;
    uint32_t version = 0;
    auto chunk = loader.GetChunkOrFail(ChunkType::costDataCache, 5, "data cache cost model", version);
    if (!chunk) return;
    uint8_t bytes[cost::kDataCacheSaveBytes];
    uint64_t clock = 0, debt = 0;
    LoadChunkHelper helper(*chunk);
    helper.Do64(clock).DoBuffer(bytes, version >= 2 ? cost::kDataCacheSaveBytes : cost::kDataCacheSaveBytesV1);
    if (version == 3 || version == 5) helper.Do64(debt);
    uint8_t victims[sizeof(cpu->dcache.setVictim)] = {};
    if (version >= 4) helper.DoBuffer(victims, sizeof(victims));
    if (chunk->HasError()) {
        loader.NotifyError();
        return;
    }
    cost::dataCacheLoadBytes(cpu->dcache, bytes, version);
    if (cost::cacheGeometry(cost::Core(cpu->costCore)).setBits > 5) {
        // Older sessions kept the PXA310's lines in the XScale's shape: the cache starts empty.
        if (version >= 4) std::memcpy(cpu->dcache.setVictim, victims, sizeof(victims));
        else for (uint32_t &l : cpu->dcache.line) l = 0;
    }
    if (auto* index = cpuPrvCacheIndex(cpu)) index->rebuild(cpu->dcache, cost::Core(cpu->costCore));
    cpu->costClock = clock;
    if (cpu->lateOn) cpu->lateDebt = debt;
}

template void cpuCostSave<Savestate<ChunkType>>(const struct ArmCpu *cpu, Savestate<ChunkType> &savestate);
template void cpuCostSave<SavestateProbe<ChunkType>>(const struct ArmCpu *cpu,
                                                     SavestateProbe<ChunkType> &savestate);
template void cpuCostLoad<SavestateLoader<ChunkType>>(struct ArmCpu *cpu, SavestateLoader<ChunkType> &loader);
