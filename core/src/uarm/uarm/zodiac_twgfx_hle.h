#ifndef FROND_ZODIAC_TWGFX_HLE_H
#define FROND_ZODIAC_TWGFX_HLE_H

// Fast only: whole TwGfx calls of the Zodiac 2 v1.1 ROM run as host code (doc: step-zodiac-hle-plan, Z2b).
// The host code does what the ROM's driver does for the call: the same stores to the driver's context, the shadow
// registers, the ring struct and the surfaces, the same ring words, and the same producer write, which the board
// takes as it takes the guest's (the W4200 model decodes and times the batch). It runs against a Journal: reads
// come from guest memory through the Journal's own stores, stores stay in the Journal until the call is known to
// finish, so any path the host code doesn't cover declines with nothing changed and the guest code runs instead.
// What the caller sees is r0 and memory; inside the call Fast doesn't match Exact instruction by instruction, and
// the call is charged the CPU cycles Exact spends on its path (zodiac_twgfx_charges.h).
// FROND_TWGFX_HLE: 1 on in Fast (the default, unset), 0 off, check (Exact) runs the host code beside the guest at
// every call and compares the result at the return (imx1_boot_probe.cpp, twgfx_check.h), count arms the hook but
// declines every call (the baseline for the window gate). Never on in Exact. Only a ROM whose pages match kPages
// takes it; with any other ROM the hook disarms at the first call.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace twgfxhle {

enum Entry : int { kBitBlt, kFillRect, kSetClip, kGetClip, kGetSurfaceInfo, kGetDisplaySurface, kIsSurfaceReady, kEntries };
constexpr uint32_t kEntryVa[kEntries] = {0x2009a37c, 0x2009bc3c, 0x20099bfc, 0x20099c94,
                                         0x20099a14, 0x20099424, 0x20098cec};
constexpr const char* kEntryName[kEntries] = {"BitBlt", "FillRect", "SetClip", "GetClip",
                                              "GetSurfaceInfo", "GetDisplaySurface", "IsSurfaceReady"};

inline int EntryAt(uint32_t pc) {
    switch (pc) {
        case 0x2009a37c: return kBitBlt;
        case 0x2009bc3c: return kFillRect;
        case 0x20099bfc: return kSetClip;
        case 0x20099c94: return kGetClip;
        case 0x20099a14: return kGetSurfaceInfo;
        case 0x20099424: return kGetDisplaySurface;
        case 0x20098cec: return kIsSurfaceReady;
        default: return -1;
    }
}

// The ROM pages the host code stands in for (the entries, the helpers they call, the copy core, the shadow
// setters, the shadow flush and its register table): FNV-1a 64 of each 4 KB page in the v1.1 ROM.
struct Page {
    uint32_t va;
    uint64_t hash;
};
constexpr Page kPages[] = {
    {0x20098000, 0x32ab74493c1d8b15ull}, {0x20099000, 0x38277b6959af8f49ull}, {0x2009a000, 0x77e8e2a1f9864625ull},
    {0x2009b000, 0x8e7d8284f42e3374ull}, {0x2009c000, 0xd178378b1b45d781ull}, {0x200a9000, 0x0c317b769aa7282eull},
    {0x200af000, 0xa57041006e69b22aull}, {0x200b8000, 0xcd96b66ed6a55fc7ull}, {0x200d5000, 0x10d7bacf33159ad2ull},
};

// Reads guest memory at va (aligned, size 1 or 4) with no side effect. False where it can't (a device, unmapped).
using ReadFn = bool (*)(void* context, uint32_t va, uint32_t size, uint32_t* value);
// A Journal's reader through a ReadFn (aligned words).
struct FnReader {
    ReadFn fn;
    void* context;
    bool operator()(uint32_t va, uint32_t* w) const { return fn(context, va, 4, w); }
};

// Whether every page above holds the v1.1 ROM's bytes.
inline bool PagesMatch(ReadFn read, void* context) {
    for (const Page& p : kPages) {
        uint64_t h = 0xcbf29ce484222325ull;
        for (uint32_t off = 0; off < 4096; off += 4) {
            uint32_t w;
            if (!read(context, p.va + off, 4, &w)) return false;
            for (unsigned b = 0; b < 4; b++) h = (h ^ ((w >> (8 * b)) & 0xff)) * 0x100000001b3ull;
        }
        if (h != p.hash) return false;
    }
    return true;
}

// count (dev): Fast's hook counts the calls and runs them all as guest code, for the window gate's baseline.
enum class Mode : uint8_t { off, on, check, count };
inline Mode ReadMode() {
    const char* v = std::getenv("FROND_TWGFX_HLE");
    if (!v || !*v) return Mode::on;
    if (!std::strcmp(v, "0")) return Mode::off;
    if (!std::strcmp(v, "check")) return Mode::check;
    if (!std::strcmp(v, "count")) return Mode::count;
    return Mode::on;
}

// Fast's hook (jit_dynarmic.cpp Env::TwGfxHle), armed by the board in Fast unless FROND_TWGFX_HLE is 0 or check.
// pages is 0 until the first call checks the ROM pages, then 1 (match) or -1 (the hook disarms). write takes the chip
// stores (CPU.h Arm920HleWrite). FROND_TWGFX_HLE_STATS=1 prints calls taken and declined per entry at exit.
using DeviceWrite = bool (*)(void* context, uint32_t pa, uint32_t value, uint32_t pc, uint32_t ran, uint32_t left,
                             uint32_t* cost, bool full);
struct Hook {
    bool armed = false, countOnly = false;
    int pages = 0;
    DeviceWrite write = nullptr;
    uint64_t taken[kEntries] = {}, declined[kEntries] = {}, late = 0;
    double charged = 0;  // cycles charged for the calls taken
    ~Hook();
};
inline Hook hook;
inline bool Armed() { return hook.armed; }

// One store of the call. pc is the guest store's pc where the board looks at it (the producer write), else 0.
struct Write {
    uint32_t va, value, pc;
    uint8_t size;
};

// The call's view of memory: guest memory with the call's own stores on top, and the stores in order. The stores'
// bytes are also kept by word, chained from a 64-slot hash, so a read finds them at once.
template <class Reader>
class Journal {
   public:
    static constexpr unsigned kMax = 160;
    explicit Journal(Reader read) : read(read) { std::memset(head, 0xff, sizeof head); }
    Write writes[kMax];
    unsigned count = 0;
    bool full = false;

    bool R32(uint32_t va, uint32_t& v) const {
        if (va & 3) return false;
        const int i = find(va);
        if (i >= 0 && words[i].mask == 0xf) {
            v = words[i].value;
            return true;
        }
        uint32_t m;
        if (!read(va, &m)) return false;
        if (i >= 0) {
            const uint32_t keep = byteMask(words[i].mask);
            m = (m & ~keep) | (words[i].value & keep);
        }
        v = m;
        return true;
    }
    bool R8(uint32_t va, uint32_t& v) const {
        uint32_t w;
        if (!R32(va & ~3u, w)) return false;
        v = (w >> (8 * (va & 3))) & 0xff;
        return true;
    }
    void W(uint32_t va, uint32_t value, uint8_t size, uint32_t pc = 0) {
        if (count == kMax || (va & (size - 1))) {
            full = true;
            return;
        }
        writes[count++] = {va, size == 1 ? value & 0xff : value, pc, size};
        const uint32_t at = va & ~3u;
        int i = find(at);
        if (i < 0) {
            i = int(nwords++);
            const unsigned h = hash(at);
            words[i] = {at, 0, 0, head[h]};
            head[h] = uint8_t(i);
        }
        Word& w = words[i];
        if (size == 4) {
            w.value = value;
            w.mask = 0xf;
        } else {
            const unsigned b = va & 3;
            w.value = (w.value & ~(0xffu << (8 * b))) | (value & 0xff) << (8 * b);
            w.mask |= uint8_t(1u << b);
        }
    }

   private:
    struct Word {
        uint32_t va, value;
        uint8_t mask, next;
    };
    Word words[kMax];
    unsigned nwords = 0;
    uint8_t head[64];
    Reader read;
    static unsigned hash(uint32_t va) { return ((va >> 2) * 0x9e3779b1u) >> 26; }
    static uint32_t byteMask(uint8_t m) {
        return (m & 1 ? 0xffu : 0) | (m & 2 ? 0xff00u : 0) | (m & 4 ? 0xff0000u : 0) | (m & 8 ? 0xff000000u : 0);
    }
    int find(uint32_t va) const {
        for (unsigned i = head[hash(va)]; i != 0xff; i = words[i].next)
            if (words[i].va == va) return int(i);
        return -1;
    }
};

// Path bits (for the charge and the check summary). Error and early returns set kExit plus an exit number.
enum : uint32_t {
    pDestSurface = 1u << 0,   // the destination surface changed (200af860 and 200af574)
    pDestRect = 1u << 1,      // the same surface, its clip rect changed (200af574)
    pDestEmpty = 1u << 2,     // the destination clip is empty (200af574)
    pSource = 1u << 3,        // the source surface changed (200af6d4, 200af514)
    pRop = 1u << 4,           // the ROP changed (200af9e4)
    pCoreEmpty = 1u << 5,     // the copy core found nothing to draw after the clip
    pCoreError = 1u << 6,     // the copy core refused the ROP (0x4008)
    pFlush = 1u << 7,         // dirty shadow registers were flushed
    pSourcePoint = 1u << 8,   // the copy packet carries a source point (4 words)
    pFillMode = 1u << 9,      // FillRect switched the brush to solid fill
    pFillColour = 1u << 10,   // FillRect changed the fill colour
    pEmpty = 1u << 11,        // FillRect or SetClip: clipped to nothing
    pFormatError = 1u << 12,  // 200af860 or 200af6d4 refused the surface format
    pClipAll = 1u << 13,      // SetClip with no rect (the whole surface)
    kExit = 1u << 15,         // an early return; the low bits number it
};

struct Result {
    uint32_t r0 = 0;
    uint32_t path = 0;
    uint8_t pairs = 0, singles = 0;  // shadow flush packets: register pairs and single registers
    uint8_t ringWords = 0;
};

namespace detail {

constexpr uint32_t kSurfaceMagic = 0xff051962, kContextMagic = 0xff072959;
constexpr uint32_t kGlobals = 0x4a28;      // the driver data's offset from the module globals
constexpr uint32_t kRegTable = 0x200d53c4;  // the flush's register numbers (ROM)
constexpr uint32_t kSubmitPc = 0x200a9ed4;  // the copy core's producer write

template <class J>
struct HT {
    J& j;
    const uint32_t* a;  // r0-r15 at the entry
    Result& o;
    bool ok = true;     // false: decline
    uint32_t M = 0;     // module globals ([[r9]])

    uint32_t r32(uint32_t va) {
        uint32_t v = 0;
        if (ok && !j.R32(va, v)) ok = false;
        return v;
    }
    uint32_t r8(uint32_t va) {
        uint32_t v = 0;
        if (ok && !j.R8(va, v)) ok = false;
        return v;
    }
    void w32(uint32_t va, uint32_t v) {
        if (ok) j.W(va, v, 4);
    }
    void w8(uint32_t va, uint32_t v) {
        if (ok) j.W(va, v, 1);
    }
    void dirty(uint32_t C, uint32_t bits) { w32(C + 44, r32(C + 44) | bits); }
    void decline() { ok = false; }
    bool exit(uint32_t code, uint32_t n) {
        o.r0 = code;
        o.path = kExit | n;
        return ok;
    }
    void globals() { M = r32(r32(a[9])); }
    uint32_t g = 0;  // the context (G), read once: no call here stores to its pointer
    uint32_t G() {
        if (!g) g = r32(r32(M + kGlobals + 16) + 0x1dc);
        return g;
    }
    void rect(uint32_t va, int32_t* r) {
        for (unsigned i = 0; i < 4; i++) r[i] = int32_t(r32(va + 4 * i));
    }
};

// 200a9b88: a and b intersected into out; out's x words always, its y words when x overlaps.
template <class H>
inline bool Intersect(H& h, const int32_t* a, const int32_t* b, uint32_t out) {
    const int32_t x0 = a[0] > b[0] ? a[0] : b[0], x1 = a[2] < b[2] ? a[2] : b[2];
    h.w32(out, uint32_t(x0));
    h.w32(out + 8, uint32_t(x1));
    if (x0 >= x1) return false;
    const int32_t y0 = a[1] > b[1] ? a[1] : b[1], y1 = a[3] < b[3] ? a[3] : b[3];
    h.w32(out + 4, uint32_t(y0));
    h.w32(out + 12, uint32_t(y1));
    return y0 < y1;
}

// 2009c614: the intersection in out when it isn't empty.
inline bool IntersectTo(const int32_t* a, const int32_t* b, int32_t* out) {
    const int32_t x0 = a[0] > b[0] ? a[0] : b[0], x1 = a[2] < b[2] ? a[2] : b[2];
    if (x0 >= x1) return false;
    const int32_t y0 = a[1] > b[1] ? a[1] : b[1], y1 = a[3] < b[3] ? a[3] : b[3];
    if (y0 >= y1) return false;
    out[0] = x0, out[1] = y0, out[2] = x1, out[3] = y1;
    return true;
}

// 200af860 (destination, flags 0) and 200af6d4 (source, flags 0): the surface's address and pitch registers and
// its format fields. False where the format is refused (0x4005).
template <class H>
inline bool SurfaceRegs(H& h, uint32_t C, uint32_t s, bool dest) {
    if (h.r32(C + (dest ? 168 : 172)) == s) return true;
    uint32_t address = 0, pitch = 0;
    if (h.r32(s + 76) == 1) {
        pitch = h.r32(s + 32);
        address = h.r32(s + 28);
        if (int32_t(pitch) < 0) pitch = 0u - pitch;
    }
    const uint32_t format = h.r32(s + 72);
    uint32_t field;
    if (dest) {
        switch (format) {
            case 2: case 8: case 9: field = 2; break;
            case 3: case 6: case 7: field = 5, pitch >>= 1; break;
            case 4: field = 3, pitch >>= 1; break;
            case 5: field = 4, pitch >>= 1; break;
            default: h.o.path |= pFormatError; return false;
        }
    } else {
        switch (format) {
            case 0: field = 0, pitch <<= 3; break;
            case 2: case 8: case 9: field = 3; break;
            case 3: case 4: case 5: case 6: case 7: case 10: case 11: field = 3, pitch >>= 1; break;
            default: h.o.path |= pFormatError; return false;
        }
    }
    const uint32_t at = dest ? 88 : 96;
    if (h.r32(C + at) != address) {
        h.w32(C + at, address);
        h.dirty(C, dest ? 0x400 : 0x1000);
    }
    if (h.r32(C + at + 4) != pitch) {
        h.w32(C + at + 4, pitch);
        h.dirty(C, dest ? 0x800 : 0x2000);
    }
    const uint32_t r1 = h.r32(C + 52);
    const uint32_t n1 = dest ? (r1 & ~0xf00u) | field << 8 : (r1 & ~0x7000u) | field << 12;
    if (r1 != n1) {
        h.w32(C + 52, n1);
        h.dirty(C, 2);
    }
    const uint32_t r5 = h.r32(C + 68);
    h.w32(C + 68, dest ? (r5 & ~15u) | field : (r5 & ~0x70000u) | field << 16);
    h.w32(C + (dest ? 168 : 172), s);
    return true;
}

// 200af574 with a clip rect: the destination clip against the surface's size.
template <class H>
inline void DestClip(H& h, uint32_t C, uint32_t rectVa) {
    int32_t clip[4];
    h.rect(rectVa, clip);
    for (unsigned i = 0; i < 4; i++) h.w32(C + 0x160 + 4 * i, uint32_t(clip[i]));
    const uint32_t ds = h.r32(C + 168);
    const int32_t whole[4] = {0, 0, int32_t(h.r32(ds + 20)), int32_t(h.r32(ds + 24))};
    if (Intersect(h, whole, clip, C + 0x170)) {
        const uint32_t tl = (h.r32(C + 0x170) & 0xffff) | h.r32(C + 0x174) << 16;
        if (tl != h.r32(C + 80)) {
            h.w32(C + 80, tl);
            h.dirty(C, 0x100);
        }
        const uint32_t br = (h.r32(C + 0x178) & 0xffff) | h.r32(C + 0x17c) << 16;
        if (br != h.r32(C + 84)) {
            h.w32(C + 84, br);
            h.dirty(C, 0x200);
        }
        h.w32(C + 0x180, 0);
    } else {
        h.o.path |= pDestEmpty;
        if (h.r32(C + 80)) {
            h.w32(C + 80, 0);
            h.dirty(C, 0x100);
        }
        if (h.r32(C + 84)) {
            h.w32(C + 84, 0);
            h.dirty(C, 0x200);
        }
        h.w32(C + 0x180, 1);
    }
}

// 2009c3f8: the destination surface and its clip rect (rectVa, the surface's +0x58).
template <class H>
inline void SetDest(H& h, uint32_t surface, uint32_t rectVa) {
    const uint32_t G = h.G();
    int32_t rect[4];
    h.rect(rectVa, rect);
    if (h.r32(G + 20) == surface) {
        if (int32_t(h.r32(G + 24)) == rect[0] && int32_t(h.r32(G + 32)) == rect[2] &&
            int32_t(h.r32(G + 28)) == rect[1] && int32_t(h.r32(G + 36)) == rect[3])
            return;
        for (unsigned i = 0; i < 4; i++) h.w32(G + 24 + 4 * i, uint32_t(rect[i]));
        h.o.path |= pDestRect;
        DestClip(h, h.r32(G + 4), rectVa);
        return;
    }
    const uint32_t C = h.r32(G + 4);
    h.w32(G + 20, surface);
    for (unsigned i = 0; i < 4; i++) h.w32(G + 24 + 4 * i, uint32_t(rect[i]));
    h.o.path |= pDestSurface;
    if (!C || !surface) {
        h.decline();
        return;
    }
    SurfaceRegs(h, C, surface, true);
    DestClip(h, C, rectVa);
}

// 2009c3a4: the source surface (200af6d4, then 200af514 with no rect).
template <class H>
inline void SetSource(H& h, uint32_t surface) {
    const uint32_t G = h.G();
    if (h.r32(G + 40) == surface) return;
    const uint32_t C = h.r32(G + 4);
    h.w32(G + 40, surface);
    h.o.path |= pSource;
    if (!C || !surface) {
        h.decline();
        return;
    }
    SurfaceRegs(h, C, surface, false);
    if (h.r32(C + 116) != 0x1fff1fff) {
        h.w32(C + 116, 0x1fff1fff);
        h.dirty(C, 0x20000);
    }
}

// 200af9e4: the ROP into shadow registers 1 and 4.
template <class H>
inline void Rop(H& h, uint32_t C, uint32_t rop) {
    if (h.r32(C + 164) == rop) return;
    h.w32(C + 164, rop);
    const uint32_t low = rop & 0xff, high = rop >> 8;
    const uint32_t keep = h.r32(C + 64) & 0xfc00ff00u;
    const uint32_t r4 = low != high ? high | low << 16 | keep | 0x2000000 : keep | low << 16;
    const uint32_t r1 = h.r32(C + 52), n1 = (r1 & ~0x1000000u & ~0xfe0000u) | low << 17;
    if (r1 != n1) {
        h.w32(C + 52, n1);
        h.dirty(C, 2);
    }
    if (h.r32(C + 64) != r4) {
        h.w32(C + 64, r4);
        h.dirty(C, 16);
    }
}

// 2009c5cc: the context's ROP (brush mode 3).
template <class H>
inline void SetRop(H& h, uint32_t rop) {
    const uint32_t G = h.G();
    if (h.r32(G + 52) == rop) return;
    h.w32(G + 52, rop);
    h.w8(G + 44, 3);
    h.o.path |= pRop;
    const uint32_t C = h.r32(G + 4);
    if (!C) {
        h.decline();
        return;
    }
    Rop(h, C, rop);
}

// 2009c22c: a solid fill colour (0x00rrggbb), switching the brush to solid fill first where needed.
template <class H>
inline void SetFillColour(H& h, uint32_t colour) {
    const uint32_t G = h.G();
    const uint32_t c565 = ((colour >> 8) & 0xf800) | ((colour >> 5) & 0x7e0) | ((colour << 24) >> 27);
    uint32_t C;
    if (h.r8(G + 44) != 1) {
        C = h.r32(G + 4);
        h.w32(G + 52, 0xf0f0);
        h.w8(G + 44, 1);
        h.w32(G + 48, colour);
        h.o.path |= pFillMode;
        if (!C) {
            h.decline();
            return;
        }
        Rop(h, C, 0xf0f0);
        // 200aedd0 with flags 2 (solid brush).
        const uint32_t r1 = h.r32(C + 52), n1 = (r1 & ~0xf0u) | 0xd0;
        if (r1 != n1) {
            h.w32(C + 52, n1);
            h.dirty(C, 2);
        }
        const uint32_t r5 = h.r32(C + 68), n5 = (r5 & ~0x1f00u) | 0xd00;
        if (r5 != n5) {
            h.w32(C + 68, n5);
            h.dirty(C, 32);
        }
    } else {
        if (h.r32(G + 48) == colour) return;
        h.w32(G + 48, colour);
        h.o.path |= pFillColour;
        C = h.r32(G + 4);
        if (!C) {
            h.decline();
            return;
        }
    }
    // 200aed78: shadow register 2.
    if (h.r32(C + 56) != c565) {
        h.w32(C + 56, c565);
        h.dirty(C, 4);
    }
}

// A shadow register's chip register number, from the flush's table in ROM (read once: the pages are checked).
template <class H>
inline uint32_t RegNumber(H& h, unsigned i) {
    static uint32_t number[29];
    static bool known[29];
    if (!known[i]) {
        number[i] = h.r32(kRegTable + 4 * i);
        known[i] = h.ok;
    }
    return number[i];
}

// 200b8a7c: the dirty shadow registers as ring packets at ptr (two registers a packet, the odd one alone).
template <class H>
inline uint32_t Flush(H& h, uint32_t C, uint32_t ptr) {
    const uint32_t R = h.r32(C + 4);
    const uint32_t r1 = h.r32(C + 52), rf = h.r32(R);
    const uint32_t want = h.r32(C + 108) & 31;
    if (r1 & 0x80000000u) {
        if (!(rf & 0x800) || (rf & 31) != want) {
            h.w32(C + 48, 0);
            h.dirty(C, 1);
            const uint32_t v = h.r32(R) & ~31u;
            h.w32(R, v);
            h.w32(h.r32(C + 4), v | want | (rf & 0x800 ? 0 : 0x800));
        }
    } else if (rf & 0x800) {
        h.w32(C + 48, 0);
        h.dirty(C, 1);
        h.w32(R, h.r32(R) & ~0x800u);
    }
    uint32_t bits = h.r32(C + 44);
    h.w32(C + 44, 0);
    int pending = -1;
    for (unsigned i = 0; i < 29 && bits; i++) {
        if (!(bits & (1u << i))) continue;
        bits &= ~(1u << i);
        if (pending < 0) {
            pending = int(i);
            continue;
        }
        h.w32(ptr, RegNumber(h, pending) | RegNumber(h, i) << 11 | 0x40000000);
        h.w32(ptr + 4, h.r32(C + 48 + 4 * pending));
        h.w32(ptr + 8, h.r32(C + 48 + 4 * i));
        ptr += 12;
        pending = -1;
        h.o.pairs++;
    }
    if (pending >= 0) {
        h.w32(ptr, RegNumber(h, pending));
        h.w32(ptr + 4, h.r32(C + 48 + 4 * pending));
        ptr += 8;
        h.o.singles++;
    }
    return ptr;
}

// 200a9ce8: the copy core (BitBlt and FillRect). dest: the destination rect (x0, y0, x1, y1), source its point.
template <class H>
inline void Copy(H& h, uint32_t C, const int32_t* dest, const int32_t* source) {
    if (!C) return;
    if (h.r32(C + 0x180)) {
        h.o.path |= pCoreEmpty;
        return;
    }
    int32_t clip[4], out[4];
    h.rect(C + 0x170, clip);
    // 200a9b88 into the core's own stack.
    out[0] = clip[0] > dest[0] ? clip[0] : dest[0];
    out[2] = clip[2] < dest[2] ? clip[2] : dest[2];
    if (out[0] >= out[2]) {
        h.o.path |= pCoreEmpty;
        return;
    }
    out[1] = clip[1] > dest[1] ? clip[1] : dest[1];
    out[3] = clip[3] < dest[3] ? clip[3] : dest[3];
    if (out[1] >= out[3]) {
        h.o.path |= pCoreEmpty;
        return;
    }
    const int32_t px = out[0] - dest[0] + source[0], py = out[1] - dest[1] + source[1];
    const uint32_t r4 = h.r32(C + 64);
    if (r4 & 0x2000000) {
        h.o.path |= pCoreError;
        return;
    }
    h.w32(C + 64, (r4 & ~0x1000000u & ~0x700u) | 0x200);
    h.w32(C + 68, (h.r32(C + 68) & ~0x70000u) | 0x30000);
    const uint32_t r1 = h.r32(C + 52), n1 = (r1 & ~0x8e000000u & ~0x7000u) | 0x54000000 | 0x3000;
    if (r1 != n1) {
        h.w32(C + 52, n1);
        h.dirty(C, 2);
    }
    const uint32_t R = h.r32(C + 4);
    const uint32_t rf = h.r32(R);
    // The lock (200bc6cc), owner switch (200b89a8), ring wait (200b8f9c) and after-submit (200b8d1c, 200bc6f4)
    // paths stay guest code.
    if ((rf & (0x1000 | 0x2000 | 0x80000000u)) || h.r32(R + 28) != h.r32(C) || int32_t(h.r32(R + 12)) < 62) {
        h.decline();
        return;
    }
    uint32_t ptr = h.r32(R + 4);
    const uint32_t start = ptr;
    h.w32(R + 36, 62);
    h.w32(R, h.r32(R) | 0x200);
    if (h.r32(C + 44)) {
        h.o.path |= pFlush;
        ptr = Flush(h, C, ptr);
    }
    const uint32_t x = (n1 >> 19) ^ ((n1 << 7) >> 24);
    if (!(x & 0x33)) {
        h.w32(ptr, 0xc0011a00);
    } else {
        h.o.path |= pSourcePoint;
        h.w32(ptr, 0xc0021b00);
        ptr += 4;
        h.w32(ptr, (uint32_t(py) & 0xffff) | uint32_t(px) << 16);
    }
    ptr += 4;
    h.w32(ptr, (uint32_t(out[1]) & 0xffff) | uint32_t(out[0]) << 16);
    ptr += 4;
    h.w32(ptr, (uint32_t(out[3] - out[1]) & 0xffff) | uint32_t(out[2] - out[0]) << 16);
    ptr += 4;
    h.o.ringWords = uint8_t((ptr - start) / 4);
    const uint32_t R2 = h.r32(C + 4);
    h.w32(R2 + 12, h.r32(R2 + 12) - uint32_t(int32_t(ptr - h.r32(R2 + 4)) >> 2));
    const uint32_t base = h.r32(R2 + 24);
    const uint32_t index = ((ptr - base) & (h.r32(R2 + 8) - 1)) >> 2;
    h.w32(R2 + 16, index);
    h.w32(R2 + 4, base + index * 4);
    if (h.ok) h.j.W(h.r32(C + 28) + 0x220, index, 4, kSubmitPc);
    h.w32(R2, h.r32(R2) & ~0x300u);
}

template <class H>
inline bool BadSurface(H& h, uint32_t s) { return !s || h.r32(s) != kSurfaceMagic; }

template <class H>
inline bool BitBlt(H& h) {
    const uint32_t* a = h.a;
    const uint32_t dst = a[0], pt = a[1], src = a[2], sr = a[3];
    h.globals();
    if (!dst) return h.exit(0x710a, 0);
    if (h.r32(dst) != kSurfaceMagic) return h.exit(0x710a, 1);
    const uint32_t flags = h.r32(dst + 44);
    if (flags & 1) return h.exit(0x7115, 2);
    if (!src) return h.exit(0x710a, 3);
    if (h.r32(src) != kSurfaceMagic) return h.exit(0x710a, 4);
    if (h.r32(src + 44) & 1) return h.exit(0x7115, 5);
    if (!pt || !sr) return h.exit(0x7101, 6);
    int32_t s[4];
    h.rect(sr, s);
    if (s[0] < 0) return h.exit(0x7112, 7);
    if (s[0] + s[2] > int32_t(h.r32(src + 52))) return h.exit(0x7112, 8);
    if (s[1] < 0) return h.exit(0x7112, 9);
    if (s[1] + s[3] > int32_t(h.r32(src + 56))) return h.exit(0x7112, 10);
    if (!(s[2] > 0 && s[3] > 0)) return h.exit(0x7112, 11);
    if (flags & 32) return h.exit(0, 12);
    const int32_t source[2] = {int32_t(h.r32(src + 16)) + s[0], int32_t(h.r32(src + 20)) + s[1]};
    int32_t dest[4];
    dest[0] = int32_t(h.r32(dst + 16)) + int32_t(h.r32(pt));
    dest[1] = int32_t(h.r32(dst + 20)) + int32_t(h.r32(pt + 4));
    dest[2] = dest[0] + s[2];
    dest[3] = dest[1] + s[3];
    h.w8(h.G(), 1);
    SetDest(h, h.r32(dst + 28), dst + 0x58);
    SetSource(h, h.r32(src + 28));
    SetRop(h, 0xcccc);
    Copy(h, h.r32(h.G() + 4), dest, source);
    h.w8(h.G(), 0);
    h.o.r0 = 0;
    return h.ok;
}

template <class H>
inline bool FillRect(H& h) {
    const uint32_t* a = h.a;
    const uint32_t surface = a[0], rectVa = a[1], colour = a[2];
    h.globals();
    if (!surface) return h.exit(0x710a, 0);
    if (h.r32(surface) != kSurfaceMagic) return h.exit(0x710a, 1);
    const uint32_t flags = h.r32(surface + 44);
    if (flags & 1) return h.exit(0x7115, 2);
    if (!rectVa) return h.exit(0x7101, 3);
    if (flags & 32) return h.exit(0, 4);
    int32_t r[4], clip[4], dest[4];
    h.rect(rectVa, r);
    const int32_t x0 = int32_t(h.r32(surface + 16)) + r[0], y0 = int32_t(h.r32(surface + 20)) + r[1];
    const int32_t want[4] = {x0, y0, x0 + r[2], y0 + r[3]};
    h.rect(surface + 0x58, clip);
    if (!IntersectTo(want, clip, dest)) {
        h.o.path |= pEmpty;
        h.o.r0 = 0;
        return h.ok;
    }
    h.w8(h.G(), 1);
    SetDest(h, h.r32(surface + 28), surface + 0x58);
    SetFillColour(h, colour);
    const int32_t none[2] = {0, 0};
    Copy(h, h.r32(h.G() + 4), dest, none);
    h.w8(h.G(), 0);
    h.o.r0 = 0;
    return h.ok;
}

// 20098998: the surface's clip in screen terms (+0x58) and its empty flag (bit 5 of +0x2c).
template <class H>
inline void SurfaceClip(H& h, uint32_t S) {
    const uint32_t f = h.r32(S + 44);
    const int32_t ox = int32_t(h.r32(S + 16)), oy = int32_t(h.r32(S + 20));
    if (f & 16) {
        const uint32_t w = h.r32(S + 52), height = h.r32(S + 56);
        h.w32(S + 88, uint32_t(ox));
        h.w32(S + 96, w + uint32_t(ox));
        h.w32(S + 92, uint32_t(oy));
        h.w32(S + 100, height + uint32_t(oy));
        h.w32(S + 72, 0);
        h.w32(S + 84, height);
        h.w32(S + 76, 0);
        h.w32(S + 80, w);
        h.w32(S + 44, f & ~32u);
        return;
    }
    int32_t c[4], out[4];
    h.rect(S + 72, c);
    const int32_t a[4] = {ox + c[0], oy + c[1], ox + c[0] + c[2], oy + c[1] + c[3]};
    const int32_t b[4] = {ox, oy, ox + int32_t(h.r32(S + 52)), oy + int32_t(h.r32(S + 56))};
    const bool any = IntersectTo(a, b, out);
    if (any)
        for (unsigned i = 0; i < 4; i++) h.w32(S + 88 + 4 * i, uint32_t(out[i]));
    else
        h.o.path |= pEmpty;
    const uint32_t f2 = h.r32(S + 44);
    h.w32(S + 44, any ? f2 & ~32u : f2 | 32);
}

template <class H>
inline bool SetClip(H& h) {
    const uint32_t S = h.a[0], rectVa = h.a[1];
    if (BadSurface(h, S)) return h.exit(0x710a, 0);
    if (rectVa && (int32_t(h.r32(rectVa + 8)) < 0 || int32_t(h.r32(rectVa + 12)) < 0)) return h.exit(0x7112, 1);
    uint32_t f;
    if (rectVa) {
        int32_t r[4];
        h.rect(rectVa, r);
        for (unsigned i = 0; i < 4; i++) h.w32(S + 72 + 4 * i, uint32_t(r[i]));
        f = h.r32(S + 44) & ~16u;
    } else {
        h.o.path |= pClipAll;
        h.w32(S + 72, 0);
        h.w32(S + 76, 0);
        h.w32(S + 80, h.r32(S + 52));
        h.w32(S + 84, h.r32(S + 56));
        f = h.r32(S + 44) | 16;
    }
    h.w32(S + 44, f);
    SurfaceClip(h, S);
    h.o.r0 = 0;
    return h.ok;
}

template <class H>
inline bool GetClip(H& h) {
    const uint32_t S = h.a[0], out = h.a[1];
    if (BadSurface(h, S)) return h.exit(0x710a, 0);
    if (!out) return h.exit(0x7101, 1);
    for (unsigned i = 0; i < 4; i++) h.w32(out + 4 * i, h.r32(S + 72 + 4 * i));
    h.o.r0 = 0;
    return h.ok;
}

template <class H>
inline bool GetSurfaceInfo(H& h) {
    const uint32_t S = h.a[0], info = h.a[1];
    if (BadSurface(h, S)) return h.exit(0x710a, 0);
    if (!info) return h.exit(0x7101, 1);
    if (h.r32(info) != 24) return h.exit(0x7102, 2);
    h.w32(info + 4, h.r32(S + 52));
    h.w32(info + 8, h.r32(S + 56));
    h.w32(info + 12, h.r32(S + 60));
    h.w32(info + 16, h.r32(S + 40) ? 1 : 0x101);
    h.w32(info + 20, h.r32(S + 64));
    h.o.r0 = 0;
    return h.ok;
}

template <class H>
inline bool GetDisplaySurface(H& h) {
    const uint32_t ctx = h.a[0], out = h.a[1];
    if (!ctx || h.r32(ctx) != kContextMagic) return h.exit(0x710a, 0);
    if (!out) return h.exit(0x7101, 1);
    const uint32_t s = h.r32(ctx + 16);
    // The first call makes the surface (2009931c): guest code.
    if (!s) {
        h.decline();
        return false;
    }
    h.w32(out, s);
    h.o.r0 = 0;
    return h.ok;
}

template <class H>
inline bool IsSurfaceReady(H& h) {
    const uint32_t S = h.a[0];
    if (BadSurface(h, S)) return h.exit(0x710a, 0);
    if (h.r32(S + 44) & 1) return h.exit(0x7115, 1);
    h.o.r0 = 0;
    return h.ok;
}

}  // namespace detail

// The call at entry with the guest's registers r (r0-r15) against j. True when the host code covers it: o.r0 is
// the return value, j holds the call's stores in order and o its path. False declines (j and o are then unused).
template <class J>
inline bool Run(int entry, const uint32_t* r, J& j, Result& o) {
    o = Result{};
    detail::HT<J> h{j, r, o};
    bool done = false;
    switch (entry) {
        case kBitBlt: done = detail::BitBlt(h); break;
        case kFillRect: done = detail::FillRect(h); break;
        case kSetClip: done = detail::SetClip(h); break;
        case kGetClip: done = detail::GetClip(h); break;
        case kGetSurfaceInfo: done = detail::GetSurfaceInfo(h); break;
        case kGetDisplaySurface: done = detail::GetDisplaySurface(h); break;
        case kIsSurfaceReady: done = detail::IsSurfaceReady(h); break;
        default: return false;
    }
    return done && h.ok && !j.full;
}

inline Hook::~Hook() {
    const char* v = std::getenv("FROND_TWGFX_HLE_STATS");
    if (!v || !*v || !std::strcmp(v, "0")) return;
    for (int e = 0; e < kEntries; e++)
        if (taken[e] || declined[e])
            std::fprintf(stderr, "twgfx-hle %s taken %llu declined %llu\n", kEntryName[e],
                         (unsigned long long) taken[e], (unsigned long long) declined[e]);
    std::fprintf(stderr, "twgfx-hle pages %d late %llu\n", pages, (unsigned long long) late);
}

}  // namespace twgfxhle

#endif
