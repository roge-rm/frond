#ifndef FROND_COST_SPLIT_H
#define FROND_COST_SPLIT_H
// Cost split (dev builds only, make COST_SPLIT=1): where the main thread's wall time goes per 100 ms
// guest window. Code marks what it's doing with FROND_COST_SCOPE(phase), which saves the current phase in
// a global and puts it back at the end of the scope. A timer signal on the main thread samples the phase
// and the interrupted PC every FROND_COST_SPLIT_US microseconds (default 100); the runner says which guest
// window it's in (costSplitWindow) and writes the samples at the end (costSplitFinish). Without
// FROND_COST_SPLIT the macros are empty and nothing here is compiled. dev/tools/cost-split-report.py reads
// the output: PCs in the JIT's code cache are translated code, others are named from the binary's symbols.
//
// Runtime: FROND_COST_SPLIT=PREFIX writes PREFIX.samples, PREFIX.windows and PREFIX.maps.
#include <cstdint>

enum CostPhase : uint8_t {
    kCostBoard = 0,    // outside the CPU: board, devices' timers, scheduling, the runner
    kCostInterp = 1,   // the CPU outside translated code: interpreter, run loops, skips
    kCostLean = 2,     // the ARM920T lean interpreter runs
    kCostJit = 3,      // inside jitRun: translated code, inline direct hits, dispatch, compiles
    kCostMemCall = 4,  // a full memory callback from translated code (MemoryRead/MemoryWrite)
    kCostJitCall = 5,  // other callbacks from translated code (fallback, SVC, coprocessor, exceptions)
    kCostDevice = 6,   // a device region's handler (memAccess past RAM and ROM, the JIT's I/O table)
    kCostScreen = 7,   // the runner taking a frame (GetPendingFrame and its conversion)
    kCostAudio = 8,    // the runner taking audio
    kCostPhases = 9
};

// Counters, each bumped where its phase starts.
enum CostCount : uint8_t {
    kCountGrants,      // CPU run calls from the board (cpuCycle and the model run calls)
    kCountRefusals,    // grants that never entered jitRun (all of them in Exact)
    kCountJitRuns,     // jitRun calls
    kCountJitZero,     // jitRun calls that ran no clocks
    kCountMemCalls,    // full memory callbacks
    kCountJitCalls,    // other callbacks from translated code
    kCountDevice,      // device handler calls
    kCountCounts
};

#ifdef FROND_COST_SPLIT
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

namespace costsplit {
inline volatile uint8_t phase = kCostBoard;
inline uint64_t counts[kCountCounts];
inline bool on = false;
inline volatile int32_t window = -1;  // -1: not sampling (outside the active scene)
struct Sample { uint32_t window; uint8_t phase; uint8_t pad[3]; uint64_t pc; };
inline Sample* samples = nullptr;
inline size_t capacity = 0;
inline volatile size_t used = 0;
inline volatile size_t dropped = 0;
inline timer_t timer{};
inline std::string prefix;
struct WindowRow { int32_t window; uint64_t guestNs, wallNs, instructions, jitInstructions; uint64_t counts[kCountCounts]; };
inline std::vector<WindowRow> rows;

inline void handler(int, siginfo_t*, void* context) {
    const int32_t w = window;
    if (w < 0) return;
    const size_t n = used;
    if (n >= capacity) { dropped = dropped + 1; return; }
    uint64_t pc = 0;
    auto* uc = static_cast<ucontext_t*>(context);
#if defined(__x86_64__)
    pc = uint64_t(uc->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
    pc = uint64_t(uc->uc_mcontext.pc);
#else
    (void)uc;
#endif
    samples[n] = Sample{uint32_t(w), phase, {}, pc};
    used = n + 1;
}

inline uint64_t nowNs() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}

// Call once from the main thread before the run. Does nothing unless FROND_COST_SPLIT is set.
inline void start() {
    const char* path = std::getenv("FROND_COST_SPLIT");
    if (on || !path || !*path) return;
    prefix = path;
    const char* us = std::getenv("FROND_COST_SPLIT_US");
    const long interval = us && *us ? std::max(10l, std::strtol(us, nullptr, 10)) : 100;
    capacity = 1u << 23;
    samples = static_cast<Sample*>(std::calloc(capacity, sizeof(Sample)));
    struct sigaction action{};
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(SIGRTMIN + 3, &action, nullptr);
    sigevent event{};
    event.sigev_notify = SIGEV_THREAD_ID;
    event.sigev_signo = SIGRTMIN + 3;
    event._sigev_un._tid = pid_t(syscall(SYS_gettid));
    if (timer_create(CLOCK_MONOTONIC, &event, &timer) != 0) {
        std::fprintf(stderr, "cost split: timer_create failed (%s)\n", std::strerror(errno));
        return;
    }
    itimerspec spec{};
    spec.it_interval.tv_sec = interval / 1000000;
    spec.it_interval.tv_nsec = (interval % 1000000) * 1000;
    spec.it_value = spec.it_interval;
    timer_settime(timer, 0, &spec, nullptr);
    on = true;
    std::fprintf(stderr, "cost split: sampling every %ld us to %s.*\n", interval, path);
}

// The runner's guest window, from guest ns since the active scene started (negative: not sampling).
// Row counters are what each window added; instructions are the runner's totals so far.
inline void setWindow(int64_t guestNs, uint64_t instructions, uint64_t jitInstructions) {
    if (!on) return;
    const int32_t w = guestNs < 0 ? -1 : int32_t(guestNs / 100000000);
    if (w == window) return;
    if (w >= 0) {
        WindowRow row{w, uint64_t(guestNs), nowNs(), instructions, jitInstructions, {}};
        std::memcpy(row.counts, counts, sizeof counts);
        rows.push_back(row);
    }
    window = w;
}

inline void finish(uint64_t guestNs, uint64_t instructions, uint64_t jitInstructions) {
    if (!on) return;
    on = false;
    itimerspec stop{};
    timer_settime(timer, 0, &stop, nullptr);
    timer_delete(timer);
    WindowRow last{-1, guestNs, nowNs(), instructions, jitInstructions, {}};
    std::memcpy(last.counts, counts, sizeof counts);
    rows.push_back(last);
    window = -1;
    if (FILE* f = std::fopen((prefix + ".samples").c_str(), "wb")) {
        std::fwrite(samples, sizeof(Sample), used, f);
        std::fclose(f);
    }
    if (FILE* f = std::fopen((prefix + ".windows").c_str(), "w")) {
        std::fprintf(f, "window,guest_ns,wall_ns,instructions,jit_instructions,grants,refusals,jit_runs,jit_zero,mem_calls,jit_calls,device\n");
        for (const auto& r : rows) {
            std::fprintf(f, "%d,%llu,%llu,%llu,%llu", r.window, (unsigned long long)r.guestNs, (unsigned long long)r.wallNs,
                         (unsigned long long)r.instructions, (unsigned long long)r.jitInstructions);
            for (uint64_t c : r.counts) std::fprintf(f, ",%llu", (unsigned long long)c);
            std::fprintf(f, "\n");
        }
        std::fclose(f);
    }
    std::ifstream maps("/proc/self/maps");
    std::ofstream out(prefix + ".maps");
    out << maps.rdbuf();
    std::fprintf(stderr, "cost split: %zu samples, %zu dropped, %zu windows\n", size_t(used), size_t(dropped), rows.size() - 1);
}

struct Scope {
    uint8_t saved;
    explicit Scope(uint8_t p) : saved(phase) { phase = p; }
    ~Scope() { phase = saved; }
};
// A CPU run call. Only the outermost one (called from outside the CPU) counts as a grant.
struct Grant {
    uint8_t saved;
    bool outer;
    uint64_t runs;
    Grant() : saved(phase), outer(saved == kCostBoard), runs(counts[kCountJitRuns]) {
        if (outer) ++counts[kCountGrants];
        phase = kCostInterp;
    }
    ~Grant() {
        if (outer && counts[kCountJitRuns] == runs) ++counts[kCountRefusals];
        phase = saved;
    }
};
}  // namespace costsplit

#define FROND_COST_CAT2(a, b) a##b
#define FROND_COST_CAT(a, b) FROND_COST_CAT2(a, b)
#define FROND_COST_SCOPE(p) costsplit::Scope FROND_COST_CAT(costScope_, __LINE__)(p)
#define FROND_COST_COUNT(c) (++costsplit::counts[c])
#define FROND_COST_CALL(p, c) FROND_COST_COUNT(c); FROND_COST_SCOPE(p)
#define FROND_COST_GRANT() costsplit::Grant FROND_COST_CAT(costGrant_, __LINE__)
#else
#define FROND_COST_SCOPE(p) do {} while (0)
#define FROND_COST_COUNT(c) do {} while (0)
#define FROND_COST_CALL(p, c) do {} while (0)
#define FROND_COST_GRANT() do {} while (0)
#endif

#endif
