// ARMv7 Advanced SIMD uses 32 D registers shared with VFP. Each instruction
// takes copies of its inputs before any destination can overwrite an alias.
namespace {

using WideLane = __int128;
using UnsignedWideLane = unsigned __int128;

constexpr WideLane laneLimit(unsigned bits) { return WideLane{1} << bits; }
constexpr uint64_t laneMask(unsigned bits) { return uint64_t(laneLimit(bits) - 1); }

WideLane signedLane(uint64_t value, unsigned bits) {
    value &= laneMask(bits);
    WideLane result = value;
    if (value & (uint64_t{1} << (bits - 1))) result -= laneLimit(bits);
    return result;
}

struct NeonVector {
    std::array<uint64_t, 2> halves{};

    uint64_t lane(unsigned bits, unsigned index) const {
        const unsigned start = bits * index;
        return (halves[start / 64] >> (start & 63)) & laneMask(bits);
    }

    void put(unsigned bits, unsigned index, uint64_t value) {
        const unsigned start = bits * index;
        const unsigned shift = start & 63;
        auto& word = halves[start / 64];
        const uint64_t mask = laneMask(bits);
        word = (word & ~(mask << shift)) | ((value & mask) << shift);
    }
};

NeonVector neonRead(const ArmVfpV2& vfp, unsigned d, unsigned bytes = 8) {
    NeonVector result;
    result.halves[0] = readFP<uint64_t>(vfp, d);
    if (bytes == 16) result.halves[1] = readFP<uint64_t>(vfp, d + 1);
    return result;
}

void neonWrite(ArmVfpV2& vfp, unsigned d, unsigned bytes, const NeonVector& value) {
    writeFP(vfp, d, value.halves[0]);
    if (bytes == 16) writeFP(vfp, d + 1, value.halves[1]);
}

struct NeonOperands {
    explicit NeonOperands(uint32_t word, unsigned max)
        : d(((word >> 12) & 15) | ((word >> 18) & 16)),
          n(((word >> 16) & 15) | ((word >> 3) & 16)),
          m((word & 15) | ((word >> 1) & 16)), limit(max),
          u(word & (1u << 24)), q(word & 64), o(word & 16),
          size((word >> 20) & 3), op((word >> 8) & 15) {}
    unsigned d, n, m, limit;
    bool u, q, o;
    unsigned size, op;

    unsigned bytes() const { return q ? 16 : 8; }
    bool reg(unsigned index, bool quad) const {
        return index < limit && (!quad || !(index & 1));
    }
    WideLane integer(uint64_t value, unsigned width) const {
        return u ? WideLane(value) : signedLane(value, width);
    }
};

uint64_t neonSaturate(ArmVfpV2& vfp, WideLane value, unsigned bits, bool unsignedDest) {
    const auto hi = laneLimit(bits - unsigned(!unsignedDest)) - 1;
    const auto lo = unsignedDest ? 0 : -(hi + 1);
    if (value < lo || value > hi) vfp.fpscr |= 1u << 27;
    return uint64_t(std::clamp(value, lo, hi));
}

WideLane neonShiftRight(WideLane value, unsigned bits, unsigned amount, bool round) {
    if (amount > bits) return round ? 0 : (value < 0 ? -1 : 0);
    if (round && amount) value += laneLimit(amount - 1);
    return value >> amount;
}

uint64_t polynomialMultiply(uint64_t a, uint64_t b) {
    uint64_t product = 0;
    for (unsigned bit = 0; bit < 8; ++bit)
        if (b & (1u << bit)) product ^= a << bit;
    return product;
}

uint32_t neonEstimate(uint32_t raw, bool floating, bool root, uint32_t& flags) {
    constexpr uint32_t mode = DefaultNaN | FlushZero | PreserveFlushedSign;
    unsigned exp = 0, significand;
    if (floating) {
        raw = processInput(raw, mode, flags);
        const uint32_t magnitude = raw & ~signBit<uint32_t>;
        if (isNaN(raw)) {
            if (isSignallingNaN(raw)) flags |= Invalid;
            return 0x7fc00000;
        }
        if (!magnitude) {
            flags |= DivideByZero;
            return raw | 0x7f800000;
        }
        if (root && (raw >> 31)) {
            flags |= Invalid;
            return 0x7fc00000;
        }
        if (magnitude == 0x7f800000) return raw & signBit<uint32_t>;
        exp = magnitude >> 23;
        if (!root && exp >= 253) {
            flags |= Underflow;
            return raw & signBit<uint32_t>;
        }
        significand = 256 | ((magnitude >> 15) & 255);
        if (root && (exp & 1)) significand >>= 1;
    } else {
        if (raw < (root ? 0x40000000u : 0x80000000u)) return ~0u;
        significand = raw >> 23;
    }

    unsigned estimate;
    if (root) {
        // DDI 0406 A2.7.12 uses the midpoint of the bin containing the input.
        const double midpoint = significand < 256 ? (significand + 0.5) / 512 :
                                ((significand >> 1) + 0.5) / 256;
        estimate = unsigned(256.0 / std::sqrt(midpoint) + 0.5);
    } else {
        const unsigned midpoint = significand * 2 + 1;
        estimate = ((524288 / midpoint) + 1) / 2;
    }
    if (!floating) return estimate << 23;
    const unsigned resultExp = root ? (380 - exp) / 2 : 253 - exp;
    return (raw & signBit<uint32_t>) | (resultExp << 23) | ((estimate & 255) << 15);
}

uint32_t neonConvertFixed(uint32_t raw, bool toFixed, bool unsignedValue, unsigned bits, uint32_t& flags) {
    constexpr uint32_t mode = DefaultNaN | FlushZero | PreserveFlushedSign;
    if (!toFixed) {
        const double value = unsignedValue ? double(raw) : double(int32_t(raw));
        volatile double scaled = std::ldexp(value, -int(bits));
        const uint32_t result = fpBits<uint32_t>(static_cast<float>(scaled));
        flags |= hostExceptionFlags();
        std::feclearexcept(FE_ALL_EXCEPT);
        return result;
    }
    if (isNaN(raw)) {
        flags |= Invalid;
        return 0;
    }
    const double value = std::ldexp(double(fpBits<float>(processInput(raw, mode, flags))), bits);
    const double lo = unsignedValue ? 0. : -2147483648.0;
    const double hi = unsignedValue ? 4294967295.0 : 2147483647.0;
    const double integral = std::trunc(value);
    if (integral < lo || integral > hi) flags |= Invalid;
    else if (value != integral) flags |= Inexact;
    return uint32_t(int64_t(std::clamp(integral, lo, hi)));
}

bool neonSameFloat(ArmVfpV2& vfp, const NeonOperands& op, const NeonVector& n, const NeonVector& m,
                   NeonVector& result) {
    if (op.size & 1) return false;
    const bool variant = op.size & 2;
    const bool pair = op.u && !op.o && (op.op == 15 || (op.op == 13 && !variant));
    if (pair && op.q) return false;
    constexpr uint32_t mode = DefaultNaN | FlushZero | PreserveFlushedSign;
    HostFPEnvironment environment(mode);
    uint32_t flags = 0;
    for (unsigned i = 0; i < op.bytes() / 4; ++i) {
        const NeonVector& source = i == 0 ? n : m;
        uint32_t x = pair ? source.lane(32, 0) : n.lane(32, i);
        uint32_t y = pair ? source.lane(32, 1) : m.lane(32, i);
        uint32_t value;
        if (op.op == 13) {
            if (op.o && op.u && variant) return false;
            if (op.o) value = binaryResult(op.u ? 4 : unsigned(variant), x, y, uint32_t(result.lane(32, i)), mode, flags);
            else {
                value = arithmetic(variant ? Arithmetic::subtract : Arithmetic::add, x, y, mode, flags);
                if (op.u && variant) value &= ~signBit<uint32_t>;
            }
        } else if (op.op == 14) {
            if (!op.u && (op.o || variant)) return false;
            if (op.o) {
                x &= ~signBit<uint32_t>;
                y &= ~signBit<uint32_t>;
            }
            x = processInput(x, mode, flags);
            y = processInput(y, mode, flags);
            const auto ordered = !isNaN(x) && !isNaN(y);
            if ((!ordered && op.u) || isSignallingNaN(x) || isSignallingNaN(y)) flags |= Invalid;
            const float a = fpBits<float>(x), b = fpBits<float>(y);
            value = ordered && (op.u ? (variant ? a > b : a >= b) : a == b) ? ~0u : 0;
        } else if (op.op == 15 && op.o) {
            if (op.u) return false;  // ARMv8 maximum-number instructions.
            x = processInput(x, mode, flags);
            y = processInput(y, mode, flags);
            if (((x & ~signBit<uint32_t>) == 0 && (y & ~signBit<uint32_t>) == 0x7f800000) ||
                ((y & ~signBit<uint32_t>) == 0 && (x & ~signBit<uint32_t>) == 0x7f800000))
                value = variant ? fpBits<uint32_t>(1.5f) : fpBits<uint32_t>(2.0f);
            else {
                const auto product = arithmetic(Arithmetic::multiply, x, y, mode, flags);
                if (!variant) value = arithmetic(Arithmetic::subtract, fpBits<uint32_t>(2.0f), product, mode, flags);
                else if (isNaN(product)) value = 0x7fc00000;
                else {
                    const double difference = (3.0 - double(fpBits<float>(product))) * 0.5;
                    volatile float rounded = static_cast<float>(difference);
                    uint32_t raised = hostExceptionFlags();
                    value = processOutput(fpBits<uint32_t>(float(rounded)), mode, raised);
                    flags |= raised;
                    std::feclearexcept(FE_ALL_EXCEPT);
                }
            }
        } else if (op.op == 15) {
            x = processInput(x, mode, flags);
            y = processInput(y, mode, flags);
            if (isSignallingNaN(x) || isSignallingNaN(y)) flags |= Invalid;
            if (isNaN(x) || isNaN(y)) value = 0x7fc00000;
            else if ((x | y) == signBit<uint32_t>) value = variant ? x | y : x & y;
            else {
                const bool less = fpBits<float>(x) < fpBits<float>(y);
                value = less == variant ? x : y;
            }
        } else return false;
        result.put(32, i, value);
    }
    vfp.fpscr |= flags;
    return true;
}

bool neonSame(ArmVfpV2& vfp, const NeonOperands& op) {
    if (!op.reg(op.d, op.q) || !op.reg(op.n, op.q) || !op.reg(op.m, op.q)) return false;
    const unsigned bytes = op.bytes(), bits = 8 << op.size;
    const auto n = neonRead(vfp, op.n, bytes), m = neonRead(vfp, op.m, bytes);
    auto result = neonRead(vfp, op.d, bytes);
    if (op.op == 1 && op.o) {
        for (unsigned i = 0; i < bytes / 8; ++i) {
            const uint64_t a = n.halves[i], b = m.halves[i], old = result.halves[i];
            switch ((unsigned(op.u) << 2) | op.size) {
                case 0: result.halves[i] = a & b; break;
                case 1: result.halves[i] = a & ~b; break;
                case 2: result.halves[i] = a | b; break;
                case 3: result.halves[i] = a | ~b; break;
                case 4: result.halves[i] = a ^ b; break;
                case 5: result.halves[i] = (old & a) | (~old & b); break;
                case 6: result.halves[i] = (b & a) | (~b & old); break;
                case 7: result.halves[i] = (b & old) | (~b & a); break;
            }
        }
    } else if (op.op >= 13) {
        if (!neonSameFloat(vfp, op, n, m, result)) return false;
    } else {
        if (op.op == 12 || (op.size == 3 && (op.op > 5 && (op.op != 8 || op.o))) ||
            (op.size == 3 && (op.op == 1 || op.op == 3 || (op.op == 2 && !op.o) || (op.op == 0 && !op.o))) ||
            (op.op == 9 && op.u && op.o && bits != 8) ||
            (op.op == 11 && !op.o && bits != 16 && bits != 32))
            return false;
        const bool pair = op.op == 10 || (op.op == 11 && op.o);
        if (pair && (op.q || (op.op == 11 && op.u))) return false;
        const unsigned lanes = bytes * 8 / bits;
        for (unsigned i = 0; i < lanes; ++i) {
            const NeonVector& pairInput = i < lanes / 2 ? n : m;
            const unsigned pairLane = (i % (lanes / 2 ? lanes / 2 : 1)) * 2;
            const uint64_t a = pair ? pairInput.lane(bits, pairLane) : n.lane(bits, i);
            const uint64_t b = pair ? pairInput.lane(bits, pairLane + 1) : m.lane(bits, i);
            const WideLane x = op.integer(a, bits), y = op.integer(b, bits);
            const uint64_t old = result.lane(bits, i);
            uint64_t answer;
            switch (op.op) {
                case 0: answer = op.o ? neonSaturate(vfp, x + y, bits, op.u) : uint64_t((x + y) >> 1); break;
                case 1: answer = uint64_t((x + y + 1) >> 1); break;
                case 2: answer = op.o ? neonSaturate(vfp, x - y, bits, op.u) : uint64_t((x - y) >> 1); break;
                case 3: answer = (op.o ? x >= y : x > y) ? ~0ull : 0; break;
                case 4: case 5: {
                    const int shift = int(signedLane(a & 255, 8));
                    const bool round = op.op == 5;
                    if (shift < 0) answer = uint64_t(neonShiftRight(y, bits, -shift, round));
                    else if (op.o) {
                        const auto shifted = shift < int(bits) ? y * laneLimit(shift) :
                                             y > 0 ? laneLimit(bits) : y < 0 ? -laneLimit(bits) : 0;
                        answer = neonSaturate(vfp, shifted, bits, op.u);
                    } else answer = shift < int(bits) ? b << shift : 0;
                    break;
                }
                case 6: case 10: answer = (x < y) == op.o ? a : b; break;
                case 7: answer = uint64_t(x < y ? y - x : x - y) + (op.o ? old : 0); break;
                case 8: answer = op.o ? ((op.u ? a == b : (a & b) != 0) ? ~0ull : 0)
                                      : (op.u ? a - b : a + b); break;
                case 9: answer = op.o ? (op.u ? polynomialMultiply(a, b) : a * b)
                                      : (op.u ? old - a * b : old + a * b); break;
                case 11:
                    answer = op.o ? a + b : neonSaturate(vfp,
                        ((signedLane(a, bits) * signedLane(b, bits) * 2) +
                         (op.u ? laneLimit(bits - 1) : 0)) >> bits, bits, false);
                    break;
                default: return false;
            }
            result.put(bits, i, answer);
        }
    }
    neonWrite(vfp, op.d, bytes, result);
    return true;
}

bool neonDifferent(ArmVfpV2& vfp, const NeonOperands& op) {
    if (op.size == 3) return false;
    const unsigned bits = 8 << op.size;
    const bool narrow = op.op == 4 || op.op == 6;
    const bool wideN = op.op == 1 || op.op == 3 || narrow;
    if (!op.reg(op.d, !narrow) || !op.reg(op.n, wideN) || !op.reg(op.m, narrow)) return false;
    const auto n = neonRead(vfp, op.n, wideN ? 16 : 8), m = neonRead(vfp, op.m, narrow ? 16 : 8);
    auto result = neonRead(vfp, op.d, narrow ? 8 : 16);
    for (unsigned i = 0; i < 64 / bits; ++i) {
        const unsigned nbits = wideN ? 2 * bits : bits, mbits = narrow ? 2 * bits : bits;
        const auto a = n.lane(nbits, i), b = m.lane(mbits, i);
        const WideLane x = op.integer(a, nbits), y = op.integer(b, mbits);
        const uint64_t old = result.lane(narrow ? bits : 2 * bits, i);
        uint64_t answer;
        switch (op.op) {
            case 0: case 1: answer = uint64_t(x + y); break;
            case 2: case 3: answer = uint64_t(x - y); break;
            case 4: answer = uint64_t((x + y + (op.u ? laneLimit(bits - 1) : 0)) >> bits); break;
            case 6: answer = uint64_t((x - y + (op.u ? laneLimit(bits - 1) : 0)) >> bits); break;
            case 5: case 7: answer = uint64_t(x < y ? y - x : x - y) + (op.op == 5 ? old : 0); break;
            case 8: answer = old + uint64_t(x * y); break;
            case 10: answer = old - uint64_t(x * y); break;
            case 12: answer = uint64_t(x * y); break;
            case 9: case 11: case 13: {
                if (op.u || bits == 8) return false;
                const auto doubled = signedLane(neonSaturate(vfp, x * y * 2, 2 * bits, false), 2 * bits);
                const auto acc = signedLane(old, 2 * bits);
                answer = op.op == 13 ? uint64_t(doubled) :
                         neonSaturate(vfp, op.op == 9 ? acc + doubled : acc - doubled, 2 * bits, false);
                break;
            }
            case 14:
                if (bits != 8 || op.u) return false;
                answer = polynomialMultiply(a, b);
                break;
            default: return false;
        }
        result.put(narrow ? bits : 2 * bits, i, answer);
    }
    neonWrite(vfp, op.d, narrow ? 8 : 16, result);
    return true;
}

bool neonScalar(ArmVfpV2& vfp, const NeonOperands& op) {
    if (op.size != 1 && op.size != 2) return false;
    const unsigned bits = 8 << op.size;
    const bool floating = op.op == 1 || op.op == 5 || op.op == 9;
    if (floating && bits != 32) return false;
    const bool wide = op.op == 2 || op.op == 3 || op.op == 6 || op.op == 7 || op.op == 10 || op.op == 11;
    const unsigned bytes = wide || op.u ? 16 : 8;
    const unsigned index = bits == 16 ? ((op.m >> 3) & 1) | ((op.m >> 3) & 2) : op.m >> 4;
    const unsigned mreg = op.m & (bits == 16 ? 7 : 15);
    if (!op.reg(op.d, bytes == 16) || !op.reg(op.n, !wide && op.u) || !op.reg(mreg, false))
        return false;

    const uint64_t scalar = neonRead(vfp, mreg).lane(bits, index);
    const auto n = neonRead(vfp, op.n, !wide && op.u ? 16 : 8);
    auto result = neonRead(vfp, op.d, bytes);
    const unsigned destBits = wide ? 2 * bits : bits;
    constexpr uint32_t fpMode = DefaultNaN | FlushZero | PreserveFlushedSign;
    std::optional<HostFPEnvironment> environment;
    if (floating) environment.emplace(fpMode);
    uint32_t flags = 0;
    for (unsigned i = 0; i < bytes * 8 / destBits; ++i) {
        const uint64_t raw = n.lane(bits, i), old = result.lane(destBits, i);
        const WideLane signedProduct = signedLane(raw, bits) * signedLane(scalar, bits);
        const WideLane product = op.u && wide ? WideLane(raw) * scalar : signedProduct;
        uint64_t answer;
        switch (op.op) {
            case 0: case 2: answer = old + uint64_t(product); break;
            case 4: case 6: answer = old - uint64_t(product); break;
            case 8: case 10: answer = uint64_t(product); break;
            case 1: case 5: case 9:
                answer = binaryResult(op.op == 9 ? 4 : op.op == 5 ? 1 : 0, uint32_t(raw),
                                      uint32_t(scalar), uint32_t(old), fpMode, flags);
                break;
            case 3: case 7: case 11: {
                if (op.u) return false;
                const auto doubled = signedLane(neonSaturate(vfp, signedProduct * 2, destBits, false), destBits);
                const auto accum = signedLane(old, destBits);
                answer = op.op == 11 ? uint64_t(doubled)
                    : neonSaturate(vfp, op.op == 3 ? accum + doubled : accum - doubled, destBits, false);
                break;
            }
            case 12: case 13:
                answer = neonSaturate(vfp, (signedProduct * 2 + (op.op & 1 ? laneLimit(bits - 1) : 0)) >> bits,
                                      bits, false);
                break;
            default: return false;
        }
        result.put(destBits, i, answer);
    }
    vfp.fpscr |= flags;
    neonWrite(vfp, op.d, bytes, result);
    return true;
}

bool neonImmediate(ArmVfpV2& vfp, uint32_t word, const NeonOperands& op) {
    if (!op.reg(op.d, op.q)) return false;
    const unsigned mode = op.op;
    const bool invert = word & 32;
    const unsigned imm = (unsigned(op.u) << 7) | ((word >> 12) & 0x70) | (word & 15);
    uint64_t expanded;
    if (mode < 8) expanded = uint64_t(imm << ((mode >> 1) * 8)) * 0x0000000100000001ull;
    else if (mode < 12) expanded = uint64_t(imm << ((mode >> 1 & 1) * 8)) * 0x0001000100010001ull;
    else if (mode < 14) {
        const uint32_t payload = mode == 12 ? imm << 8 | 255 : imm << 16 | 65535;
        expanded = uint64_t(payload) * 0x0000000100000001ull;
    } else if (mode == 14) {
        expanded = 0;
        if (invert) {
            for (unsigned i = 0; i < 8; ++i)
                if (imm & (1u << i)) expanded |= uint64_t(255) << (8 * i);
        } else expanded = uint64_t(imm) * 0x0101010101010101ull;
    } else {
        if (invert) return false;
        const uint32_t s = (imm & 0x80) << 24;
        const uint32_t e = ((imm & 0x40) ? 124u : 128u) | ((imm >> 4) & 3);
        expanded = uint64_t(s | (e << 23) | ((imm & 15) << 19)) * 0x0000000100000001ull;
    }
    auto result = neonRead(vfp, op.d, op.bytes());
    for (unsigned i = 0; i < op.bytes() / 8; ++i) {
        if (mode < 12 && (mode & 1)) {
            if (invert) result.halves[i] &= ~expanded;
            else result.halves[i] |= expanded;
        } else result.halves[i] = invert && mode < 14 ? ~expanded : expanded;
    }
    neonWrite(vfp, op.d, op.bytes(), result);
    return true;
}

bool neonImmediateShift(ArmVfpV2& vfp, uint32_t word, const NeonOperands& op) {
    const unsigned imm = ((word >> 16) & 63) | (word & 128 ? 64 : 0);
    if (imm < 8) return neonImmediate(vfp, word, op);
    const unsigned bits = 1u << (31 - __builtin_clz(imm));
    const unsigned right = 2 * bits - imm, left = imm - bits;
    const bool narrow = op.op == 8 || op.op == 9;
    const bool widen = op.op == 10;
    if ((narrow || widen) && bits == 64) return false;
    if (!op.reg(op.d, widen || (!narrow && op.q)) || !op.reg(op.m, narrow || (!widen && op.q))) return false;
    if (op.op == 14 || op.op == 15) {
        if (bits != 32 || (word & 128)) return false;
        auto result = neonRead(vfp, op.m, op.bytes());
        HostFPEnvironment environment(DefaultNaN | FlushZero | PreserveFlushedSign);
        uint32_t flags = 0;
        for (unsigned i = 0; i < op.bytes() / 4; ++i)
            result.put(32, i, neonConvertFixed(result.lane(32, i), op.op == 15, op.u, right, flags));
        vfp.fpscr |= flags;
        neonWrite(vfp, op.d, op.bytes(), result);
        return true;
    }
    const unsigned bytes = narrow ? 8 : widen ? 16 : op.bytes();
    const auto input = neonRead(vfp, op.m, narrow ? 16 : widen ? 8 : bytes);
    auto result = neonRead(vfp, op.d, bytes);
    const unsigned sourceBits = narrow ? 2 * bits : bits, destBits = widen ? 2 * bits : bits;
    for (unsigned i = 0; i < bytes * 8 / destBits; ++i) {
        const uint64_t raw = input.lane(sourceBits, i), old = result.lane(destBits, i);
        const auto value = op.integer(raw, sourceBits);
        uint64_t answer;
        switch (op.op) {
            case 0: case 1: case 2: case 3:
                answer = uint64_t(neonShiftRight(value, sourceBits, right, op.op & 2));
                if (op.op & 1) answer += old;
                break;
            case 4:
                if (!op.u) return false;
                answer = right == bits ? old : (old & ~laneMask(bits - right)) | (raw >> right);
                break;
            case 5:
                answer = raw << left;
                if (op.u && left) answer |= old & laneMask(left);
                break;
            case 6: case 7:
                if (op.op == 6 && !op.u) return false;
                answer = neonSaturate(vfp, (op.op == 6 ? signedLane(raw, bits) : value) * laneLimit(left),
                                      destBits, op.u);
                break;
            case 8: case 9: {
                const bool signToUnsigned = op.op == 8 && op.u;
                const auto original = signToUnsigned ? signedLane(raw, sourceBits) : value;
                const auto shifted = neonShiftRight(original, sourceBits, right, op.q);
                answer = op.op == 9 || signToUnsigned
                    ? neonSaturate(vfp, shifted, destBits, op.u) : uint64_t(shifted);
                break;
            }
            case 10:
                if (op.q) return false;
                answer = uint64_t(value * laneLimit(left));
                break;
            default: return false;
        }
        result.put(destBits, i, answer);
    }
    neonWrite(vfp, op.d, bytes, result);
    return true;
}

bool neonMisc(ArmVfpV2& vfp, uint32_t word, const NeonOperands& op) {
    const unsigned group = (word >> 16) & 3, detail = (word >> 7) & 31;
    const unsigned size = (word >> 18) & 3, bits = 8 << size;
    const unsigned bytes = op.bytes();
    if (group == 2 && detail >= 4 && detail <= 6) {  // Narrowing moves and maximum left shift.
        const bool widen = detail == 6;
        const unsigned kind = (word >> 6) & 3;
        if (size == 3 || (widen && kind != 0) || !op.reg(op.d, widen) || !op.reg(op.m, !widen))
            return false;
        const auto input = neonRead(vfp, op.m, widen ? 8 : 16);
        NeonVector result;
        for (unsigned i = 0; i < 64 / bits; ++i) {
            const uint64_t value = input.lane(widen ? bits : 2 * bits, i);
            uint64_t answer;
            if (widen) answer = value << bits;
            else if (!kind) answer = value;
            else answer = neonSaturate(vfp, kind == 3 ? WideLane(value) : signedLane(value, 2 * bits),
                                       bits, kind != 2);
            result.put(widen ? 2 * bits : bits, i, answer);
        }
        neonWrite(vfp, op.d, widen ? 16 : 8, result);
        return true;
    }
    if (!op.reg(op.d, op.q) || !op.reg(op.m, op.q) || size == 3) return false;
    const auto m = neonRead(vfp, op.m, bytes);
    auto result = neonRead(vfp, op.d, bytes);
    const unsigned lanes = bytes * 8 / bits;
    if (group == 2 && detail < 4) {
        if (detail == 0 && size != 0) return false;
        if (op.m == op.d) return detail == 0;
        const auto d = result;
        NeonVector second;
        for (unsigned i = 0; i < lanes; ++i) {
            if (detail == 0) {
                result.put(bits, i, m.lane(bits, i));
                second.put(bits, i, d.lane(bits, i));
            } else if (detail == 1) {
                const auto& source = i & 1 ? m : d;
                result.put(bits, i, source.lane(bits, i & ~1u));
                second.put(bits, i, source.lane(bits, i | 1));
            } else if (detail == 2) {
                const auto& source = i < lanes / 2 ? d : m;
                const unsigned index = (i % (lanes / 2)) * 2;
                result.put(bits, i, source.lane(bits, index));
                second.put(bits, i, source.lane(bits, index + 1));
            } else {
                const auto& source = i & 1 ? m : d;
                result.put(bits, i, source.lane(bits, i / 2));
                second.put(bits, i, source.lane(bits, lanes / 2 + i / 2));
            }
        }
        neonWrite(vfp, op.m, bytes, second);
    } else if (group == 0 && detail < 3) {
        const unsigned chunk = (64 >> detail) / bits;
        if (chunk < 2) return false;
        for (unsigned i = 0; i < lanes; ++i)
            result.put(bits, i, m.lane(bits, i / chunk * chunk + chunk - i % chunk - 1));
    } else if (group == 0 && (detail == 4 || detail == 5 || detail == 12 || detail == 13)) {
        const bool unsignedLanes = detail & 1, accum = detail & 8;
        for (unsigned i = 0; i < lanes / 2; ++i) {
            const auto a = m.lane(bits, i * 2), b = m.lane(bits, i * 2 + 1);
            const uint64_t value = unsignedLanes ? a + b : uint64_t(signedLane(a, bits) + signedLane(b, bits));
            result.put(2 * bits, i, value + (accum ? result.lane(2 * bits, i) : 0));
        }
    } else if (group == 0 && detail >= 8 && detail <= 11) {
        if (detail >= 10 && size != 0) return false;
        for (unsigned i = 0; i < lanes; ++i) {
            const uint64_t a = m.lane(bits, i);
            uint64_t resultLane;
            if (detail == 11) resultLane = ~a;
            else if (detail == 10) resultLane = __builtin_popcount(uint32_t(a));
            else {
                const uint32_t value = uint32_t(detail == 8 && (a >> (bits - 1)) ? (~a & laneMask(bits)) : a);
                const unsigned zeros = value ? unsigned(__builtin_clz(value)) - (32 - bits) : bits;
                resultLane = zeros - unsigned(detail == 8);
            }
            result.put(bits, i, resultLane);
        }
    } else if (group == 3 && detail >= 8 && detail <= 15) {
        if (bits != 32) return false;
        HostFPEnvironment environment(DefaultNaN | FlushZero | PreserveFlushedSign);
        uint32_t flags = 0;
        for (unsigned i = 0; i < lanes; ++i) {
            const uint32_t raw = m.lane(32, i);
            const uint32_t value = detail < 12 ? neonEstimate(raw, detail & 2, detail & 1, flags)
                : neonConvertFixed(raw, detail & 2, detail & 1, 0, flags);
            result.put(32, i, value);
        }
        vfp.fpscr |= flags;
    } else if ((group == 0 && detail >= 14) || group == 1) {
        if (group == 1 && detail >= 8 && (size != 2 || detail > 15)) return false;
        if (group == 1 && (detail == 5 || detail == 13)) return false;
        uint32_t flags = 0;
        for (unsigned i = 0; i < lanes; ++i) {
            const uint64_t raw = m.lane(bits, i);
            const WideLane value = signedLane(raw, bits);
            uint64_t answer;
            if (!group) answer = neonSaturate(vfp, detail == 14 && value > 0 ? value : -value, bits, false);
            else if (detail >= 8) {
                if (detail >= 14) answer = raw ^ (detail == 14 ? (raw & signBit<uint32_t>) : signBit<uint32_t>);
                else {
                    constexpr uint32_t mode = DefaultNaN | FlushZero | PreserveFlushedSign;
                    const auto input = processInput(uint32_t(raw), mode, flags);
                    if (isNaN(input)) {
                        if (detail != 10 || isSignallingNaN(input)) flags |= Invalid;
                        answer = 0;
                    } else {
                        const float f = fpBits<float>(input);
                        const bool yes = detail == 8 ? f > 0 : detail == 9 ? f >= 0 :
                                         detail == 10 ? f == 0 : detail == 11 ? f <= 0 : f < 0;
                        answer = yes ? ~0ull : 0;
                    }
                }
            } else if (detail >= 6) answer = uint64_t(detail == 6 && value > 0 ? value : -value);
            else {
                const bool yes = detail == 0 ? value > 0 : detail == 1 ? value >= 0 :
                                 detail == 2 ? value == 0 : detail == 3 ? value <= 0 : value < 0;
                answer = yes ? ~0ull : 0;
            }
            result.put(bits, i, answer);
        }
        vfp.fpscr |= flags;
    } else return false;
    neonWrite(vfp, op.d, bytes, result);
    return true;
}

bool neonExtractTableDup(ArmVfpV2& vfp, uint32_t word, const NeonOperands& op) {
    const bool table = op.u && op.op >= 8 && op.op < 12;
    const bool dup = op.u && op.op == 12;
    if (!op.reg(op.d, op.q && !table) || !op.reg(op.m, op.q && !table && !dup)) return false;
    const unsigned bytes = table ? 8 : op.bytes();
    auto result = neonRead(vfp, op.d, bytes);
    if (!op.u) {  // VEXT.
        if (!op.reg(op.n, op.q) || op.op >= bytes) return false;
        const auto n = neonRead(vfp, op.n, bytes), m = neonRead(vfp, op.m, bytes);
        for (unsigned i = 0; i < bytes; ++i) {
            const unsigned index = i + op.op;
            result.put(8, i, index < bytes ? n.lane(8, index) : m.lane(8, index - bytes));
        }
    } else if (op.op >= 8 && op.op < 12) {
        const unsigned count = (op.op & 3) + 1;
        if (op.n + count > op.limit) return false;
        const auto indices = neonRead(vfp, op.m);
        for (unsigned i = 0; i < 8; ++i) {
            const unsigned index = indices.lane(8, i);
            if (index < count * 8)
                result.put(8, i, neonRead(vfp, op.n + index / 8).lane(8, index & 7));
            else if (!op.q) result.put(8, i, 0);  // bit 6 selects VTBX rather than Q.
        }
        neonWrite(vfp, op.d, 8, result);
        return true;
    } else if (op.op == 12 && (word & 128) == 0) {
        const unsigned imm = (word >> 16) & 15;
        if (!imm || (imm & 7) == 0) return false;
        const unsigned size = __builtin_ctz(imm);
        const unsigned bits = 8 << size;
        const auto data = neonRead(vfp, op.m).lane(bits, imm >> (size + 1));
        for (unsigned i = 0; i < bytes * 8 / bits; ++i) result.put(bits, i, data);
    } else return neonMisc(vfp, word, op);
    neonWrite(vfp, op.d, bytes, result);
    return true;
}

template <typename T>
bool neonAccess(ArmCpu* cpu, T& data, uint32_t address, bool load) {
    uint_fast8_t fault = 0;
    const bool ok = load ? cpuPrvArm1136MemOp<sizeof(T), false, true, false>(
                               cpu, &data, address, cpu->privileged, &fault)
                         : cpuPrvArm1136MemOp<sizeof(T), true, true, false>(
                               cpu, &data, address, cpu->privileged, &fault);
    if (!ok) cpuPrvHandleMemErr<ARM_MEMORY_SYSTEM_ARM1136JFS>(cpu, address, !load, false, fault);
    return ok;
}

template <typename T>
bool neonElement(ArmCpu* cpu, uint64_t& value, uint32_t address, bool load) {
    if constexpr (sizeof(T) == 8) {
        // Without an alignment qualifier a 64-bit element may sit at any address; the 8-byte
        // access keeps LDRD's word rule, so off a word boundary this takes two unaligned words.
        if (address & 3) {
            uint32_t words[2] = {uint32_t(value), uint32_t(value >> 32)};
            for (unsigned i = 0; i < 2; ++i)
                if (!neonAccess(cpu, words[i], address + 4 * i, load)) return false;
            if (load) value = words[0] | uint64_t(words[1]) << 32;
            return true;
        }
    }
    T data = T(value);
    if (!neonAccess(cpu, data, address, load)) return false;
    if (load) value = data;
    return true;
}

bool neonMemory(ArmCpu* cpu, ArmVfpV2& vfp, uint32_t word, const NeonOperands& op) {
    if (word & 0x01100000) return false;
    const bool load = word & (1u << 21);
    const bool single = word & (1u << 23);
    const unsigned base = (word >> 16) & 15, indexReg = word & 15;
    if (base == 15) return false;
    unsigned size, align = 1, structures, repeats, stride, lane = 0;
    const bool duplicate = single && op.op >= 12;
    if (!single) {
        struct Layout { uint8_t structures, repeats, stride, maxAlign; };
        constexpr Layout layouts[] = {{4, 1, 1, 3}, {4, 1, 2, 3}, {1, 4, 1, 3}, {2, 2, 2, 3},
                                      {3, 1, 1, 1}, {3, 1, 2, 1}, {1, 3, 1, 1}, {1, 1, 1, 1},
                                      {2, 1, 1, 2}, {2, 1, 2, 2}, {1, 2, 1, 2}};
        if (op.op >= std::size(layouts)) return false;
        const auto layout = layouts[op.op];
        const unsigned alignment = (word >> 4) & 3;
        size = (word >> 6) & 3;
        if (alignment > layout.maxAlign || (size == 3 && layout.structures != 1)) return false;
        if (alignment) align = 4 << alignment;
        structures = layout.structures;
        repeats = layout.repeats;
        stride = layout.stride;
    } else {
        structures = (op.op & 3) + 1;
        if (duplicate) {
            if (!load) return false;
            size = (word >> 6) & 3;
            const bool alignment = word & 16;
            if (size == 3 && (structures != 4 || !alignment)) return false;
            if (alignment) {
                if (structures == 3 || (structures == 1 && size == 0)) return false;
                align = structures == 4 && size >= 2 ? 8 : structures << size;
            }
            if (size == 3) size = 2;
            stride = word & 32 ? 2 : 1;
            repeats = structures == 1 ? stride : 1;
        } else {
            size = op.op >> 2;
            const unsigned indexAlign = (word >> 4) & 15;
            lane = indexAlign >> (size + 1);
            stride = size && (indexAlign & (1u << size)) ? 2 : 1;
            repeats = 1;
            if (indexAlign & ((1u << size) - 1)) {
                if (structures == 3 || (structures == 1 && stride == 2)) return false;
                align = (1u << size) * (structures == 1 ? 1 : structures);
            }
        }
    }
    const unsigned elementBytes = 1u << size, bits = 8 * elementBytes;
    if (op.d + (structures - 1) * stride + repeats > op.limit) return false;
    const uint32_t original = cpu->regs[base];
    uint32_t address = original;
    if (align > 1 && (address & (align - 1))) {
        cpuPrvHandleMemErr<ARM_MEMORY_SYSTEM_ARM1136JFS>(cpu, address, !load, false, 1);
        return true;
    }
    const auto transfer = [&](unsigned d, unsigned element, bool fill) {
        auto result = neonRead(vfp, d);
        auto value = result.lane(bits, element);
        bool ok;
        switch (size) {
            case 0: ok = neonElement<uint8_t>(cpu, value, address, load); break;
            case 1: ok = neonElement<uint16_t>(cpu, value, address, load); break;
            case 2: ok = neonElement<uint32_t>(cpu, value, address, load); break;
            default: ok = neonElement<uint64_t>(cpu, value, address, load); break;
        }
        if (!ok) return false;
        address += elementBytes;
        if (load) {
            if (fill) {
                for (unsigned i = 0; i < 64 / bits; ++i) result.put(bits, i, value);
                if (structures == 1 && repeats == 2) neonWrite(vfp, d + 1, 8, result);
            } else result.put(bits, element, value);
            neonWrite(vfp, d, 8, result);
        }
        return true;
    };
    if (single) {
        for (unsigned i = 0; i < structures; ++i)
            if (!transfer(op.d + i * stride, lane, duplicate)) return true;
    } else {
        for (unsigned r = 0; r < repeats; ++r)
            for (unsigned e = 0; e < 64 / bits; ++e)
                for (unsigned i = 0; i < structures; ++i)
                    if (!transfer(op.d + r + i * stride, e, false)) return true;
    }
    if (indexReg != 15) cpu->regs[base] = indexReg == 13 ? address : original + cpu->regs[indexReg];
    return true;
}

}  // namespace

bool armNeonV7Execute(ArmCpu* cpu, ArmVfpV2& vfp, uint32_t word) {
    const uint32_t cpacr = cp15MMUArm1136CoprocessorAccess(cpu->cp15.cp15mmu);
    if (cpu->model != ArmCpuModel::cortexA8 || !(vfp.fpexc & Enable) || (vfp.fpexc & Exception) ||
        (cpacr & (1u << 31)) || !accessPermitted(cpu, true))
        return false;
    const NeonOperands op(word, cpacr & (1u << 30) ? 16 : 32);
    if ((word & 0xff000000) == 0xf4000000) return neonMemory(cpu, vfp, word, op);
    if ((word & 0xfe000000) != 0xf2000000) return false;
    if (!(word & (1u << 23))) return neonSame(vfp, op);
    if (op.o) return neonImmediateShift(vfp, word, op);
    if (op.size == 3) return neonExtractTableDup(vfp, word, op);
    if (!op.q) return neonDifferent(vfp, op);
    return neonScalar(vfp, op);
}
