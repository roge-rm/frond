#ifndef _WINCE_LZX_HLE_H_
#define _WINCE_LZX_HLE_H_

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "wince_hle.h"

// Fast only: the hot loops of the rx5915's LZX decoder (cecompr.dll at 03de0000), which unpacks its ROM's files, run
// natively (Env::LzxHle in jit_dynarmic.cpp). Each loop is entered at its head and left at its head again, or just
// past it, after whole passes: every register, flag, stack word and table is what the guest's own code leaves there,
// and each pass is charged the instructions the guest's code runs for it. A pass whose ticks don't fit the run's
// budget, that touches a page without a direct host address or that finds bad data is left to the guest's code, and so
// is a loop whose tables or window lie over the decoder's own state or stack, which the loops here keep in registers.
// Matched by a hash of the decoder's code, so another build runs its own code.

namespace wincelzx {

using wincehle::Range;

// The decoder's constants and the code of the loops below, to the end of each function.
constexpr Range kRanges[] = {
    {0x03de1024, nullptr, 72, 0x715da63c3c0d5cc7ull},
    {0x03de1c20, nullptr, 84, 0xf674896ba0a313adull},
    {0x03de20dc, nullptr, 63, 0x96f0129d8e6d0306ull},
    {0x03de230c, nullptr, 808, 0xc0df974b12bdb3a5ull},
    {0x03de3088, nullptr, 463, 0x368782fb4bdcf4f9ull},
};
constexpr unsigned kRangeCount = sizeof kRanges / sizeof(Range);

enum Loop : uint8_t { none, aligned, alignedFirst, verbatim, verbatimFirst, callTranslate, countLengths, makeTable, readLengths };

struct Head {
    uint32_t pc, word;
    Loop loop;
};
constexpr Head kHeads[] = {
    {0x03de2f68, 0xe156000b, aligned},       {0x03de2c2c, 0xe1550003, alignedFirst},
    {0x03de2828, 0xe155000b, verbatim},      {0x03de2598, 0xe154000b, verbatimFirst},
    {0x03de1cb0, 0xe35300e8, callTranslate}, {0x03de3558, 0xe7d50002, countLengths},
    {0x03de36d8, 0xe59d3004, makeTable},     {0x03de3150, 0xe5911eb0, readLengths},
};

inline Loop loopAt(uint32_t pc) {
    if (pc - 0x03de1000u >= 0x3000u) return none;
    for (const Head &h : kHeads)
        if (h.pc == pc) return h.loop;
    return none;
}

// Instructions of a block loop's pass, by the part of the pass.
struct Costs {
    uint8_t main, mainRefill, literal, match, length, lengthRefill, slot, wide, wideRefill, three, align, alignRefill;
    uint8_t zero, narrow, narrowRefill, copy, byte, tail;
};
constexpr Costs kAligned = {9, 9, 5, 7, 17, 0, 4, 13, 9, 3, 24, 0, 4, 22, 0, 6, 6, 1};
constexpr Costs kAlignedFirst = {9, 9, 9, 10, 10, 9, 4, 13, 10, 3, 17, 9, 3, 15, 9, 4, 13, 3};
// The verbatim loops' slot 3 is zero, every wider one wide.
constexpr Costs kVerbatim = {16, 0, 6, 8, 17, 0, 2, 31, 0, 0, 0, 0, 2, 0, 0, 4, 8, 1};
constexpr Costs kVerbatimFirst = {16, 0, 10, 12, 17, 0, 2, 31, 0, 0, 0, 0, 1, 0, 0, 4, 18, 1};

constexpr uint32_t kN = 0x80000000u, kZ = 0x40000000u, kC = 0x20000000u, kV = 0x10000000u;
// NZCV of cmp a, b.
constexpr uint32_t compare(uint32_t a, uint32_t b) {
    const uint32_t d = a - b;
    return (d & kN) | (d ? 0 : kZ) | (a >= b ? kC : 0) | ((((a ^ b) & (a ^ d)) >> 31) << 28);
}

// Host is the JIT's side: const uint8_t *read(va) and uint8_t *write(va), the byte's host address up to the end of its
// 4 KB page, or null where the guest's own access has to run, and uint32_t mva(va), the address with the process's slot.
template <class Host>
class Decoder {
   public:
    // r: the 16 registers, left: the instructions that fit. ran and nzcv are what a true result leaves.
    Decoder(Host &host, uint32_t *r, uint64_t left, uint32_t nzcv) : nzcv(nzcv), host(host), r(r), left(left) {}

    uint64_t ran = 0;
    uint32_t nzcv;

    bool run(Loop loop) {
        switch (loop) {
            case aligned: return block<aligned>(kAligned);
            case alignedFirst: return block<alignedFirst>(kAlignedFirst);
            case verbatim: return block<verbatim>(kVerbatim);
            case verbatimFirst: return block<verbatimFirst>(kVerbatimFirst);
            case callTranslate: return calls();
            case countLengths: return count();
            case makeTable: return table();
            case readLengths: return lengths();
            default: return false;
        }
    }

   private:
    // The decoder's state, from the register that has its address.
    enum : uint32_t {
        sWindow = 0, sSize = 4, sMask = 8, sRepeat = 12, sMain = 24, sLength = 0x818, sMainBits = 0xa18, sLengthBits = 0xcb8,
        sAlign = 0xdb4, sAlignBits = 0xe34, sMainTree = 0xe3c, sLengthTree = 0x233c, sInput = 0x2b04, sInputEnd = 0x2b08,
        sBuffer = 0x2eb0, sCount = 0x2eb4, sError = 0x2ebc, sCallSize = 0x2ec4, sCallPos = 0x2ec8,
    };

    Host &host;
    uint32_t *const r;
    uint64_t left;
    // Host pages looked up in this call; nothing remaps them while it runs.
    struct Page {
        uint32_t tag = UINT32_MAX;
        uint8_t *host = nullptr;
    };
    Page reads[16], writes[16];
    bool ok = true;  // every address since the last test had a host address
    alignas(8) uint8_t dummy[8] = {};

    const uint8_t *in(uint32_t va) {
        Page &p = reads[(va >> 12) & 15];
        if (p.tag != va >> 12) {
            p.host = const_cast<uint8_t *>(host.read(va & ~0xfffu));
            p.tag = va >> 12;
        }
        if (p.host) return p.host + (va & 0xfffu);
        ok = false;
        return dummy;
    }
    uint8_t *out(uint32_t va) {
        Page &p = writes[(va >> 12) & 15];
        if (p.tag != va >> 12) {
            p.host = host.write(va & ~0xfffu);
            p.tag = va >> 12;
        }
        if (p.host) return p.host + (va & 0xfffu);
        ok = false;
        return dummy;
    }
    uint32_t byte(uint32_t va) { return *in(va); }
    int32_t half(uint32_t va) {
        if (va & 1) ok = false;
        int16_t v;
        std::memcpy(&v, in(va & ~1u), 2);
        return v;
    }
    uint32_t word(uint32_t va) {
        if (va & 3) ok = false;
        uint32_t v;
        std::memcpy(&v, in(va & ~3u), 4);
        return v;
    }
    // Whether a bytes from va and b bytes from vb share none.
    bool apart(uint32_t va, uint32_t a, uint32_t vb, uint32_t b) {
        if (!a || !b) return true;
        // Only addresses below 32 MB get the slot, so a range has to stay on one side.
        if (a > 1u << 25 || (va ^ (va + a - 1)) >> 25 || (vb ^ (vb + b - 1)) >> 25) return false;
        va = host.mva(va);
        vb = host.mva(vb);
        return va < vb ? vb - va >= a : va - vb >= b;
    }
    void setWord(uint32_t va, uint32_t v) { std::memcpy(out(va), &v, 4); }
    void setHalf(uint32_t va, uint32_t v) {
        const uint16_t h = uint16_t(v);
        std::memcpy(out(va), &h, 2);
    }

    struct Bits {
        uint32_t buffer = 0;
        int32_t count = 0;  // a signed byte in the guest
        uint32_t input = 0;
        uint32_t low = 0, high = 0, word = 0;  // the last refill
    };
    static uint32_t shifted(uint32_t v, uint32_t n) { return n < 32 ? v << n : 0; }
    // Takes n bits off; true when that needs a refill.
    static bool drop(Bits &b, uint32_t n) {
        b.count = int8_t(b.count - int8_t(n));
        b.buffer = shifted(b.buffer, n);
        return b.count <= 0;
    }
    void refill(Bits &b) {
        b.low = byte(b.input);
        b.high = byte(b.input + 1);
        b.input += 2;
        b.word = b.low | b.high << 8;
        b.buffer |= shifted(b.word, uint32_t(-b.count) & 255);
        b.count = int8_t(b.count + 16);
    }
    // A table's entry for the top bits, on down its tree for longer codes; steps counts the tree's levels.
    int32_t symbol(uint32_t buffer, uint32_t table, uint32_t tree, unsigned bits, unsigned &steps) {
        int32_t v = half(table + 2 * (buffer >> (32 - bits)));
        steps = 0;
        for (uint32_t bit = 0x80000000u >> bits; v < 0; bit >>= 1) {
            if (++steps > 24) {
                ok = false;
                return 0;
            }
            v = half(tree + 4 * uint32_t(-v) + (buffer & bit ? 2 : 0));
        }
        return v;
    }

    static uint32_t base(uint32_t slot) {
        if (slot < 4) return slot == 3 ? 1 : slot - 2;
        return slot < 38 ? ((2u + (slot & 1)) << (slot / 2 - 1)) - 2 : 0x40000u + (slot - 36) * 0x20000u - 2;
    }
    static uint32_t extra(uint32_t slot) { return slot < 4 ? 0 : slot < 36 ? slot / 2 - 1 : 17; }

    // The four loops that decode a block's literals and matches into the window: aligned offset or verbatim blocks,
    // each with a version for the window's first 257 bytes, which it also stores past the window's end.
    template <Loop kind>
    bool block(const Costs &costs) {
        constexpr bool first = kind == alignedFirst || kind == verbatimFirst;
        constexpr bool offsets = kind == aligned || kind == alignedFirst;
        constexpr unsigned rPos = kind == aligned ? 6 : kind == verbatimFirst ? 4 : 5;
        constexpr unsigned rBuffer = offsets ? 4 : 6;
        constexpr unsigned rCount = kind == aligned ? 5 : kind == alignedFirst ? 6 : 9;
        constexpr unsigned rInput = offsets ? 8 : 10;
        const uint32_t state = r[14], sp = r[13], inputEnd = r[1];
        const uint32_t end = kind == alignedFirst ? r[3] : r[11];
        const uint32_t window = word(state + sWindow), size = word(state + sSize), mask = word(state + sMask);
        uint32_t repeat[3];
        for (unsigned i = 0; i < 3; ++i) {
            repeat[i] = word(state + sRepeat + 4 * i);
            out(state + sRepeat + 4 * i);
        }
        if (kind == alignedFirst) out(sp);
        if (!ok || (sp & 3) || (state & 3)) return false;
        Bits bits;
        bits.buffer = r[rBuffer];
        bits.count = int32_t(r[rCount]);
        bits.input = r[rInput];
        if (bits.count != int8_t(bits.count)) return false;
        uint32_t pos = r[rPos];
        // The window, a match past its end and the first loops' second copy, against what is kept or stored below.
        if (int32_t(pos) >= int32_t(end)) return false;
        if (pos > 1u << 24 || size > 1u << 24 || mask > 1u << 24) return false;
        const uint32_t reach = std::max(end, mask) + 302 + (first ? size : 0);
        if (!apart(window, reach, state, sRepeat + 12) || !apart(window, reach, sp, 12)) return false;
        const uint64_t before = ran;
        while (int32_t(pos) < int32_t(end)) {
            // Nothing below changes the guest's state before the pass is known to fit.
            Bits b = bits;
            uint32_t ticks = 7;
            unsigned steps;
            const int32_t v = symbol(b.buffer, state + sMain, state + sMainTree, 10, steps);
            if (steps) ticks += 1 + 9 * steps;
            if (!ok || b.input >= inputEnd) break;
            const uint32_t n = byte(state + sMainBits + uint32_t(v));
            const uint32_t rest = uint32_t(b.count - int8_t(n));
            ticks += 2 + costs.main;
            const bool filled = drop(b, n);
            if (filled) {
                refill(b);
                ticks += costs.mainRefill;
            }
            if (v < 256) {
                ticks += costs.literal;
                uint8_t *const to = out(window + pos);
                uint8_t *const copy = first ? out(window + size + pos) : nullptr;
                if (!ok || ticks > left) break;
                *to = uint8_t(v);
                if (first) *copy = uint8_t(v);
                ++pos;
                r[2] = filled ? b.low : n;
                if (kind == aligned) {
                    r[0] = window;
                    r[3] = filled ? b.word : rest;
                } else {
                    if (filled) r[0] = b.high;
                    r[3] = kind == alignedFirst ? end : window;
                    if (kind == verbatimFirst) {
                        r[2] = size;
                        r[3] = window + size;
                    }
                }
                r[offsets ? 7 : kind == verbatim ? 4 : 5] = uint32_t(v);
                r[offsets ? 9 : 7] = uint32_t(v - 256);
                nzcv = kN;
                if (kind == alignedFirst && filled) setWord(sp, b.input);
                bits = b;
                take(ticks);
                continue;
            }
            const uint32_t code = uint32_t(v - 256);
            ticks += costs.match;
            uint32_t length = code & 7;
            if (length == 7) {
                const int32_t l = symbol(b.buffer, state + sLength, state + sLengthTree, 8, steps);
                if (steps) ticks += 1 + 9 * steps;
                ticks += 6 + costs.length;
                if (drop(b, byte(state + sLengthBits + uint32_t(l)))) {
                    refill(b);
                    ticks += costs.lengthRefill;
                }
                length = uint32_t(l) + 7;
            }
            const uint32_t slot = code >> 3;
            ticks += 5;
            if (slot > 50 || length > 300) break;
            uint32_t distance, seven = slot, nine = code;
            if (slot > 2) {
                const uint32_t e = extra(slot);
                ticks += costs.slot;
                distance = base(slot);
                if (offsets && e >= 3) {
                    uint32_t high = 0;
                    if (e > 3) {
                        high = b.buffer >> (35 - e);
                        ticks += costs.wide;
                        if (drop(b, e - 3)) {
                            refill(b);
                            ticks += costs.wideRefill;
                        }
                    } else {
                        ticks += costs.three;
                    }
                    nine = distance + high * 8;
                    seven = uint32_t(int32_t(int8_t(byte(state + sAlign + (b.buffer >> 25)))));
                    if (seven > 7) break;
                    ticks += costs.align;
                    if (drop(b, byte(state + sAlignBits + seven))) {
                        refill(b);
                        ticks += costs.alignRefill;
                    }
                    distance = nine + seven;
                } else if (!e) {
                    ticks += costs.zero;
                } else {
                    nine = b.buffer >> (32 - e);
                    ticks += offsets ? costs.narrow : costs.wide;
                    if (drop(b, e)) {
                        refill(b);
                        ticks += costs.narrowRefill;
                        if (!offsets && b.count <= 0) refill(b);
                    }
                    distance += nine;
                }
                ticks += 5;
            } else {
                distance = repeat[slot];
                ticks += 6;
            }
            const uint32_t bytes = length + 2;
            ticks += costs.copy + costs.byte * bytes + costs.tail;
            const uint32_t from = (pos - distance) & mask;
            if (!reachable<first>(window, size, mask, pos, from, bytes) || !ok || ticks > left) break;
            const uint8_t last = first ? copyFirst(window, size, mask, pos, from, bytes) : copy(window + pos, window + from, bytes);
            pos += bytes;
            if (slot > 2) {
                repeat[2] = repeat[1];
                repeat[1] = repeat[0];
                repeat[0] = distance;
                r[12] = state + sRepeat;
            } else if (slot) {
                std::swap(repeat[0], repeat[slot]);
            }
            for (unsigned i = 0; i < 3; ++i) setWord(state + sRepeat + 4 * i, repeat[i]);
            if (offsets) {
                r[7] = seven;
                r[9] = nine;
                r[10] = length;
                if (kind == aligned) {
                    r[0] = window;
                    r[2] = window + from + bytes;
                    r[3] = last;
                } else {
                    r[0] = last;
                    r[2] = 0;
                    if (b.input != bits.input) setWord(sp, b.input);
                }
            } else {
                r[7] = nine;
                r[8] = length;
                if (kind == verbatim) {
                    r[0] = from + bytes;
                    r[2] = window;
                    r[3] = last;
                    r[4] = slot;
                } else {
                    const bool low = int32_t(pos - 1) < 257;
                    r[0] = 0;
                    r[2] = low ? last : window;
                    r[3] = low ? window + size : last;
                    r[5] = pos - distance;
                }
            }
            nzcv = kZ | kC;
            bits = b;
            take(ticks);
        }
        if (ran == before) return false;
        r[rPos] = pos;
        r[rBuffer] = bits.buffer;
        r[rCount] = uint32_t(bits.count);
        r[rInput] = bits.input;
        return true;
    }

    template <bool first>
    bool reachable(uint32_t window, uint32_t size, uint32_t mask, uint32_t pos, uint32_t from, uint32_t bytes) {
        out(window + pos);
        out(window + pos + bytes - 1);
        if (first) {
            out(window + size + pos);
            out(window + size + pos + bytes - 1);
            for (uint32_t i = 0; i < bytes && ok; ++i) in(window + ((from + i) & mask));
        } else {
            in(window + from);
            in(window + from + bytes - 1);
        }
        return ok;
    }
    // A match, a byte at a time as the guest copies it where the two overlap.
    uint8_t copy(uint32_t to, uint32_t from, uint32_t bytes) {
        uint8_t *d = nullptr;
        while (bytes) {
            const uint32_t n = std::min({bytes, 0x1000 - (to & 0xfffu), 0x1000 - (from & 0xfffu)});
            d = out(to);
            const uint8_t *s = in(from);
            if (d >= s + n || s >= d + n) std::memcpy(d, s, n);
            else
                for (uint32_t i = 0; i < n; ++i) d[i] = s[i];
            d += n - 1;
            to += n;
            from += n;
            bytes -= n;
        }
        return *d;
    }
    uint8_t copyFirst(uint32_t window, uint32_t size, uint32_t mask, uint32_t pos, uint32_t from, uint32_t bytes) {
        uint8_t v = 0;
        for (uint32_t i = 0; i < bytes; ++i, ++pos) {
            v = *in(window + ((from + i) & mask));
            *out(window + pos) = v;
            if (int32_t(pos) < 257) *out(window + size + pos) = v;
        }
        return v;
    }

    void take(uint32_t ticks) {
        left -= ticks;
        ran += ticks;
    }

    // The pass over a decoded frame that turns the targets of x86 calls (e8) back into relative ones.
    bool calls() {
        const uint32_t state = r[5], limit = r[7];
        uint32_t at = r[4], pos = word(state + sCallPos);
        const uint32_t size = word(state + sCallSize);
        out(state + sCallPos);
        if (byte(at) != r[3] || !ok || (state & 3) || r[9] != state + 0x2000 || r[10] != r[9]) return false;
        while (left >= 7) {
            const uint8_t *const p = in(at);
            if (*p != 0xe8) {
                const uint32_t most = uint32_t(std::min<uint64_t>(left / 7, 0x1000 - (at & 0xfffu)));
                if (!apart(at, most + 1, state + sCallSize, 8)) break;
                const void *const found = std::memchr(p, 0xe8, most);
                uint32_t n = found ? uint32_t(static_cast<const uint8_t *>(found) - p) : most;
                in(at + n);
                if (!ok) {
                    // The next page has no host address: stop on this one's last byte.
                    ok = true;
                    if (!--n) break;
                }
                nzcv = compare(p[n - 1], 0xe8);
                at += n;
                pos += n;
                r[2] = state + 0x2000;
                take(7 * n);
                continue;
            }
            if (pos >= limit || !apart(at, 6, state + sCallSize, 8)) break;
            uint32_t v = 0;
            for (unsigned i = 0; i < 4; ++i) {
                v |= byte(at + 1 + i) << (8 * i);
                out(at + 1 + i);
            }
            in(at + 5);
            uint32_t ticks = 22, to = v & 255, high = size, flags;
            bool change = true;
            if (v < size) {
                ticks += 9;
                to = v - pos;
                flags = compare(v, size);
            } else {
                flags = compare(0u - v, pos);
                change = 0u - v <= pos;
                ticks += change ? 13 : 5;
                if (change) to = size + v;
            }
            if (!ok || ticks > left) break;
            if (change) {
                high = to >> 24;
                for (unsigned i = 0; i < 4; ++i) *out(at + 1 + i) = uint8_t(to >> (8 * i));
            }
            r[0] = to;
            r[1] = high;
            r[2] = state + 0x2000;
            r[6] = pos;
            r[14] = at + 1;
            nzcv = flags;
            at += 5;
            pos += 5;
            take(ticks);
        }
        if (!ran) return false;
        setWord(state + sCallPos, pos);
        r[4] = at;
        r[3] = byte(at);
        return true;
    }

    // Making a decoding table from its code lengths. First how many codes have each length, counted on the stack.
    bool count() {
        const uint32_t counts = r[13] + 8, list = r[2], n = r[8];
        uint32_t i = r[5];
        if (r[13] & 3) return false;
        while (i < n && left >= 8) {
            const uint32_t length = byte(list + i), at = counts + 4 * length;
            if (length > 16) break;
            const uint32_t v = word(at);
            out(at);
            if (!ok) break;
            setWord(at, v + 1);
            r[0] = v;
            r[3] = v + 1;
            r[14] = at;
            ++i;
            take(8);
        }
        if (!ran) return false;
        r[5] = i;
        nzcv = compare(i, n);
        if (i == n) r[15] = 0x03de3578;
        return true;
    }

    // Then each symbol into the table's entries for its code, or into the tree of the longer codes.
    bool table() {
        const uint32_t sp = r[13], list = word(sp + 4), n = r[8], at = r[9], tree = r[10], bits = r[4], down = r[11];
        const uint32_t starts = sp + 80, weights = sp + 8;
        uint32_t i = r[1], node = r[7];
        if (!ok || (sp & 3) || (at & 1) || (tree & 3) || bits - 1 > 11 || down != 16 - bits || n > 0x400 || node > 0x800 ||
            word(sp) != n || !apart(at, 2u << bits, sp, 148) || !apart(tree, 8 * n, sp, 148))
            return false;
        // Every page of the table, so nothing stops a pass half way. The tree's come with the codes that use them.
        for (uint32_t o = 0; o < 2u << bits; o += 0x800) out(at + o);
        out(at + (2u << bits) - 2);
        if (!ok) return false;
        while (int32_t(i) < int32_t(n)) {
            const uint32_t length = byte(list + i);
            if (length > 16 || !ok) break;
            if (!length) {
                if (left < 7) break;
                r[2] = r[3] = 0;
                ++i;
                take(7);
                continue;
            }
            const uint32_t start = word(starts + 4 * length), weight = word(weights + 4 * length), stop = start + weight;
            out(starts + 4 * length);
            if (!ok || start > 0x10000 || weight > 0x10000) break;
            if (length <= bits) {
                if (stop > 1u << bits) break;
                const uint32_t fill = stop > start ? stop - start : 0;
                const uint32_t ticks = 20 + (fill ? 4 + 3 * fill : 0);
                if (ticks > left) break;
                for (uint32_t e = start; e < stop; ++e) setHalf(at + 2 * e, i);
                r[2] = fill ? at + 2 * stop : length;
                r[3] = fill ? at + 2 * stop : weight;
                setWord(starts + 4 * length, stop);
                take(ticks);
            } else {
                const uint32_t deep = length - bits, ticks = 26 + 17 * deep, begin = start >> down;
                if (ticks > left || begin >= 1u << bits || node + deep > 2 * n) break;
                // Down the nodes that are there first: each has to be in the tree.
                uint32_t entry = at + 2 * begin, path = start << bits, step = 0;
                for (; step < deep; ++step, path <<= 1) {
                    const int32_t e = half(entry);
                    if (!e) break;
                    if (e > 0 || uint32_t(-e) >= node) break;
                    entry = tree + 4 * uint32_t(-e) + (path & 0x8000 ? 2 : 0);
                }
                if (step < deep) {
                    if (half(entry)) break;
                    out(tree + 4 * node);
                    out(tree + 4 * (node + deep - step) - 2);
                }
                out(entry);
                if (!ok) break;
                for (; step < deep; ++step, path <<= 1) {
                    setWord(tree + 4 * node, 0);
                    setHalf(entry, 0u - node);
                    entry = tree + 4 * node + (path & 0x8000 ? 2 : 0);
                    ++node;
                }
                setHalf(entry, i);
                setWord(starts + 4 * length, stop);
                r[0] = tree + 4 * node;
                r[2] = 0u - node;
                r[3] = 256;
                take(ticks);
            }
            // r6 and r0 are the start's address and value for a code in the table, r6 the levels left (0) for one in the tree.
            if (length <= bits) {
                r[0] = start;
                r[6] = starts + 4 * length;
            } else {
                r[6] = 0;
            }
            ++i;
        }
        if (!ran) return false;
        r[1] = i;
        r[7] = node;
        r[14] = sp + 8;
        nzcv = compare(i, n);
        if (i == n) r[15] = 0x03de37b8;
        return true;
    }

    // One call of the decoder's bit reader (03de20dc): the instructions it runs.
    uint32_t readBits(Bits &b, uint32_t n, uint32_t inputEnd) {
        if (!drop(b, n)) return 16;
        if (b.input >= inputEnd) ok = false;
        refill(b);
        if (b.count > 0) return 36;
        if (b.input >= inputEnd) ok = false;
        refill(b);
        return 50;
    }
    // Its push of four registers below sp.
    void push(uint32_t sp, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        const uint32_t v[4] = {a, b, c, d};
        for (unsigned i = 0; i < 4; ++i) setWord(sp - 16 + 4 * i, v[i]);
    }

    // The code lengths of a tree, themselves coded with the small tree the function makes first.
    bool lengths() {
        const uint32_t state = r[6], sp = r[13], n = r[8], to = r[9], old = r[10];
        const uint32_t small = sp + 240, tree = sp + 48, list = sp + 24, mod = 0x03de1124 + 17;
        const uint32_t inputEnd = word(state + sInputEnd);
        uint32_t i = r[4];
        Bits bits;
        bits.buffer = word(state + sBuffer);
        bits.count = int8_t(byte(state + sCount));
        bits.input = word(state + sInput);
        out(state + sBuffer);
        out(state + sCount);
        out(state + sInput);
        for (uint32_t o = 4; o <= 28; o += 4) out(sp - o);
        if (word(state + sError) || !ok || (sp & 3) || (state & 3) || r[5] != small || r[0] != tree || r[14] != tree ||
            r[1] != state + 0x2000 ||
            r[7] != list || r[11] != mod || word(sp + 12) != mod || word(sp + 8) != mod || word(sp + 16) != old)
            return false;
        // The lengths read and written, against the state kept here and the stack.
        if (int32_t(i) >= int32_t(n)) return false;
        for (const uint32_t at : {old + i, to + i})
            if (!apart(at, n - i, state + sInput, 8) || !apart(at, n - i, state + sBuffer, sError + 4 - sBuffer) ||
                !apart(at, n - i, sp - 28, 28 + 0x2f4))
                return false;
        while (int32_t(i) < int32_t(n)) {
            Bits b = bits;
            unsigned steps;
            const int32_t v = symbol(b.buffer, small, tree, 8, steps);
            uint32_t ticks = 9 + (steps ? 1 + 11 * steps : 0);
            if (!ok || v > 19) break;
            ticks += readBits(b, byte(list + uint32_t(v)), inputEnd) + 8;
            uint32_t run = 1, fill, from = 0, buffer = 0, wide = 0, back = 0;
            int32_t second = 0;
            if (v < 17) {
                ticks += 8;
                from = byte(old + i);
                fill = byte(mod + from - uint32_t(v));
            } else {
                wide = v == 17 ? 4 : v == 18 ? 5 : 1;
                back = v == 17 ? 0x03de31d0 : v == 18 ? 0x03de322c : 0x03de3280;
                buffer = b.buffer;
                ticks += readBits(b, wide, inputEnd) + 8 + 3 + (v == 17 ? 0 : v == 18 ? 2 : 4);
                run = ((buffer >> (32 - wide)) & 255) + (v == 18 ? 20 : 4);
                if (int32_t(run + i) >= int32_t(n)) run = n - i;
                fill = 0;
                if (v == 19) {
                    second = symbol(b.buffer, small, tree, 8, steps);
                    if (!ok || second > 19) break;
                    ticks += 13 + (steps ? 5 + 11 * steps : 0);
                    ticks += readBits(b, byte(list + uint32_t(second)), inputEnd);
                    ticks += 4 + 6 + 4 + 3 * run + 4;
                    fill = byte(mod + byte(old + i) - uint32_t(second));
                } else {
                    ticks += 7 + 5 + 3 * run + 3 + (v == 18);
                }
            }
            ticks += 7;
            for (uint32_t o = 0; o < run; o += 0x800) out(to + i + o);
            out(to + i + run - 1);
            if (!ok || ticks > left) break;
            push(sp, i, uint32_t(v), state, 0x03de31a4);
            if (v >= 17) {
                setWord(sp - 12, i);
                setWord(sp - 8, uint32_t(v));
                setWord(sp - 4, back);
                push(sp - 12, 32 - wide, buffer, state, 0x03de21cc);
                if (v == 19) push(sp, i, uint32_t(second), state, 0x03de3304);
            }
            for (uint32_t k = 0; k < run; ++k) *out(to + i + k) = uint8_t(fill);
            const uint32_t stop = to + i + run;
            r[2] = v < 17 ? from : v == 19 ? stop : run;
            r[3] = v < 17 ? fill : stop;
            i += run;
            bits = b;
            take(ticks);
        }
        if (!ran) return false;
        setWord(state + sBuffer, bits.buffer);
        *out(state + sCount) = uint8_t(bits.count);
        setWord(state + sInput, bits.input);
        r[4] = i;
        r[1] = state + 0x2000;
        nzcv = compare(i, n);
        if (int32_t(i) >= int32_t(n)) r[15] = 0x03de3374;
        return true;
    }
};

}  // namespace wincelzx

#endif
