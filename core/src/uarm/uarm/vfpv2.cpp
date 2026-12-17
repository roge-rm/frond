//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "vfpv2.h"

#include "CPU_internal.h"
#include "cp15mmu.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <type_traits>

#if defined(__clang__)
#pragma STDC FENV_ACCESS ON
#elif defined(__GNUC__)
#pragma GCC optimize ("rounding-math", "fp-contract=off")
#endif

namespace {

template <typename To, typename From>
To fpBits(From from) {
    static_assert(sizeof(To) == sizeof(From));
    To result;
    std::memcpy(&result, &from, sizeof(result));
    return result;
}

constexpr uint32_t FpscrMask = 0xf3f79f9fu;
constexpr uint32_t FpscrFlags = 0x0000009fu;
constexpr uint32_t Nzcv = 0xf0000000u;
constexpr uint32_t Enable = 1u << 30;
constexpr uint32_t Exception = 1u << 31;
constexpr uint32_t InexactEnable = 1u << 12;
constexpr uint32_t FpexcMask = 0xd000078du;
constexpr uint32_t DefaultNaN = 1u << 25;
constexpr uint32_t FlushZero = 1u << 24;

bool accessPermitted(const ArmCpu* cpu, bool doublePrecision) {
    const uint32_t cpacr = cp15MMUArm1136CoprocessorAccess(cpu->cp15.cp15mmu);
    if (cpu->model == ArmCpuModel::cortexA8 && ((cpacr >> 20) & 3) != ((cpacr >> 22) & 3))
        return false;
    const unsigned access = (cpacr >> (doublePrecision ? 22 : 20)) & 3;
    return access == 3 || (access == 1 && cpu->privileged);
}

bool systemTransfer(ArmCpu* cpu, ArmVfpV2& vfp, uint32_t instr) {
    const bool read = instr & (1u << 20);
    const bool enabled = vfp.fpexc & Enable;
    const unsigned target = (instr >> 12) & 15;
    const unsigned reg = (instr >> 16) & 15;
    if (target == 15 && (!read || reg != 1)) return false;

    const uint32_t midr = cp15MMUArm1136MainId(cpu->cp15.cp15mmu);
    const bool newerCore = (midr >> 20) & 15;
    const bool a8 = cpu->model == ArmCpuModel::cortexA8;
    uint32_t value;
    switch (reg) {
        case 0:  // FPSID
            if ((!enabled || a8) && !cpu->privileged) return false;
            if (!read) return true;
            value = a8 ? 0x410330c3 : 0x410120b0 | (newerCore ? ((midr & 15) >= 5 ? 5 : 3) : 2);
            break;
        case 1:  // FPSCR
            if (!enabled || (vfp.fpexc & Exception)) return false;
            if (!read) {
                vfp.fpscr = cpu->regs[target] & (a8 ? (FpscrMask & ~0x9f00u) | 0x08000000u : FpscrMask);
                return true;
            }
            value = vfp.fpscr;
            break;
        case 6:  // MVFR1
        case 7:  // MVFR0
            if (!newerCore || ((!enabled || a8) && !cpu->privileged)) return false;
            if (!read) return a8;
            value = reg == 7 ? (a8 ? 0x11110222 : 0x11111111) : (a8 ? 0x00011111 : 0);
            break;
        case 8:  // FPEXC
        case 9:  // FPINST
        case 10: {  // FPINST2
            if (!cpu->privileged || (a8 && reg != 8)) return false;
            uint32_t& selected = reg == 8 ? vfp.fpexc : reg == 9 ? vfp.fpinst : vfp.fpinst2;
            if (!read) {
                selected = cpu->regs[target];
                if (reg == 8) selected &= a8 ? (Enable | Exception) : FpexcMask;
                return true;
            }
            value = selected;
            break;
        }
        default:
            return false;
    }
    if (target == 15)
        cpuPrvSetPSRhi8(cpu, (cpuPrvMaterializeCPSR(cpu) & ~Nzcv) | (value & Nzcv));
    else
        cpu->regs[target] = value;
    return true;
}

bool coreTransfer(ArmCpu* cpu, ArmVfpV2& vfp, uint32_t instr, bool doublePrecision) {
    const bool read = instr & (1u << 20);
    const unsigned target = (instr >> 12) & 15;
    const uint32_t cpacr = cp15MMUArm1136CoprocessorAccess(cpu->cp15.cp15mmu);
    const bool a8 = cpu->model == ArmCpuModel::cortexA8;
    const bool d32 = a8 && !(cpacr & (1u << 30));

    if ((instr & 0x0f000000) == 0x0e000000) {
        if (target == 15) return false;
        if (a8 && doublePrecision && (instr & (1u << 4))) {
            const unsigned reg = ((instr >> 16) & 15) | ((instr >> 3) & 16);
            if (!d32 && reg >= 16) return false;
            const unsigned lane = ((instr >> 21) & 1) * 4 + ((instr >> 5) & 3);
            const bool simd = !(cpacr & (1u << 31));
            if ((instr & 0x0f900f5f) == 0x0e800b10 && simd) {  // VDUP from a core register.
                const bool quad = instr & (1u << 21);
                if (quad && (reg & 1)) return false;
                const uint32_t value = cpu->regs[target];
                const uint32_t lanes = instr & (1u << 22) ? (value & 255) * 0x01010101 :
                                       instr & (1u << 5) ? (value & 65535) * 0x00010001 : value;
                for (unsigned i = 0; i < (quad ? 4u : 2u); ++i) vfp.singles[reg * 2 + i] = lanes;
                return true;
            }
            if ((instr & 0x0f000f1f) != 0x0e000b10) return false;
            const unsigned size = (instr & (1u << 22)) ? 8 : (instr & (1u << 5)) ? 16 : 32;
            if (size != 32 && !simd) return false;
            if ((size == 32 && (instr & 0x00400060)) || (!read && (instr & (1u << 23))))
                return false;
            const unsigned bit = size == 8 ? lane * 8 : size == 16 ? (lane & ~1u) * 8 : (lane & 4) * 8;
            uint32_t& part = vfp.singles[reg * 2 + bit / 32];
            const unsigned shift = bit & 31;
            const uint32_t mask = size == 32 ? ~0u : (1u << size) - 1;
            if (read) {
                uint32_t value = (part >> shift) & mask;
                if (size < 32 && !(instr & (1u << 23)) && (value & (1u << (size - 1)))) value |= ~mask;
                cpu->regs[target] = value;
            } else {
                part = (part & ~(mask << shift)) | ((cpu->regs[target] & mask) << shift);
            }
            return true;
        }
        if (doublePrecision ? (instr & 0x0fc00fff) != 0x0e000b10 : (instr & 0x0fe00f7f) != 0x0e000a10)
            return false;
        const unsigned half = doublePrecision ? (instr >> 21) & 1 : (instr >> 7) & 1;
        const unsigned single = 2 * ((instr >> 16) & 15) + half;
        if (read)
            cpu->regs[target] = vfp.singles[single];
        else
            vfp.singles[single] = cpu->regs[target];
        return true;
    }
    if ((instr & 0x0fe00ed0) != 0x0c400a10) return false;
    const unsigned second = (instr >> 16) & 15;
    const unsigned extra = (instr >> 5) & 1;
    const unsigned reg = instr & 15;
    const unsigned single = doublePrecision ? (reg + extra * 16) * 2 : reg * 2 + extra;
    if (target == 15 || second == 15 || (read && target == second) ||
        single >= (doublePrecision && d32 ? 63u : 31u))
        return false;

    if (read) {
        cpu->regs[target] = vfp.singles[single];
        cpu->regs[second] = vfp.singles[single + 1];
    } else {
        vfp.singles[single] = cpu->regs[target];
        vfp.singles[single + 1] = cpu->regs[second];
    }
    return true;
}

bool transferWord(ArmCpu* cpu, uint32_t& word, uint32_t address, bool load) {
    uint_fast8_t fsr = 1;
    uint32_t value = word;
    if ((address & 3) || !cpuMemOpGuest(cpu, &value, address, 4, !load, &fsr)) {
        cpuDataAbortExternal(cpu, address, 4, !load, fsr);
        return false;
    }
    if (load) word = value;
    return true;
}

bool memoryTransfer(ArmCpu* cpu, ArmVfpV2& vfp, uint32_t instr, bool doublePrecision) {
    const bool pre = instr & (1u << 24);
    const bool up = instr & (1u << 23);
    const bool extra = instr & (1u << 22);
    const bool writeBack = instr & (1u << 21);
    const bool load = instr & (1u << 20);
    const unsigned baseReg = (instr >> 16) & 15;
    const unsigned reg = (instr >> 12) & 15;
    const unsigned imm = instr & 255;
    const bool singleTransfer = pre && !writeBack;
    const bool a8 = cpu->model == ArmCpuModel::cortexA8;
    const bool d32 = a8 && !(cp15MMUArm1136CoprocessorAccess(cpu->cp15.cp15mmu) & (1u << 30));
    const bool context = !singleTransfer && doublePrecision && (imm & 1);
    const unsigned words = singleTransfer ? (doublePrecision ? 2 : 1) : imm - unsigned(context);
    const unsigned first = doublePrecision ? (reg + unsigned(extra) * 16) * 2 : reg * 2 + unsigned(extra);
    if ((!singleTransfer && (pre == up || (pre && !writeBack))) || (writeBack && baseReg == 15) ||
        (!load && baseReg == 15) || !words || first + words > (doublePrecision && d32 && !context ? 64u : 32u))
        return false;

    const bool bigEndian = cpuPrvMaterializeCPSR(cpu) & (1u << 9);
    const uint32_t pc = cpu->T ? (cpu->curInstrPC + 4) & ~3u : cpu->curInstrPC + 8;
    const uint32_t base = baseReg == 15 ? pc : cpu->regs[baseReg];
    const uint32_t offset = imm * 4;
    const uint32_t finalBase = up ? base + offset : base - offset;
    uint32_t address = singleTransfer || pre ? finalBase : base;
    // FSTMX/FLDMX use format 1. The extra word is unused in format 1.
    for (unsigned i = 0; i < words; ++i, address += 4) {
        unsigned index = first + i;
        if (bigEndian && doublePrecision) index ^= 1;
        if (!transferWord(cpu, vfp.singles[index], address, load)) return true;
    }
    if (writeBack) cpu->regs[baseReg] = finalBase;
    return true;
}

constexpr uint32_t Invalid = 1;
constexpr uint32_t DivideByZero = 2;
constexpr uint32_t Overflow = 4;
constexpr uint32_t Underflow = 8;
constexpr uint32_t Inexact = 16;
constexpr uint32_t InputDenormal = 1u << 7;
constexpr uint32_t InputDenormalEnable = InputDenormal << 8;
constexpr uint32_t PreserveFlushedSign = 1u << 19;

class HostFPEnvironment {
public:
    explicit HostFPEnvironment(uint32_t fpscr) {
        std::fegetenv(&previous);
        std::fesetenv(FE_DFL_ENV);
        constexpr int rounding[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
        std::fesetround(rounding[(fpscr >> 22) & 3]);
    }

    ~HostFPEnvironment() { std::fesetenv(&previous); }
    HostFPEnvironment(const HostFPEnvironment&) = delete;
    HostFPEnvironment& operator=(const HostFPEnvironment&) = delete;

private:
    std::fenv_t previous;
};

uint32_t hostExceptionFlags() {
    const int flags = std::fetestexcept(FE_ALL_EXCEPT);
    return ((flags & FE_INVALID) ? Invalid : 0) | ((flags & FE_DIVBYZERO) ? DivideByZero : 0) |
           ((flags & FE_OVERFLOW) ? Overflow : 0) | ((flags & FE_UNDERFLOW) ? Underflow : 0) |
           ((flags & FE_INEXACT) ? Inexact : 0);
}

template <typename U>
constexpr U signBit = U{1} << (sizeof(U) * 8 - 1);

template <typename U>
constexpr unsigned fractionBits = sizeof(U) == 4 ? 23 : 52;

template <typename U>
constexpr U exponentMask = (signBit<U> - 1) & ~((U{1} << fractionBits<U>) - 1);

template <typename U>
constexpr U quietBit = U{1} << (fractionBits<U> - 1);

template <typename U>
using Float = std::conditional_t<sizeof(U) == 4, float, double>;

template <typename U>
U readFP(const ArmVfpV2& vfp, unsigned reg) {
    if constexpr (sizeof(U) == 4)
        return vfp.singles[reg];
    else
        return U(vfp.singles[reg * 2]) | (U(vfp.singles[reg * 2 + 1]) << 32);
}

template <typename U>
void writeFP(ArmVfpV2& vfp, unsigned reg, U value) {
    if constexpr (sizeof(U) == 4)
        vfp.singles[reg] = value;
    else {
        vfp.singles[reg * 2] = uint32_t(value);
        vfp.singles[reg * 2 + 1] = uint32_t(value >> 32);
    }
}

template <typename U>
bool isNaN(U bits) {
    return (bits & ~signBit<U>) > exponentMask<U>;
}

template <typename U>
bool isSignallingNaN(U bits) {
    return isNaN(bits) && !(bits & quietBit<U>);
}

template <typename U>
bool isSubnormal(U bits) {
    const U magnitude = bits & ~signBit<U>;
    return magnitude && magnitude < (U{1} << fractionBits<U>);
}

template <typename U>
U processInput(U bits, uint32_t fpscr, uint32_t& flags) {
    if ((fpscr & (FlushZero | InputDenormalEnable)) && isSubnormal(bits)) {
        flags |= InputDenormal;
        if (fpscr & FlushZero) return fpscr & PreserveFlushedSign ? bits & signBit<U> : 0;
    }
    return bits;
}

template <typename U>
U processOutput(U bits, uint32_t fpscr, uint32_t& flags) {
    if ((fpscr & FlushZero) && (isSubnormal(bits) || (flags & Underflow))) {
        flags = (flags & ~Inexact) | Underflow;
        return fpscr & PreserveFlushedSign ? bits & signBit<U> : 0;
    }
    return bits;
}

// VFP11 reports an enabled arithmetic exception on the next VFP instruction.
// Encode the remaining vector and leave its destination untouched for the guest handler.
bool finishArithmetic(ArmVfpV2& vfp, uint32_t flags, uint32_t instr, unsigned remaining = 1) {
    uint32_t enabled = (vfp.fpscr >> 8) & FpscrFlags;
    if (vfp.fpscr & FlushZero) enabled &= ~Underflow;
    if (flags & enabled) {
        uint32_t cause = flags & 0x8d;
        if (flags & enabled & InputDenormal) {
            // IDC sticks in FPSCR even though the arithmetic has yet to run.
            vfp.fpscr |= InputDenormal;
            cause = vfp.fpscr & FlushZero ? 0 : InputDenormal;  // FPEXC.INV
        }
        vfp.fpexc = Enable | Exception | (((remaining + 6) & 7) << 8) | cause;
        vfp.fpinst = (instr & 0x0fffffff) | 0xe0000000;
        return false;
    }
    vfp.fpscr |= flags;
    return true;
}

enum class Arithmetic { add, subtract, multiply, divide };

template <typename U>
U arithmetic(Arithmetic op, U a, U b, uint32_t fpscr, uint32_t& flags) {
    a = processInput(a, fpscr, flags);
    b = processInput(b, fpscr, flags);
    if ((flags & InputDenormal) && (fpscr & InputDenormalEnable)) return 0;
    if (isSignallingNaN(a) || isSignallingNaN(b)) flags |= Invalid;
    if (isNaN(a) || isNaN(b)) {
        if (fpscr & DefaultNaN) return exponentMask<U> | quietBit<U>;
        if (isSignallingNaN(a)) return a | quietBit<U>;
        if (isSignallingNaN(b)) return b | quietBit<U>;
        return isNaN(a) ? a : b;
    }

    volatile Float<U> lhs = fpBits<Float<U>>(a);
    volatile Float<U> rhs = fpBits<Float<U>>(b);
    const auto evaluate = [&]() -> Float<U> {
        switch (op) {
            case Arithmetic::add: return lhs + rhs;
            case Arithmetic::subtract: return lhs - rhs;
            case Arithmetic::multiply: return lhs * rhs;
            case Arithmetic::divide: return lhs / rhs;
        }
        std::abort();
    };
    const U bits = fpBits<U>(evaluate());
    uint32_t raised = hostExceptionFlags();
    // VFP11 tests for a tiny result before rounding in flush-to-zero mode.
    constexpr U minNormal = U{1} << fractionBits<U>;
    if ((fpscr & FlushZero) && (raised & Inexact) && (bits & ~signBit<U>) == minNormal) {
        const int rounding = std::fegetround();
        std::fesetround(FE_TOWARDZERO);
        const U truncated = fpBits<U>(evaluate());
        std::fesetround(rounding);
        if ((truncated & ~signBit<U>) < minNormal) raised |= Underflow;
    }
    const U result = isNaN(bits) ? exponentMask<U> | quietBit<U> : processOutput(bits, fpscr, raised);
    flags |= raised;
    std::feclearexcept(FE_ALL_EXCEPT);
    return result;
}

template <typename U>
U binaryResult(unsigned op, U a, U b, U acc, uint32_t fpscr, uint32_t& flags) {
    switch (op) {
        case 6: return arithmetic(Arithmetic::add, a, b, fpscr, flags);
        case 7: return arithmetic(Arithmetic::subtract, a, b, fpscr, flags);
        case 8: return arithmetic(Arithmetic::divide, a, b, fpscr, flags);
    }
    U product = arithmetic(Arithmetic::multiply, a, b, fpscr, flags);
    if (op & 1) product ^= signBit<U>;
    if (op >= 4) return product;

    // VFPv2 multiply-accumulate rounds multiplication and addition separately.
    if (op & 2) acc ^= signBit<U>;
    uint32_t addFlags = 0;
    const U result = arithmetic(Arithmetic::add, acc, product, fpscr, addFlags);
    flags |= addFlags;
    return result;
}

template <typename U>
uint32_t compareResult(U a, U b, bool signalAllNaNs, uint32_t fpscr, uint32_t& flags) {
    // VFPv3 flushes compare inputs like any other; VFP11 compares them as they are.
    if (fpscr & PreserveFlushedSign) {
        a = processInput(a, fpscr, flags);
        b = processInput(b, fpscr, flags);
    }
    if ((fpscr & InputDenormalEnable) && (isSubnormal(a) || isSubnormal(b))) {
        flags |= InputDenormal;
        return 0;
    }
    if (isNaN(a) || isNaN(b)) {
        if (signalAllNaNs || isSignallingNaN(a) || isSignallingNaN(b)) flags |= Invalid;
        return 0x30000000;
    }
    const Float<U> lhs = fpBits<Float<U>>(a);
    const Float<U> rhs = fpBits<Float<U>>(b);
    if (lhs == rhs) return 0x60000000;
    return lhs < rhs ? 0x80000000 : 0x20000000;
}

template <typename U>
void convertPrecision(ArmVfpV2& vfp, unsigned dest, U source, uint32_t fpscr, uint32_t instr) {
    using Other = std::conditional_t<sizeof(U) == 4, uint64_t, uint32_t>;
    uint32_t flags = 0;
    Other result;
    if (isNaN(source)) {
        if (isSignallingNaN(source)) flags |= Invalid;
        result = exponentMask<Other> | quietBit<Other>;
        if (!(vfp.fpscr & DefaultNaN)) {
            result |= (source & signBit<U>) ? signBit<Other> : 0;
            const U payload = source & (quietBit<U> - 1);
            if constexpr (sizeof(U) < sizeof(Other))
                result |= Other(payload) << (fractionBits<Other> - fractionBits<U>);
            else
                result |= Other(payload >> (fractionBits<U> - fractionBits<Other>));
        }
    } else {
        volatile Float<U> input = fpBits<Float<U>>(processInput(source, fpscr, flags));
        result = fpBits<Other>(static_cast<Float<Other>>(input));
        flags |= hostExceptionFlags();
        result = processOutput(result, fpscr, flags);
    }
    if (finishArithmetic(vfp, flags, instr)) writeFP(vfp, dest, result);
}

template <typename U>
void convertFromInt(ArmVfpV2& vfp, unsigned dest, uint32_t source, bool isSigned, uint32_t instr) {
    volatile uint32_t input = source;
    const Float<U> result = isSigned ? static_cast<Float<U>>(fpBits<int32_t>(uint32_t(input)))
                                     : static_cast<Float<U>>(input);
    if (finishArithmetic(vfp, hostExceptionFlags(), instr))
        writeFP(vfp, dest, fpBits<U>(result));
}

template <typename U>
void convertToInt(ArmVfpV2& vfp, unsigned dest, U source, bool isSigned, bool truncate, uint32_t fpscr,
                  uint32_t instr) {
    uint32_t flags = 0;
    uint32_t result = 0;
    if (isNaN(source)) {
        flags = Invalid;
    } else {
        const Float<U> input = fpBits<Float<U>>(processInput(source, fpscr, flags));
        const double rounded = truncate ? std::trunc(input) : std::nearbyint(input);
        const double min = isSigned ? -2147483648.0 : 0.0;
        const double max = isSigned ? 2147483647.0 : 4294967295.0;
        if (rounded < min || rounded > max) flags |= Invalid;
        else if (rounded != input) flags |= Inexact;
        const double bounded = std::clamp(rounded, min, max);
        result = isSigned ? uint32_t(int32_t(bounded)) : uint32_t(bounded);
    }
    if (finishArithmetic(vfp, flags, instr)) vfp.singles[dest] = result;
}

unsigned vectorNext(unsigned reg, unsigned bankSize, unsigned stride) {
    return (reg & ~(bankSize - 1)) | ((reg + stride) & (bankSize - 1));
}

template <typename U>
bool dataProcessing(ArmVfpV2& vfp, uint32_t instr, bool a8, bool d32) {
    constexpr bool dp = sizeof(U) == 8;
    constexpr unsigned bankSize = dp ? 4 : 8;
    const bool dHigh = instr & (1u << 22);
    const bool nHigh = instr & (1u << 7);
    const bool mHigh = instr & (1u << 5);
    const bool odd = instr & (1u << 6);
    const unsigned dField = (instr >> 12) & 15;
    const unsigned nField = (instr >> 16) & 15;
    const unsigned mField = instr & 15;
    const unsigned opcode = ((instr >> 21) & 4) | ((instr >> 20) & 3);
    unsigned d = dp ? dField + (d32 && dHigh ? 16 : 0) : dField * 2 + dHigh;
    unsigned n = dp ? nField + (d32 && nHigh ? 16 : 0) : nField * 2 + nHigh;
    unsigned m = dp ? mField + (d32 && mHigh ? 16 : 0) : mField * 2 + mHigh;
    const bool unary = opcode == 7;
    if (opcode > 4 && !unary) return false;
    if (opcode == 4 && odd) return false;
    if (dp && !d32 && ((dHigh && (!unary || (nField != 7 && nField != 12 && nField != 13))) ||
               (mHigh && (!unary || nField != 8)) || (!unary && nHigh)))
        return false;

    HostFPEnvironment environment(vfp.fpscr);
    // VFPv3 flushes to a zero of the input's sign, VFP11 to +0. Only mode bits are read from this
    // copy, so the flag updates below don't need to reach it.
    const uint32_t fpscr = vfp.fpscr | (a8 ? PreserveFlushedSign : 0);

    if (unary) {
        if (!odd) {
            if (!a8 || (instr & 0xf0) || (dp && !d32 && dHigh)) return false;
            const unsigned imm = nField * 16 + mField;
            const U sign = (imm & 0x80) ? signBit<U> : 0;
            constexpr unsigned expBits = sizeof(U) == 4 ? 8 : 11;
            const U exponent = ((imm & 0x40) ? (U{1} << (expBits - 1)) - 4 : U{1} << (expBits - 1))
                               | (imm >> 4 & 3);
            writeFP(vfp, d, sign | (exponent << fractionBits<U>) | (U(imm & 15) << (fractionBits<U> - 4)));
            return true;
        }
        if (a8 && (nField == 10 || nField == 11 || nField == 14 || nField == 15)) {
            const bool isSigned = !(nField & 1), toFixed = nField & 4;
            const unsigned width = nHigh ? 32 : 16;
            const int fraction = int(width) - int(mField * 2 + mHigh);
            if (fraction < 0) return false;
            const U source = readFP<U>(vfp, d);
            uint32_t flags = 0;
            U result;
            if (toFixed) {
                double value = std::ldexp(double(fpBits<Float<U>>(processInput(source, fpscr, flags))), fraction);
                const double lo = isSigned ? -std::ldexp(1., width - 1) : 0;
                const double hi = std::ldexp(1., width - unsigned(isSigned)) - 1;
                const bool nan = isNaN(source);
                if (nan || value < lo || value > hi) flags |= Invalid;
                else if (value != std::trunc(value)) flags |= Inexact;
                value = nan ? 0 : std::clamp(value, lo, hi);
                result = isSigned ? U(int64_t(value)) : U(value);
            } else {
                const uint32_t integer = uint32_t(source);
                const double value = isSigned ? double(width == 32 ? int32_t(integer) : int16_t(integer))
                                              : double(width == 32 ? integer : uint16_t(integer));
                volatile double scaled = std::ldexp(value, -fraction);
                result = fpBits<U>(static_cast<Float<U>>(scaled));
                flags |= hostExceptionFlags();
            }
            if (finishArithmetic(vfp, flags, instr)) writeFP(vfp, d, result);
            return true;
        }
        const auto value = readFP<U>(vfp, m);
        switch (nField) {
            case 4:
            case 5: {
                if (nField == 5 && (mField || mHigh)) return false;
                uint32_t flags = 0;
                const uint32_t nzcv = compareResult(readFP<U>(vfp, d), nField == 4 ? value : U{0}, nHigh,
                                                    fpscr, flags);
                if (finishArithmetic(vfp, flags, instr)) vfp.fpscr = (vfp.fpscr & ~Nzcv) | nzcv;
                return true;
            }
            case 7:
                if (!nHigh || (!dp && !d32 && dHigh)) return false;
                convertPrecision(vfp, dp ? dField * 2 + dHigh : dField + (d32 && dHigh ? 16 : 0), value, fpscr, instr);
                return true;
            case 8:
                convertFromInt<U>(vfp, d, vfp.singles[mField * 2 + mHigh], nHigh, instr);
                return true;
            case 12:
            case 13:
                convertToInt(vfp, dField * 2 + dHigh, value, nField == 13, nHigh, fpscr, instr);
                return true;
            case 0:
            case 1:
                break;
            default:
                return false;
        }
    }

    const unsigned length = d < bankSize || (a8 && d >= 16 && dp) ? 1 : ((vfp.fpscr >> 16) & 7) + 1;
    const unsigned step = (vfp.fpscr >> 20) & 3;
    const unsigned stride = step == 3 ? 2 : 1;
    if ((length > 1 && step != 0 && step != 3) || length * stride > bankSize) return false;

    for (unsigned i = 0; i < length; ++i) {
        uint32_t flags = 0;
        U result;
        const U value = readFP<U>(vfp, m);
        if (!unary) {
            result = binaryResult(opcode * 2 + unsigned(odd), readFP<U>(vfp, n), value,
                                  opcode < 2 ? readFP<U>(vfp, d) : U{0}, fpscr, flags);
        } else if (nField == 0) {
            result = nHigh ? value & ~signBit<U> : value;
        } else if (!nHigh) {
            result = value ^ signBit<U>;
        } else if (isNaN(value)) {
            if (isSignallingNaN(value)) flags |= Invalid;
            result = (vfp.fpscr & DefaultNaN) ? exponentMask<U> | quietBit<U> : value | quietBit<U>;
        } else {
            volatile Float<U> input = fpBits<Float<U>>(processInput(value, fpscr, flags));
            const U bits = fpBits<U>(std::sqrt(Float<U>(input)));
            flags |= hostExceptionFlags();
            result = isNaN(bits) ? exponentMask<U> | quietBit<U> : processOutput(bits, fpscr, flags);
        }
        // FPINST points to the iteration where the exception was detected.
        uint32_t current = instr & ~((15u << 12) | (15u << 16) | 15u | (1u << 22) | (1u << 5));
        if (!unary) current &= ~(1u << 7);
        const auto field = [](unsigned reg) { return dp ? reg : reg >> 1; };
        current |= (field(d) << 12) | ((unary ? nField : field(n)) << 16) | field(m);
        if constexpr (!dp) {
            current |= ((d & 1) << 22) | ((m & 1) << 5);
            if (!unary) current |= (n & 1) << 7;
        }
        if (!finishArithmetic(vfp, flags, current, length - i)) break;
        writeFP(vfp, d, result);
        std::feclearexcept(FE_ALL_EXCEPT);
        d = vectorNext(d, bankSize, stride);
        n = vectorNext(n, bankSize, stride);
        if (m >= bankSize) m = vectorNext(m, bankSize, stride);
    }
    return true;
}

}  // namespace

#include "neon_v7.ipp"

bool armVfpV2Execute(ArmCpu* cpu, ArmVfpV2& vfp, uint32_t instr) {
    const bool doublePrecision = instr & (1u << 8);
    const bool a8 = cpu->model == ArmCpuModel::cortexA8;
    const bool d32 = a8 && !(cp15MMUArm1136CoprocessorAccess(cpu->cp15.cp15mmu) & (1u << 30));
    if ((instr >> 28) == 15 || !accessPermitted(cpu, doublePrecision)) return false;
    if ((instr & 0x0fe00fff) == 0x0ee00a10) return systemTransfer(cpu, vfp, instr);
    if (!(vfp.fpexc & Enable) || (vfp.fpexc & Exception)) return false;
    if ((instr & 0x0f000010) == 0x0e000010 || (instr & 0x0fe00000) == 0x0c400000)
        return coreTransfer(cpu, vfp, instr, doublePrecision);
    if ((instr & 0x0f000010) == 0x0e000000) {
        // IXE bounces the current data-processing opcode without setting FPEXC.EX.
        if (vfp.fpscr & InexactEnable) return false;
        return doublePrecision ? dataProcessing<uint64_t>(vfp, instr, a8, d32)
                               : dataProcessing<uint32_t>(vfp, instr, a8, d32);
    }
    if ((instr & 0x0e000000) == 0x0c000000) return memoryTransfer(cpu, vfp, instr, doublePrecision);
    return false;
}
