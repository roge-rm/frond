#ifndef FROND_TWGFX_TRACE_H
#define FROND_TWGFX_TRACE_H

// Z2b tracing tool, not product code. FROND_TWGFX_TRACE=FILE: every call into a TwGfx entry point (DAL#282-319 and
// TwGfxDrawPalmBitmap), from games and from the ROM, with its arguments' shape and the time it took, summed per
// entry and shape, with a sample of single calls for cost fitting. Rides the Zodiac's per-instruction observer, so
// run it on Exact. Time is attributed per instruction to the innermost open call on the same stack and mode;
// time in other modes or other threads' stacks is counted apart (foreign) and calls with any are flagged.
#include "CPU.h"
#include "MMU.h"
#include "imx1_boot_probe.h"
#include "imx1_reference_time.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class TwGfxTrace {
public:
    using PhysicalRead = bool (*)(void* context, uint32_t pa, void* data, uint32_t size);
    TwGfxTrace(ArmCpu* cpu, const Imx1ReferenceTime* time, FILE* out, PhysicalRead physical, void* physicalContext)
        : cpu(cpu), time(time), out(out), physical(physical), physicalContext(physicalContext) {
        for (const auto& e : kEntries) entries[e.va] = &e;
    }
    ~TwGfxTrace() {
        report();
        if (out) std::fclose(out);
    }

    void step(const Imx1ProbeTrace& t) {
        const uint32_t* r = cpuGetRegisters(cpu);
        const uint32_t pc = t.pc & ~1u;
        const double now = refNs();
        const uint64_t cyc = cpuCoreCycles(cpu);
        const uint32_t mode = t.cpsr & 0x1f;
        // The time since the last instruction belongs to that instruction's owner.
        if (lastOwner >= 0 && lastOwner < int(frames.size())) {
            Frame& f = frames[lastOwner];
            f.ns += now - lastNs;
            f.cycles += cyc - lastCyc;
            ++f.insns;
            if (lastWait) { f.waitNs += now - lastNs; f.waitInsns++; }
        } else if (!frames.empty()) {
            frames.back().foreignNs += now - lastNs;
        }
        lastNs = now;
        lastCyc = cyc;
        const bool jumped = pc != expectedPc;
        expectedPc = pc + t.instructionSize;
        if (jumped && !frames.empty()) returns(pc, r, mode);
        // TwGfxDrawPalmBitmap's TwGlue stub (ldr ip,[r9,#-16]; ldr pc,[ip,#0x88]): learn its target.
        if (pc == 0x202153f4 && !palmBitmapVa) {
            uint32_t target = 0;
            if (read(r[12] + 0x88, &target, 4) && target) {
                palmBitmapVa = target & ~1u;
                entries[palmBitmapVa] = &kPalmBitmap;
                std::fprintf(out, "palm-bitmap-entry %08x\n", target);
            }
        }
        if (jumped) {
            const auto it = entries.find(pc);
            if (it != entries.end()) enter(*it->second, pc, r, mode);
        }
        // The owner of this instruction: the innermost open call on this stack and mode.
        lastOwner = -1;
        for (int i = int(frames.size()) - 1; i >= 0; --i) {
            const Frame& f = frames[i];
            if (f.mode == mode && r[13] <= f.sp + 64 && f.sp - r[13] < 0x8000) { lastOwner = i; break; }
        }
        if (lastOwner >= 0) {
            Frame& f = frames[lastOwner];
            const bool thumb = t.instructionSize == 2;
            if ((thumb && (t.instruction & 0xff00) == 0xdf00) || (!thumb && (t.instruction & 0x0f000000) == 0x0f000000)) {
                ++f.svcs;
                note(f, "svc" + std::to_string(thumb ? t.instruction & 0xff : t.instruction & 0xffffff));
            }
            // ldr pc,[ip,#off] after ldr ip,[r9,#-4k]: a module call.
            if (!thumb && (t.instruction & 0xfffff000) == 0xe59cf000) {
                uint32_t prev = 0;
                if (read(pc - 4, &prev, 4) && (prev & 0xfffff000) == 0xe519c000) {
                    static const char* const mods[] = {"?", "DAL", "Boot", "UI", "M4"};
                    const uint32_t m = (prev & 0xfff) / 4;
                    note(f, std::string(m < 5 ? mods[m] : "?") + "#" + std::to_string((t.instruction & 0xfff) / 4));
                }
            }
            if (jumped) {
                switch (pc) {
                case 0x200b8a7c: note(f, "flush"); break;
                case 0x20083516: note(f, "ringwait"); break;
                case 0x200ce2cc: note(f, "kwait"); break;
                case 0x200a9ce8: note(f, "blitcore"); break;
                case 0x200aa26c: note(f, "tblitcore"); break;
                case 0x200b7f98: note(f, "swapcopy"); break;
                case 0x200a8e30: note(f, "svc3b"); break;
                case 0x2009dba8: note(f, "dma7"); break;
                default: break;
                }
            }
        }
        // The DAL's ring wait (Thumb 0x20083516): its loop body and the kernel wait it calls.
        lastWait = pc >= 0x20083542 && pc < 0x20083564;
        if (lastWait && lastOwner >= 0) frames[lastOwner].waited = true;
    }

    void access(const Imx1ProbeAccess& a) {
        if (lastOwner < 0 || lastOwner >= int(frames.size())) return;
        Frame& f = frames[lastOwner];
        if (a.address >= 0x16000000 && a.address < 0x17000000) {
            const bool reg = a.address < 0x16100000;
            (reg ? (a.write ? f.regW : f.regR) : (a.write ? f.memW : f.memR))++;
            if (a.write && a.address == 0x16010220) ++f.kicks;
        } else if (a.address >= 0x00200000 && a.address < 0x00230000) {
            ++f.periph;
        }
        f.waitClocks += a.cs5WaitClocks;
    }

private:
    struct Entry { uint32_t va; uint32_t dal; const char* name; };
    static constexpr Entry kEntries[] = {
        {0x2009957c, 282, "Open"}, {0x20098e28, 283, "Close"}, {0x200994b4, 284, "GetInfo"},
        {0x2009980c, 285, "GetMemoryUsage"}, {0x20099424, 286, "GetDisplaySurface"}, {0x20099950, 287, "InVBlank"},
        {0x200999c0, 288, "WaitForVBlank"}, {0x20099a8c, 289, "AllocSurface"}, {0x20098d1c, 290, "FreeSurface"},
        {0x20099bfc, 291, "SetClip"}, {0x20099c94, 292, "GetClip"}, {0x20099a14, 293, "GetSurfaceInfo"},
        {0x20099cd4, 294, "LockSurface"}, {0x20099d68, 295, "UnlockSurface"}, {0x20099f98, 296, "ReadSurface"},
        {0x2009a30c, 297, "WriteSurface"}, {0x20098cec, 298, "IsSurfaceReady"}, {0x2009a37c, 299, "BitBlt"},
        {0x2009b2e4, 300, "TransformBlt"}, {0x2009b564, 301, "DrawPoints"}, {0x2009b6d4, 302, "DrawColorPoints"},
        {0x2009b86c, 303, "DrawLines"}, {0x2009b9c8, 304, "DrawLineSegments"}, {0x2009bb24, 305, "DrawRect"},
        {0x2009bc3c, 306, "FillRect"}, {0x2009bd5c, 307, "DrawSpans"}, {0x2009bed4, 308, "DrawBitmap"},
        {0x200998a8, 309, "GetPalmDisplaySurface"}, {0x2009a008, 310, "WriteSurfaceRegion"},
        {0x20099de4, 311, "ReadSurfaceRegion"}, {0x2009ab24, 312, "BlendBlt"}, {0x2009b138, 313, "StretchBlt"},
        {0x2009b158, 314, "TileBlt"}, {0x2009ace4, 315, "MaskBlendBlt"}, {0x2009a8c8, 316, "MaskBlt"},
        {0x2009a6d8, 317, "TransparentBlt"}, {0x2009a520, 318, "AsyncBlt"}, {0x2009af2c, 319, "StretchBlt2"},
    };
    static constexpr Entry kPalmBitmap = {0, 463, "DrawPalmBitmap"};

    struct Frame {
        const Entry* e;
        uint32_t lr, sp, mode, a[8];
        std::string key;
        uint64_t units = 0;
        uint32_t w = 0, h = 0;
        double ns = 0, waitNs = 0, foreignNs = 0;
        uint64_t cycles = 0, insns = 0, waitInsns = 0;
        bool waited = false, nested = false, game = false;
        // Bus profile: chip register reads/writes, chip memory reads/writes, ring kicks (0x16010220 writes),
        // i.MX1 peripheral accesses, CS5 wait clocks; svc instructions; DAL calls and known helpers reached.
        uint64_t regR = 0, regW = 0, memR = 0, memW = 0, kicks = 0, periph = 0, waitClocks = 0, svcs = 0;
        std::string calls;
    };
    void note(Frame& f, const std::string& what) {
        if (f.calls.find(what + ",") == std::string::npos && f.calls.size() < 400) f.calls += what + ",";
    }
    struct Sample { uint64_t units; uint32_t w, h, ret; double ns; uint64_t cycles, insns, regW, memW, kicks, svcs; bool flush; };
    struct Stat {
        uint64_t count = 0, game = 0, waited = 0, foreign = 0, nested = 0, insns = 0, cycles = 0, units = 0, seen = 0;
        uint64_t regR = 0, regW = 0, memR = 0, memW = 0, kicks = 0, periph = 0, waitClocks = 0, svcs = 0;
        std::map<std::string, uint64_t> calls;
        double ns = 0, waitNs = 0, minNs = 1e300, maxNs = 0;
        std::map<uint32_t, uint64_t> rets;
        std::vector<Sample> samples;
    };
    struct SurfaceInfo { uint32_t w, h, rowBytes, location, format; };

    ArmCpu* cpu;
    const Imx1ReferenceTime* time;
    FILE* out;
    PhysicalRead physical;
    void* physicalContext;
    std::unordered_map<uint32_t, const Entry*> entries;
    std::vector<Frame> frames;
    std::map<std::string, Stat> stats;          // "Entry|key"
    std::map<std::string, uint64_t> romCallers;  // "Entry lr"
    std::unordered_map<uint32_t, std::string> named;  // surface handle -> display/palm
    std::unordered_map<uint32_t, bool> clipped;       // surface handle -> has a clip set
    uint32_t palmBitmapVa = 0, expectedPc = 0, surfaceMagic = 0;
    int lastOwner = -1;
    bool lastWait = false;
    double lastNs = 0;
    uint64_t lastCyc = 0, rng = 0x9e3779b97f4a7c15ull, frameDrops = 0;

    double refNs() const {
        return (double(time->ticks) + (time->denominator ? double(time->numerator) / double(time->denominator) : 0.0)) *
               (1e9 / 32768.0);
    }
    bool translate(uint32_t va, uint32_t& pa) {
        const uint32_t ttb = mmuGetTTP(cpuGetMMU(cpu));
        if (ttb == MMU_DISABLED_TTP) { pa = va; return true; }
        uint32_t first, second;
        if (!physical(physicalContext, (ttb & ~0x3fffu) + (va >> 20) * 4, &first, 4)) return false;
        switch (first & 3) {
        case 2: pa = (first & 0xfff00000u) | (va & 0xfffff); return true;
        case 1: if (!physical(physicalContext, (first & 0xfffffc00u) + ((va >> 12) & 0xff) * 4, &second, 4)) return false; break;
        case 3: if (!physical(physicalContext, (first & 0xfffff000u) + ((va >> 10) & 0x3ff) * 4, &second, 4)) return false; break;
        default: return false;
        }
        switch (second & 3) {
        case 1: pa = (second & 0xffff0000u) | (va & 0xffff); return true;
        case 2: pa = (second & 0xfffff000u) | (va & 0xfff); return true;
        case 3: pa = (second & 0xfffffc00u) | (va & 0x3ff); return true;
        default: return false;
        }
    }
    bool read(uint32_t address, void* data, uint32_t size) {
        if (address < 0x1000) return false;
        for (uint32_t offset = 0; offset < size;) {
            const uint32_t va = address + offset, count = std::min<uint32_t>(0x400 - (va & 0x3ff), size - offset);
            uint32_t pa;
            if (va < address || !translate(va, pa) || !physical(physicalContext, pa, static_cast<uint8_t*>(data) + offset, count))
                return false;
            offset += count;
        }
        return true;
    }
    uint32_t word(uint32_t a) { uint32_t v = 0; read(a, &v, 4); return v; }
    bool rect(uint32_t a, int32_t* r4) { return read(a, r4, 16); }
    bool point(uint32_t a, int32_t* p2) { return read(a, p2, 8); }

    bool surface(uint32_t s, SurfaceInfo& i) {
        if (!surfaceMagic) read(0x200991c8, &surfaceMagic, 4);
        uint32_t b[17];
        if (!read(s, b, sizeof b) || b[0] != surfaceMagic) return false;
        i = {b[13], b[14], b[15], b[10], b[16]};
        return true;
    }
    static const char* format(uint32_t f) {
        static const char* const n[] = {"1bpp", "565", "565BE", "2bpp", "4bpp", "8bpp"};
        return f < 6 ? n[f] : "fmt?";
    }
    std::string tag(uint32_t s) {
        if (!s) return "null";
        SurfaceInfo i;
        if (!surface(s, i)) {
            uint32_t m = 0;
            if (!read(s, &m, 4)) { uint32_t pa = 0; return translate(s, pa) ? "unread" : "unmapped"; }
            return "magic" + hex(m).substr(4);
        }
        std::string t = (i.location ? "A" : "M") + std::string(format(i.format));
        const auto n = named.find(s);
        if (n != named.end()) t += "/" + n->second;
        if (clipped.count(s) && clipped[s]) t += "/clip";
        return t;
    }
    // Clipped size of a w x h copy from (sx,sy) in src to (dx,dy) in dst, and whether clipping changed it.
    bool clip(uint32_t dst, uint32_t src, int32_t dx, int32_t dy, int32_t sx, int32_t sy, int32_t& w, int32_t& h) {
        const int32_t w0 = w, h0 = h;
        SurfaceInfo d, s;
        auto cut = [&](int32_t& x, int32_t& len, int32_t& other, int32_t limit) {
            if (x < 0) { len += x; other -= x; x = 0; }
            if (x + len > limit) len = limit - x;
        };
        if (surface(dst, d)) { cut(dx, w, sx, int32_t(d.w)); cut(dy, h, sy, int32_t(d.h)); }
        if (src && surface(src, s)) { cut(sx, w, dx, int32_t(s.w)); cut(sy, h, dy, int32_t(s.h)); }
        if (w < 0) w = 0;
        if (h < 0) h = 0;
        return w != w0 || h != h0;
    }
    static std::string sizeBucket(uint64_t units) {
        if (!units) return "0";
        uint64_t b = 1;
        while (b < units) b <<= 2;
        return "<=" + std::to_string(b);
    }

    void enter(const Entry& e, uint32_t pc, const uint32_t* r, uint32_t mode) {
        if (frames.size() >= 64) { frames.erase(frames.begin()); ++frameDrops; }
        Frame f{};
        f.e = &e;
        f.lr = r[14] & ~1u;
        f.sp = r[13];
        f.mode = mode;
        uint32_t s[4] = {};
        read(r[13], s, 16);
        const uint32_t a[8] = {r[0], r[1], r[2], r[3], s[0], s[1], s[2], s[3]};
        std::memcpy(f.a, a, sizeof a);
        f.game = (r[14] >> 24) != 0x20;
        f.nested = !frames.empty() && frames.back().mode == mode && frames.back().sp >= r[13] && frames.back().sp - r[13] < 0x8000;
        shape(f);
        if (!f.game) ++romCallers[std::string(e.name) + " " + hex(r[14])];
        (void) pc;
        frames.push_back(std::move(f));
    }
    static std::string hex(uint32_t v) { char b[12]; std::snprintf(b, sizeof b, "%08x", v); return b; }

    void shape(Frame& f) {
        const uint32_t* a = f.a;
        int32_t rc[4] = {}, pt[2] = {};
        std::string k;
        auto blit = [&](uint32_t dst, uint32_t ptA, uint32_t src, uint32_t rcA) {
            k = "d=" + tag(dst) + " s=" + tag(src) + (dst == src ? " same" : "");
            if (rect(rcA, rc) && point(ptA, pt)) {
                int32_t w = rc[2], h = rc[3];
                const bool c = clip(dst, src, pt[0], pt[1], rc[0], rc[1], w, h);
                f.w = uint32_t(std::max(w, 0)); f.h = uint32_t(std::max(h, 0));
                f.units = uint64_t(f.w) * f.h;
                if (c) k += " clipped";
                if (!f.units) k += " empty";
            } else {
                k += " badargs";
            }
        };
        switch (f.e->dal) {
        case 299: case 318: blit(a[0], a[1], a[2], a[3]); break;
        case 317: blit(a[0], a[1], a[2], a[3]); k += " key"; break;
        case 316: blit(a[0], a[1], a[2], a[3]); k += " mask=" + tag(a[4]); break;
        case 315: blit(a[0], a[1], a[2], a[3]); k += " mask=" + tag(a[4]); break;
        case 312: blit(a[0], a[1], a[2], a[3]);
            k += a[4] == 0 ? " a=0" : a[4] >= 255 && a[4] <= 256 ? " a=255" : a[4] < 256 ? " a=mid" : " a=" + hex(a[4]);
            break;
        case 300: blit(a[0], a[1], a[2], a[3]); k += " rot=" + std::to_string(int32_t(a[4])) + " mir=" + std::to_string(int32_t(a[5])); break;
        case 313: case 319: {
            k = "d=" + tag(a[0]) + " s=" + tag(a[2]);
            int32_t dr[4] = {};
            if (rect(a[1], dr) && rect(a[3], rc)) {
                f.w = uint32_t(std::max(dr[2], 0)); f.h = uint32_t(std::max(dr[3], 0));
                f.units = uint64_t(f.w) * f.h;
                k += dr[2] == rc[2] && dr[3] == rc[3] ? " 1:1" : dr[2] >= rc[2] && dr[3] >= rc[3] ? " up" : dr[2] <= rc[2] && dr[3] <= rc[3] ? " down" : " mixed";
            } else k += " badargs";
            if (f.e->dal == 319) k += " flags=" + std::to_string(a[4]);
            break;
        }
        case 314: {
            k = "d=" + tag(a[0]) + " s=" + tag(a[2]);
            if (rect(a[1], rc)) { f.w = uint32_t(std::max(rc[2], 0)); f.h = uint32_t(std::max(rc[3], 0)); f.units = uint64_t(f.w) * f.h; }
            break;
        }
        case 301: case 302: case 303: case 304:
            k = "d=" + tag(a[0]); f.units = a[2]; f.w = a[2]; f.h = 1;
            if (f.e->dal == 303 || f.e->dal == 304) {
                // Length in pixels of the lines, the longer axis of each.
                uint64_t len = 0;
                const uint32_t n = std::min<uint32_t>(a[2], 256);
                std::vector<int32_t> p(n * 2);
                if (n && read(a[1], p.data(), n * 8)) {
                    const uint32_t step = f.e->dal == 303 ? 1 : 2;
                    for (uint32_t i = 0; i + 1 < n; i += step)
                        len += std::max(std::abs(p[2 * i + 2] - p[2 * i]), std::abs(p[2 * i + 3] - p[2 * i + 1])) + 1;
                }
                f.h = uint32_t(len);
            }
            break;
        case 305: case 306:
            k = "d=" + tag(a[0]);
            if (rect(a[1], rc)) {
                int32_t x = rc[0], y = rc[1], w = rc[2], h = rc[3], sx = 0, sy = 0;
                if (clip(a[0], 0, x, y, sx, sy, w, h)) k += " clipped";
                f.w = uint32_t(w); f.h = uint32_t(h); f.units = uint64_t(f.w) * f.h;
                if (!f.units) k += " empty";
            } else k += " badargs";
            break;
        case 307: {
            k = "d=" + tag(a[0]);
            const uint32_t n = std::min<uint32_t>(a[2], 1024);
            std::vector<int32_t> sp(n * 3);
            uint64_t px = 0;
            if (n && read(a[1], sp.data(), n * 12))
                for (uint32_t i = 0; i < n; ++i) px += uint64_t(std::max(sp[3 * i + 2], 0));
            f.w = a[2]; f.h = uint32_t(px); f.units = px;
            break;
        }
        case 308: {
            k = "d=" + tag(a[0]);
            int32_t b[7] = {};
            if (read(a[2], b, sizeof b)) {
                k += std::string(" bmp=") + format(uint32_t(b[4])) + (b[6] ? " pal" : "");
                f.w = uint32_t(std::max(b[1], 0)); f.h = uint32_t(std::max(b[2], 0)); f.units = uint64_t(f.w) * f.h;
            } else k += " badargs";
            break;
        }
        case 463: {
            k = "d=" + tag(a[0]);
            uint8_t b[10] = {};
            if (read(a[2], b, sizeof b)) {
                // Palm BitmapType as the OS keeps it natively (little-endian on ARM): width, height, rowBytes,
                // flags, pixelSize, version.
                const uint32_t w = b[0] | b[1] << 8, h = b[2] | b[3] << 8;
                k += " bpp=" + std::to_string(b[8]) + " v=" + std::to_string(b[9]) + " fl=" + hex(b[6] | b[7] << 8).substr(4);
                f.w = w; f.h = h; f.units = uint64_t(w) * h;
            } else k += " badargs";
            break;
        }
        case 297: case 296: {
            k = "s=" + tag(a[0]) + " async=" + std::to_string(a[2] & 0xff);
            SurfaceInfo i;
            if (surface(a[0], i)) { f.w = i.w; f.h = i.h; f.units = uint64_t(i.w) * i.h; }
            break;
        }
        case 310: case 311: {
            k = "s=" + tag(a[0]) + " async=" + std::to_string(a[4] & 0xff);
            if (rect(a[1], rc)) {
                f.w = uint32_t(std::max(rc[2], 0)); f.h = uint32_t(std::max(rc[3], 0)); f.units = uint64_t(f.w) * f.h;
                k += a[3] == f.w * 2 ? " packed" : " stride";
            }
            break;
        }
        case 289: {
            int32_t i[6] = {};
            if (read(a[2], i, sizeof i)) {
                k = std::string(i[4] ? "A" : "M") + format(uint32_t(i[5]));
                f.w = uint32_t(i[1]); f.h = uint32_t(i[2]); f.units = uint64_t(f.w) * f.h;
            }
            break;
        }
        case 291:
            k = "s=" + tag(a[0]) + (a[1] ? " rect" : " none");
            clipped[a[0]] = a[1] != 0;
            break;
        case 290: case 292: case 293: case 294: case 295: case 298:
            k = "s=" + tag(a[0]);
            if (f.e->dal == 295) k += " upd=" + std::to_string(a[1] & 0xff);
            break;
        default: break;
        }
        f.key = k;
    }

    void returns(uint32_t pc, const uint32_t* r, uint32_t mode) {
        for (int i = int(frames.size()) - 1; i >= 0; --i) {
            if (frames[i].lr != pc || frames[i].sp != r[13] || frames[i].mode != mode) continue;
            // Calls above it on the same stack never returned here (an exception, a longjmp): dropped.
            Frame f = std::move(frames[i]);
            frames.erase(frames.begin() + i, frames.end());
            if (!frames.empty() && f.nested) {
                Frame& o = frames.back();
                o.ns += f.ns; o.cycles += f.cycles; o.insns += f.insns; o.waitNs += f.waitNs; o.foreignNs += f.foreignNs;
                o.waited |= f.waited;
                o.regR += f.regR; o.regW += f.regW; o.memR += f.memR; o.memW += f.memW; o.kicks += f.kicks;
                o.periph += f.periph; o.waitClocks += f.waitClocks; o.svcs += f.svcs;
                note(o, std::string(f.e->name));
            }
            finish(f, r[0]);
            if (f.e->dal == 289 || f.e->dal == 286 || f.e->dal == 309) {
                const uint32_t s = word(f.a[1]);
                if (f.e->dal == 286) named[s] = "display";
                if (f.e->dal == 309) named[s] = "palm";
            }
            return;
        }
    }

    void finish(const Frame& f, uint32_t ret) {
        Stat& s = stats[std::string(f.e->name) + "|" + f.key + (f.nested ? " nested" : "")];
        ++s.count;
        s.game += f.game;
        s.waited += f.waited;
        s.foreign += f.foreignNs > 0;
        s.nested += f.nested;
        s.insns += f.insns;
        s.cycles += f.cycles;
        s.units += f.units;
        s.ns += f.ns;
        s.waitNs += f.waitNs;
        s.minNs = std::min(s.minNs, f.ns);
        s.maxNs = std::max(s.maxNs, f.ns);
        ++s.rets[ret & 0xffff];
        s.regR += f.regR; s.regW += f.regW; s.memR += f.memR; s.memW += f.memW; s.kicks += f.kicks;
        s.periph += f.periph; s.waitClocks += f.waitClocks; s.svcs += f.svcs;
        ++s.calls[f.calls];
        // Reservoir sample of the calls that ran alone (no wait, no foreign time) for fitting.
        if (f.waited || f.foreignNs > 0) return;
        ++s.seen;
        const Sample x{f.units, f.w, f.h, ret & 0xffff, f.ns, f.cycles, f.insns, f.regW, f.memW, f.kicks, f.svcs,
                       f.calls.find("flush,") != std::string::npos};
        if (s.samples.size() < 400) s.samples.push_back(x);
        else {
            rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
            const uint64_t j = rng % s.seen;
            if (j < 400) s.samples[j] = x;
        }
    }

    void report() {
        if (!out) return;
        std::fprintf(out, "# stat entry|shape count game waited foreign nested insns cycles units ns waitNs minNs maxNs rets\n");
        for (const auto& [k, s] : stats) {
            std::string rets;
            for (const auto& [v, n] : s.rets) rets += (rets.empty() ? "" : ",") + hex(v).substr(4) + ":" + std::to_string(n);
            std::fprintf(out, "stat\t%s\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%.0f\t%.0f\t%.0f\t%.0f\t%s\n", k.c_str(),
                         (unsigned long long) s.count, (unsigned long long) s.game, (unsigned long long) s.waited,
                         (unsigned long long) s.foreign, (unsigned long long) s.nested, (unsigned long long) s.insns,
                         (unsigned long long) s.cycles, (unsigned long long) s.units, s.ns, s.waitNs, s.minNs, s.maxNs, rets.c_str());
        }
        std::fprintf(out, "# bus entry|shape regR regW memR memW kicks periph waitClocks svcs\n");
        for (const auto& [k, s] : stats)
            std::fprintf(out, "bus\t%s\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\n", k.c_str(), (unsigned long long) s.regR,
                         (unsigned long long) s.regW, (unsigned long long) s.memR, (unsigned long long) s.memW,
                         (unsigned long long) s.kicks, (unsigned long long) s.periph, (unsigned long long) s.waitClocks,
                         (unsigned long long) s.svcs);
        for (const auto& [k, s] : stats)
            for (const auto& [c, n] : s.calls) std::fprintf(out, "calls\t%s\t%llu\t%s\n", k.c_str(), (unsigned long long) n, c.c_str());
        std::fprintf(out, "# sample entry|shape units w h ret ns cycles insns regW memW kicks svcs flush\n");
        for (const auto& [k, s] : stats)
            for (const auto& x : s.samples)
                std::fprintf(out, "sample\t%s\t%llu\t%u\t%u\t%04x\t%.0f\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%d\n", k.c_str(),
                             (unsigned long long) x.units, x.w, x.h, x.ret, x.ns, (unsigned long long) x.cycles,
                             (unsigned long long) x.insns, (unsigned long long) x.regW, (unsigned long long) x.memW,
                             (unsigned long long) x.kicks, (unsigned long long) x.svcs, int(x.flush));
        for (const auto& [k, n] : romCallers) std::fprintf(out, "romcaller\t%s\t%llu\n", k.c_str(), (unsigned long long) n);
        std::fprintf(out, "open-frames %zu dropped %llu\n", frames.size(), (unsigned long long) frameDrops);
        std::fflush(out);
    }
};

inline std::unique_ptr<TwGfxTrace>& twGfxTraceInstance() {
    static std::unique_ptr<TwGfxTrace> trace;
    return trace;
}
inline void twGfxTraceObserve(void* context, const Imx1ProbeTrace& t) { static_cast<TwGfxTrace*>(context)->step(t); }
inline void twGfxTraceBus(void* context, const Imx1ProbeAccess& a) { static_cast<TwGfxTrace*>(context)->access(a); }
inline TwGfxTrace* twGfxTraceCreate(ArmCpu* cpu, const Imx1ReferenceTime* time, TwGfxTrace::PhysicalRead physical, void* context) {
    const char* path = std::getenv("FROND_TWGFX_TRACE");
    if (!path || !*path) return nullptr;
    FILE* out = std::fopen(path, "w");
    if (!out) return nullptr;
    twGfxTraceInstance() = std::make_unique<TwGfxTrace>(cpu, time, out, physical, context);
    return twGfxTraceInstance().get();
}

#endif
