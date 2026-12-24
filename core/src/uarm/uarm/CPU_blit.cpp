// The Windows CE software blit's pixel loop as host code (blit_hle.h).

#include "blit_hle.h"
#include "CPU.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>

#include "CPU_internal.h"
#include "cp15mmu.h"
#include "mem_internal.h"

#ifdef FROND_DYNARMIC

namespace {

// The loop's code, by offset from the row's start: cmp r2, #0 (r2 the row's width) and a branch past the row.
constexpr uint32_t kWords = 710, kFirst = 0xe3520000, kSecond = 0xda000274;
constexpr uint64_t kHash = 0x78768a01a70b5c17ull;
constexpr uint32_t kHead = 0x8, kRowEnd = 0x9d8;
constexpr uint32_t kFrameWords = 0x2a0 / 4;

enum : unsigned { V = 1, C = 2, Z = 4, N = 8 };

bool passes(uint32_t word, unsigned nzcv) {
    const bool n = nzcv & N, z = nzcv & Z, c = nzcv & C, v = nzcv & V;
    bool pass;
    switch (word >> 29) {
        case 0: pass = z; break;
        case 1: pass = c; break;
        case 2: pass = n; break;
        case 3: pass = v; break;
        case 4: pass = c && !z; break;
        case 5: pass = n == v; break;
        case 6: pass = n == v && !z; break;
        default: return true;
    }
    return pass != bool(word >> 28 & 1);
}

unsigned compare(uint32_t a, uint32_t b) {
    const uint32_t d = a - b;
    return (d >> 31 ? N : 0) | (d ? 0 : Z) | (a >= b ? C : 0) | (((a ^ b) & (a ^ d)) >> 31 ? V : 0);
}

constexpr unsigned zero(uint32_t v) { return v ? 0 : Z; }

uint32_t lsr(uint32_t v, uint32_t by) { return (by & 0xff) < 32 ? v >> (by & 0xff) : 0; }
uint32_t lsl(uint32_t v, uint32_t by) { return (by & 0xff) < 32 ? v << (by & 0xff) : 0; }

// Offsets in the row loop's stack frame. A pos holds a source's place in its current word: the shift in the high half
// and a count that empties bits 8 to 15 at the word's end.
enum Frame : uint32_t {
    fRop = 0x0c, fKey = 0x14, fParms = 0x18, fWidth = 0x20, fDstPos = 0x24, fMaskPos = 0x28, fDst = 0x2c,
    fRopClear = 0x34, fSrc = 0x38, fDstStep = 0x3c, fPixel = 0x40, fError = 0x4c, fOld = 0x50, fSrcPos = 0x54,
    fSrcBits = 0x58, fIndex = 0x5c, fMaskAt = 0x68, fDstWord = 0x70, fRopSet = 0x7c, fErrorDown = 0x80,
    fMaskWord = 0x84, fSrcWord = 0x88, fErrorUp = 0x8c, fPattern = 0xa4, fDstWhole = 0xb0, fPatternLeft = 0xb8,
    fDstBits = 0xbc, fSrcKeyMask = 0xc0, fDstMask = 0xc4, fRepeats = 0xc8, fPatternWord = 0xd0, fFlags = 0xe0,
    fBrush = 0xe4, fReadsDst = 0xe8, fHeldMaskAt = 0xec, fAlpha = 0xf0, fHeldMaskPos = 0xf4, fHeldSrcWord = 0xfc,
    fMatches = 0x100, fPatternPos = 0x104, fHeldSrc = 0x10c, fHeldMaskWord = 0x114, fStretch = 0x118,
    fHeldSrcPos = 0x11c, fPatternStart = 0x124, fFull = 0x130, fLastIndex = 0x164, fSrcFirst = 0x17c,
    fSrcNext = 0x184, fSrc24 = 0x18c, fSrcMask = 0x190, fSrcStep = 0x194, fSrcFlip = 0x19c, fDstFirst = 0x1bc,
    fDstSkip = 0x1c4, fDstNext = 0x1c8, fDstFlip = 0x1dc, fOldBits = 0x1e8, fMaskFirst = 0x20c, fMaskNext = 0x214,
    fMaskStep = 0x224, fMaskFlip = 0x22c, fPatternFirst = 0x24c, fPatternNext = 0x254, fPatternStep = 0x264,
    fPatternFlip = 0x26c, fPatternWidth = 0x284,
};
// And in the blit's parameters, which lr points to.
constexpr uint32_t pMasked = 0x0c, pTable = 0x3c, pConvert = 0x40, pAlpha = 0x4e, pFormat = 0x4f, pBytes = 0x50;

struct Page {
    uint32_t va = 1;
    uint8_t info = 0;
    bool uncached = false;
    uint8_t *host = nullptr;
};

}  // namespace

struct BlitHle {
    uint32_t code[kWords];
    bool known = false;
    uint32_t costKey = 0;
    // Clocks of the instructions before each word, for each value of the flags.
    uint16_t clocks[16][kWords + 1];
    // A raster operation's clocks from its choice to its end, and 0 for one the loop calls a function for.
    uint16_t rop[256];
    BlitHleStats stats;
};

namespace {

void setCosts(ArmCpu *cpu, BlitHle &b) {
    const bool on = cpu->ic->costOn;
    const uint32_t key = (uint32_t(on) << 8 | cpu->costCore) + 1;
    if (b.costKey == key) return;
    b.costKey = key;
    const cost::Core core = cost::Core(cpu->costCore);
    const auto cost = [&](uint32_t word, bool pass) {
        return !on ? 1 : pass ? cost::armCost(word, core) : cost::conditionFailedCost(core);
    };
    for (unsigned f = 0; f < 16; ++f) {
        b.clocks[f][0] = 0;
        for (uint32_t i = 0; i < kWords; ++i)
            b.clocks[f][i + 1] = uint16_t(b.clocks[f][i] + cost(b.code[i], passes(b.code[i], f)));
    }
    constexpr uint32_t choice = (0xa20 - 0x668) / 4, calls = (0xb68 - 0x668) / 4, end = (0xbb0 - 0x668) / 4;
    for (uint32_t r = 0; r < 256; ++r) {
        uint32_t at = choice, sum = 0;
        unsigned flags = 0;
        while (at != end && at != calls) {
            const uint32_t w = b.code[at];
            const bool pass = passes(w, flags);
            sum += cost(w, pass);
            if ((w & 0x0fff0000) == 0x03560000) flags = compare(r, w & 0xff);
            const bool branch = (w & 0x0f000000) == 0x0a000000;
            at = branch && pass ? at + 2 + uint32_t(int32_t(w << 8) >> 8) : at + 1;
        }
        b.rop[r] = at == calls ? 0 : uint16_t(sum);
    }
}

// Raster operations the loop has code of its own for: s the source, d the destination, p the brush.
uint32_t combine(uint8_t rop, uint32_t s, uint32_t d, uint32_t p) {
    switch (rop) {
        case 0x00: return 0;
        case 0x11: return ~(d | s);
        case 0x22: return ~s & d;
        case 0x33: return ~s;
        case 0x44: return s & ~d;
        case 0x55: return ~d;
        case 0x5a: return d ^ p;
        case 0x66: return d ^ s;
        case 0x88: return d & s;
        case 0xac: return ((d ^ s) & p) ^ s;
        case 0xb8: return (p & ~s) | (d & s);
        case 0xbb: return ~s | d;
        case 0xc0: return p & s;
        case 0xe2: return (d & ~s) | (p & s);
        case 0xee: return d | s;
        case 0xf0: return p;
        case 0xfb: return ~s | d | p;
        case 0xff: return ~0u;
        default: return s;  // 0xaa, 0xcc
    }
}

// One call's work on a row.
struct Row {
    ArmCpu *cpu;
    BlitHle &b;
    uint32_t r[16], f[kFrameWords], was[kFrameWords];
    uint32_t sp, table = 0;
    uint8_t *frame[2] = {}, *code[2] = {};
    uint32_t frameSize[2] = {};
    uint32_t &acc;
    Page reads[8], writes[4];
    bool charges;
    uint32_t lastPage = ~0u;  // the last page copyRow stored to
    uint32_t loaded = 0;      // the frame's cache lines, a bit each
    uint64_t stored = 0;      // and their halves, which are written back on their own
    uint32_t again = 0;       // clocks of this pixel's uncached loads, which the guest pays if it draws the pixel
    bool evicts = false;      // a line fill went to a cache set that holds one of the frame's lines
    // The frame's changes in the pixel under way, to take back if it can't be finished.
    struct { uint16_t at; uint32_t was; } undo[48];
    unsigned undone = 0;

    Row(ArmCpu *cpu, uint32_t &acc) : cpu(cpu), b(*cpu->blit), acc(acc), charges(cpu->costMemory) {}

    uint32_t clocks(uint32_t from, uint32_t to, unsigned flags = 0) const {
        // from and to are the low bits of the addresses in the driver, with the row's start at 0x668.
        return b.clocks[flags][(to - 0x668) / 4] - b.clocks[flags][(from - 0x668) / 4];
    }

    // A page of RAM the guest can read now, or null. Nothing else is touched.
    uint8_t *ramAt(uint32_t va, bool write) {
        const MMUTranslateResult t =
            mmuTranslateInspectAccess(cpu->memorySystem.mmu, cpuPrvXscaleMva(cpu, va), cpu->privileged, write);
        if (!MMU_TRANSLATE_RESULT_OK(t)) return nullptr;
        const uint32_t pa = MMU_TRANSLATE_RESULT_PA(t) & ~0xfffu;
        const ArmMemRegion &ram = cpu->mem->regions[REGION_RAM];
        if (!ram.ub || pa < ram.pa || uint64_t(pa) + 0x1000 > ram.ub) return nullptr;
        const ArmRam *memory = static_cast<const ArmRam *>(ram.uD);
        return memory->buf.buffer + (pa - memory->adr);
    }

    // An access that only gets the page into the host TLB. It charges nothing, as the pixel's own access follows.
    template <typename F>
    bool probe(F access) {
        const bool cost = cpu->costMemory;
        cpu->costMemory = false;
        const bool ok = access();
        cpu->costMemory = cost;
        return ok;
    }

    Page pageAt(uint32_t va, uint8_t *host, bool write) const {
        const uint8_t info = cpu->hostTlbInfo[write][(va >> 12) & (HOST_TLB_SIZE - 1)];
        const cost::Policy p = cost::policyOf(cost::Core(cpu->costCore), true, cpu->memorySystem.mmu->dcOn, info & 1,
                                              info & 2, info & 4);
        return {va & ~0xfffu, info, !cost::policyCached(p), host};
    }

    const Page *readPage(uint32_t va) {
        Page &p = reads[(va >> 12) & 7];
        if (p.va == (va & ~0xfffu)) return &p;
        uint8_t *host = cpuJitReadPage(cpu, va);
        if (!host) {
            if (!ramAt(va, false)) return nullptr;
            uint32_t v;
            uint_fast8_t fsr;
            if (!probe([&] { return cpuJitRead(cpu, va & ~3u, 4, &v, &fsr); }) || !(host = cpuJitReadPage(cpu, va)))
                return nullptr;
        }
        p = pageAt(va, host, false);
        return &p;
    }

    const Page *writePage(uint32_t va) {
        Page &p = writes[(va >> 12) & 3];
        if (p.va == (va & ~0xfffu)) return &p;
        uint8_t *host = cpuJitWritePage(cpu, va);
        if (!host) {
            const uint8_t *now = ramAt(va, true);
            if (!now) return nullptr;
            uint32_t v;
            std::memcpy(&v, now + (va & 0xffc), 4);
            uint_fast8_t fsr;
            if (!probe([&] { return cpuJitWrite(cpu, va & ~3u, 4, &v, &fsr); }) || !(host = cpuJitWritePage(cpu, va)))
                return nullptr;
        }
        p = pageAt(va, host, true);
        return &p;
    }

    void charge(uint32_t va, const Page &p, bool write) {
        if (!charges) return;
        const uint32_t mva = cpuPrvXscaleMva(cpu, va);
        // A load of a line the hint has, or a store to a half it has as dirty, is free, as in generated code.
        if (cpu->costJitHint && !cpu->costLite && !cpu->lateOn &&
            (write ? cpu->jitHint.store[(mva >> 4) & 2047] == (mva & ~15u)
                   : cpu->jitHint.load[(mva >> 5) & 1023] == (mva & ~31u)))
            return;
        const uint32_t before = cpu->jitHint.pending;
        cpuPrvCostAccess(cpu, mva, p.info, write);
        const uint32_t paid = cpu->jitHint.pending - before;
        if (!paid) return;
        if (p.uncached && !write) again += paid;
        const uint32_t sets = (1u << cost::cacheGeometry(cost::Core(cpu->costCore)).setBits) - 1;
        evicts |= (((va >> 5) - (sp >> 5)) & sets) <= sizeof f / 32 || !(((va ^ (r[14] + pTable)) >> 5) & sets);
    }

    // The guest draws the pixel under way. Lines it filled stay in the cache and paid for.
    void leave() {
        cpu->jitHint.pending -= again;
        again = 0;
    }

    // Notes the frame's cache lines this row's pixels load from and store to.
    void noteLines() {
        const auto loads = [this](std::initializer_list<uint32_t> list) {
            for (uint32_t o : list) loaded |= 1u << (((sp & 31) + o) / 32);
        };
        const auto stores = [&](std::initializer_list<uint32_t> list) {
            loads(list);
            for (uint32_t o : list) stored |= uint64_t(1) << (((sp & 31) + o) / 16);
        };
        loads({fFull, fDstWhole, fDstStep, fDstPos, fWidth, fParms, fOld, fSrc, fMaskAt, fSrcPos, fDstMask});
        stores({fDst, fIndex});
        if (r[6]) {
            loads({fSrc24, fSrcStep, fSrcMask, fSrcKeyMask});
            stores({fPixel, fSrcBits, fSrc});
            if (!at(fSrc24)) {
                loads({fSrcFirst, fSrcNext, fSrcFlip});
                stores({fSrcWord, fSrcPos});
            }
        }
        if (!at(fDstWhole)) {
            loads({fDstFirst, fDstNext, fDstFlip});
            stores({fDstWord, fDstPos});
        }
        if (!at(fFull)) return;
        loads({fPattern, fBrush, fMaskPos, fStretch, fReadsDst, fRop, fAlpha, fFlags});
        stores({fPixel});
        if (at(fPattern)) {
            loads({fPatternFirst, fPatternNext, fPatternStep, fPatternFlip});
            stores({fPatternLeft, fPatternPos, fBrush});
        }
        if (r[11]) {
            loads({fMaskFirst, fMaskNext, fMaskFlip, fRopSet, fRopClear, fMaskWord});
            stores({fRop, fMaskPos});
        }
        if (at(fStretch)) {
            loads({fRepeats, fErrorUp, fErrorDown});
            stores({fError, fMaskWord, fMaskPos, fMaskAt, fSrcWord, fSrcPos});
            if (at(fRepeats)) stores({fHeldMaskAt, fHeldMaskPos, fHeldSrcWord, fHeldSrc, fHeldMaskWord, fHeldSrcPos});
            else loads({fLastIndex, fDstBits});
        }
        if (at(fReadsDst)) stores({fOldBits, fOld});
        if (at(fAlpha)) {
            loads({0x64, 0x6c, 0x74, 0x90, 0x94, 0x9c, 0xa8, 0xac, fDstBits, fMatches});
            stores({0x12c});
        }
    }

    // Charges for the lines of the frame and the parameters every pixel goes to.
    void chargeFrame() {
        if (!charges) return;
        for (uint32_t i = 0, va = sp & ~31u; i <= sizeof f / 32; ++i, va += 32) {
            if (!(loaded >> i & 1)) continue;
            const Page &p = *readPage(va);
            charge(va, p, false);
            if (stored >> 2 * i & 1) charge(va, p, true);
            if (stored >> 2 * i & 2) charge(va + 16, p, true);
        }
        if (r[6]) charge(r[14] + pTable, *readPage(r[14] + pTable), false);
        again = 0;
        evicts = false;
    }

    // Whether a page's bytes are in the frame, by any address: what's there now is in f.
    bool inFrame(const Page &p, uint32_t va, unsigned size) const {
        for (unsigned i = 0; i < 2; ++i) {
            if (!frame[i] || p.host != frame[i]) continue;
            const uint32_t from = i ? 0 : sp & 0xfff, at = va & 0xfff;
            if (at < from + frameSize[i] && at + size > from) return true;
        }
        return false;
    }

    template <typename T>
    bool load(uint32_t va, uint32_t &v) {
        if (va & (sizeof(T) - 1)) return false;
        const Page *p = readPage(va);
        if (!p || inFrame(*p, va, sizeof(T))) return false;
        T raw;
        std::memcpy(&raw, p->host + (va & 0xfff), sizeof raw);
        charge(va, *p, false);
        v = raw;
        return true;
    }

    bool loadBytes(uint32_t va, unsigned count, uint32_t &v) {
        v = 0;
        for (unsigned i = 0; i < count; ++i) {
            uint32_t byte;
            if (!load<uint8_t>(va + i, byte)) return false;
            v |= byte << (8 * i);
        }
        return true;
    }

    // Whether a word can be loaded.
    bool readable(uint32_t va) {
        const Page *p = va & 3 ? nullptr : readPage(va);
        return p && !inFrame(*p, va, 4);
    }

    // Where a store can go: not to the loop's own frame, parameters or code.
    const Page *storeTo(uint32_t va, unsigned size) {
        if ((va & (size - 1)) || !size) return nullptr;
        const Page *p = writePage(va);
        if (!p || p->host == frame[0] || p->host == frame[1] || p->host == code[0] || p->host == code[1]) return nullptr;
        for (uint32_t at : {r[14], r[14] + pBytes - 1, table}) {
            const Page *q = at ? readPage(at) : nullptr;
            if (q && q->host == p->host) return nullptr;
        }
        return p;
    }

    uint32_t at(Frame o) const { return f[o / 4]; }
    uint32_t byteAt(Frame o) const { return f[o / 4] & 0xff; }
    void set(Frame o, uint32_t v) {
        undo[undone++] = {uint16_t(o / 4), f[o / 4]};
        f[o / 4] = v;
    }

    bool open(bool first);
    void close();
    bool pixel(uint32_t &spent);
    bool plainCopy() const;
    uint32_t copyRow(uint32_t cycles);
    bool blend(uint32_t &spent, uint32_t &r4, uint32_t r7);
};

// Reads the frame and checks what holds for the whole row.
bool Row::open(bool first) {
    std::memcpy(r, cpu->regs, sizeof r);
    sp = r[13];
    const uint32_t start = r[REG_NO_PC] - (first ? 0 : kHead);
    if ((sp & 3) || sp + sizeof f < sp || (r[14] & 3) || r[14] - sp + pBytes < sizeof f + pBytes)
        return false;
    // The loop's code as it is now.
    for (uint32_t done = 0, i = 0; done < sizeof b.code; ++i) {
        const uint32_t va = start + done, n = std::min<uint32_t>(sizeof b.code - done, 0x1000 - (va & 0xfff));
        if (i == 2 || !(code[i] = ramAt(va, false)) ||
            std::memcmp(code[i] + (va & 0xfff), reinterpret_cast<const uint8_t *>(b.code) + done, n))
            return false;
        done += n;
    }
    for (uint32_t done = 0, i = 0; done < sizeof f; ++i) {
        const uint32_t va = sp + done, n = std::min<uint32_t>(sizeof f - done, 0x1000 - (va & 0xfff));
        const Page *p = readPage(va);
        if (!p || !writePage(va)) return false;
        frame[i] = p->host;
        frameSize[i] = n;
        std::memcpy(reinterpret_cast<uint8_t *>(f) + done, p->host + (va & 0xfff), n);
        done += n;
    }
    std::memcpy(was, f, sizeof f);
    if (r[14] != at(fParms)) return false;
    const Page *parms = readPage(r[14]), *parmsEnd = readPage(r[14] + pBytes - 1);
    if (!parms || !parmsEnd) return false;
    uint32_t convert;
    if (!load<uint32_t>(r[14] + pTable, table) || !load<uint32_t>(r[14] + pConvert, convert)) return false;
    // A colour conversion function, or a brush or mask match against a palette.
    if ((convert && r[6]) || (at(fFull) && at(fAlpha) && at(fMatches))) return false;
    if (first && int32_t(r[2]) <= 0) return false;
    if (charges) noteLines();
    return true;
}

// Writes back what changed.
void Row::close() {
    for (uint32_t i = 0; i < kFrameWords; ++i) {
        if (f[i] == was[i]) continue;
        const uint32_t va = sp + 4 * i;
        std::memcpy(writePage(va)->host + (va & 0xfff), &f[i], 4);
    }
    std::memcpy(cpu->regs, r, sizeof r);
}

// The alpha blend, from 0x7bbc to 0x7fc8.
bool Row::blend(uint32_t &spent, uint32_t &r4, uint32_t r7) {
    uint32_t constant, format;
    if (!load<uint8_t>(r[14] + pAlpha, constant) || !load<uint8_t>(r[14] + pFormat, format)) return false;
    set(Frame(0x12c), 0);
    const uint32_t maskR = f[0x94 / 4], maskG = f[0x6c / 4], maskB = f[0x74 / 4], maskA = f[0x64 / 4];
    const uint32_t shiftR = f[0x90 / 4], shiftG = f[0x9c / 4], shiftB = f[0xa8 / 4], shiftA = f[0xac / 4];
    const uint32_t sr = lsr(r4 & maskR, shiftR), sg = lsr(r4 & maskG, shiftG), sb = lsr(r4 & maskB, shiftB);
    uint32_t sa = lsr(r4 & maskA, shiftA);
    const uint32_t dr = lsr(r7 & maskR, shiftR), dg = lsr(r7 & maskG, shiftG), db = lsr(r7 & maskB, shiftB);
    const uint32_t da = lsr(r7 & maskA, shiftA);
    spent += clocks(0xbbc, 0xbe0, Z) + clocks(0xc0c, 0xc80, zero(format));
    constexpr uint32_t low = 0x00ff00ff, high = 0xffff0000;
    // Each half of two 8.8 products divided by 255 and rounded, as the loop does it.
    const auto divided = [](uint32_t v) {
        const uint32_t w = v + 0x800080;
        return low & ((low & (w >> 8)) + w) >> 8;
    };
    const auto clamp = [](uint32_t v, uint32_t top, uint32_t bottom) {
        if ((v & high) > top) v = (v & 0xffff) | top;
        if ((v & 0xffff) > bottom) v = (v & 0xff0000) | bottom;
        return v;
    };
    uint32_t out;
    bool mix = !format;
    if (format) {
        const uint32_t alpha = lsr(at(fSrcBits) & f[0xf8 / 4], f[0xd8 / 4]);
        sa = alpha;
        spent += clocks(0xc80, 0xca4, zero(alpha));
        if (!alpha) {
            out = db | (dg | (dr | da << 8) << 8) << 8;
        } else {
            spent += clocks(0xca4, 0xcac, compare(alpha, 0xff));
            if (alpha == 0xff) {
                spent += clocks(0xcac, 0xcb4, compare(constant, 0xff));
                if (constant != 0xff) {
                    mix = true;
                } else {
                    spent += clocks(0xcb4, 0xcc8);
                    out = sb | (sg | (sr | 0xffffff00) << 8) << 8;
                }
            } else {
                spent += clocks(0xcc8, 0xcd0, compare(constant, 0xff));
                uint32_t ag, rb;
                if (constant == 0xff) {
                    spent += clocks(0xddc, 0xe98);
                    const uint32_t left = 0xff - alpha;
                    ag = clamp(divided((dg | da << 16) * left) + (sg | alpha << 16), f[0x15c / 4], f[0x14c / 4]);
                    rb = clamp(divided((db | dr << 16) * left) + (sb | sr << 16), f[0x16c / 4], f[0x168 / 4]);
                } else {
                    spent += clocks(0xcd0, 0xddc);
                    // The source scaled by the constant first; its scaled alpha is in the top byte of agScaled.
                    const uint32_t x = (sg | alpha << 16) * constant + 0x800080;
                    const uint32_t y = (sb | sr << 16) * constant + 0x800080;
                    const uint32_t rbSum = (low & (y >> 8)) + y;
                    const uint32_t e = ((0xffff00ffu & (x >> 8)) + x) ^ rbSum >> 8;
                    const uint32_t scaled = (e & low) ^ ((low & (x >> 8)) + x);
                    const uint32_t left = (0xff - (scaled >> 24)) & 0xff;
                    ag = clamp(divided((dg | da << 16) * left) + (low & (scaled >> 8)), f[0x150 / 4], f[0x158 / 4]);
                    rb = clamp(divided((db | dr << 16) * left) + (scaled & low), f[0x154 / 4], f[0x160 / 4]);
                }
                out = rb | ag << 8;
            }
        }
    }
    if (mix) {
        spent += clocks(0xe98, 0xf00);
        const uint32_t drb = db | dr << 16, srb = sb | sr << 16, dag = dg | da << 16, sag = sg | sa << 16;
        const uint32_t y = (srb - drb) * constant + drb * 255 + 0x800080;
        const uint32_t x = (sag - dag) * constant + dag * 255 + 0x800080;
        const uint32_t rbSum = (low & (y >> 8)) + y;
        const uint32_t e = ((0xffff00ffu & (x >> 8)) + x) ^ rbSum >> 8;
        out = (e & low) ^ ((low & (x >> 8)) + x);
    }
    r4 = (maskG & lsl((out >> 8) & 0xff, shiftG)) | (maskR & lsl((out >> 16) & 0xff, shiftR)) |
         (maskB & lsl(out & 0xff, shiftB)) | (maskA & lsl(out >> 24, shiftA));
    spent += clocks(0xf00, 0xf60, Z) + clocks(0xfb8, 0xfc8);
    r[8] = at(fDstBits);
    r[9] = at(fError);
    r[10] = sg;
    return true;
}

// Any pixel, in the order the guest's code goes. False with nothing changed but r and f, which the caller puts back.
bool Row::pixel(uint32_t &spent) {
    undone = 0;
    again = 0;
    const uint32_t owed = cpu->jitHint.pending;
    uint32_t s = r[4], src = r[6], pos = r[1], mask = r[11], error = r[9], dst = r[5], old = r[7];
    spent += clocks(0x670, 0x678, zero(src));
    if (src) {
        uint32_t v;
        spent += clocks(0x678, 0x6a0, zero(at(fSrc24)));
        if (at(fSrc24)) {
            if (!loadBytes(src, 3, v)) return false;
            src += at(fSrcStep);
            set(fSrc, src);
        } else {
            const bool next = !(pos & 0xff00);
            if (next) {
                src += at(fSrcStep);
                if (!load<uint32_t>(src, v)) return false;
                pos = at(fSrcFirst);
                set(fSrcWord, v);
                set(fSrc, src);
            }
            v = lsr(at(fSrcWord), byteAt(fSrcFlip) ^ pos >> 16);
            pos += at(fSrcNext);
            set(fSrcPos, pos);
            spent += clocks(0x6a0, 0x6d4, next ? Z : 0);
        }
        s = v & at(fSrcMask);
        set(fSrcBits, s & at(fSrcKeyMask));
        if (table && !load<uint32_t>(table + 4 * s, s)) return false;
        spent += clocks(0x6d4, 0x700, zero(table)) + clocks(0x700, 0x708, Z);
        set(fPixel, s);
    }
    spent += clocks(0x724, 0x730, zero(at(fFull)));
    bool stores = true;
    if (!at(fFull)) {
        spent += clocks(0x80ac - 0x7000, 0x80b0 - 0x7000);
    } else {
        // The brush.
        uint32_t brush;
        const uint32_t pattern = at(fPattern);
        spent += clocks(0x730, 0x73c, zero(pattern));
        if (pattern) {
            const uint32_t left = at(fPatternLeft);
            uint32_t place = at(fPatternPos), v;
            spent += clocks(0x73c, 0x76c, zero(left));
            if (!left) {
                const uint32_t start = at(fPatternStart);
                if (!load<uint32_t>(start, v)) return false;
                set(fPattern, start);
                set(fPatternWord, v);
                set(fPatternLeft, at(fPatternWidth) - 1);
            } else {
                set(fPatternLeft, left - 1);
                spent += clocks(0x76c, 0x778, zero(place & 0xff00));
                if (!(place & 0xff00)) {
                    const uint32_t next = pattern + at(fPatternStep);
                    if (!load<uint32_t>(next, v)) return false;
                    set(fPatternWord, v);
                    set(fPattern, next);
                    spent += clocks(0x778, 0x788);
                }
            }
            if (!left || !(place & 0xff00)) {
                place = at(fPatternFirst);
                spent += clocks(0x788, 0x78c);
            }
            brush = lsr(at(fPatternWord), byteAt(fPatternFlip) ^ place >> 16);
            set(fBrush, brush);
            set(fPatternPos, place + at(fPatternNext));
            spent += clocks(0x78c, 0x7b0);
        } else {
            brush = at(fBrush);
            spent += clocks(0x7b0, 0x7b4);
        }
        r[10] = brush;
        // The mask picks the raster operation.
        uint32_t maskPos = at(fMaskPos);
        spent += clocks(0x7b4, 0x7c0, zero(mask));
        if (mask) {
            const bool next = !(maskPos & 0xff00);
            spent += clocks(0x7c0, 0x7c8, next ? Z : 0);
            if (next) {
                uint32_t v;
                mask += at(fMaskStep);
                if (!loadBytes(mask, 4, v)) return false;
                maskPos = at(fMaskFirst);
                set(fMaskWord, v);
                set(fMaskAt, mask);
                spent += clocks(0x7c8, 0x7f8);
            } else {
                spent += clocks(0x7f8, 0x7fc);
            }
            const uint32_t bit = at(fMaskWord) & lsl(1, byteAt(fMaskFlip) ^ maskPos >> 16);
            set(fRop, (at(fRop) & ~0xffu) | (bit ? byteAt(fRopSet) : byteAt(fRopClear)));
            maskPos += at(fMaskNext);
            set(fMaskPos, maskPos);
            spent += clocks(0x7fc, 0x82c, zero(bit));
        } else {
            spent += clocks(0x82c, 0x830);
        }
        // Stretching and shrinking: the source stays put or skips by an error term.
        spent += clocks(0x830, 0x83c, zero(at(fStretch)));
        if (at(fStretch)) {
            const unsigned sign = int32_t(error) < 0 ? N : 0;
            spent += clocks(0x83c, 0x848, zero(at(fRepeats)));
            if (at(fRepeats)) {
                spent += clocks(0x848, 0x850, sign);
                if (sign) {
                    error += at(fErrorDown);
                    set(fSrc, at(fHeldSrc));
                    set(fSrcWord, at(fHeldSrcWord));
                    set(fMaskAt, at(fHeldMaskAt));
                    set(fMaskWord, at(fHeldMaskWord));
                    set(fMaskPos, at(fHeldMaskPos));
                    set(fSrcPos, at(fHeldSrcPos));
                    spent += clocks(0x850, 0x88c);
                } else {
                    error += at(fErrorUp);
                    set(fHeldMaskPos, maskPos);
                    set(fHeldMaskAt, mask);
                    set(fHeldMaskWord, at(fMaskWord));
                    set(fHeldSrcPos, at(fSrcPos));
                    set(fHeldSrc, src);
                    set(fHeldSrcWord, at(fSrcWord));
                    spent += clocks(0x88c, 0x8b8);
                }
            } else {
                spent += clocks(0x8b8, 0x8c0, sign);
                if (sign) {
                    uint32_t masked;
                    if (!load<uint32_t>(r[14] + pMasked, masked)) return false;
                    spent += clocks(0x8c0, 0x8d8);
                    uint32_t place = at(fSrcPos), word = at(fSrcWord), maskWord = at(fMaskWord);
                    const uint32_t step = at(fSrcStep);
                    do {
                        // A long skip goes to the guest, which an interrupt can come into.
                        if (spent + cpu->jitHint.pending - owed > 1500) return false;
                        spent += clocks(0x8d8, 0x8e4, zero(at(fSrc24)));
                        if (at(fSrc24)) {
                            src += step;
                        } else {
                            const bool next = !(place & 0xff00);
                            spent += clocks(0x8e4, 0x8ec, next ? Z : 0);
                            if (next) {
                                const bool last = at(fIndex) == at(fLastIndex);
                                src += step;
                                place = at(fSrcFirst);
                                if (!last && !load<uint32_t>(src, word)) return false;
                                spent += clocks(0x8ec, 0x904, last ? Z : 0);
                            }
                            place += at(fSrcNext);
                            spent += clocks(0x904, 0x908);
                        }
                        spent += clocks(0x908, 0x910, zero(masked));
                        if (masked) {
                            const bool next = !(maskPos & 0xff00);
                            spent += clocks(0x910, 0x918, next ? Z : 0);
                            if (next) {
                                mask += at(fMaskStep);
                                if (!loadBytes(mask, 4, maskWord)) return false;
                                maskPos = at(fMaskFirst);
                                spent += clocks(0x918, 0x940);
                            }
                            maskPos += at(fMaskNext);
                            spent += clocks(0x940, 0x948);
                        }
                        error += at(fErrorDown);
                        spent += clocks(0x948, 0x954, int32_t(error) < 0 ? N : 0);
                    } while (int32_t(error) < 0);
                    set(fSrcWord, word);
                    set(fMaskWord, maskWord);
                    set(fSrcPos, place);
                    set(fSrc, src);
                    set(fMaskPos, maskPos);
                    set(fMaskAt, mask);
                    s = at(fPixel);
                    dst = at(fDst);
                    r[8] = at(fDstBits);
                    r[10] = brush = at(fBrush);
                    old = at(fOld);
                    spent += clocks(0x954, 0x97c);
                }
                error += at(fErrorUp);
                spent += clocks(0x97c, 0x984);
            }
            set(fError, error);
            spent += clocks(0x984, 0x988);
        }
        // What the destination holds.
        spent += clocks(0x988, 0x994, zero(at(fReadsDst)));
        if (at(fReadsDst)) {
            spent += clocks(0x994, 0x9a0, zero(at(fDstWhole)));
            const uint32_t bits = r[8];
            uint32_t v = 0;
            if (!at(fDstWhole)) {
                old = lsr(at(fDstWord), byteAt(fDstFlip) ^ at(fDstPos) >> 16);
                set(fOldBits, old);
                set(fOld, old);
                spent += clocks(0xa04, 0xa20);
            } else {
                spent += clocks(0x9a0, 0x9a8, compare(bits, 8));
                if (bits != 8) spent += clocks(0x9a8, 0x9b0, compare(bits, 16));
                if (bits != 8 && bits != 16) spent += clocks(0x9b0, 0x9b8, compare(bits, 24));
                if (bits != 8 && bits != 16 && bits != 24) spent += clocks(0x9b8, 0x9c0, compare(bits, 32));
                if (bits == 8) {
                    if (!load<uint8_t>(dst, v)) return false;
                    old = (at(fOldBits) & ~0xffu) | v;
                    spent += clocks(0x9f4, 0xa04) + clocks(0xa1c, 0xa20);
                } else if (bits == 16) {
                    if (!load<uint16_t>(dst, v)) return false;
                    old = (at(fOldBits) & ~0xffffu) | v;
                    r[12] = sp + 0x100;
                    spent += clocks(0x9e0, 0x9f4) + clocks(0xa1c, 0xa20);
                } else if (bits == 24) {
                    if (!loadBytes(dst, 3, v)) return false;
                    old = v;
                    spent += clocks(0x9c8, 0x9e0) + clocks(0xa18, 0xa20);
                } else if (bits == 32) {
                    if (!load<uint32_t>(dst, v)) return false;
                    old = v;
                    spent += clocks(0x9c0, 0x9c8) + clocks(0xa18, 0xa20);
                }
                if (bits == 8 || bits == 16 || bits == 24 || bits == 32) {
                    set(fOldBits, old);
                    set(fOld, old);
                }
            }
        }
        const uint8_t rop = uint8_t(at(fRop));
        if (!b.rop[rop]) return false;
        spent += b.rop[rop];
        s = combine(rop, s, old, brush);
        spent += clocks(0xbb0, 0xbbc, zero(at(fAlpha)));
        if (at(fAlpha)) {
            set(fPixel, 0);
            if (!blend(spent, s, old)) return false;
            error = r[9];
            dst = at(fDst);
        }
        s &= at(fDstMask);
        set(fPixel, s);
        spent += clocks(0xfc8, 0xfdc, compare(rop, 0xaa));
        stores = rop != 0xaa;
        if (stores) {
            const bool keyed = at(fFlags) & 4;
            spent += clocks(0xfdc, 0xfe8, keyed ? 0 : Z);
            if (keyed) {
                stores = at(fSrcBits) != at(fKey);
                spent += clocks(0xfe8, 0xff8, compare(at(fSrcBits), at(fKey)));
            }
        }
    }
    // The store, or the step over a pixel that stays.
    const uint32_t step = at(fDstStep);
    const auto put = [&](const Page *p, uint32_t va, const void *v, unsigned size) {
        std::memcpy(p->host + (va & 0xfff), v, size);
        charge(va, *p, true);
    };
    uint32_t place = at(fDstPos);
    bool whole = at(fDstWhole), joins = true;
    if (stores) {
        spent += clocks(0x80b0 - 0x7000, 0x80bc - 0x7000, zero(whole));
        if (whole) {
            const uint32_t bits = r[8];
            spent += clocks(0x10bc, 0x10c4, compare(bits, 8));
            if (bits != 8) spent += clocks(0x10c4, 0x10cc, compare(bits, 16));
            if (bits != 8 && bits != 16) spent += clocks(0x10cc, 0x10d4, compare(bits, 24));
            if (bits != 8 && bits != 16 && bits != 24) spent += clocks(0x10d4, 0x10dc, compare(bits, 32));
            if (bits == 8 || bits == 16 || bits == 32) {
                const Page *p = storeTo(dst, bits / 8);
                if (!p) return false;
                put(p, dst, &s, bits / 8);
                spent += bits == 8 ? clocks(0x1104, 0x1108) : bits == 16 ? clocks(0x10fc, 0x1104) : clocks(0x10dc, 0x10e4);
            } else if (bits == 24) {
                const Page *p[3];
                for (unsigned i = 0; i < 3; ++i)
                    if (!(p[i] = storeTo(dst + i, 1))) return false;
                for (unsigned i = 0; i < 3; ++i) {
                    const uint8_t byte = uint8_t(s >> (8 * i));
                    put(p[i], dst + i, &byte, 1);
                }
                spent += clocks(0x10e4, 0x10fc);
            }
            dst += step;
            spent += clocks(0x1108, 0x111c);
        } else {
            const uint32_t by = byteAt(fDstFlip) ^ place >> 16;
            uint32_t word = (at(fDstWord) & ~lsl(at(fDstMask), by)) | lsl(s, by);
            place += at(fDstNext);
            const bool next = !(place & 0xff00);
            spent += clocks(0x111c, 0x1150, next ? Z : 0);
            r[10] = word;
            if (next) {
                const Page *p = storeTo(dst, 4);
                const bool last = at(fIndex) == f[0x10 / 4];
                if (!p || (!last && !readable(dst + step))) return false;
                put(p, dst, &word, 4);
                dst += step;
                place = at(fDstFirst);
                spent += clocks(0x1150, 0x1174, last ? Z : 0);
                if (!last) {
                    if (!load<uint32_t>(dst, word)) return false;
                    spent += clocks(0x1174, 0x1180);
                }
                joins = false;
            }
            set(fDstWord, word);
            set(fDstPos, place);
        }
    } else {
        spent += clocks(0xff8, 0x1008, zero(whole));
        if (whole) {
            dst += step;
            spent += clocks(0x1008, 0x1014);
        } else {
            place += at(fDstSkip);
            const bool next = !(place & 0xff00);
            spent += clocks(0x1070, 0x1084, next ? Z : 0);
            if (next) {
                const bool changed = place & 0xff;
                const uint32_t to = dst + step;
                uint32_t word = at(fDstWord);
                const Page *p = changed ? storeTo(dst, 4) : nullptr;
                if ((changed && !p) || !readable(to)) return false;
                if (changed) put(p, dst, &word, 4);
                if (!load<uint32_t>(to, word)) return false;
                dst = to;
                place = at(fDstFirst);
                set(fDstWord, word);
                r[10] = word;
                spent += clocks(0x1084, 0x10ac, zero(changed));
            }
            set(fDstPos, place);
        }
    }
    set(fDst, dst);
    const uint32_t index = at(fIndex) + 1, width = at(fWidth);
    set(fIndex, index);
    const unsigned flags = compare(index, width);
    spent += (joins ? clocks(0x1014, 0x1018) : 0) + clocks(0x1018, 0x1040, flags);
    r[0] = at(fDstPos);
    r[1] = at(fSrcPos);
    r[2] = width;
    r[3] = index;
    r[4] = s;
    r[5] = dst;
    r[6] = at(fSrc);
    r[7] = at(fOld);
    r[9] = error;
    r[11] = at(fMaskAt);
    r[14] = at(fParms);
    cpu->flags = uint32_t(flags) << 28;
    return true;
}

// The common case, a 16 bit destination with a plain copy, stretched or not: copyRow keeps what changes in locals.
bool Row::plainCopy() const {
    if (!r[6] || at(fSrc24) || r[8] != 16 || !at(fDstWhole) || r[1] != at(fSrcPos) || r[6] != at(fSrc) ||
        r[5] != at(fDst) || r[9] != at(fError) || r[14] != at(fParms) || r[11] != at(fMaskAt))
        return false;
    return !at(fFull) || (byteAt(fRop) == 0xcc && !at(fPattern) && !r[11] && !at(fReadsDst) && !at(fAlpha) &&
                          !(at(fFlags) & 4) && (!at(fStretch) || (at(fRepeats) && !at(fHeldMaskAt))));
}

// Pixels up to the row's end, the clocks' end or one it can't do. Returns how many.
uint32_t Row::copyRow(uint32_t cycles) {
    const bool full = at(fFull), stretch = full && at(fStretch);
    const uint32_t step = at(fSrcStep), first = at(fSrcFirst), nextPos = at(fSrcNext), flip = byteAt(fSrcFlip);
    const uint32_t srcMask = at(fSrcMask), keyMask = at(fSrcKeyMask), dstMask = full ? at(fDstMask) : ~0u;
    const uint32_t up = at(fErrorUp), down = at(fErrorDown), dstStep = at(fDstStep), width = at(fWidth);
    // Clocks by whether the source moves to a new word, then by the error term's sign, and for the last pixel.
    const uint32_t same = clocks(0x670, 0x678) + clocks(0x678, 0x6a0, Z) + clocks(0x6d4, 0x700, zero(table)) +
                          clocks(0x700, 0x708, Z) + clocks(0x724, 0x730, full ? 0 : Z) + clocks(0x10b0, 0x10bc) +
                          clocks(0x10bc, 0x10c4) + clocks(0x10c4, 0x10cc, Z) + clocks(0x10fc, 0x1104) +
                          clocks(0x1108, 0x111c) + clocks(0x1014, 0x1018) +
                          (!full ? clocks(0x10ac, 0x10b0)
                                 : clocks(0x730, 0x73c, Z) + clocks(0x7b0, 0x7b4) + clocks(0x7b4, 0x7c0, Z) +
                                       clocks(0x82c, 0x830) + clocks(0x830, 0x83c, stretch ? 0 : Z) +
                                       clocks(0x988, 0x994, Z) + b.rop[0xcc] + clocks(0xbb0, 0xbbc, Z) +
                                       clocks(0xfc8, 0xfdc, compare(0xcc, 0xaa)) + clocks(0xfdc, 0xfe8, Z));
    const uint32_t word[2] = {same + clocks(0x6a0, 0x6d4), same + clocks(0x6a0, 0x6d4, Z)};
    const uint32_t shared = stretch ? clocks(0x83c, 0x848) + clocks(0x984, 0x988) : 0;
    const uint32_t term[2] = {stretch ? shared + clocks(0x848, 0x850) + clocks(0x88c, 0x8b8) : 0,
                              stretch ? shared + clocks(0x848, 0x850, N) + clocks(0x850, 0x88c) : 0};
    const uint32_t round[2] = {clocks(0x1018, 0x1040, N), clocks(0x1018, 0x1040, Z | C)};

    uint32_t src = r[6], pos = r[1], bits = at(fSrcWord), dst = r[5], error = r[9], index = at(fIndex);
    uint32_t heldSrc = at(fHeldSrc), heldPos = at(fHeldSrcPos), heldBits = at(fHeldSrcWord);
    uint32_t s = r[4], key = at(fSrcBits), done = 0;
    const bool back = stretch && int32_t(error) < 0;
    if (int32_t(index + 1) < 0) return 0;
    for (; acc + cpu->jitHint.pending < cycles; ++done) {
        const bool next = !(pos & 0xff00);
        again = 0;
        uint32_t at = src, v = bits;
        if (next && !load<uint32_t>(at += step, v)) {
            leave();
            break;
        }
        uint32_t place = next ? first : pos;
        uint32_t pixel = lsr(v, flip ^ place >> 16) & srcMask;
        const uint32_t unkeyed = pixel & keyMask;
        if (table && !load<uint32_t>(table + 4 * pixel, pixel)) {
            leave();
            break;
        }
        const Page *p = writes[(dst >> 12) & 3].va == (dst & ~0xfffu) && !(dst & 1) && dst >> 12 == lastPage
                            ? &writes[(dst >> 12) & 3] : storeTo(dst, 2);
        if (!p) {
            leave();
            break;
        }
        lastPage = dst >> 12;
        s = pixel & dstMask;
        key = unkeyed;
        const uint16_t half = uint16_t(s);
        std::memcpy(p->host + (dst & 0xfff), &half, 2);
        charge(dst, *p, true);
        if (evicts) chargeFrame();
        src = at;
        bits = v;
        pos = place + nextPos;
        const bool stay = stretch && int32_t(error) < 0;
        if (stay) {
            src = heldSrc;
            bits = heldBits;
            pos = heldPos;
            error += down;
        } else if (stretch) {
            heldSrc = src;
            heldBits = bits;
            heldPos = pos;
            error += up;
        }
        dst += dstStep;
        ++index;
        const bool last = int32_t(index) >= int32_t(width);
        acc += word[next] + term[stay] + round[last];
        if (last || !src) {
            ++done;
            break;
        }
    }
    if (!done) return 0;
    if (stretch) {
        // With no mask its words only go back and forth, so the first pixel's move is all of them.
        if (back) {
            f[fMaskWord / 4] = at(fHeldMaskWord);
            f[fMaskPos / 4] = at(fHeldMaskPos);
            f[fMaskAt / 4] = 0;
        } else {
            f[fHeldMaskWord / 4] = at(fMaskWord);
            f[fHeldMaskPos / 4] = at(fMaskPos);
            f[fHeldMaskAt / 4] = 0;
        }
        f[fHeldSrc / 4] = heldSrc;
        f[fHeldSrcPos / 4] = heldPos;
        f[fHeldSrcWord / 4] = heldBits;
        f[fError / 4] = error;
    }
    f[fSrc / 4] = r[6] = src;
    f[fSrcPos / 4] = r[1] = pos;
    f[fSrcWord / 4] = bits;
    f[fSrcBits / 4] = key;
    f[fPixel / 4] = r[4] = s;
    f[fDst / 4] = r[5] = dst;
    f[fIndex / 4] = r[3] = index;
    r[0] = at(fDstPos);
    r[2] = width;
    r[7] = at(fOld);
    r[9] = error;
    if (full) r[10] = at(fBrush);
    cpu->flags = uint32_t(compare(index, width)) << 28;
    return done;
}

}  // namespace

BlitHle *blitCreate() { return new BlitHle; }
void blitDestroy(BlitHle *blit) { delete blit; }

void blitForget(ArmCpu *cpu) { cpu->blitHead = 0; }

bool blitRowAt(ArmCpu *cpu, uint32_t pc, uint32_t word) {
    if (word != kFirst || (pc & 3)) return false;
    uint32_t w;
    if (!cpuJitFetch(cpu, pc + 4, &w) || w != kSecond) return false;
    BlitHle &b = *cpu->blit;
    uint32_t code[kWords];
    uint64_t hash = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < kWords; ++i) {
        if (!cpuJitFetch(cpu, pc + 4 * i, &code[i])) return false;
        for (unsigned n = 0; n < 32; n += 8) hash = (hash ^ (code[i] >> n & 0xff)) * 0x100000001b3ull;
    }
    if (hash != kHash) return false;
    if (!b.known) std::memcpy(b.code, code, sizeof code);
    b.known = true;
    cpu->blitHead = pc + kHead;
    return true;
}

bool blitRun(ArmCpu *cpu, uint32_t &acc, uint32_t cycles) {
    BlitHle &b = *cpu->blit;
    if (!b.known || cpu->T || (cpu->waitingIrqs && !cpu->I) || (cpu->waitingFiqs && !cpu->F) || cpu->slowPath ||
        cpu->nativeCallDepth || cpu->modePace || cpu->debugStub || cpu->codeHookCount || !cpu->cyclesInProgress ||
        cpu->memorySystem.mmu->transTablPA == MMU_DISABLED_TTP || cpu->memorySystem.mmu->staleOn)
        return false;
    setCosts(cpu, b);
    const bool first = cpu->regs[REG_NO_PC] != cpu->blitHead;
    Row row(cpu, acc);
    if (!row.open(first)) {
        row.leave();
        ++b.stats.declined;
        return false;
    }
    const uint32_t from = acc, flags = cpu->flags;
    bool refused = false;
    if (first) {
        acc += row.clocks(0x668, 0x670, compare(row.r[2], 0));
        cpu->flags = uint32_t(compare(row.r[2], 0)) << 28;
    }
    // Before the pixels, so they stop when these clocks use up the call's.
    row.chargeFrame();
    uint32_t done = 0;
    if (row.plainCopy()) done = row.copyRow(cycles);
    const auto ended = [&] { return int32_t(row.f[fIndex / 4]) >= int32_t(row.f[fWidth / 4]); };
    b.stats.copied += done;
    while (!(done && ended()) && acc + cpu->jitHint.pending < cycles) {
        uint32_t held[16], spent = 0;
        std::memcpy(held, row.r, sizeof held);
        if (!row.pixel(spent)) {
            while (row.undone) {
                const auto &u = row.undo[--row.undone];
                row.f[u.at] = u.was;
            }
            std::memcpy(row.r, held, sizeof held);
            row.leave();
            ++b.stats.refused;
            refused = true;
            break;
        }
        acc += spent;
        if (row.evicts) row.chargeFrame();
        ++done;
    }
    // With no clocks left for a pixel the next call goes on from the head.
    if (!done && refused) {
        acc = from;
        cpu->flags = flags;
        return false;
    }
    row.r[REG_NO_PC] = cpu->blitHead + (done && ended() ? kRowEnd - kHead : 0);
    row.close();
    acc += cpu->jitHint.pending;
    cpu->jitHint.pending = 0;
    b.stats.rows += first;
    b.stats.pixels += done;
    b.stats.clocks += acc - from;
    b.stats.calls += done != 0;
    return true;
}

void cpuSetBlitHle(ArmCpu *cpu, bool on) {
    blitDestroy(cpu->blit);
    cpu->blit = on && cpuJitOn(cpu) && cpu->xscale ? blitCreate() : nullptr;
    cpu->blitHead = 0;
}

BlitHleStats cpuBlitHleStats(const ArmCpu *cpu) { return cpu->blit ? cpu->blit->stats : BlitHleStats{}; }

#else
BlitHle *blitCreate() { return nullptr; }
void blitDestroy(BlitHle *) {}
void blitForget(ArmCpu *) {}
void cpuSetBlitHle(ArmCpu *, bool) {}
BlitHleStats cpuBlitHleStats(const ArmCpu *) { return {}; }
#endif
