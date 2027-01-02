uint32_t Cpu::shift(unsigned op, unsigned bytes, uint32_t value, unsigned count) {
    const unsigned bits = bytes * 8;
    count &= 31;
    if (op < 2) count %= bits;
    if (op == 2 || op == 3) count %= bits + 1;
    if (!count) return value;
    const auto original = value;
    bool carry = s.eflags & CF;
    for (unsigned i = 0; i < count; ++i) {
        const bool oldCarry = carry;
        if (op == 0 || op == 2 || op == 4 || op == 6) {
            carry = value & sign(bytes);
            value <<= 1;
            if (op == 0) value |= carry;
            if (op == 2) value |= oldCarry;
        } else {
            carry = value & 1;
            value >>= 1;
            if (op == 3 && oldCarry) value |= sign(bytes);
            if (op == 1 && carry) value |= sign(bytes);
            if (op == 7) value |= original & sign(bytes);
        }
        value &= mask(bytes);
    }
    setFlag(CF, carry);
    if (op >= 4) setSzp(value, bytes);
    if (count == 1) {
        if (op == 5) setFlag(OF, original & sign(bytes));
        else if (op == 7) setFlag(OF, false);
        else if (op == 1 || op == 3) setFlag(OF, (value ^ (value << 1)) & sign(bytes));
        else setFlag(OF, bool(value & sign(bytes)) != carry);
    }
    return value;
}

void Cpu::string(unsigned op) {
    const unsigned width = op & 1 ? operandBytes : 1;
    uint32_t count = getReg(ECX, addressBytes);
    if (repeat && !count) return;
    const auto change = s.eflags & DF ? uint32_t(0) - width : width;
    const auto si = getReg(ESI, addressBytes);
    const auto di = getReg(EDI, addressBytes);
    const Operand src{0, segmentOverride < 0 ? unsigned(DS) : unsigned(segmentOverride), si, false};
    const Operand dst{0, ES, di, false};
    const auto port = uint16_t(s.regs[EDX]);
    if (op >= 0x6c && op <= 0x6f && cpl() > ((s.eflags & IOPL) >> 12)) throw Fault{13, 0};
    switch (op & ~1u) {
        case 0x6c:
            checkWrite(memoryAddress(dst, width, true), width);
            put(dst, width, bus.in(port, width));
            setReg(EDI, addressBytes, di + change);
            break;
        case 0x6e:
            bus.out(port, width, get(src, width));
            setReg(ESI, addressBytes, si + change);
            break;
        case 0xa4:
            put(dst, width, get(src, width));
            setReg(ESI, addressBytes, si + change);
            setReg(EDI, addressBytes, di + change);
            break;
        case 0xa6: {
            const auto lhs = get(src, width);
            alu(7, width, lhs, get(dst, width));
            setReg(ESI, addressBytes, si + change);
            setReg(EDI, addressBytes, di + change);
            break;
        }
        case 0xaa:
            put(dst, width, getReg(EAX, width));
            setReg(EDI, addressBytes, di + change);
            break;
        case 0xac:
            setReg(EAX, width, get(src, width));
            setReg(ESI, addressBytes, si + change);
            break;
        case 0xae:
            alu(7, width, getReg(EAX, width), get(dst, width));
            setReg(EDI, addressBytes, di + change);
            break;
    }
    if (repeat) {
        setReg(ECX, addressBytes, --count);
        const bool compare = (op & 0xfe) == 0xa6 || (op & 0xfe) == 0xae;
        if (count && (!compare || (bool(s.eflags & ZF) == (repeat == 0xf3))))
            s.eip = start;
    }
}

bool Cpu::execute(unsigned op) {
    const auto width = operandBytes;
    const auto codeBytes = s.segments[CS].wide() ? 4u : 2u;
    const auto relative = [this](unsigned dispBytes, unsigned ipBytes) {
        const auto disp = extend(fetch(dispBytes), dispBytes);
        jump(s.eip + disp, ipBytes);
    };
    const auto checkIO = [this] {
        if (cpl() > ((s.eflags & IOPL) >> 12)) throw Fault{13, 0};
    };
    const auto incdec = [this](unsigned kind, unsigned bytes, uint32_t value) {
        const bool carry = s.eflags & CF;
        const auto result = alu(kind ? 5 : 0, bytes, value, 1);
        setFlag(CF, carry);
        return result;
    };
    const auto binary = op >> 3;
    if (op < 0x40 && (op & 7) < 6) {
        const unsigned size = op & 1 ? width : 1;
        if (op & 4) {
            if (lock) throw Fault{6, 0};
            const auto value = alu(binary, size, getReg(EAX, size), fetch(size));
            if (binary != 7) setReg(EAX, size, value);
        } else {
            const auto modrm = fetch();
            const Operand mem = decode(modrm), reg{(modrm >> 3) & 7, 0, 0, true};
            const auto dst = op & 2 ? reg : mem;
            const auto src = op & 2 ? mem : reg;
            if (lock && (dst.reg || binary == 7)) throw Fault{6, 0};
            const auto result = alu(binary, size, get(dst, size, binary != 7), get(src, size));
            if (binary != 7) put(dst, size, result);
        }
        return true;
    }
    if (lock && op != 0x0f && op != 0x80 && op != 0x81 && op != 0x82 && op != 0x83 &&
        op != 0x86 && op != 0x87 && op != 0xf6 && op != 0xf7 && op != 0xfe && op != 0xff)
        throw Fault{6, 0};
    if (op >= 0x40 && op <= 0x4f) {
        setReg(op & 7, width, incdec(op & 8, width, getReg(op & 7, width)));
        return true;
    }
    if (op >= 0x50 && op <= 0x57) { push(width, getReg(op & 7, width)); return true; }
    if (op >= 0x58 && op <= 0x5f) { setReg(op & 7, width, pop(width)); return true; }
    if (op >= 0x70 && op <= 0x7f) {
        if (condition(op & 15)) relative(1, codeBytes);
        else fetch();
        return true;
    }
    if (op >= 0x91 && op <= 0x97) {
        const auto acc = getReg(EAX, width);
        setReg(EAX, width, getReg(op & 7, width));
        setReg(op & 7, width, acc);
        return true;
    }
    if (op >= 0xb0 && op <= 0xbf) {
        const unsigned size = op & 8 ? width : 1;
        setReg(op & 7, size, fetch(size));
        return true;
    }
    switch (op) {
        case 0x06: case 0x0e: case 0x16: case 0x1e:
            push(width, s.segments[op >> 3].selector);
            break;
        case 0x07: case 0x17: case 0x1f:
            loadSegment(op >> 3, uint16_t(pop(width)));
            if (op == 0x17) s.interruptShadow = afterSs;
            break;
        case 0x0f: { const auto ext = fetch(); opcode = 0x0f00 | ext; return extended(ext); }
        case 0x27: case 0x2f: {
            const bool subtract = op == 0x2f;
            const auto old = getReg(EAX, 1);
            auto value = old;
            const bool oldCarry = s.eflags & CF;
            const bool adjustLow = (old & 15) > 9 || (s.eflags & AF);
            if (adjustLow) value += subtract ? -6 : 6;
            const bool adjustHigh = old > 0x99 || oldCarry;
            if (adjustHigh) value += subtract ? -0x60 : 0x60;
            setFlag(AF, adjustLow);
            setFlag(CF, adjustHigh || (subtract && adjustLow && old < 6));
            setReg(EAX, 1, value);
            setSzp(value, 1);
            break;
        }
        case 0x37: case 0x3f: {
            auto value = getReg(EAX, 2);
            const bool adjust = (value & 15) > 9 || (s.eflags & AF);
            if (adjust) value += op == 0x37 ? 0x106 : -0x106;
            setFlag(AF | CF, adjust);
            setReg(EAX, 2, value & 0xff0f);
            break;
        }
        case 0x60: {
            const auto saved = getReg(ESP, width);
            for (unsigned i = 0; i < 8; ++i) push(width, i == ESP ? saved : getReg(i, width));
            break;
        }
        case 0x61:
            for (unsigned i = 8; i > 0; --i) {
                const auto value = pop(width);
                if (i - 1 != ESP) setReg(i - 1, width, value);
            }
            break;
        case 0x62: {
            const auto modrm = fetch();
            auto limit = decode(modrm);
            if (limit.reg) throw Fault{6, 0};
            const auto lower = signedValue(get(limit, width), width);
            limit.offset += width;
            const auto upper = signedValue(get(limit, width), width);
            const auto value = signedValue(getReg((modrm >> 3) & 7, width), width);
            if (value < lower || value > upper) throw Fault{5, 0};
            break;
        }
        case 0x63: {
            if (!protectedMode()) throw Fault{6, 0};
            const auto modrm = fetch();
            const auto dst = decode(modrm);
            const auto selector = get(dst, 2, true);
            const auto sourceRpl = getReg((modrm >> 3) & 7, 2) & 3;
            const bool increase = (selector & 3) < sourceRpl;
            if (increase) put(dst, 2, (selector & ~3u) | sourceRpl);
            setFlag(ZF, increase);
            break;
        }
        case 0x68: push(width, fetch(width)); break;
        case 0x6a: push(width, extend(fetch(), 1)); break;
        case 0x69: case 0x6b: {
            const auto modrm = fetch();
            const auto src = decode(modrm);
            const auto immWidth = op == 0x69 ? width : 1;
            const auto imm = signedValue(fetch(immWidth), immWidth);
            const auto result = signedValue(get(src, width), width) * imm;
            const auto clipped = uint32_t(result) & mask(width);
            setReg((modrm >> 3) & 7, width, clipped);
            setFlag(CF | OF, result != signedValue(clipped, width));
            break;
        }
        case 0x6c: case 0x6d: case 0x6e: case 0x6f:
        case 0xa4: case 0xa5: case 0xa6: case 0xa7:
        case 0xaa: case 0xab: case 0xac: case 0xad: case 0xae: case 0xaf:
            string(op);
            break;
        case 0x80: case 0x81: case 0x82: case 0x83: {
            const unsigned bytes = op & 1 ? width : 1;
            const auto modrm = fetch();
            const auto dst = decode(modrm);
            const auto group = (modrm >> 3) & 7;
            if (lock && (dst.reg || group == 7)) throw Fault{6, 0};
            const auto rhs = op == 0x83 ? extend(fetch(), 1) & mask(bytes) : fetch(bytes);
            const auto result = alu(group, bytes, get(dst, bytes, group != 7), rhs);
            if (group != 7) put(dst, bytes, result);
            break;
        }
        case 0x84: case 0x85: case 0x86: case 0x87: case 0x88: case 0x89: case 0x8a: case 0x8b: {
            const unsigned bytes = op & 1 ? width : 1;
            const auto modrm = fetch();
            const auto rm = decode(modrm);
            const Operand reg{(modrm >> 3) & 7, 0, 0, true};
            if (op < 0x86) alu(4, bytes, get(rm, bytes), get(reg, bytes));
            else if (op < 0x88) {
                if (lock && rm.reg) throw Fault{6, 0};
                const auto value = get(rm, bytes, true);
                put(rm, bytes, get(reg, bytes));
                put(reg, bytes, value);
            } else if (op & 2) put(reg, bytes, get(rm, bytes));
            else put(rm, bytes, get(reg, bytes));
            break;
        }
        case 0x8c: case 0x8e: {
            const auto modrm = fetch();
            const auto rm = decode(modrm);
            const auto segment = (modrm >> 3) & 7;
            if (segment >= 6 || (op == 0x8e && segment == CS)) throw Fault{6, 0};
            if (op == 0x8c) put(rm, rm.reg ? width : 2, s.segments[segment].selector);
            else {
                loadSegment(segment, uint16_t(get(rm, 2)));
                if (segment == SS) s.interruptShadow = afterSs;
            }
            break;
        }
        case 0x8d: {
            const auto modrm = fetch();
            const auto rm = decode(modrm);
            if (rm.reg) throw Fault{6, 0};
            setReg((modrm >> 3) & 7, width, rm.offset);
            break;
        }
        case 0x8f: {
            const auto modrm = fetch();
            if (modrm & 0x38) throw Fault{6, 0};
            const auto value = pop(width);
            put(decode(modrm), width, value);
            break;
        }
        case 0x90: break;
        case 0x9b:
            if ((s.cr0 & 0x0a) == 0x0a) throw Fault{7, 0};
            break;
        case 0x98:
            setReg(EAX, width, extend(getReg(EAX, width / 2), width / 2));
            break;
        case 0x99:
            setReg(EDX, width, getReg(EAX, width) & sign(width) ? mask(width) : 0);
            break;
        case 0x9a: case 0xea: {
            const auto target = fetch(width);
            const auto selector = fetch(2);
            if (op == 0x9a) {
                push(width, s.segments[CS].selector);
                push(width, s.eip);
            }
            farJump(uint16_t(selector), target);
            break;
        }
        case 0x9c: push(width, s.eflags & ~(RF | VM)); break;
        case 0x9d: flagsFromStack(pop(width), width); break;
        case 0x9e: s.eflags = (s.eflags & ~0xd5u) | (getReg(4, 1) & 0xd5); break;
        case 0x9f: setReg(4, 1, s.eflags & 0xd7); break;
        case 0xa0: case 0xa1: case 0xa2: case 0xa3: {
            const Operand mem{0, segmentOverride < 0 ? unsigned(DS) : unsigned(segmentOverride),
                              fetch(addressBytes), false};
            const unsigned bytes = op & 1 ? width : 1;
            if (op & 2) put(mem, bytes, getReg(EAX, bytes));
            else setReg(EAX, bytes, get(mem, bytes));
            break;
        }
        case 0xa8: case 0xa9: {
            const unsigned bytes = op & 1 ? width : 1;
            alu(4, bytes, getReg(EAX, bytes), fetch(bytes));
            break;
        }
        case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
            const unsigned bytes = op & 1 ? width : 1;
            const auto modrm = fetch();
            const auto rm = decode(modrm);
            const auto count = (op < 0xd0 ? fetch() : op & 2 ? getReg(ECX, 1) : 1) & 31;
            // Even a zero count reads and writes the memory destination.
            put(rm, bytes, shift((modrm >> 3) & 7, bytes, get(rm, bytes, true), count));
            break;
        }
        case 0xc2: case 0xc3: case 0xca: case 0xcb: {
            const auto cleanup = op & 1 ? 0 : fetch(2);
            const auto target = pop(width);
            if (op & 8) farJump(uint16_t(pop(width)), target);
            else jump(target, width);
            if (cleanup) setReg(ESP, stackBytes, getReg(ESP, stackBytes) + cleanup);
            break;
        }
        case 0xc4: case 0xc5: {
            const auto modrm = fetch();
            auto rm = decode(modrm);
            if (rm.reg) throw Fault{6, 0};
            const auto value = get(rm, width);
            rm.offset += width;
            loadSegment(op == 0xc4 ? ES : DS, uint16_t(get(rm, 2)));
            setReg((modrm >> 3) & 7, width, value);
            break;
        }
        case 0xc6: case 0xc7: {
            const auto modrm = fetch();
            if (modrm & 0x38) throw Fault{6, 0};
            const auto rm = decode(modrm);
            const unsigned bytes = op & 1 ? width : 1;
            put(rm, bytes, fetch(bytes));
            break;
        }
        case 0xc8: {
            const auto size = fetch(2);
            const auto nesting = fetch() & 31;
            auto frame = getReg(EBP, stackBytes);
            push(width, getReg(EBP, width));
            const auto sp = getReg(ESP, stackBytes);
            if (nesting) {
                for (unsigned i = 1; i < nesting; ++i) {
                    frame = (frame - width) & mask(stackBytes);
                    push(width, get({0, SS, frame, false}, width));
                }
                push(width, sp);
            }
            setReg(EBP, width, sp);
            setReg(ESP, stackBytes, getReg(ESP, stackBytes) - size);
            break;
        }
        case 0xc9:
            setReg(ESP, stackBytes, getReg(EBP, stackBytes));
            setReg(EBP, width, pop(width));
            break;
        case 0xcc: vector(3, true); break;
        case 0xcd: vector(uint8_t(fetch()), true); break;
        case 0xce: if (s.eflags & OF) vector(4, true); break;
        case 0xcf: {
            s.nmiBlocked = false;
            if (protectedMode() && (s.eflags & NT)) {
                // No nested hardware tasks. Report the invalid TSS backlink to the guest.
                const auto link = s.tr.selector && s.tr.limit >= 1 ? readLinear(s.tr.base, 2, true) : 0;
                throw Fault{10, uint16_t(link & ~3u)};
            }
            const auto ip = pop(width);
            const auto cs = pop(width);
            const auto flags = pop(width);
            if (protectedMode() && (flags & VM)) throw Fault{13, 0};
            farJump(uint16_t(cs), ip);
            flagsFromStack(flags, width);
            break;
        }
        case 0xd4: case 0xd5: {
            const auto base = fetch();
            const auto al = getReg(EAX, 1), ah = getReg(4, 1);
            if (op == 0xd4) {
                if (!base) throw Fault{0, 0};
                setReg(4, 1, al / base);
                setReg(EAX, 1, al % base);
            } else {
                setReg(EAX, 1, ah * base + al);
                setReg(4, 1, 0);
            }
            setSzp(getReg(EAX, 1), 1);
            break;
        }
        case 0xd6: setReg(EAX, 1, s.eflags & CF ? 0xff : 0); break;  // SALC
        case 0xf1: vector(1, false); break;  // ICEBP traps after the opcode.
        case 0xd7: {
            const auto offset = (getReg(EBX, addressBytes) + getReg(EAX, 1)) & mask(addressBytes);
            setReg(EAX, 1, get({0, segmentOverride < 0 ? unsigned(DS) : unsigned(segmentOverride), offset, false}, 1));
            break;
        }
        case 0xe0: case 0xe1: case 0xe2: case 0xe3: {
            const auto disp = extend(fetch(), 1);
            auto count = getReg(ECX, addressBytes);
            if (op != 0xe3) {
                setReg(ECX, addressBytes, --count);
                count &= mask(addressBytes);
            }
            const bool zf = s.eflags & ZF;
            if ((op == 0xe3 && !count) ||
                (op != 0xe3 && count && (op == 0xe2 || zf == bool(op & 1))))
                jump(s.eip + disp, codeBytes);
            break;
        }
        case 0xe4: case 0xe5: case 0xe6: case 0xe7:
        case 0xec: case 0xed: case 0xee: case 0xef: {
            checkIO();
            const auto port = uint16_t(op & 8 ? s.regs[EDX] : fetch());
            const unsigned bytes = op & 1 ? width : 1;
            if (op & 2) bus.out(port, bytes, getReg(EAX, bytes));
            else setReg(EAX, bytes, bus.in(port, bytes));
            break;
        }
        case 0xe8: {
            const auto disp = extend(fetch(width), width);
            push(width, s.eip);
            jump(s.eip + disp, width);
            break;
        }
        case 0xe9: relative(width, width); break;
        case 0xeb: relative(1, codeBytes); break;
        case 0xf4:
            if (cpl()) throw Fault{13, 0};
            s.halted = true;
            break;
        case 0xf5: s.eflags ^= CF; break;
        case 0xf6: case 0xf7: {
            const unsigned bytes = op & 1 ? width : 1;
            const auto modrm = fetch();
            const auto rm = decode(modrm);
            const auto group = (modrm >> 3) & 7;
            if (lock && (rm.reg || (group != 2 && group != 3))) throw Fault{6, 0};
            const auto value = get(rm, bytes, group == 2 || group == 3);
            if (group < 2) alu(4, bytes, value, fetch(bytes));
            else if (group == 2) put(rm, bytes, ~value);
            else if (group == 3) put(rm, bytes, alu(5, bytes, 0, value));
            else if (group < 6) {
                const auto acc = getReg(EAX, bytes);
                const uint64_t product = group == 4 ? uint64_t(acc) * value :
                    uint64_t(signedValue(acc, bytes) * signedValue(value, bytes));
                const uint32_t low = uint32_t(product) & mask(bytes);
                const uint32_t high = uint32_t(product >> (bytes * 8)) & mask(bytes);
                setReg(EAX, bytes, low);
                setReg(bytes == 1 ? 4 : EDX, bytes, high);
                setFlag(CF | OF, group == 4 ? high != 0 : high != (low & sign(bytes) ? mask(bytes) : 0));
            } else {
                if (!value) throw Fault{0, 0};
                const uint64_t low = getReg(EAX, bytes);
                const uint64_t high = getReg(bytes == 1 ? 4 : EDX, bytes);
                const uint64_t dividend = (high << (bytes * 8)) | low;
                uint64_t quotient, remainder;
                if (group == 6) {
                    quotient = dividend / value;
                    remainder = dividend % value;
                    if (quotient > mask(bytes)) throw Fault{0, 0};
                } else {
                    const auto numerator = bytes == 4 ? int64_t(dividend) : signedValue(uint32_t(dividend), 2 * bytes);
                    const auto denominator = signedValue(value, bytes);
                    if (numerator == std::numeric_limits<int64_t>::min() && denominator == -1) throw Fault{0, 0};
                    const auto q = numerator / denominator;
                    if (q < -int64_t(sign(bytes)) || q >= sign(bytes)) throw Fault{0, 0};
                    quotient = uint64_t(q);
                    remainder = uint64_t(numerator % denominator);
                }
                setReg(EAX, bytes, uint32_t(quotient));
                setReg(bytes == 1 ? 4 : EDX, bytes, uint32_t(remainder));
            }
            break;
        }
        case 0xf8: s.eflags &= ~CF; break;
        case 0xf9: s.eflags |= CF; break;
        case 0xfa: checkIO(); s.eflags &= ~IF; break;
        case 0xfb: checkIO(); if (!(s.eflags & IF)) s.interruptShadow = afterSti; s.eflags |= IF; break;
        case 0xfc: s.eflags &= ~DF; break;
        case 0xfd: s.eflags |= DF; break;
        case 0xfe: case 0xff: {
            const auto modrm = fetch();
            auto rm = decode(modrm);
            const auto group = (modrm >> 3) & 7;
            const unsigned bytes = op & 1 ? width : 1;
            if (lock && (rm.reg || group > 1)) throw Fault{6, 0};
            if (op == 0xfe && group > 1) throw Fault{6, 0};
            const auto value = get(rm, bytes, group < 2);
            switch (group) {
                case 0: case 1: put(rm, bytes, incdec(group, bytes, value)); break;
                case 2: push(width, s.eip); jump(value, width); break;
                case 3: case 5: {
                    if (rm.reg) throw Fault{6, 0};
                    rm.offset += width;
                    const auto selector = get(rm, 2);
                    if (group == 3) { push(width, s.segments[CS].selector); push(width, s.eip); }
                    farJump(uint16_t(selector), value);
                    break;
                }
                case 4: jump(value, width); break;
                case 6: push(width, value); break;
                default: throw Fault{6, 0};
            }
            break;
        }
        default:
            if (op >= 0xd8 && op <= 0xdf) {
                if (s.cr0 & 0xc) throw Fault{7, 0};
                // Without a coprocessor, consume the ESC operand and leave probe data alone.
                decode(fetch());
                break;
            }
            return false;
    }
    return true;
}
