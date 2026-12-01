#include "dynarmic/frontend/SH3/translate.h"

#include <cstdlib>

#include "dynarmic/frontend/A32/a32_ir_emitter.h"
#include "dynarmic/frontend/A32/a32_types.h"
#include "sh3_decode.h"
#include "dynarmic/ir/acc_type.h"
#include "dynarmic/ir/cond.h"

namespace Dynarmic::SH3 {

bool Translate(A32::IREmitter& ir, uint16_t word, unsigned index, bool dependentRead) {
    const auto op = decode(word);
    // The shared emitters store SH-3 guest words in the A32 extended register array.
    const unsigned n = (word >> 8) & 15;
    const unsigned m = (word >> 4) & 15;
    constexpr unsigned sr = 16, mach = 17, macl = 18, pr = 19;
    const auto get = [&](unsigned reg) { return IR::U32{ir.GetExtendedRegister(A32::ExtReg(reg))}; };
    const auto set = [&](unsigned reg, const IR::U32& val) {
        ir.SetExtendedRegister(A32::ExtReg(reg), val);
    };
    const auto clear = ir.Imm1(false);
    const auto one = ir.Imm32(1);
    const auto zero = ir.Imm32(0);
    const auto literal = [&] {
        if (index < literalExtRegs) return get(firstLiteralExtReg + index);
        return ir.GetRegister(A32::Reg(index - literalExtRegs));
    };
    const auto read = [&](const IR::U32& address, unsigned size) -> IR::U32 {
        if (!dependentRead) return literal();
        switch (size) {
        case 1: return ir.SignExtendByteToWord(ir.ReadMemory8(address, IR::AccType::NORMAL));
        case 2: return ir.SignExtendHalfToWord(ir.ReadMemory16(address, IR::AccType::NORMAL));
        default: return ir.ReadMemory32(address, IR::AccType::NORMAL);
        }
    };
    const auto imm = ir.Imm32(word & 255);
    const auto simm = ir.Imm32((uint32_t(word & 255) ^ 128u) - 128u);
    const auto t = [&] { return IR::U32{ir.And(get(sr), one)}; };
    const auto sign = [&](const IR::U32& value) { return IR::U32{ir.LogicalShiftRight(value, ir.Imm8(31))}; };
    const auto flags = [&](uint32_t mask, const IR::U32& bits) {
        set(sr, ir.Or(ir.And(get(sr), ir.Imm32(~mask)), bits));
    };
    const auto compare = [&](IR::Cond cond, const IR::U32& lhs, const IR::U32& rhs) {
        ir.SetCpsrNZCV(ir.NZCVFrom(ir.Sub(lhs, rhs)));
        return ir.ConditionalSelect(cond, one, zero);
    };
    const auto compareT = [&](IR::Cond cond, const IR::U32& lhs, const IR::U32& rhs) {
        flags(1, compare(cond, lhs, rhs));
    };

    switch (op) {
    case Op::loadPcWord: case Op::loadPcLong: set(n, literal()); break;
    case Op::loadIndirect: set(n, read(get(m), 1u << (word & 3))); break;
    case Op::loadIndexed: set(n, read(ir.Add(get(m), get(0)), 1u << (word & 3))); break;
    case Op::loadDisplacement: set(n, read(ir.Add(get(m), ir.Imm32((word & 15) * 4)), 4)); break;
    case Op::loadPostincrement: {
        const unsigned size = 1u << (word & 3);
        const auto address = get(m);
        const auto value = read(address, size);
        if (n != m) set(m, ir.Add(address, ir.Imm32(size)));
        set(n, value);
        break;
    }
    case Op::loadR0Displacement: {
        const unsigned size = 1u << (n & 3);
        set(0, read(ir.Add(get(m), ir.Imm32((word & 15) * size)), size));
        break;
    }
    case Op::loadGbr: {
        const unsigned size = 1u << (n & 3);
        set(0, read(ir.Add(get(gbrExtReg), ir.Imm32((word & 255) * size)), size));
        break;
    }
    case Op::loadGbrRegister: set(gbrExtReg, get(n)); break;
    case Op::storeGbrRegister: set(n, get(gbrExtReg)); break;
    case Op::mova: set(0, literal()); break;
    case Op::movImmediate: set(n, simm); break;
    case Op::movRegister: set(n, get(m)); break;
    case Op::movT: set(n, ir.And(get(sr), one)); break;
    case Op::addImmediate: set(n, ir.Add(get(n), simm)); break;
    case Op::add: set(n, ir.Add(get(n), get(m))); break;
    case Op::sub: set(n, ir.Sub(get(n), get(m))); break;
    case Op::neg: set(n, ir.Sub(zero, get(m))); break;
    case Op::addC: case Op::subC: case Op::negC: {
        // Keep SH's T bit in an integer register. Dynarmic's ARM64 ADC/SBC
        // inputs expect a packed NZCV carry, rather than an arbitrary IR U1.
        const auto lhs = ir.ZeroExtendWordToLong(op == Op::negC ? zero : get(n));
        const auto rhs = ir.Add(ir.ZeroExtendWordToLong(get(m)), ir.ZeroExtendWordToLong(t()));
        const IR::U64 wide{op == Op::addC ? ir.Add(lhs, rhs) : ir.Sub(lhs, rhs)};
        set(n, ir.LeastSignificantWord(wide));
        flags(1, ir.And(ir.MostSignificantWord(wide).result, one));
        break;
    }
    case Op::addV: case Op::subV: {
        const auto lhs = get(n), rhs = get(m);
        const IR::U32 result{op == Op::addV ? ir.Add(lhs, rhs) : ir.Sub(lhs, rhs)};
        const auto signDiff = ir.Eor(lhs, rhs);
        const auto overflow = ir.And(ir.Eor(lhs, result), op == Op::addV ? ir.Not(signDiff) : signDiff);
        set(n, result);
        flags(1, sign(IR::U32{overflow}));
        break;
    }
    case Op::cmpEq: compareT(IR::Cond::EQ, get(n), get(m)); break;
    case Op::cmpHs: compareT(IR::Cond::CS, get(n), get(m)); break;
    case Op::cmpGe: compareT(IR::Cond::GE, get(n), get(m)); break;
    case Op::cmpHi: compareT(IR::Cond::HI, get(n), get(m)); break;
    case Op::cmpGt: compareT(IR::Cond::GT, get(n), get(m)); break;
    case Op::cmpPz: compareT(IR::Cond::GE, get(n), zero); break;
    case Op::cmpPl: compareT(IR::Cond::GT, get(n), zero); break;
    case Op::cmpImmediate: compareT(IR::Cond::EQ, get(0), simm); break;
    case Op::cmpStr: {
        const auto diff = ir.Eor(get(n), get(m));
        // (x - 0x01010101) & ~x & 0x80808080 tests for a zero byte.
        const auto high = ir.AndNot(ir.Sub(diff, ir.Imm32(0x01010101)), diff);
        compareT(IR::Cond::NE, IR::U32{ir.And(high, ir.Imm32(0x80808080))}, zero);
        break;
    }
    case Op::test: compareT(IR::Cond::EQ, IR::U32{ir.And(get(n), get(m))}, zero); break;
    case Op::testImmediate: compareT(IR::Cond::EQ, IR::U32{ir.And(get(0), imm)}, zero); break;
    case Op::bitAnd: set(n, ir.And(get(n), get(m))); break;
    case Op::bitXor: set(n, ir.Eor(get(n), get(m))); break;
    case Op::bitOr: set(n, ir.Or(get(n), get(m))); break;
    case Op::bitNot: set(n, ir.Not(get(m))); break;
    case Op::andImmediate: set(0, ir.And(get(0), imm)); break;
    case Op::xorImmediate: set(0, ir.Eor(get(0), imm)); break;
    case Op::orImmediate: set(0, ir.Or(get(0), imm)); break;
    case Op::decrementTest: {
        const auto result = ir.Sub(get(n), one);
        set(n, result);
        compareT(IR::Cond::EQ, IR::U32{result}, zero);
        break;
    }
    case Op::extract: set(n, ir.ExtractRegister(get(n), get(m), ir.Imm8(16))); break;
    case Op::swapByte: {
        const auto val = get(m);
        const auto half = ir.ZeroExtendHalfToWord(ir.ByteReverseHalf(ir.LeastSignificantHalf(val)));
        set(n, ir.Or(half, ir.And(val, ir.Imm32(0xffff0000))));
        break;
    }
    case Op::swapWord: set(n, ir.RotateRight(get(m), ir.Imm8(16))); break;
    case Op::zeroByte: set(n, ir.And(get(m), ir.Imm32(255))); break;
    case Op::zeroWord: set(n, ir.And(get(m), ir.Imm32(65535))); break;
    case Op::extendByte: set(n, ir.SignExtendByteToWord(ir.LeastSignificantByte(get(m)))); break;
    case Op::extendWord: set(n, ir.SignExtendHalfToWord(ir.LeastSignificantHalf(get(m)))); break;
    case Op::rotateLeft: case Op::rotateCarryLeft: case Op::shiftLeft: {
        const auto old = get(n);
        const auto top = sign(old);
        const auto low = op == Op::rotateLeft ? top : op == Op::rotateCarryLeft ? t() : zero;
        set(n, ir.Or(ir.LogicalShiftLeft(old, ir.Imm8(1)), low));
        flags(1, top);
        break;
    }
    case Op::rotateRight: case Op::rotateCarryRight: case Op::shiftRight:
    case Op::shiftArithmeticRight: {
        const auto old = get(n);
        const IR::U32 low{ir.And(old, one)};
        const auto top = op == Op::rotateRight ? low : op == Op::rotateCarryRight ? t() : zero;
        const auto result = op == Op::shiftArithmeticRight ? ir.ArithmeticShiftRight(old, ir.Imm8(1))
                            : ir.Or(ir.LogicalShiftRight(old, ir.Imm8(1)),
                                    ir.LogicalShiftLeft(top, ir.Imm8(31)));
        set(n, result);
        flags(1, low);
        break;
    }
    case Op::shiftLeft2: set(n, ir.LogicalShiftLeft(get(n), ir.Imm8(2))); break;
    case Op::shiftLeft8: set(n, ir.LogicalShiftLeft(get(n), ir.Imm8(8))); break;
    case Op::shiftLeft16: set(n, ir.LogicalShiftLeft(get(n), ir.Imm8(16))); break;
    case Op::shiftRight2: set(n, ir.LogicalShiftRight(get(n), ir.Imm8(2))); break;
    case Op::shiftRight8: set(n, ir.LogicalShiftRight(get(n), ir.Imm8(8))); break;
    case Op::shiftRight16: set(n, ir.LogicalShiftRight(get(n), ir.Imm8(16))); break;
    case Op::shiftArithmeticDynamic: case Op::shiftLogicalDynamic: {
        const auto amount = get(m);
        const auto left = ir.And(amount, ir.Imm32(31));
        const auto right = ir.Sub(ir.Imm32(32), left);
        const auto rightResult = op == Op::shiftArithmeticDynamic
                                 ? ir.ArithmeticShiftRight(get(n), ir.LeastSignificantByte(right), clear).result
                                 : ir.LogicalShiftRight(get(n), ir.LeastSignificantByte(right), clear).result;
        ir.SetCpsrNZCV(ir.NZCVFrom(ir.Sub(amount, zero)));
        set(n, ir.ConditionalSelect(IR::Cond::MI, rightResult,
                                     IR::U32{ir.LogicalShiftLeftMasked(get(n), left)}));
        break;
    }
    case Op::mulLong: set(macl, ir.Mul(get(n), get(m))); break;
    case Op::mulUnsignedWord: case Op::mulSignedWord: {
        const auto extend = [&](unsigned reg) {
            const auto half = ir.LeastSignificantHalf(get(reg));
            return op == Op::mulSignedWord ? ir.SignExtendHalfToWord(half) : ir.ZeroExtendHalfToWord(half);
        };
        set(macl, ir.Mul(extend(n), extend(m)));
        break;
    }
    case Op::dmulUnsigned: case Op::dmulSigned: {
        const auto extend = [&](unsigned reg) {
            return op == Op::dmulSigned ? ir.SignExtendWordToLong(get(reg)) : ir.ZeroExtendWordToLong(get(reg));
        };
        const IR::U64 product = ir.Mul(extend(n), extend(m));
        set(mach, ir.MostSignificantWord(product).result);
        set(macl, ir.LeastSignificantWord(product));
        break;
    }
    case Op::storeSystem: set(n, get(m == 0 ? mach : m == 1 ? macl : pr)); break;
    case Op::loadSystem: set(m == 0 ? mach : m == 1 ? macl : pr, get(n)); break;
    case Op::clearMac: set(mach, zero); set(macl, zero); break;
    case Op::clearS: flags(2, zero); break;
    case Op::setS: flags(2, ir.Imm32(2)); break;
    case Op::clearT: flags(1, zero); break;
    case Op::setT: flags(1, one); break;
    case Op::div0u: flags(0x301, zero); break;
    case Op::div0s: {
        const auto left = get(n), right = get(m);
        const auto q = ir.And(ir.LogicalShiftRight(left, ir.Imm8(23)), ir.Imm32(0x100));
        const auto mode = ir.And(ir.LogicalShiftRight(right, ir.Imm8(22)), ir.Imm32(0x200));
        const auto bit = ir.LogicalShiftRight(ir.Eor(left, right), ir.Imm8(31));
        flags(0x301, ir.Or(ir.Or(q, mode), bit));
        break;
    }
    case Op::div1: {
        const auto status = get(sr);
        const auto left = get(n);
        const auto shifted = ir.Or(ir.LogicalShiftLeft(left, ir.Imm8(1)), ir.And(status, one));
        const auto divisor = n == m ? IR::U32{shifted} : get(m);
        const auto mode = ir.And(ir.LogicalShiftRight(status, ir.Imm8(9)), one);
        const auto oldQ = ir.And(ir.LogicalShiftRight(status, ir.Imm8(8)), one);
        const auto added = ir.Add(shifted, divisor);
        const auto subtracted = ir.Sub(shifted, divisor);
        const auto borrow = compare(IR::Cond::HI, subtracted, shifted);
        const auto carry = compare(IR::Cond::CC, added, shifted);
        ir.SetCpsrNZCV(ir.NZCVFrom(ir.Sub(oldQ, mode)));
        const auto result = ir.ConditionalSelect(IR::Cond::EQ, IR::U32{subtracted}, IR::U32{added});
        const auto wrapped = ir.ConditionalSelect(IR::Cond::EQ, borrow, carry);
        const auto q = ir.Eor(ir.Eor(ir.LogicalShiftRight(left, ir.Imm8(31)), wrapped), mode);
        const auto bit = ir.Eor(ir.Eor(q, mode), one);
        flags(0x101, ir.Or(ir.LogicalShiftLeft(q, ir.Imm8(8)), bit));
        set(n, result);
        break;
    }
    case Op::nop: break;
    default: return false;
    }
    return true;
}

void TranslateExit(A32::IREmitter& ir, const Jit::Words& words, unsigned count) {
    constexpr auto pc = A32::ExtReg(20);
    constexpr auto pr = A32::ExtReg(19);
    const IR::U32 start{ir.GetExtendedRegister(pc)};
    const auto last = decode(words[count - 1]);
    const IR::U32 next{ir.Add(start, ir.Imm32(count * 2))};
    const auto conditionalTarget = [&](uint16_t word, Op op, unsigned baseOffset) {
        const uint32_t offset = ((word & 255u) ^ 128u) - 128u;
        const IR::U32 taken{ir.Add(next, ir.Imm32(baseOffset + offset * 2))};
        const IR::U32 sr{ir.GetExtendedRegister(A32::ExtReg(16))};
        const IR::U32 bit{ir.And(sr, ir.Imm32(1))};
        // The slot may replace SR.T, so expose the branch's input T to the timing model.
        ir.SetRegister(A32::Reg(branchTReg), bit);
        ir.SetCpsrNZCV(ir.NZCVFrom(ir.Sub(bit, ir.Imm32(branchesOnT(op)))));
        return ir.ConditionalSelect(IR::Cond::EQ, taken, next);
    };
    if (isJitConditional(last)) {
        ir.SetExtendedRegister(pc, conditionalTarget(words[count - 1], last, 2));
        return;
    }
    if (count < 2 || !hasJitDelaySlot(decode(words[count - 2]))) {
        ir.SetExtendedRegister(pc, next);
        return;
    }

    const uint16_t word = words[count - 2];
    const auto op = decode(word);
    IR::U32 target;
    switch (op) {
    case Op::btDelay: case Op::bfDelay: target = conditionalTarget(word, op, 0); break;
    case Op::bra: case Op::bsr: {
        const uint32_t offset = ((word & 0xfff) ^ 0x800u) - 0x800u;
        target = ir.Add(next, ir.Imm32(offset * 2));
        break;
    }
    case Op::braf: case Op::bsrf:
        target = ir.Add(next, ir.GetExtendedRegister(A32::ExtReg((word >> 8) & 15)));
        break;
    case Op::rts:
        target = ir.GetExtendedRegister(pr);
        break;
    default:
        target = ir.GetExtendedRegister(A32::ExtReg((word >> 8) & 15));
        break;
    }
    if (op == Op::bsr || op == Op::bsrf || op == Op::jsr) ir.SetExtendedRegister(pr, next);
    ir.SetExtendedRegister(pc, target);
    if (!Translate(ir, words[count - 1], count - 1)) std::abort();
}

}  // namespace Dynarmic::SH3
