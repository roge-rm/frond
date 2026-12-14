// FROND_JIT_STATS counts of the words the JIT run hands to the interpreter, for the XScale kernel ops
// (step-wince-ek-plan.md EK1). Only the stats code uses it. Counted per 100 ms of guest time from 7.5 s on.
#pragma once

#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <map>
#include <vector>

struct JitKernelNote {
    uint32_t word = 0;
    uint8_t mode = 0;
    bool priv = false, thumb = false, abort = false, masked = false;
};

struct JitKernelStats {
    enum Class { MsrCpsr, MsrSpsr, Cp15, Cp7, LdmPcS, LdmS, MovsPc, Swi, Aborted, Other, ClassCount };
    static constexpr const char *names[ClassCount] = {"msr cpsr", "msr spsr", "p15",  "p7",    "ldm^ pc",
                                                      "ldm^",     "movs pc",  "swi",  "abort", "other"};
    // After the word: back to the board (slow path), the budget ended, the next word went to the run, or to the interpreter.
    enum Outcome { Board, Budget, ToRun, Loop, OutcomeCount };
    // From the mode class before to the one after: privileged to privileged, to user, user to privileged, user to user.
    struct PerClass {
        uint64_t n = 0, move[4] = {}, modeChange = 0, outcome[OutcomeCount] = {};
    };
    struct Window {
        uint64_t runs = 0, exits = 0, byClass[ClassCount] = {}, followers = 0;
    };
    static constexpr double startSeconds = 7.5, windowSeconds = 0.1;

    PerClass cls[ClassCount];
    Window cur;
    std::vector<Window> windows;
    uint64_t clocks = 0, windowEnd = 0;  // core clocks of all runs so far, and the end of the current window
    uint32_t khz = 0;
    uint64_t followers = 0;  // interpreted words after the first of an exit that stayed in the interpreter
    // MSR CPSR: by field mask, and its reasons. A mode change that is also a privilege change counts in both.
    uint64_t msrMask[16] = {}, msrModeChange = 0, msrPrivChange = 0, msrUnmask = 0, msrUnmaskWaiting = 0,
             msrInPlace = 0, msrConditionFalse = 0;
    uint64_t ldmTarget[32] = {};  // LDM^ with PC by the mode after it
    std::map<uint32_t, uint64_t> cpKeys;  // p15 and p7 words: L, cp, crn, crm, op1, op2
    std::map<uint32_t, uint64_t> modeMatrix;  // class, mode before, mode after
    uint64_t abortModes[32] = {};  // aborts by the mode they came from

    bool Active() const { return khz && clocks >= uint64_t(startSeconds * 1000.0) * khz; }

    void NoteClocks(uint64_t acc, uint32_t coreKHz) {
        if (!coreKHz) return;
        if (!khz) khz = coreKHz;
        clocks += acc;
        if (!windowEnd) windowEnd = uint64_t(startSeconds * 1000.0) * khz;
        const uint64_t step = uint64_t(windowSeconds * 1000.0) * khz;
        while (clocks >= windowEnd + step) {
            windows.push_back(cur);
            cur = {};
            windowEnd += step;
        }
    }
    void NoteRun() {
        if (Active()) cur.runs++;
    }

    // Returns the class (so the caller can add the outcome), or -1 outside the counted windows.
    int NoteWord(const JitKernelNote &b, const JitKernelNote &a, bool waiting, bool first) {
        if (!Active()) return -1;
        Class c = Other;
        const uint32_t w = b.word;
        if (b.abort) {
            c = Aborted;
        } else if (!b.thumb) {
            if ((w & 0x0fb0f000) == 0x0120f000 || (w & 0x0fb0f000) == 0x0320f000)
                c = (w & (1u << 22)) ? MsrSpsr : MsrCpsr;
            else if ((w & 0x0f000000) == 0x0e000000 && (w & 0x10)) {
                const unsigned cp = (w >> 8) & 15;
                c = cp == 15 ? Cp15 : cp == 7 ? Cp7 : Other;
            } else if ((w & 0x0e508000) == 0x08508000)
                c = LdmPcS;
            else if ((w & 0x0e500000) == 0x08500000)
                c = LdmS;
            else if ((w & 0x0f000000) == 0x0f000000)
                c = Swi;
            else if ((w & 0x0c10f000) == 0x0010f000 && (w & 0x0c000000) == 0)
                c = MovsPc;
        }
        if (!first) {
            followers++;
            cur.followers++;
            return -1;
        }
        PerClass &pc = cls[c];
        pc.n++;
        cur.exits++;
        cur.byClass[c]++;
        const int from = b.priv ? 0 : 1, to = a.priv ? 0 : 1;
        pc.move[from * 2 + to]++;
        if (b.mode != a.mode) pc.modeChange++;
        modeMatrix[(uint32_t(c) << 16) | ((b.mode & 31u) << 8) | (a.mode & 31u)]++;
        if (c == Aborted) {
            abortModes[b.mode & 31]++;
        } else if (c == MsrCpsr) {
            msrMask[(w >> 16) & 15]++;
            const bool modeChanged = b.mode != a.mode, privChanged = b.priv != a.priv;
            const bool unmask = b.masked && !a.masked;
            if (modeChanged) msrModeChange++;
            if (privChanged) msrPrivChange++;
            if (unmask) msrUnmask++;
            if (unmask && waiting) msrUnmaskWaiting++;
            if (!modeChanged && !privChanged && !(unmask && waiting)) msrInPlace++;
        } else if (c == LdmPcS) {
            ldmTarget[a.mode & 31]++;
        } else if (c == Cp15 || c == Cp7) {
            const uint32_t k = (((w >> 20) & 1) << 28) | (((w >> 8) & 15) << 24) | (((w >> 16) & 15) << 16) |
                               ((w & 15) << 8) | (((w >> 21) & 7) << 4) | ((w >> 5) & 7);
            cpKeys[k]++;
        }
        return int(c);
    }
    void NoteOutcome(int c, Outcome o) {
        if (c >= 0) cls[c].outcome[o]++;
    }

    void Print() const {
        if (!khz) return;
        const double secs = (double(windows.size()) + 0.0) * windowSeconds;
        fprintf(stderr, "jit: ek1 windows %zu (%.1f guest s from %.1f s, core %u kHz) followers %llu\n",
                windows.size(), secs, startSeconds, khz, (unsigned long long)followers);
        if (windows.empty()) return;
        uint64_t runs = 0, exits = 0;
        for (const Window &w : windows) runs += w.runs, exits += w.exits;
        fprintf(stderr, "jit: ek1 per guest second runs %.0f run-ending exits %.0f\n", double(runs) / secs,
                double(exits) / secs);
        for (int c = 0; c < ClassCount; c++) {
            const PerClass &p = cls[c];
            if (!p.n) continue;
            std::vector<uint64_t> per;
            for (const Window &w : windows) per.push_back(w.byClass[c]);
            std::sort(per.begin(), per.end());
            fprintf(stderr,
                    "jit: ek1 %-8s k/s %.1f  priv>priv %.1f priv>user %.1f user>priv %.1f user>user %.1f  modeChange %.1f  "
                    "board %.1f budget %.1f toRun %.1f loop %.1f  window min/med/max %llu/%llu/%llu\n",
                    names[c], p.n / secs / 1000, p.move[0] / secs / 1000, p.move[1] / secs / 1000,
                    p.move[2] / secs / 1000, p.move[3] / secs / 1000, p.modeChange / secs / 1000,
                    p.outcome[Board] / secs / 1000, p.outcome[Budget] / secs / 1000, p.outcome[ToRun] / secs / 1000,
                    p.outcome[Loop] / secs / 1000, (unsigned long long)per.front(),
                    (unsigned long long)per[per.size() / 2], (unsigned long long)per.back());
        }
        fprintf(stderr,
                "jit: ek1 msr cpsr k/s modeChange %.1f privChange %.1f unmask %.1f unmaskWaiting %.1f stays-in-place %.1f; masks",
                msrModeChange / secs / 1000, msrPrivChange / secs / 1000, msrUnmask / secs / 1000,
                msrUnmaskWaiting / secs / 1000, msrInPlace / secs / 1000);
        for (int m = 0; m < 16; m++)
            if (msrMask[m]) fprintf(stderr, " %x:%.1f", m, msrMask[m] / secs / 1000);
        fprintf(stderr, "\njit: ek1 ldm^ pc k/s by mode after");
        for (int m = 0; m < 32; m++)
            if (ldmTarget[m]) fprintf(stderr, " %02x:%.1f", m | 0x10, ldmTarget[m] / secs / 1000);
        fprintf(stderr, "\njit: ek1 abort k/s by mode before");
        for (int m = 0; m < 32; m++)
            if (abortModes[m]) fprintf(stderr, " %02x:%.1f", m | 0x10, abortModes[m] / secs / 1000);
        fprintf(stderr, "\n");
        for (auto &[k, n] : modeMatrix)
            if (n / secs > 2000)
                fprintf(stderr, "jit: ek1 mode %-8s %02x > %02x  k/s %.1f\n", names[k >> 16], ((k >> 8) & 31) | 0x10,
                        (k & 31) | 0x10, n / secs / 1000);
        for (auto &[k, n] : cpKeys)
            if (n / secs > 2000)
                fprintf(stderr, "jit: ek1 %s p%u c%u c%u op1 %u op2 %u  k/s %.1f\n", (k >> 28) ? "mrc" : "mcr",
                        (k >> 24) & 15, (k >> 16) & 15, (k >> 8) & 15, (k >> 4) & 7, k & 7, n / secs / 1000);
    }
};
