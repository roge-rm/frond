#ifndef FROND_TWGFX_CHECK_H
#define FROND_TWGFX_CHECK_H

// FROND_TWGFX_HLE=check: at every call to a TwGfx entry the host code (zodiac_twgfx_hle.h) runs against a journal
// beside the guest, which runs the call as usual; at the return the two are compared: r0, every store the host
// code made outside the chip against guest memory, the words of the structs the call can touch against the entry
// snapshot plus the host stores (stores the host code missed), and the chip writes in order (ring words and the
// producer write). Rides the Zodiac's per-instruction and bus observers, so it runs on the interpreter (Exact).
// FROND_TWGFX_CHECK_OUT=FILE gets the summary and one sample line per call for the charge fit
// (dev/tools/zodiac-twgfx-fit.py).
#include "CPU.h"
#include "MMU.h"
#include "imx1_boot_probe.h"
#include "zodiac_twgfx_charges.h"
#include "zodiac_twgfx_hle.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

class TwGfxCheck {
   public:
    using PhysicalRead = bool (*)(void* context, uint32_t pa, void* data, uint32_t size);
    TwGfxCheck(ArmCpu* cpu, FILE* out, PhysicalRead physical, void* physicalContext)
        : cpu(cpu), out(out), physical(physical), physicalContext(physicalContext) {}
    ~TwGfxCheck() {
        report();
        if (out && out != stderr) std::fclose(out);
    }

    void step(const Imx1ProbeTrace& t) {
        const uint32_t* r = cpuGetRegisters(cpu);
        const uint32_t pc = t.pc & ~1u, mode = t.cpsr & 0x1f;
        for (Call& c : calls)
            if (mode != c.mode) c.foreign = true;
        while (!calls.empty()) {
            Call& c = calls.back();
            if (pc != c.ret || mode != c.mode || r[13] != c.sp) break;
            finish(c, r);
            calls.pop_back();
        }
        if (t.instructionSize != 4) return;
        const int entry = twgfxhle::EntryAt(pc);
        if (entry < 0) return;
        if (!verified) {
            verified = true;
            matches = twgfxhle::PagesMatch(&TwGfxCheck::readFn, this);
            std::fprintf(out, "pages %s\n", matches ? "match" : "differ");
        }
        if (!matches) return;
        Call c(this);
        c.entry = entry;
        c.ret = r[14] & ~1u;
        c.sp = r[13];
        c.mode = mode;
        c.cycles = cpuCoreCycles(cpu);
        std::memcpy(c.r, r, sizeof c.r);
        Stat& s = stats[entry];
        s.calls++;
        if (calls.size() >= 16) {
            s.skipped++;
            return;
        }
        if (!twgfxhle::Run(entry, r, c.journal, c.result)) {
            s.declined++;
            c.declined = true;
        } else {
            snapshot(c);
        }
        calls.push_back(std::move(c));
    }

    void access(const Imx1ProbeAccess& a) {
        if (calls.empty() || !a.write || a.address < 0x16000000 || a.address >= 0x17000000) return;
        Call& c = calls.back();
        c.wait += a.cs5WaitClocks;
        if (c.chip.size() < 256) c.chip.push_back({a.address, a.value, a.pc, uint8_t(a.size)});
    }

   private:
    struct Region {
        uint32_t va, words[0x80];
        uint32_t size;
    };
    struct Call {
        explicit Call(TwGfxCheck* owner) : journal(twgfxhle::FnReader{&TwGfxCheck::readFn, owner}) {}
        int entry = 0;
        uint32_t ret = 0, sp = 0, mode = 0, r[16] = {};
        uint64_t cycles = 0, wait = 0;
        bool declined = false, foreign = false;
        twgfxhle::Journal<twgfxhle::FnReader> journal;
        twgfxhle::Result result;
        std::vector<Region> regions;
        std::vector<twgfxhle::Write> chip;
    };
    struct Stat {
        uint64_t calls = 0, declined = 0, skipped = 0, compared = 0, foreign = 0, bad = 0, scratch = 0;
        uint64_t lines = 0;  // sample lines written (100k per entry)
        std::map<uint32_t, uint64_t> paths, badPaths;
        double charged = 0, measured = 0;
    };

    ArmCpu* cpu;
    FILE* out;
    PhysicalRead physical;
    void* physicalContext;
    std::vector<Call> calls;
    Stat stats[twgfxhle::kEntries];
    bool verified = false, matches = false;

    static bool readFn(void* context, uint32_t va, uint32_t size, uint32_t* value) {
        auto* self = static_cast<TwGfxCheck*>(context);
        uint32_t w;
        if (!self->word(va & ~3u, w)) return false;
        *value = size == 4 ? w : (w >> (8 * (va & 3))) & 0xff;
        return true;
    }
    bool translate(uint32_t va, uint32_t& pa) {
        const uint32_t ttb = mmuGetTTP(cpuGetMMU(cpu));
        if (ttb == MMU_DISABLED_TTP) {
            pa = va;
            return true;
        }
        uint32_t first, second;
        if (!physical(physicalContext, (ttb & ~0x3fffu) + (va >> 20) * 4, &first, 4)) return false;
        switch (first & 3) {
            case 2: pa = (first & 0xfff00000u) | (va & 0xfffff); return true;
            case 1:
                if (!physical(physicalContext, (first & 0xfffffc00u) + ((va >> 12) & 0xff) * 4, &second, 4)) return false;
                break;
            case 3:
                if (!physical(physicalContext, (first & 0xfffff000u) + ((va >> 10) & 0x3ff) * 4, &second, 4)) return false;
                break;
            default: return false;
        }
        switch (second & 3) {
            case 1: pa = (second & 0xffff0000u) | (va & 0xffff); return true;
            case 2: pa = (second & 0xfffff000u) | (va & 0xfff); return true;
            case 3: pa = (second & 0xfffffc00u) | (va & 0x3ff); return true;
            default: return false;
        }
    }
    static bool chipAddress(uint32_t pa) { return pa >= 0x16000000 && pa < 0x17000000; }
    // Guest memory as the next load would see it: a D-cache line first, else memory.
    bool word(uint32_t va, uint32_t& w) {
        if (va < 0x1000) return false;
        if (cpuArm920PeekCachedData(cpu, va, &w)) return true;
        uint32_t pa;
        if (!translate(va, pa) || chipAddress(pa)) return false;
        return physical(physicalContext, pa, &w, 4);
    }

    // The words the call may store to: the context, shadow block and ring struct, the surfaces and out-parameters.
    void snapshot(Call& c) {
        const uint32_t* a = c.r;
        auto add = [&](uint32_t va, uint32_t bytes) {
            if (!va || (va & 3)) return;
            Region g{va, {}, bytes / 4};
            for (uint32_t i = 0; i < g.size; i++)
                if (!word(va + 4 * i, g.words[i])) return;
            c.regions.push_back(g);
        };
        uint32_t M = 0, D = 0, G = 0, C = 0, R = 0;
        if (word(a[9], M) && word(M, M) && word(M + 0x4a28 + 16, D) && word(D + 0x1dc, G)) {
            add(G, 0x3c);
            if (word(G + 4, C)) {
                add(C, 0x1e0);  // to the line buffer's first 5 segments (C + 388)
                if (word(C + 4, R)) add(R, 0x30);
            }
        }
        add(a[0] & ~3u, 0x68);
        const bool blit = c.entry == twgfxhle::kBitBlt || c.entry == twgfxhle::kTransparentBlt ||
                          c.entry == twgfxhle::kBlendBlt || c.entry == twgfxhle::kAsyncBlt;
        if (blit) add(a[2] & ~3u, 0x68);
        if (!blit && c.entry != twgfxhle::kFillRect) add(a[1] & ~3u, 0x18);
    }

    void finish(Call& c, const uint32_t* r) {
        Stat& s = stats[c.entry];
        if (c.declined) return;
        if (c.foreign) {
            s.foreign++;
            return;
        }
        s.compared++;
        s.paths[c.result.path]++;
        std::string why;
        if (r[0] != c.result.r0) why += " r0=" + hex(r[0]) + "/" + hex(c.result.r0);
        // Final value of each byte the host code stored, outside the chip.
        std::map<uint32_t, uint8_t> bytes;
        std::vector<twgfxhle::Write> chip;
        for (unsigned i = 0; i < c.journal.count; i++) {
            const twgfxhle::Write& w = c.journal.writes[i];
            uint32_t pa;
            if (translate(w.va, pa) && chipAddress(pa)) {
                chip.push_back({pa, w.value, w.pc, w.size});
                continue;
            }
            for (unsigned b = 0; b < w.size; b++) bytes[w.va + b] = uint8_t(w.value >> (8 * b));
        }
        for (const auto& [va, v] : bytes) {
            uint32_t g;
            if (!word(va & ~3u, g)) {
                why += " unread@" + hex(va);
                break;
            }
            if (uint8_t(g >> (8 * (va & 3))) != v) {
                why += " mem@" + hex(va) + "=" + hex(g) + "/" + hex(v);
                break;
            }
        }
        for (const Region& g : c.regions) {
            for (uint32_t i = 0; i < g.size; i++) {
                const uint32_t va = g.va + 4 * i;
                uint32_t now;
                if (!word(va, now)) continue;
                uint32_t expect = g.words[i];
                for (unsigned b = 0; b < 4; b++) {
                    const auto it = bytes.find(va + b);
                    if (it != bytes.end()) expect = (expect & ~(0xffu << (8 * b))) | uint32_t(it->second) << (8 * b);
                }
                if (now != expect) {
                    why += " missed@" + hex(va) + "=" + hex(now) + "/" + hex(expect);
                    break;
                }
            }
        }
        bool chipSame = chip.size() == c.chip.size();
        for (size_t i = 0; chipSame && i < chip.size(); i++) {
            const auto &h = chip[i], &g = c.chip[i];
            chipSame = h.va == g.va && h.value == g.value && (!h.pc || h.pc == g.pc);
        }
        if (!chipSame) why += " chip " + std::to_string(c.chip.size()) + "/" + std::to_string(chip.size());
        for (unsigned i = 4; i < 12; i++)
            if (r[i] != c.r[i]) why += " r" + std::to_string(i);
        bool scratch = false;
        for (unsigned i = 1; i < 4; i++) scratch |= r[i] != c.r[i];
        if (scratch) s.scratch++;
        const uint64_t cycles = cpuCoreCycles(cpu) - c.cycles;
        const double charge = twgfxcharge::Cycles(c.entry, c.result);
        s.charged += charge;
        s.measured += double(cycles);
        if (!why.empty()) {
            s.bad++;
            s.badPaths[c.result.path]++;
            if (s.bad <= 20)
                std::fprintf(out, "bad %s path=%04x lr=%08x a=%08x,%08x,%08x,%08x%s\n", twgfxhle::kEntryName[c.entry],
                             c.result.path, c.ret, c.r[0], c.r[1], c.r[2], c.r[3], why.c_str());
            return;
        }
        if (s.lines < 100000) {
            s.lines++;
            std::fprintf(out,
                         "sample %s path=%04x pairs=%u singles=%u words=%u cycles=%llu wait=%llu charge=%.0f loops=%u "
                         "steps=%u scan=%u head=%u\n",
                         twgfxhle::kEntryName[c.entry], c.result.path, c.result.pairs, c.result.singles,
                         c.result.ringWords, (unsigned long long) cycles, (unsigned long long) c.wait, charge,
                         c.result.loops, c.result.steps, c.result.scan, c.result.head);
        }
    }

    static std::string hex(uint32_t v) {
        char b[12];
        std::snprintf(b, sizeof b, "%08x", v);
        return b;
    }

    void report() {
        std::fprintf(out, "summary entry calls declined skipped compared foreign bad scratch charged measured\n");
        for (int e = 0; e < twgfxhle::kEntries; e++) {
            const Stat& s = stats[e];
            if (!s.calls) continue;
            std::fprintf(out, "summary %s %llu %llu %llu %llu %llu %llu %llu %.0f %.0f\n", twgfxhle::kEntryName[e],
                         (unsigned long long) s.calls, (unsigned long long) s.declined,
                         (unsigned long long) s.skipped, (unsigned long long) s.compared,
                         (unsigned long long) s.foreign, (unsigned long long) s.bad, (unsigned long long) s.scratch,
                         s.charged, s.measured);
            for (const auto& [path, n] : s.paths) {
                const auto it = s.badPaths.find(path);
                std::fprintf(out, "path %s %04x %llu bad %llu\n", twgfxhle::kEntryName[e], path, (unsigned long long) n,
                             (unsigned long long) (it == s.badPaths.end() ? 0 : it->second));
            }
        }
        std::fflush(out);
    }
};

inline std::unique_ptr<TwGfxCheck>& twGfxCheckInstance() {
    static std::unique_ptr<TwGfxCheck> check;
    return check;
}
inline void twGfxCheckObserve(void* context, const Imx1ProbeTrace& t) { static_cast<TwGfxCheck*>(context)->step(t); }
inline void twGfxCheckBus(void* context, const Imx1ProbeAccess& a) { static_cast<TwGfxCheck*>(context)->access(a); }
inline TwGfxCheck* twGfxCheckCreate(ArmCpu* cpu, TwGfxCheck::PhysicalRead physical, void* context) {
    if (twgfxhle::ReadMode() != twgfxhle::Mode::check) return nullptr;
    const char* path = std::getenv("FROND_TWGFX_CHECK_OUT");
    FILE* out = path && *path ? std::fopen(path, "w") : stderr;
    if (!out) out = stderr;
    twGfxCheckInstance() = std::make_unique<TwGfxCheck>(cpu, out, physical, context);
    return twGfxCheckInstance().get();
}

#endif
