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

struct ArmCpu;

namespace twgfxhle {

enum Entry : int {
    kBitBlt,
    kFillRect,
    kSetClip,
    kGetClip,
    kGetSurfaceInfo,
    kGetDisplaySurface,
    kIsSurfaceReady,
    kTransparentBlt,
    kBlendBlt,
    kAsyncBlt,
    kDrawRect,
    kLockSurface,
    kUnlockSurface,
    kReadSurface,
    kWriteSurface,
    kReadSurfaceRegion,
    kWriteSurfaceRegion,
    kEntries
};
constexpr uint32_t kEntryVa[kEntries] = {0x2009a37c, 0x2009bc3c, 0x20099bfc, 0x20099c94, 0x20099a14, 0x20099424,
                                         0x20098cec, 0x2009a6d8, 0x2009ab24, 0x2009a520, 0x2009bb24, 0x20099cd4,
                                         0x20099d68, 0x20099f98, 0x2009a30c, 0x20099de4, 0x2009a008};
constexpr const char* kEntryName[kEntries] = {"BitBlt",         "FillRect",       "SetClip",  "GetClip",
                                              "GetSurfaceInfo", "GetDisplaySurface", "IsSurfaceReady",
                                              "TransparentBlt", "BlendBlt",       "AsyncBlt", "DrawRect",
                                              "LockSurface",    "UnlockSurface",  "ReadSurface",
                                              "WriteSurface",   "ReadSurfaceRegion", "WriteSurfaceRegion"};

inline int EntryAt(uint32_t pc) {
    switch (pc) {
        case 0x2009a37c: return kBitBlt;
        case 0x2009bc3c: return kFillRect;
        case 0x20099bfc: return kSetClip;
        case 0x20099c94: return kGetClip;
        case 0x20099a14: return kGetSurfaceInfo;
        case 0x20099424: return kGetDisplaySurface;
        case 0x20098cec: return kIsSurfaceReady;
        case 0x2009a6d8: return kTransparentBlt;
        case 0x2009ab24: return kBlendBlt;
        case 0x2009a520: return kAsyncBlt;
        case 0x2009bb24: return kDrawRect;
        case 0x20099cd4: return kLockSurface;
        case 0x20099d68: return kUnlockSurface;
        case 0x20099f98: return kReadSurface;
        case 0x2009a30c: return kWriteSurface;
        case 0x20099de4: return kReadSurfaceRegion;
        case 0x2009a008: return kWriteSurfaceRegion;
        default: return -1;
    }
}

// The ROM pages the host code stands in for (the entries, the helpers they call, the copy, keyed copy and blend
// cores, the shadow setters, the divide, the shadow flush and its register table, the lock's map and idle check):
// FNV-1a 64 of each 4 KB page in the v1.1 ROM.
struct Page {
    uint32_t va;
    uint64_t hash;
};
constexpr Page kPages[] = {
    {0x20098000, 0x32ab74493c1d8b15ull}, {0x20099000, 0x38277b6959af8f49ull}, {0x2009a000, 0x77e8e2a1f9864625ull},
    {0x2009b000, 0x8e7d8284f42e3374ull}, {0x2009c000, 0xd178378b1b45d781ull}, {0x200a9000, 0x0c317b769aa7282eull},
    {0x200af000, 0xa57041006e69b22aull}, {0x200b8000, 0xcd96b66ed6a55fc7ull}, {0x200d5000, 0x10d7bacf33159ad2ull},
    {0x200aa000, 0x478cdbb487d8d0f8ull}, {0x200c7000, 0x64efee8c25823b41ull}, {0x200b0000, 0x0a47e0d51e83bdf6ull},
    {0x200cf000, 0x8f26dbf8ba7554f1ull}, {0x200b2000, 0x1394fbca5f0082bbull}, {0x200b3000, 0x5f1e5f816eb670a7ull},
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
struct Write;
bool WriteRing(ArmCpu*, uint32_t pa, const Write*, unsigned count, uint32_t ranNow);
struct Hook {
    bool armed = false, countOnly = false;
    int pages = 0;
    DeviceWrite write = nullptr;
    bool (*ring)(void*, uint32_t, const Write*, unsigned, uint32_t, uint32_t, uint32_t*) = nullptr;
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
        if (i < 0) return read(va, &v);
        const Word& w = words[i];
        if (w.mask == 0xf) {
            v = w.value;
            return true;
        }
        if (!read(va, &v)) return false;
        const uint32_t keep = byteMask(w.mask);
        v = (v & ~keep) | (w.value & keep);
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
    pAlpha = pFillColour,     // BlendBlt: the context's alpha changed (2009c1a0)
    pTail = 1u << 14,         // AsyncBlt went on to BitBlt's code (charged as BitBlt plus the hop)
    kExit = 1u << 15,         // an early return; the low bits number it
    // LockSurface and UnlockSurface.
    pMapped = 1u << 0,      // the first lock mapped the surface (200b2198 stored its address)
    pMapRefused = 1u << 1,  // the first lock's map returned an error: the address isn't stored
    pTable1 = 1u << 2,      // the map found the surface in its second table
    pTable2 = 1u << 3,      // in its third table
    pNoChip = 1u << 4,      // no chip context: the map and the idle wait return at once
    pLast = 1u << 0,        // UnlockSurface: the last unlock (the address cleared)
};

struct Result {
    uint32_t r0 = 0;
    uint32_t path = 0;
    uint8_t pairs = 0, singles = 0;  // shadow flush packets: register pairs and single registers
    uint8_t ringWords = 0;
    // The shadow flush's loop steps (the highest dirty register plus one) and which of its five heads it took
    // (0 no format change; 1 format bit set, 2 format already right, 3 format number changed, 4 format bit cleared).
    uint8_t scan = 0, head = 0;
    // DrawRect: segments drawn and clip steps taken. LockSurface: map search steps in the first table and the others.
    // BlendBlt: loops counts the alpha divides that took the long way.
    uint16_t loops = 0, steps = 0;
};

namespace detail {

constexpr uint32_t kSurfaceMagic = 0xff051962, kContextMagic = 0xff072959;

// Guest adds and subtracts: 32-bit wrap, then read as signed, as the driver's add and sub do.
inline int32_t Add(int32_t a, int32_t b) { return int32_t(uint32_t(a) + uint32_t(b)); }
inline int32_t Sub(int32_t a, int32_t b) { return int32_t(uint32_t(a) - uint32_t(b)); }
constexpr uint32_t kGlobals = 0x4a28;      // the driver data's offset from the module globals
constexpr uint32_t kRegTable = 0x200d53c4;  // the flush's register numbers (ROM)
constexpr uint32_t kSubmitPc = 0x200a9ed4;  // the copy core's producer write
constexpr uint32_t kKeySubmitPc = 0x200aa504;    // the keyed copy core's (200aa26c)
constexpr uint32_t kBlendSubmitPc = 0x200a9788;  // the blend core's (200a9414)
constexpr uint32_t kLineSubmitPc = 0x200affe4;   // the line core's (200afd00)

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
        h.o.head = !(rf & 0x800) ? 1 : (rf & 31) != want ? 3 : 2;
        if (!(rf & 0x800) || (rf & 31) != want) {
            h.w32(C + 48, 0);
            h.dirty(C, 1);
            const uint32_t v = h.r32(R) & ~31u;
            h.w32(R, v);
            h.w32(h.r32(C + 4), v | want | (rf & 0x800 ? 0 : 0x800));
        }
    } else if (rf & 0x800) {
        h.o.head = 4;
        h.w32(C + 48, 0);
        h.dirty(C, 1);
        h.w32(R, h.r32(R) & ~0x800u);
    }
    uint32_t bits = h.r32(C + 44);
    h.w32(C + 44, 0);
    for (unsigned i = 0; i < 29; i++)
        if (bits & (1u << i)) h.o.scan = uint8_t(i + 1);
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

// 200a9c54: the destination rect clipped to the context's clip (out) and the source point moved with it (pt).
// False when nothing is left.
template <class H>
inline bool CoreClip(H& h, uint32_t C, const int32_t* dest, const int32_t* source, int32_t* out, int32_t* pt) {
    if (h.r32(C + 0x180)) return false;
    int32_t clip[4];
    h.rect(C + 0x170, clip);
    // 200a9b88 into the core's own stack.
    out[0] = clip[0] > dest[0] ? clip[0] : dest[0];
    out[2] = clip[2] < dest[2] ? clip[2] : dest[2];
    if (out[0] >= out[2]) return false;
    out[1] = clip[1] > dest[1] ? clip[1] : dest[1];
    out[3] = clip[3] < dest[3] ? clip[3] : dest[3];
    if (out[1] >= out[3]) return false;
    pt[0] = Add(Sub(out[0], dest[0]), source[0]);
    pt[1] = Add(Sub(out[1], dest[1]), source[1]);
    return true;
}

// The ring set-up every core shares: room for need words, the batch marked open, the dirty shadow registers
// flushed. Returns the write pointer after the flush, start the one before it; the lock (200bc6cc), owner switch (200b89a8), ring wait (200b8f9c) and
// after-submit (200b8d1c, 200bc6f4) paths stay guest code.
template <class H>
inline uint32_t RingOpen(H& h, uint32_t C, uint32_t need, uint32_t& start) {
    const uint32_t R = h.r32(C + 4);
    const uint32_t rf = h.r32(R);
    if ((rf & (0x1000 | 0x2000 | 0x80000000u)) || h.r32(R + 28) != h.r32(C) || int32_t(h.r32(R + 12)) < int32_t(need)) {
        h.decline();
        return 0;
    }
    uint32_t ptr = h.r32(R + 4);
    start = ptr;
    h.w32(R + 36, need);
    h.w32(R, h.r32(R) | 0x200);
    if (h.r32(C + 44)) {
        h.o.path |= pFlush;
        ptr = Flush(h, C, ptr);
    }
    return ptr;
}

// The packet's end: the ring's free count and write index, the producer write (with the core's pc), the batch
// closed.
template <class H>
inline void RingClose(H& h, uint32_t C, uint32_t ptr, uint32_t start, uint32_t pc) {
    h.o.ringWords = uint8_t((ptr - start) / 4);
    const uint32_t R2 = h.r32(C + 4);
    h.w32(R2 + 12, h.r32(R2 + 12) - uint32_t(int32_t(ptr - h.r32(R2 + 4)) >> 2));
    const uint32_t base = h.r32(R2 + 24);
    const uint32_t index = ((ptr - base) & (h.r32(R2 + 8) - 1)) >> 2;
    h.w32(R2 + 16, index);
    h.w32(R2 + 4, base + index * 4);
    if (h.ok) h.j.W(h.r32(C + 28) + 0x220, index, 4, pc);
    h.w32(R2, h.r32(R2) & ~0x300u);
}

// 200a9ce8: the copy core (BitBlt and FillRect). dest: the destination rect (x0, y0, x1, y1), source its point.
template <class H>
inline void Copy(H& h, uint32_t C, const int32_t* dest, const int32_t* source) {
    if (!C) return;
    int32_t out[4], p[2];
    if (!CoreClip(h, C, dest, source, out, p)) {
        h.o.path |= pCoreEmpty;
        return;
    }
    const int32_t px = p[0], py = p[1];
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
    uint32_t start = 0, ptr = RingOpen(h, C, 62, start);
    if (!h.ok) return;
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
    h.w32(ptr, ((uint32_t(out[3]) - uint32_t(out[1])) & 0xffff) | (uint32_t(out[2]) - uint32_t(out[0])) << 16);
    ptr += 4;
    RingClose(h, C, ptr, start, kSubmitPc);
}

// 200aa26c with TransparentBlt's arguments (no source or destination mask, keyed on the source): the keyed copy.
template <class H>
inline void KeyCopy(H& h, uint32_t C, const int32_t* dest, const int32_t* source, uint32_t key565) {
    if (!C) return;
    int32_t out[4], p[2];
    if (!CoreClip(h, C, dest, source, out, p)) {
        h.o.path |= pCoreEmpty;
        return;
    }
    const uint32_t r4 = h.r32(C + 64);
    if (r4 & 0x2000000) {
        h.o.path |= pCoreError;
        return;
    }
    h.w32(C + 64, (r4 & ~0x1000000u & ~0x700u) | 0x200);
    h.w32(C + 68, (h.r32(C + 68) & ~0x70000u) | 0x30000);
    const uint32_t r1 = h.r32(C + 52), n1 = (r1 & ~0x9e000000u & ~0x7000u) | 0x4000000 | 0x3000;
    if (r1 != n1) {
        h.w32(C + 52, n1);
        h.dirty(C, 2);
    }
    uint32_t start = 0, ptr = RingOpen(h, C, 67, start);
    if (!h.ok) return;
    // The key packet: source key mode 3 (key on the source), the mask -1, then the copy.
    const uint32_t words[9] = {0x48f,
                               0xffffffffu,
                               0xc0051c00,
                               0x1000005,
                               key565,
                               0,
                               (uint32_t(p[1]) & 0xffff) | uint32_t(p[0]) << 16,
                               (uint32_t(out[1]) & 0xffff) | uint32_t(out[0]) << 16,
                               ((uint32_t(out[3]) - uint32_t(out[1])) & 0xffff) | (uint32_t(out[2]) - uint32_t(out[0])) << 16};
    for (uint32_t w : words) {
        h.w32(ptr, w);
        ptr += 4;
    }
    RingClose(h, C, ptr, start, kKeySubmitPc);
}

// 200a9414 with BlendBlt's arguments (no mask, flags 1): the alpha blend of the source over the destination,
// with the shadow registers it changes put back after the packet.
template <class H>
inline void Blend(H& h, uint32_t C, const int32_t* dest, const int32_t* source) {
    if (!C) return;
    int32_t out[4], p[2];
    if (!CoreClip(h, C, dest, source, out, p)) {
        h.o.path |= pCoreEmpty;
        return;
    }
    const uint32_t r4 = h.r32(C + 64), r5 = h.r32(C + 68);
    if (r4 & 0x2000000) {
        h.o.path |= pCoreError;
        return;
    }
    uint32_t n5;
    switch ((r4 >> 16) & 0xff) {
        case 0xf0: n5 = r5 & ~0x1000u; break;
        case 0xcc: n5 = r5 | 0x1000; break;
        default: h.o.path |= pCoreError; return;
    }
    const uint32_t n4 = (r4 & ~0x1000000u & ~0x3f00u) | 0x1000000 | 0x1300;
    if (n4 != r4) {
        h.w32(C + 64, n4);
        h.dirty(C, 16);
    }
    n5 = (n5 & ~0x7e000u) | 0x56000;
    if (n5 != h.r32(C + 68)) {
        h.w32(C + 68, n5);
        h.dirty(C, 32);
    }
    const uint32_t r1 = h.r32(C + 52), n1 = (r1 & ~0x8e000000u & ~0x7000u) | 0xd6000000u | 0x5000;
    if (n1 != r1) {
        h.w32(C + 52, n1);
        h.dirty(C, 2);
    }
    const uint32_t r19 = h.r32(C + 108), n19 = (r19 & 0x80e0ffe0u) | 4;
    if (n19 != r19) {
        h.w32(C + 108, n19);
        h.dirty(C, 0x8000);
    }
    uint32_t start = 0, ptr = RingOpen(h, C, 69, start);
    if (!h.ok) return;
    const uint32_t x = (n1 >> 19) ^ ((n1 << 7) >> 24);
    if (x & 0x33) {
        h.o.path |= pSourcePoint;
        const uint32_t words[8] = {0x4020c419,
                                   h.r32(C + 100),
                                   h.r32(C + 96),
                                   0x40210c20,
                                   (uint32_t(out[2]) - uint32_t(out[0])),
                                   (uint32_t(out[3]) - uint32_t(out[1])),
                                   0x416,
                                   (uint32_t(p[1]) & 0xffff) | uint32_t(p[0]) << 16};
        for (uint32_t w : words) {
            h.w32(ptr, w);
            ptr += 4;
        }
    }
    h.w32(ptr, 0xc0011a00);
    h.w32(ptr + 4, (uint32_t(out[1]) & 0xffff) | uint32_t(out[0]) << 16);
    h.w32(ptr + 8, ((uint32_t(out[3]) - uint32_t(out[1])) & 0xffff) | (uint32_t(out[2]) - uint32_t(out[0])) << 16);
    ptr += 12;
    RingClose(h, C, ptr, start, kBlendSubmitPc);
    if (!h.ok) return;
    // 200a9ae0: registers 1, 5, 4 and 19 back as they were.
    if (h.r32(C + 52) != r1) {
        h.w32(C + 52, r1);
        h.dirty(C, 2);
    }
    if (h.r32(C + 68) != r5) {
        h.w32(C + 68, r5);
        h.dirty(C, 32);
    }
    if (h.r32(C + 64) != r4) {
        h.w32(C + 64, r4);
        h.dirty(C, 16);
    }
    if (h.r32(C + 108) != r19) {
        h.w32(C + 108, r19);
        h.dirty(C, 0x8000);
    }
}

// 2009c1a0: the context's alpha (0x00rrggbb, 0-255 each) as 4-bit channels in shadow register 17.
template <class H>
inline void SetAlpha(H& h, uint32_t alpha) {
    const uint32_t G = h.G();
    if (h.r32(G + 56) == alpha) return;
    h.w32(G + 56, alpha);
    h.o.path |= pAlpha;
    // 200c78b4 is an unsigned divide: x * 15 / 255. It takes its longer way (five more steps) when x * 15 >> 3
    // reaches 255, so loops counts the channels of 136 and up for the charge.
    const auto q = [&h](uint32_t x) {
        if (x >= 136) h.o.loops++;
        return x * 15 / 255;
    };
    const uint32_t packed = q((alpha >> 16) & 0xff) << 16 | q((alpha >> 8) & 0xff) << 8 | q(alpha & 0xff);
    const uint32_t C = h.r32(G + 4);
    if (!C) {
        h.decline();
        return;
    }
    // 200afaf4.
    if (h.r32(C + 112) != packed) {
        h.w32(C + 112, packed);
        h.dirty(C, 0x10000);
    }
}

// 200cf154: the Cohen-Sutherland outcode of (x, y) against the rect at r (x0, y0, x1, y1, edges inside).
inline uint32_t OutCode(const int32_t* r, int32_t x, int32_t y) {
    uint32_t c = 0;
    if (r[0] > x) c = 1;
    else if (r[2] < x) c = 2;
    if (r[1] > y) c |= 4;
    else if (r[3] < y) c |= 8;
    return c;
}

// 200c77dc: signed divide, toward zero (callers never divide by zero).
inline int32_t Div(int32_t n, int32_t d) { return d ? int32_t(int64_t(n) / d) : 0; }

// 200afba8: the segment at va (x0, y0, x1, y1) clipped to r, written back when any of it is left.
template <class H>
inline bool ClipSegment(H& h, uint32_t va, const int32_t* r) {
    int32_t x0 = int32_t(h.r32(va)), y0 = int32_t(h.r32(va + 4));
    int32_t x1 = int32_t(h.r32(va + 8)), y1 = int32_t(h.r32(va + 12));
    uint32_t c0 = OutCode(r, x0, y0), c1 = OutCode(r, x1, y1);
    for (unsigned n = 0; n < 64; n++) {
        if (!(c0 | c1)) {
            h.w32(va, uint32_t(x0));
            h.w32(va + 4, uint32_t(y0));
            h.w32(va + 8, uint32_t(x1));
            h.w32(va + 12, uint32_t(y1));
            return true;
        }
        if (c0 & c1) return false;
        if (h.o.steps < 255) h.o.steps++;
        const uint32_t c = c0 ? c0 : c1;
        const int32_t dx = int32_t(uint32_t(x1) - uint32_t(x0)), dy = int32_t(uint32_t(y1) - uint32_t(y0));
        int32_t x, y;
        if (c & 12) {
            y = c & 4 ? r[1] : r[3];
            x = Add(Div(int32_t(uint32_t(dx) * (uint32_t(y) - uint32_t(y0))), dy), x0);
        } else {
            x = c & 2 ? r[2] : r[0];
            y = Add(Div(int32_t(uint32_t(dy) * (uint32_t(x) - uint32_t(x0))), dx), y0);
        }
        if (c == c0) {
            x0 = x, y0 = y;
            c0 = OutCode(r, x, y);
        } else {
            x1 = x, y1 = y;
            c1 = OutCode(r, x, y);
        }
    }
    h.decline();
    return false;
}

// 200afd00 with DrawRect's arguments (a line strip of n points at pts, flags 0), the points in the context's
// buffer at C + 388.
template <class H>
inline void LineStrip(H& h, uint32_t C, const int32_t (*pts)[2], unsigned n) {
    if (!C) return;
    const uint32_t r4 = h.r32(C + 64), r1 = h.r32(C + 52);
    if ((r4 & 0x2000000) || (((r1 >> 19) ^ ((r1 << 7) >> 24)) & 0x33)) {
        h.o.path |= pCoreError;
        return;
    }
    const uint32_t buf = C + 388;
    int32_t clip[4];
    h.rect(C + 0x170, clip);
    uint32_t at = buf;
    for (unsigned i = 0; i + 1 < n; i++) {
        h.w32(at, uint32_t(pts[i][0]));
        h.w32(at + 4, uint32_t(pts[i][1]));
        h.w32(at + 8, uint32_t(pts[i + 1][0]));
        h.w32(at + 12, uint32_t(pts[i + 1][1]));
        if (ClipSegment(h, at, clip)) at += 16;
        if (!h.ok) return;
    }
    const unsigned segments = (at - buf) / 16;
    h.o.loops = uint8_t(segments);
    if (!segments) {
        h.o.path |= pCoreEmpty;
        return;
    }
    h.w32(C + 64, (r4 & ~0x1000000u & ~0x700u) | 0x200);
    const uint32_t n1 = (r1 & ~0x8e000000u) | 0x54000000;
    if (h.r32(C + 52) != n1) {
        h.w32(C + 52, n1);
        h.dirty(C, 2);
    }
    uint32_t start = 0, ptr = RingOpen(h, C, segments * 4 + 58, start);
    if (!h.ok) return;
    // Per segment: the line header, the start point and the end point twice (x low, y high).
    for (unsigned i = 0; i < segments; i++) {
        const uint32_t s = buf + 16 * i;
        const uint32_t p0 = (h.r32(s) & 0xffff) | h.r32(s + 4) << 16;
        const uint32_t p1 = (h.r32(s + 8) & 0xffff) | h.r32(s + 12) << 16;
        h.w32(ptr, 0xc0021500);
        h.w32(ptr + 4, p0);
        h.w32(ptr + 8, p1);
        h.w32(ptr + 12, p1);
        ptr += 16;
    }
    RingClose(h, C, ptr, start, kLineSubmitPc);
}

template <class H>
inline bool BadSurface(H& h, uint32_t s) { return !s || h.r32(s) != kSurfaceMagic; }

// The argument checks BitBlt, TransparentBlt and BlendBlt share (dest, point, source, source rect in r0-r3), then
// the destination rect and source point in screen terms. False when the call returns early (h.o set).
template <class H>
inline bool BlitArgs(H& h, int32_t* dest, int32_t* source) {
    const uint32_t* a = h.a;
    const uint32_t dst = a[0], pt = a[1], src = a[2], sr = a[3];
    h.globals();
    if (!dst) return h.exit(0x710a, 0), false;
    if (h.r32(dst) != kSurfaceMagic) return h.exit(0x710a, 1), false;
    const uint32_t flags = h.r32(dst + 44);
    if (flags & 1) return h.exit(0x7115, 2), false;
    if (!src) return h.exit(0x710a, 3), false;
    if (h.r32(src) != kSurfaceMagic) return h.exit(0x710a, 4), false;
    if (h.r32(src + 44) & 1) return h.exit(0x7115, 5), false;
    if (!pt || !sr) return h.exit(0x7101, 6), false;
    int32_t s[4];
    h.rect(sr, s);
    if (s[0] < 0) return h.exit(0x7112, 7), false;
    if (Add(s[0], s[2]) > int32_t(h.r32(src + 52))) return h.exit(0x7112, 8), false;
    if (s[1] < 0) return h.exit(0x7112, 9), false;
    if (Add(s[1], s[3]) > int32_t(h.r32(src + 56))) return h.exit(0x7112, 10), false;
    if (!(s[2] > 0 && s[3] > 0)) return h.exit(0x7112, 11), false;
    if (flags & 32) return h.exit(0, 12), false;
    source[0] = Add(int32_t(h.r32(src + 16)), s[0]);
    source[1] = Add(int32_t(h.r32(src + 20)), s[1]);
    dest[0] = Add(int32_t(h.r32(dst + 16)), int32_t(h.r32(pt)));
    dest[1] = Add(int32_t(h.r32(dst + 20)), int32_t(h.r32(pt + 4)));
    dest[2] = Add(dest[0], s[2]);
    dest[3] = Add(dest[1], s[3]);
    h.w8(h.G(), 1);
    SetDest(h, h.r32(dst + 28), dst + 0x58);
    SetSource(h, h.r32(src + 28));
    SetRop(h, 0xcccc);
    return true;
}

template <class H>
inline bool BitBlt(H& h) {
    int32_t dest[4], source[2];
    if (!BlitArgs(h, dest, source)) return h.ok;
    Copy(h, h.r32(h.G() + 4), dest, source);
    h.w8(h.G(), 0);
    h.o.r0 = 0;
    return h.ok;
}

// The asynchronous blit with the driver's async flag clear: the same checks on its handles and pointers, then a
// tail call through the DAL table to BitBlt. The async path stays guest code.
template <class H>
inline bool AsyncBlt(H& h) {
    const uint32_t* a = h.a;
    const uint32_t dst = a[0], pt = a[1], src = a[2], sr = a[3];
    h.globals();
    if (!dst || h.r32(dst) != kSurfaceMagic) return h.exit(0x710a, 0);
    if (h.r32(dst + 44) & 1) return h.exit(0x7115, 1);
    if (!src || h.r32(src) != kSurfaceMagic) return h.exit(0x710a, 2);
    if (h.r32(src + 44) & 1) return h.exit(0x7115, 3);
    if (!pt || !sr) return h.exit(0x7101, 4);
    if (h.r8(h.r32(h.M + kGlobals + 16) + 280) & 4) {
        h.decline();
        return false;
    }
    if (h.r32(h.r32(a[9] - 4) + 0x4ac) != kEntryVa[kBitBlt]) {
        h.decline();
        return false;
    }
    int32_t dest[4], source[2];
    const bool go = BlitArgs(h, dest, source);
    h.o.path |= pTail;
    if (!go) return h.ok;
    Copy(h, h.r32(h.G() + 4), dest, source);
    h.w8(h.G(), 0);
    h.o.r0 = 0;
    return h.ok;
}

// The rect's outline as a strip of 5 points (right and bottom edges at x + w - 1 and y + h - 1) in the colour.
template <class H>
inline bool DrawRect(H& h) {
    const uint32_t S = h.a[0], rectVa = h.a[1], colour = h.a[2];
    h.globals();
    if (BadSurface(h, S)) return h.exit(0x710a, 0);
    const uint32_t flags = h.r32(S + 44);
    if (flags & 1) return h.exit(0x7115, 1);
    if (!rectVa) return h.exit(0x7101, 2);
    if (flags & 32) return h.exit(0, 3);
    int32_t r[4];
    h.rect(rectVa, r);
    const int32_t x0 = Add(int32_t(h.r32(S + 16)), r[0]), y0 = Add(int32_t(h.r32(S + 20)), r[1]);
    const int32_t x1 = Sub(Add(x0, r[2]), 1), y1 = Sub(Add(y0, r[3]), 1);
    const int32_t pts[5][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}, {x0, y0}};
    h.w8(h.G(), 1);
    SetDest(h, h.r32(S + 28), S + 0x58);
    SetFillColour(h, colour);
    LineStrip(h, h.r32(h.G() + 4), pts, 5);
    h.w8(h.G(), 0);
    h.o.r0 = 0;
    return h.ok;
}

// The key colour (0x00rrggbb) is the first stack argument.
template <class H>
inline bool TransparentBlt(H& h) {
    int32_t dest[4], source[2];
    const uint32_t key = h.r32(h.a[13]);
    if (!BlitArgs(h, dest, source)) return h.ok;
    const uint32_t key565 = ((key >> 8) & 0xf800) | ((key >> 5) & 0x7e0) | ((key << 24) >> 27);
    KeyCopy(h, h.r32(h.G() + 4), dest, source, key565);
    h.w8(h.G(), 0);
    h.o.r0 = 0;
    return h.ok;
}

// The alpha (0x00rrggbb) is the first stack argument.
template <class H>
inline bool BlendBlt(H& h) {
    int32_t dest[4], source[2];
    const uint32_t alpha = h.r32(h.a[13]);
    if (!BlitArgs(h, dest, source)) return h.ok;
    SetAlpha(h, alpha);
    Blend(h, h.r32(h.G() + 4), dest, source);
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
    const int32_t x0 = Add(int32_t(h.r32(surface + 16)), r[0]), y0 = Add(int32_t(h.r32(surface + 20)), r[1]);
    const int32_t want[4] = {x0, y0, Add(x0, r[2]), Add(y0, r[3])};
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
    const int32_t a[4] = {Add(ox, c[0]), Add(oy, c[1]), Add(Add(ox, c[0]), c[2]), Add(Add(oy, c[1]), c[3])};
    const int32_t b[4] = {ox, oy, Add(ox, int32_t(h.r32(S + 52))), Add(oy, int32_t(h.r32(S + 56)))};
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

// 200b8d1c from 2009c684 and 200b0498: the wait for the chip to finish its batches. The host code takes it only
// when the ring struct already says the chip is idle (0x100, 200b8c14's first test, no stores); anything else
// polls the chip's registers, so the guest runs the call. No chip context returns at once (200b0498's 4).
template <class H>
inline void IdleWait(H& h, uint32_t C) {
    if (!C) return;
    if (!(h.r32(h.r32(C + 4)) & 0x100)) h.decline();
}

// 200b2198 with flags 0 for the surface S's chip surface: the map of a first lock. Its address goes in S + 32,
// or nothing is stored when it returns an error (the callers don't look at the error).
template <class H>
inline void LockMap(H& h, uint32_t C, uint32_t S) {
    const uint32_t cs = h.r32(S + 28);
    if (!C || !cs) {
        h.o.path |= pNoChip;
        return;
    }
    const uint32_t R = h.r32(C + 4);
    if (!h.r32(R + 0xa964)) {
        h.o.path |= pMapRefused;
        return;
    }
    IdleWait(h, C);
    // 200b2f34: the chip surface's entry in one of three tables of 512 entries (key, value, ..., owner).
    const uint32_t key = h.r32(cs + 16);
    if (!key) {
        h.o.path |= pMapRefused;  // 200b2f34 returns 3 at once
        return;
    }
    static constexpr uint32_t kTables[3] = {160, 0x28a0, 0x50a0};
    bool found = false;
    for (unsigned t = 0; t < 3 && !found && h.ok; t++)
        for (uint32_t i = 0; i < 512 && h.ok; i++) {
            if (t) h.o.steps++;
            else h.o.loops++;
            const uint32_t e = R + kTables[t] + 20 * i;
            if (h.r32(e) == key && h.r32(e + 12) == C) {
                found = true;
                h.o.path |= t == 1 ? uint32_t(pTable1) : t == 2 ? uint32_t(pTable2) : 0u;
                break;
            }
        }
    if (!found) {
        h.o.path |= pMapRefused;
        return;
    }
    // 200b1f8c: formats 8 and 9 want a location in the flags' top bits, which flags 0 doesn't give.
    const uint32_t format = h.r32(cs + 72);
    if (format > 11 || format == 8 || format == 9) {
        h.o.path |= pMapRefused;
        return;
    }
    const uint32_t offset = h.r32(cs + 28);
    const bool high = h.r32(cs + 4) & 16;
    uint32_t address = h.r32(C + (high ? 36 : 40)) + offset;
    if (high) address -= 0x400000;
    h.w32(S + 32, address);
    h.o.path |= pMapped;
}

// The lock count in S + 36; the first lock maps the surface; then the chip idle wait and the address out.
template <class H>
inline bool LockSurface(H& h) {
    const uint32_t S = h.a[0], out = h.a[1];
    if (BadSurface(h, S)) return h.exit(0x710a, 0);
    if (!out) return h.exit(0x7101, 1);
    h.globals();
    const uint32_t n = h.r32(S + 36);
    h.w32(S + 36, n + 1);
    const uint32_t C = h.r32(h.G() + 4);
    if (!n) LockMap(h, C, S);
    else if (!C) h.o.path |= pNoChip;  // a nested lock with no chip context: never measured, so declined
    IdleWait(h, C);
    h.w32(out, h.r32(S + 24) + h.r32(S + 32));
    h.o.r0 = 0;
    return h.ok;
}

// The last unlock clears the address (200b2258 does nothing past its checks).
template <class H>
inline bool UnlockSurface(H& h) {
    const uint32_t S = h.a[0];
    if (BadSurface(h, S)) return h.exit(0x710a, 0);
    const uint32_t n = h.r32(S + 36);
    if (!n) return h.exit(0x7114, 1);
    h.w32(S + 36, n - 1);
    if (n == 1) {
        h.o.path |= pLast;
        h.w32(S + 32, 0);
        // No chip context: never measured, so declined.
        h.globals();
        if (!h.r32(h.G() + 4)) h.o.path |= pNoChip;
    }
    h.o.r0 = 0;
    return h.ok;
}

// The checks WriteSurfaceRegion and ReadSurfaceRegion make (surface, rect r at rectVa, pixels, row bytes), exits
// numbered from first. False when the call returns early (h.o set). Past them the call locks the surface, waits
// for the chip and copies (a DMA for whole-width writes, the CPU otherwise): guest code.
template <class H>
inline bool RegionArgs(H& h, uint32_t S, const int32_t* r, uint32_t rectVa, uint32_t pixels, uint32_t rowBytes,
                       unsigned first) {
    if (BadSurface(h, S)) return h.exit(0x710a, first), false;
    if (h.r32(S + 44) & 1) return h.exit(0x7115, first + 1), false;
    if (!rectVa || !pixels) return h.exit(0x7101, first + 2), false;
    if (r[0] < 0) return h.exit(0x7112, first + 3), false;
    if (Add(r[0], r[2]) > int32_t(h.r32(S + 52))) return h.exit(0x7112, first + 4), false;
    if (r[1] < 0) return h.exit(0x7112, first + 5), false;
    if (Add(r[1], r[3]) > int32_t(h.r32(S + 56))) return h.exit(0x7112, first + 6), false;
    if (!(r[2] > 0 && r[3] > 0)) return h.exit(0x7112, first + 7), false;
    if (pixels & 1) return h.exit(0x7109, first + 8), false;
    if (rowBytes < uint32_t(r[2]) << 1) return h.exit(0x710d, first + 9), false;
    return true;
}

// WriteSurfaceRegion or ReadSurfaceRegion: surface, rect, pixels, row bytes, flags (stack).
template <class H>
inline bool Region(H& h) {
    const uint32_t S = h.a[0], rectVa = h.a[1];
    int32_t r[4] = {};
    if (rectVa && h.a[2] && !BadSurface(h, S) && !(h.r32(S + 44) & 1)) h.rect(rectVa, r);
    if (!RegionArgs(h, S, r, rectVa, h.a[2], h.a[3], 0)) return h.ok;
    h.decline();
    return false;
}

// WriteSurface or ReadSurface: surface, pixels, flags. The whole surface at its own row bytes through the DAL
// table's region entry at slot (declined when the table points elsewhere); exits from 2 are the region's.
template <class H>
inline bool Whole(H& h, uint32_t slot, uint32_t region) {
    const uint32_t S = h.a[0], pixels = h.a[1];
    if (BadSurface(h, S)) return h.exit(0x710a, 0);
    if (!pixels) return h.exit(0x7101, 1);
    if (h.r32(h.r32(h.a[9] - 4) + slot) != region) {
        h.decline();
        return false;
    }
    const int32_t r[4] = {0, 0, int32_t(h.r32(S + 52)), int32_t(h.r32(S + 56))};
    if (!RegionArgs(h, S, r, 1, pixels, h.r32(S + 60), 2)) return h.ok;
    h.decline();
    return false;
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
        case kTransparentBlt: done = detail::TransparentBlt(h); break;
        case kBlendBlt: done = detail::BlendBlt(h); break;
        case kAsyncBlt: done = detail::AsyncBlt(h); break;
        case kDrawRect: done = detail::DrawRect(h); break;
        case kLockSurface: done = detail::LockSurface(h); break;
        case kUnlockSurface: done = detail::UnlockSurface(h); break;
        case kReadSurface: done = detail::Whole(h, 0x4dc, kEntryVa[kReadSurfaceRegion]); break;
        case kWriteSurface: done = detail::Whole(h, 0x4d8, kEntryVa[kWriteSurfaceRegion]); break;
        case kReadSurfaceRegion:
        case kWriteSurfaceRegion: done = detail::Region(h); break;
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
