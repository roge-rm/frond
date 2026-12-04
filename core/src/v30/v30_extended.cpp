#include "v30_cpu.h"
#include "v30_cost.h"

namespace v30 {

unsigned Cpu::adjustPacked(unsigned value, bool subtract) {
    const bool low = (flags & AF) || (value & 15) > 9;
    // The half carry selects the high-digit threshold on the V20 and V30.
    const bool high = (flags & CF) || value > ((flags & AF) ? 0x9f : 0x99);
    const unsigned correction = (low ? 6 : 0) + (high ? 0x60 : 0);
    value = alu(subtract ? 5 : 0, value, correction, false);
    flag(AF, low);
    flag(CF, high);
    return value;
}

void Cpu::decimal(uint8_t opcode) {
    const unsigned al = reg(AX, false);
    switch (opcode) {
        case 0x27: case 0x2f:
            setReg(AX, false, adjustPacked(al, opcode == 0x2f));
            break;
        case 0x37: case 0x3f: {
            const bool adjust = (flags & AF) || (al & 15) > 9;
            const unsigned adjusted = alu(opcode == 0x37 ? 0 : 5, al, adjust ? 6 : 0, false);
            if (adjust) r[AX] += opcode == 0x37 ? 0x100 : -0x100;
            setReg(AX, false, adjusted & 15);
            flag(AF | CF, adjust);
            break;
        }
        case 0xd4: {
            const unsigned base = fetch();
            r[AX] = base ? ((al / base) << 8) | (al % base) : 0xff00 | al;
            alu(4, r[AX] & 255, 255, false);
            break;
        }
        case 0xd5:
            fetch();
            r[AX] = alu(0, al, ((r[AX] >> 8) * 10) & 255, false);
            break;
    }
}

void Cpu::shift(uint8_t opcode) {
    const bool word = opcode & 1;
    const uint8_t mr = fetch();
    const unsigned kind = (mr >> 3) & 7;
    const Operand dest = decode(mr);
    const unsigned value = get(dest, word);
    unsigned count = 1;
    if (opcode < 0xd0) count = fetch();
    if (opcode == 0xd2 || opcode == 0xd3) count = reg(CX, false);
    const bool single = opcode == 0xd0 || opcode == 0xd1;
    coreClocks = single ? cost::operand(2, 14, dest.reg) :
                          cost::operand(7, 17, dest.reg) + count;
    if (!count && !dest.reg && word && (dest.offset & 1)) extraClocks += cost::busCycle;
    if (count) put(dest, word, shiftValue(value, kind, word, count));
}

unsigned Cpu::shiftValue(unsigned value, unsigned kind, bool word, unsigned count) {
    const unsigned mask = word ? 0xffff : 0xff;
    const unsigned sign = (mask + 1) >> 1;
    bool carry = flags & CF;
    const bool right = kind == 1 || kind == 3 || kind == 5 || kind == 7;
    for (unsigned i = 0; i < count; ++i) {
        const bool out = value & (right ? 1 : sign);
        switch (kind) {
            case 0: value = ((value << 1) | out) & mask; break;
            case 1: value = (value >> 1) | (out ? sign : 0); break;
            case 2: value = ((value << 1) | carry) & mask; break;
            case 3: value = (value >> 1) | (carry ? sign : 0); break;
            case 4: case 6: value = (value << 1) & mask; break;
            case 5: value >>= 1; break;
            case 7: value = (value >> 1) | (value & sign); break;
        }
        carry = out;
    }
    flag(CF, carry);
    flag(OF, right ? ((value ^ (value << 1)) & sign) != 0 : bool(value & sign) != carry);
    if (kind >= 4) {
        szp(value, word);
        flag(AF, false);
    }
    return value;
}

void Cpu::multiplyDivide(uint8_t opcode) {
    const bool word = opcode & 1;
    const unsigned bits = word ? 16 : 8;
    const unsigned mask = (1u << bits) - 1;
    const uint8_t mr = fetch();
    const unsigned kind = (mr >> 3) & 7;
    const Operand src = decode(mr);
    constexpr unsigned registerClocks[2][8] = {
        {4, 4, 2, 2, 21, 36, 19, 31},
        {4, 4, 2, 2, 29, 44, 25, 40},
    };
    constexpr unsigned memoryExtra[] = {7, 7, 14, 14, 6, 6, 6, 6};
    coreClocks = registerClocks[word][kind] + (src.reg ? 0 : memoryExtra[kind]);
    const unsigned operand = get(src, word);
    if (kind <= 1) {
        alu(4, operand, word ? fetch16() : fetch(), word);
    } else if (kind == 2) {
        put(src, word, ~operand);
    } else if (kind == 3) {
        put(src, word, alu(5, 0, operand, word));
    } else {
        const unsigned low = reg(AX, word);
        const int signedLow = word ? int16_t(low) : int8_t(low);
        const int signedOperand = word ? int16_t(operand) : int8_t(operand);
        if (kind <= 5) {
            const uint32_t product = kind == 4 ? low * operand : uint32_t(signedLow * signedOperand);
            if (kind == 4 && product > mask) ++coreClocks;
            if (word) r[DX] = product >> 16;
            r[AX] = product;
            const int truncated = word ? int16_t(product) : int8_t(product);
            const bool overflow = kind == 4 ? product > mask : signedLow * signedOperand != truncated;
            // Signed multiply leaves the flags from its final doubling step.
            if (kind == 5) alu(0, product & mask, product & mask, word);
            flag(CF | OF, overflow);
            return;
        }
        const uint32_t dividend = word ? (uint32_t(r[DX]) << 16) | r[AX] : r[AX];
        const int64_t numerator = kind == 6 ? int64_t(dividend) :
                                              word ? int32_t(dividend) : int16_t(dividend);
        const int denominator = kind == 6 ? int(operand) : signedOperand;
        const uint32_t magnitude = numerator < 0 ? -numerator : numerator;
        const unsigned divisor = denominator < 0 ? -denominator : denominator;
        // A division trap saves the flags from the comparison that failed.
        alu(7, magnitude >> bits, divisor, word);
        if ((magnitude >> bits) >= divisor) {
            interrupt(0);
            return;
        }
        const int64_t quotient = numerator / denominator;
        if (kind == 7) {
            const unsigned absoluteQuotient = magnitude / divisor;
            alu(4, absoluteQuotient, mask, word);
            if (absoluteQuotient >= (1u << (bits - 1))) {
                interrupt(0);
                return;
            }
        }
        const unsigned remainder = numerator % denominator;
        setReg(AX, word, unsigned(quotient));
        setReg(word ? DX : 4, word, remainder);
    }
}

void Cpu::decimalString(uint8_t opcode) {
    const bool subtract = opcode != 0x20;
    const unsigned digits = reg(CX, false);
    unsigned bytes = uint8_t(digits + 1) >> 1;
    if (!bytes) bytes = 65536;  // The internal 16-bit loop counter wraps.
    coreClocks = 7 + 19 * bytes;
    const unsigned source = overrideSeg >= 0 ? overrideSeg : DS;
    bool zero = true;
    flag(CF, false);
    for (unsigned i = 0; i < bytes; ++i) {
        const unsigned a = mem(ES, r[DI] + i, false);
        const unsigned b = mem(source, r[SI] + i, false);
        const unsigned sum = alu(subtract ? 3 : 2, a, b, false);
        const unsigned adjusted = adjustPacked(sum, subtract);
        if (opcode != 0x26) store(ES, r[DI] + i, false, adjusted);
        zero &= sum == 0;
    }
    flag(AF | SF, flags & CF);
    flag(OF, false);
    flag(ZF | PF, zero);
}

Result Cpu::bitField(uint8_t opcode) {
    const uint8_t mr = fetch();
    if (mr < 0xc0) return Result::unsupported;
    const unsigned posReg = mr & 7;
    const unsigned pos = reg(posReg, false) & 15;
    const unsigned len = 1 + ((opcode & 8 ? fetch() : reg((mr >> 3) & 7, false)) & 15);
    const bool extract = opcode & 2;
    // NEC lists operand-dependent ranges for these forms.
    coreClocks = extract ? ((opcode & 8) ? 21 : 26) + len + (pos + len > 16 ? 12 : 0)
                         : ((opcode & 8) ? 67 : 31) + 2 * len + (pos + len > 16 ? 24 : 0);
    const unsigned seg = extract ? (overrideSeg >= 0 ? overrideSeg : DS) : ES;
    auto &index = r[extract ? SI : DI];
    const unsigned mask = (1u << len) - 1;
    // INS updates the bit offset before reading AX, including offsets in AL or AH.
    setReg(posReg, false, (pos + len) & 15);
    unsigned data = mem(seg, index, true);
    if (pos + len > 16) data |= uint32_t(mem(seg, index + 2, true)) << 16;
    if (extract) {
        r[AX] = (data >> pos) & mask;
    } else {
        data = (data & ~(mask << pos)) | ((r[AX] & mask) << pos);
        store(seg, index, true, data);
        if (pos + len > 16) store(seg, index + 2, true, data >> 16);
    }
    if (pos + len >= 16) index += 2;
    const int remaining = (extract ? 16 : 15) - int(pos + len);
    szp(uint8_t(remaining), false);
    flag(CF, remaining < 0);
    flag(AF | OF, false);
    return Result::ok;
}

Result Cpu::extended(uint8_t opcode) {
    if (opcode == 0xc0 || opcode == 0xc1 || (opcode >= 0xd0 && opcode <= 0xd3)) {
        shift(opcode);
    } else if (opcode == 0xf6 || opcode == 0xf7) {
        multiplyDivide(opcode);
    } else if (opcode != 0x0f) {
        switch (opcode) {
            case 0x27: case 0x2f: case 0x37: case 0x3f: case 0xd4: case 0xd5:
                decimal(opcode);
                break;
            default: return Result::unsupported;
        }
    } else {
        const uint8_t sub = fetch();
        if (sub >= 0x10 && sub <= 0x1f) {
            const uint8_t mr = fetch();
            const Operand dest = decode(mr);
            constexpr unsigned registers[] = {3, 5, 4, 4};
            constexpr unsigned memory[] = {12, 14, 13, 18};
            const auto kind = (sub >> 1) & 3;
            coreClocks = (dest.reg ? registers[kind] : memory[kind]) + bool(sub & 8);
            const bool word = sub & 1;
            const unsigned pos = sub & 8 ? fetch() : reg(CX, false);
            const unsigned mask = 1u << (pos & (word ? 15 : 7));
            unsigned value = get(dest, word);
            switch ((sub >> 1) & 3) {
                case 0: alu(4, value, mask, word); return Result::ok;
                case 1: value &= ~mask; break;
                case 2: value |= mask; break;
                case 3: value ^= mask; break;
            }
            put(dest, word, value);
        } else if (sub == 0x20 || sub == 0x22 || sub == 0x26) {
            decimalString(sub);
        } else if (sub == 0x28 || sub == 0x2a) {
            const Operand dest = decode(fetch());
            coreClocks = sub == 0x28 ? cost::operand(25, 26, dest.reg) : cost::operand(29, 31, dest.reg);
            const unsigned value = get(dest, false);
            const unsigned al = reg(AX, false);
            if (sub == 0x28) {
                put(dest, false, (value << 4) | (al & 15));
                setReg(AX, false, (al << 4) | (value >> 4));
            } else {
                put(dest, false, (value >> 4) | (al << 4));
                setReg(AX, false, value);
            }
        } else if (sub == 0x31 || sub == 0x33 || sub == 0x39 || sub == 0x3b) {
            return bitField(sub);
        } else if (sub == 0xff) {
            fetch();
            coreClocks = cost::interrupt;
            return Result::brkem;
        } else {
            return Result::unsupported;
        }
    }
    return Result::ok;
}

}
