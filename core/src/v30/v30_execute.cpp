#include "v30_cpu.h"
#include "v30_cost.h"

#include <utility>

namespace v30 {

bool Cpu::condition(unsigned opcode) const {
    bool taken;
    switch ((opcode >> 1) & 7) {
        case 0: taken = flags & OF; break;
        case 1: taken = flags & CF; break;
        case 2: taken = flags & ZF; break;
        case 3: taken = flags & (CF | ZF); break;
        case 4: taken = flags & SF; break;
        case 5: taken = flags & PF; break;
        case 6: taken = bool(flags & SF) != bool(flags & OF); break;
        default: taken = (bool(flags & SF) != bool(flags & OF)) || (flags & ZF); break;
    }
    return taken != bool(opcode & 1);
}

unsigned Cpu::incdec(unsigned value, bool decrement, bool word) {
    const bool carry = flags & CF;
    value = alu(decrement ? 5 : 0, value, 1, word);
    flag(CF, carry);
    return value;
}

Result Cpu::execute(uint8_t op, uint8_t repeat) {
    const bool word = op & 1;
    const unsigned data = overrideSeg < 0 ? unsigned(DS) : unsigned(overrideSeg);
    auto immediate = [&](bool wide) -> unsigned { return wide ? fetch16() : fetch(); };
    auto branch = [&](int displacement) {
        ip += displacement;
        flush();
    };

    if (op < 0x40 && (op & 7) <= 5) {
        const unsigned group = op >> 3;
        if (op & 4) {
            unsigned result = alu(group, reg(AX, word), immediate(word), word);
            if (group != 7) setReg(AX, word, result);
        } else {
            uint8_t modrm = fetch();
            Operand rm = decode(modrm);
            coreClocks = cost::operand(2, (op & 2) || group == 7 ? 9 : 14, rm.reg);
            Operand rr{true, unsigned((modrm >> 3) & 7), 0, 0};
            auto dest = op & 2 ? rr : rm;
            auto src = op & 2 ? rm : rr;
            unsigned result = alu(group, get(dest, word), get(src, word), word);
            if (group != 7) put(dest, word, result);
        }
        return Result::ok;
    }

    if (op >= 0x40 && op < 0x60) {
        uint16_t& dest = r[op & 7];
        if (op < 0x50) dest = incdec(dest, op & 8, true);
        else if (op < 0x58) push(op == 0x54 ? uint16_t(dest - 2) : dest);
        else dest = pop();
        return Result::ok;
    }
    if (op >= 0x70 && op < 0x80) {
        int displacement = int8_t(fetch());
        if (condition(op)) {
            coreClocks = 14;
            branch(displacement);
        }
        return Result::ok;
    }
    if (op >= 0x90 && op <= 0x97) {
        std::swap(r[AX], r[op & 7]);
        return Result::ok;
    }
    if (op >= 0xb0 && op < 0xc0) {
        setReg(op & 7, op & 8, immediate(op & 8));
        return Result::ok;
    }

    switch (op) {
        case 0x06: case 0x0e: case 0x16: case 0x1e:
            push(s[op >> 3]);
            break;
        case 0x07: case 0x17: case 0x1f:
            s[op >> 3] = pop();
            shadow = segmentLoad;
            break;
        case 0x0f:
        case 0x27: case 0x2f: case 0x37: case 0x3f:
        case 0xc0: case 0xc1:
        case 0xd0: case 0xd1: case 0xd2: case 0xd3: case 0xd4: case 0xd5:
        case 0xf6: case 0xf7:
            return extended(op);
        case 0x60: {
            const auto regs = r;
            for (auto value : regs) push(value);
            break;
        }
        case 0x61:
            for (int i = DI; i >= AX; --i) {
                auto value = pop();
                if (i != SP) r[i] = value;
            }
            break;
        case 0x62: {
            uint8_t modrm = fetch();
            auto bounds = decode(modrm);
            if (bounds.reg) return Result::unsupported;
            int value = int16_t(r[(modrm >> 3) & 7]);
            int low = int16_t(get(bounds, true));
            int high = int16_t(mem(bounds.segment, bounds.offset + 2, true));
            if (value < low || value > high) interrupt(5, 37);
            break;
        }
        case 0x63: case 0x66: case 0x67:
        case 0xd8: case 0xd9: case 0xda: case 0xdb:
        case 0xdc: case 0xdd: case 0xde: case 0xdf: {
            // The coprocessor escapes and opcode 63 read a memory operand.
            auto operand = decode(fetch());
            if (!operand.reg) {
                coreClocks = 11;
                get(operand, true);
            }
            break;
        }
        case 0x68: push(fetch16()); break;
        case 0x6a: push(int8_t(fetch())); break;
        case 0x69: case 0x6b: {
            uint8_t modrm = fetch();
            auto src = decode(modrm);
            int a = int16_t(get(src, true));
            int b = op == 0x69 ? int16_t(fetch16()) : int8_t(fetch());
            coreClocks += src.reg ? 0 : 6;
            int product = a * b;
            r[(modrm >> 3) & 7] = product;
            // The final internal add leaves its flags behind for IMUL.
            alu(0, uint16_t(product), uint16_t(product), true);
            flag(OF | CF, product != int16_t(product));
            break;
        }
        case 0x6c: case 0x6d: case 0x6e: case 0x6f:
        case 0xa4: case 0xa5: case 0xa6: case 0xa7:
        case 0xaa: case 0xab: case 0xac: case 0xad: case 0xae: case 0xaf: {
            const int width = word ? 2 : 1;
            const int delta = (flags & DF) ? -width : width;
            const unsigned kind = op & 0xfe;
            const auto timing = cost::string(op);
            if (repeat) {
                coreClocks = timing.setup;
                prefixClocks -= cost::prefix; // REP is included in the string setup.
            }
            while (!repeat || r[CX]) {
                if (repeat) coreClocks += timing.iteration;
                switch (kind) {
                    case 0x6c:
                        store(ES, r[DI], word, input(r[DX], word));
                        r[DI] += delta;
                        break;
                    case 0x6e: {
                        auto value = mem(data, r[SI], word);
                        output(r[DX], word, value);
                        r[SI] += delta;
                        break;
                    }
                    case 0xa4:
                        store(ES, r[DI], word, mem(data, r[SI], word));
                        r[SI] += delta;
                        r[DI] += delta;
                        break;
                    case 0xa6: {
                        unsigned left, right;
                        // REP CMPS reads the destination first.
                        if (repeat) {
                            right = mem(ES, r[DI], word);
                            left = mem(data, r[SI], word);
                        } else {
                            left = mem(data, r[SI], word);
                            right = mem(ES, r[DI], word);
                        }
                        alu(7, left, right, word);
                        r[SI] += delta;
                        r[DI] += delta;
                        break;
                    }
                    case 0xaa:
                        store(ES, r[DI], word, reg(AX, word));
                        r[DI] += delta;
                        break;
                    case 0xac:
                        setReg(AX, word, mem(data, r[SI], word));
                        r[SI] += delta;
                        break;
                    case 0xae:
                        alu(7, reg(AX, word), mem(ES, r[DI], word), word);
                        r[DI] += delta;
                        break;
                }
                if (!repeat) break;
                --r[CX];
                finishRepeatIteration();
                if (kind == 0xa6 || kind == 0xae) {
                    unsigned conditionFlag = repeat < 0xf0 ? CF : ZF;
                    if (bool(flags & conditionFlag) != bool(repeat & 1)) break;
                }
                if (r[CX] && interruptPending()) {
                    ip = start;
                    flush();
                    break;
                }
            }
            break;
        }
        case 0x80: case 0x81: case 0x82: case 0x83: {
            uint8_t modrm = fetch();
            auto dest = decode(modrm);
            unsigned group = (modrm >> 3) & 7;
            coreClocks = cost::operand(4, group == 7 ? 11 : 16, dest.reg);
            unsigned value = op == 0x83 ? uint16_t(int8_t(fetch())) : immediate(word);
            value = alu(group, get(dest, word), value, word);
            if (group != 7) put(dest, word, value);
            break;
        }
        case 0x84: case 0x85: case 0x86: case 0x87:
        case 0x88: case 0x89: case 0x8a: case 0x8b:
        case 0x8c: case 0x8d: case 0x8e: case 0x8f: {
            uint8_t modrm = fetch();
            auto operand = decode(modrm);
            unsigned index = (modrm >> 3) & 7;
            constexpr unsigned memoryClocks[] = {10, 10, 16, 16, 9, 9, 11, 11, 11, 4, 12, 17};
            coreClocks = operand.reg ? coreClocks : memoryClocks[op - 0x84];
            if (op == 0x8f && operand.reg) coreClocks = 8;
            switch (op) {
                case 0x84: case 0x85: alu(4, get(operand, word), reg(index, word), word); break;
                case 0x86: case 0x87: {
                    auto value = get(operand, word);
                    put(operand, word, reg(index, word));
                    setReg(index, word, value);
                    break;
                }
                case 0x88: case 0x89: put(operand, word, reg(index, word)); break;
                case 0x8a: case 0x8b: setReg(index, word, get(operand, word)); break;
                case 0x8c:
                    put(operand, true, s[index & 3]);
                    shadow = segmentRead;
                    break;
                case 0x8d:
                    if (operand.reg) return Result::unsupported;
                    r[index] = operand.offset;
                    break;
                case 0x8e:
                    s[index & 3] = get(operand, true);
                    shadow = segmentLoad;
                    break;
                case 0x8f:
                    if (index != 0) return Result::unsupported;
                    put(operand, true, pop());
                    break;
            }
            break;
        }
        case 0x98: r[AX] = int8_t(r[AX]); break;
        case 0x99:
            r[DX] = int16_t(r[AX]) < 0 ? 0xffff : 0;
            coreClocks += r[DX] != 0;
            break;
        case 0x9a: case 0xea: {
            auto offset = fetch16();
            auto segment = fetch16();
            if (op == 0x9a) {
                push(s[CS]);
                push(ip);
            }
            ip = offset;
            s[CS] = segment;
            flush();
            break;
        }
        case 0x9b:
            if (bus.busy()) {
                coreClocks += cost::poll;
                polling = true;
                return Result::poll;
            }
            break;
        case 0x9c: push(flags); break;
        case 0x9d: {
            auto value = pop();
            if ((value & IF) && !(flags & IF)) shadow = irqOnly;
            flags = (value & 0xfd5) | 0xf002;
            break;
        }
        case 0x9e: flags = (flags & 0xff00) | (reg(4, false) & 0xd5) | 2; break;
        case 0x9f: setReg(4, false, flags); break;
        case 0xa0: case 0xa1: setReg(AX, word, mem(data, fetch16(), word)); break;
        case 0xa2: case 0xa3: store(data, fetch16(), word, reg(AX, word)); break;
        case 0xa8: case 0xa9: alu(4, reg(AX, word), immediate(word), word); break;
        case 0xc2: case 0xc3: case 0xca: case 0xcb: {
            unsigned discard = word ? 0 : fetch16();
            ip = pop();
            if (op & 8) s[CS] = pop();
            r[SP] += discard;
            flush();
            break;
        }
        case 0xc4: case 0xc5: {
            uint8_t modrm = fetch();
            auto src = decode(modrm);
            if (src.reg) return Result::unsupported;
            coreClocks = 18;
            auto offset = get(src, true);
            auto segment = mem(src.segment, src.offset + 2, true);
            r[(modrm >> 3) & 7] = offset;
            s[word ? DS : ES] = segment;
            break;
        }
        case 0xc6: case 0xc7: {
            auto dest = decode(fetch());
            coreClocks = cost::operand(4, 9, dest.reg);
            put(dest, word, immediate(word));
            break;
        }
        case 0xc8: {
            auto size = fetch16();
            unsigned level = fetch();
            if (level) coreClocks = 19 + 8 * (level - 1);
            push(r[BP]);
            auto frame = r[SP];
            for (unsigned i = 1; i < level; ++i) {
                r[BP] -= 2;
                push(mem(SS, r[BP], true));
            }
            if (level) push(frame);
            r[BP] = frame;
            r[SP] -= size;
            break;
        }
        case 0xc9:
            r[SP] = r[BP];
            r[BP] = pop();
            break;
        case 0xcc: interrupt(3); break;
        case 0xcd: interrupt(fetch()); break;
        case 0xce: if (flags & OF) interrupt(4); break;
        case 0xcf:
            ip = pop();
            s[CS] = pop();
            flags = (pop() & 0xfd5) | 0xf002;
            flush();
            break;
        case 0xd6:
        case 0xd7: setReg(AX, false, mem(data, r[BX] + reg(AX, false), false)); break;
        case 0xe0: case 0xe1: case 0xe2: case 0xe3: {
            int displacement = int8_t(fetch());
            bool taken;
            if (op == 0xe3) taken = r[CX] == 0;
            else {
                const auto condition = repeat == 0x64 || repeat == 0x65 ? CF : ZF;
                taken = --r[CX] && (op == 0xe2 || bool(flags & condition) == word);
            }
            if (taken) {
                coreClocks = op < 0xe2 ? 14 : 13;
                branch(displacement);
            }
            break;
        }
        case 0xe4: case 0xe5: case 0xe6: case 0xe7:
        case 0xec: case 0xed: case 0xee: case 0xef: {
            uint16_t port = op & 8 ? r[DX] : fetch();
            if (op & 2) {
                output(port, word, r[AX]);
            } else {
                setReg(AX, word, input(port, word));
            }
            break;
        }
        case 0xe8: case 0xe9: {
            auto displacement = fetch16();
            if (op == 0xe8) push(ip);
            branch(displacement);
            break;
        }
        case 0xeb: branch(int8_t(fetch())); break;
        case 0xf4:
            halted = true;
            return Result::halted;
        case 0xf5: flags ^= CF; break;
        case 0xf8: case 0xf9: flag(CF, word); break;
        case 0xfa: case 0xfb:
            flag(IF, word);
            if (word) shadow = irqOnly;
            break;
        case 0xfc: case 0xfd: flag(DF, word); break;
        case 0xfe: case 0xff: {
            uint8_t modrm = fetch();
            auto operand = decode(modrm);
            unsigned group = (modrm >> 3) & 7;
            if (!word && group > 1) return Result::unsupported;
            if ((group == 3 || group == 5) && operand.reg) return Result::unsupported;
            constexpr unsigned registerClocks[] = {2, 2, 14, 0, 11, 0, 8, 8};
            constexpr unsigned memoryClocks[] = {16, 16, 23, 31, 20, 27, 18, 18};
            coreClocks = operand.reg ? registerClocks[group] : memoryClocks[group];
            auto value = get(operand, word);
            switch (group) {
                case 0: case 1:
                    put(operand, word, incdec(value, group, word));
                    break;
                case 2: case 4:
                    if (group == 2) push(ip);
                    ip = value;
                    flush();
                    break;
                case 3: case 5: {
                    auto segment = mem(operand.segment, operand.offset + 2, true);
                    if (group == 3) {
                        push(s[CS]);
                        push(ip);
                    }
                    ip = value;
                    s[CS] = segment;
                    flush();
                    break;
                }
                case 6: case 7:
                    push(operand.reg && operand.index == SP ? value - 2 : value);
                    break;
            }
            break;
        }
        default: return Result::unsupported;
    }

    return Result::ok;
}

}  // namespace v30
