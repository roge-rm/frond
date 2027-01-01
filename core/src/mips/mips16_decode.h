#pragma once

#include <cstdint>

namespace mips16 {
enum Kind { Normal, PcRelative, Branch, Call, Jump, Invalid };
struct Decoded {
    Kind kind;
    uint32_t op;
};

inline bool pair(uint16_t first) { return first >> 11 == 30 || first >> 11 == 3; }

// Expand register fields and immediates once. Normal ops use the MIPS III executor.
inline Decoded decode(uint32_t bits) {
    unsigned first = uint16_t(bits);
    bool ext = first >> 11 == 30;
    unsigned h = ext ? bits >> 16 : first;
    unsigned m = h >> 11, a = h >> 8 & 7, b = h >> 5 & 7, f = h & 31;
    auto reg = [](unsigned n) { return n < 2 ? n + 16 : n; };
    unsigned x = reg(a), y = reg(b), z = reg(h >> 2 & 7);
    unsigned wide = (first & 31) << 11 | (first & 0x7e0) | f;
    unsigned u = ext ? wide : h & 255;
    int s = ext ? int16_t(wide) : int8_t(h);
    auto imm = [](unsigned op, unsigned rs, unsigned rt, int value, Kind kind = Normal) {
        return Decoded{kind, op << 26 | rs << 21 | rt << 16 | uint16_t(value)};
    };
    auto rr = [](unsigned fn, unsigned rs, unsigned rt, unsigned rd, unsigned shift = 0) {
        return Decoded{Normal, rs << 21 | rt << 16 | rd << 11 | shift << 6 | fn};
    };
    auto branch = [&](unsigned test, int offset) {
        return imm(4 + (m == 12 ? a : m == 5), test, 0, offset, Branch);
    };
    constexpr Decoded bad{Invalid, 0};
    if (ext && ((m == 2 && (h & 0x7e0)) ||
        ((m <= 1 || m == 4 || m == 5 || (m >= 9 && m <= 14) ||
          m == 18 || m == 22 || m == 26 || (m == 31 && (a == 2 || a == 3))) && b)))
        return bad;
    switch (m) {
        case 0: return imm(9, 29, x, ext ? wide : u * 4);
        case 1: return imm(9, 0, x, ext ? wide : u * 4, PcRelative);
        case 2: return branch(0, ext ? int16_t(wide) : int16_t(h << 5) >> 5);
        case 3:
            if (ext) return bad;
            return {Call, (h & 31) << 21 | (h & 0x3e0) << 11 | (bits >> 16) |
                          ((h & 1024) ? 29u : 3u) << 26};
        case 4: case 5: return branch(x, s);
        case 6: case 29:
            if (m == 6 || f == 8 || f == 19) {
                unsigned fn = m == 6 ? h & 3 : f == 8 ? 58 : 59;
                if (fn == 1) fn = 56;
                unsigned n = m == 6 ? h >> 2 & 7 : a;
                if (ext && n) return bad;
                if (ext && fn >= 4 && (first & 32)) fn += 4;
                return rr(fn, 0, y, m == 6 ? x : y, ext ? first >> 6 & 31 : n ? n : 8);
            }
            if (ext) return bad;
            switch (f) {
                case 0:
                    if (b > 2 || (b == 1 && a)) return bad;
                    return {Jump, (b == 1 ? 31 : x) << 21 | (b == 2 ? 31u << 11 | 9 : 8)};
                case 2: case 3: return rr(40 + f, x, y, 24);
                case 4: case 6: case 7: case 20: case 22: case 23: return rr(f, x, y, y);
                case 5: return rr(13, 0, 0, 0);
                case 10: return rr(38, x, y, 24);
                case 11: return rr(35, 0, y, x);
                case 12: case 13: case 14: return rr(24 + f, x, y, x);
                case 15: return rr(39, 0, y, x);
                case 16: case 18: return b ? bad : rr(f, 0, 0, x);
                default: return f >= 24 ? rr(f, x, y, 0) : bad;
            }
        case 7: case 15: return imm(m == 7 ? 55 : 63, x, y, ext ? wide : f * 8);
        case 8: {
            unsigned v = (first & 15) << 11 | (first & 0x7f0) | (f & 15);
            return imm(f & 16 ? 25 : 9, x, y, ext ? int16_t(v << 1) >> 1 : int8_t(f << 4) >> 4);
        }
        case 9: return imm(9, x, x, s);
        case 10: case 11: return imm(m, x, 24, u);
        case 12:
            if (a < 2) return branch(24, s);
            if (a == 2) return imm(43, 29, 31, ext ? wide : u * 4);
            if (a == 3) return imm(9, 29, 29, ext ? s : s * 8);
            if (!ext && a == 5) return rr(37, reg(h & 7), 0, b | (h & 24));
            if (!ext && a == 7) return rr(37, f, 0, y);
            return bad;
        case 13: return imm(13, 0, x, u);
        case 14: return imm(14, x, 24, u);
        case 18: case 26: return imm(m == 18 ? 35 : 43, 29, x, ext ? wide : u * 4);
        case 22: return imm(35, 0, x, ext ? wide : u * 4, PcRelative);
        case 28: return ext ? bad : rr((h & 1 ? 33 : 45) + (h & 2), x, y, z);
        case 30: return bad;
        case 31:
            switch (a) {
                case 0: case 1: return imm(a ? 63 : 55, 29, y, ext ? wide : f * 8);
                case 2: return imm(63, 29, 31, ext ? wide : u * 8);
                case 3: return imm(25, 29, 29, ext ? s : s * 8);
                case 4: return imm(55, 0, y, ext ? wide : f * 8, PcRelative);
                case 5: return imm(25, y, y, ext ? int16_t(wide) : int8_t(f << 3) >> 3);
                case 6: return imm(25, 0, y, ext ? wide : f * 4, PcRelative);
                default: return imm(25, 29, y, ext ? wide : f * 4);
            }
        default: {
            unsigned scale = m == 23 ? 4 : 1u << ((m & 3) == 3 ? 2 : m & 3);
            return imm(m + 16, x, y, ext ? wide : f * scale);
        }
    }
}
}  // namespace mips16
