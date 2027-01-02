bool Cpu::extended(unsigned op) {
    const auto width = operandBytes;
    if (lock && op != 0xab && op != 0xb0 && op != 0xb1 && op != 0xb3 &&
        op != 0xba && op != 0xbb && op != 0xc0 && op != 0xc1) throw Fault{6, 0};
    const auto privileged = [this] {
        if (cpl()) throw Fault{13, 0};
    };
    if (op >= 0x80 && op <= 0x8f) {
        const auto disp = extend(fetch(width), width);
        if (condition(op & 15)) jump(s.eip + disp, width);
        return true;
    }
    if (op >= 0x90 && op <= 0x9f) {
        const auto dst = decode(fetch());
        put(dst, 1, condition(op & 15));
        return true;
    }
    if (op >= 0xc8 && op <= 0xcf) {
        if (model != Model::i486) throw Fault{6, 0};
        const auto value = s.regs[op & 7];
        s.regs[op & 7] = (value << 24) | ((value << 8) & 0xff0000) |
                         ((value >> 8) & 0xff00) | (value >> 24);
        return true;
    }
    switch (op) {
        case 0x00: {
            if (!protectedMode()) throw Fault{6, 0};
            const auto modrm = fetch();
            const auto rm = decode(modrm);
            const auto group = (modrm >> 3) & 7;
            if (group == 0 || group == 1) put(rm, 2, group == 0 ? s.ldtr.selector : s.tr.selector);
            else if (group == 2 || group == 3) {
                privileged();
                const auto selector = uint16_t(get(rm, 2));
                if (!(selector & 0xfffc) && group == 2) { s.ldtr = {selector, 0, 0, 0}; break; }
                if ((selector & 4) || !(selector & 0xfffc)) throw Fault{13, uint16_t(selector & ~3u)};
                auto segment = descriptor(selector);
                const auto type = segment.attr & 0x1f;
                if (group == 2 ? type != 2 : type != 1 && type != 9) throw Fault{13, uint16_t(selector & ~3u)};
                if (!(segment.attr & 0x80)) throw Fault{11, uint16_t(selector & ~3u)};
                if (group == 2) s.ldtr = segment;
                else {
                    segment.attr |= 2;
                    writeLinear(s.gdtr.base + (selector & 0xfff8) + 5, 1, segment.attr & 0xff, true);
                    s.tr = segment;
                }
            } else if (group == 4 || group == 5) {
                const auto selector = uint16_t(get(rm, 2));
                bool visible = false;
                if (selector & ~3u) {
                    try {
                        const auto entry = descriptor(selector);
                        const bool conforming = isCode(entry) && (entry.attr & 4);
                        visible = (entry.attr & 0x80) &&
                                  (conforming || (dpl(entry) >= cpl() && dpl(entry) >= (selector & 3))) &&
                                  (group == 4 ? isData(entry) || (isCode(entry) && (entry.attr & 2)) :
                                                isData(entry) && (entry.attr & 2));
                    } catch (Fault fault) { if (fault.vector == 14) throw; }
                }
                setFlag(ZF, visible);
            } else throw Fault{6, 0};
            break;
        }
        case 0x01: {
            const auto modrm = fetch();
            auto rm = decode(modrm);
            const auto group = (modrm >> 3) & 7;
            if (group <= 3) {
                if (rm.reg) throw Fault{6, 0};
                if (group >= 2) privileged();
                auto& table = group & 1 ? s.idtr : s.gdtr;
                const auto address = memoryAddress(rm, 6, group < 2);
                if (group < 2) {
                    checkWrite(address, 6);
                    writeLinear(address, 2, table.limit);
                    writeLinear(address + 2, 4, width == 2 ? table.base & 0xffffff : table.base);
                } else {
                    const auto limit = uint16_t(readLinear(address, 2));
                    auto base = readLinear(address + 2, 4);
                    if (width == 2) base &= 0xffffff;
                    table = {base, limit};
                }
            } else if (group == 4) put(rm, rm.reg ? width : 2, s.cr0 & 0xffff);
            else if (group == 6) {
                privileged();
                const auto controls = get(rm, 2) & 15;
                s.cr0 = (s.cr0 & ~14u) | controls;
            } else if (group == 7 && model == Model::i486 && !rm.reg) {
                privileged();
                memoryAddress(rm, 1, false);
            } else throw Fault{6, 0};
            break;
        }
        case 0x02: case 0x03: {
            if (!protectedMode()) throw Fault{6, 0};
            const auto modrm = fetch();
            const auto selector = uint16_t(get(decode(modrm), 2));
            bool valid = false;
            if (selector & ~3u) {
                try {
                    const auto segment = descriptor(selector);
                    const bool conforming = isCode(segment) && (segment.attr & 4);
                    const auto type = segment.attr & 15;
                    const bool system = type == 1 || type == 2 || type == 3 || type == 9 || type == 11 ||
                                        (op == 2 && (type == 4 || type == 5 || type == 12));
                    valid = ((segment.attr & 0x10) || system) &&
                            (conforming || (dpl(segment) >= cpl() && dpl(segment) >= (selector & 3)));
                    if (valid) setReg((modrm >> 3) & 7, width,
                                      op == 2 ? uint32_t(segment.attr & 0xf0ff) << 8 : segment.limit);
                } catch (Fault fault) { if (fault.vector == 14) throw; }
            }
            setFlag(ZF, valid);
            break;
        }
        case 0x06: privileged(); s.cr0 &= ~8u; break;
        case 0x08: case 0x09:
            if (model != Model::i486) throw Fault{6, 0};
            privileged();
            s.cycles += 4;
            break;
        case 0x20: case 0x21: case 0x22: case 0x23: {
            privileged();
            const auto modrm = fetch();
            if ((modrm >> 6) != 3) throw Fault{6, 0};
            auto index = (modrm >> 3) & 7;
            const auto reg = modrm & 7;
            if (op & 1) {
                if (index == 4 || index == 5) index += 2;
                if (op & 2) s.dr[index] = s.regs[reg];
                else s.regs[reg] = s.dr[index];
                break;
            }
            if (index != 0 && index != 2 && index != 3) throw Fault{6, 0};
            auto& control = index == 0 ? s.cr0 : index == 2 ? s.cr2 : s.cr3;
            if (!(op & 2)) s.regs[reg] = control;
            else if (index == 0) {
                const auto value = s.regs[reg];
                if ((value & 0x80000000) && !(value & 1)) throw Fault{13, 0};
                if (model == Model::i486 && (value & 0x60000000) == 0x20000000) throw Fault{13, 0};
                const auto valid = model == Model::i486 ? 0xe005003fu : 0x8000001fu;
                control = (value & valid) | 0x10;
            } else control = s.regs[reg];
            break;
        }
        case 0xa0: case 0xa8: push(width, s.segments[op == 0xa0 ? FS : GS].selector); break;
        case 0xa1: case 0xa9: loadSegment(op == 0xa1 ? FS : GS, uint16_t(pop(width))); break;
        case 0xa2: {
            // ÉlanSC400 family manual, table 3-5. Unsupported leaves return zero.
            if (model != Model::i486) throw Fault{6, 0};
            const auto leaf = s.regs[EAX];
            s.regs[EAX] = leaf == 0 ? 1 : leaf == 1 ? elanSignature : 0;
            s.regs[EBX] = leaf == 0 ? 0x68747541 : 0;
            s.regs[EDX] = leaf == 0 ? 0x69746e65 : 0;
            s.regs[ECX] = leaf == 0 ? 0x444d4163 : 0;
            s.cycles += (leaf == 0 ? 41 : leaf == 1 ? 14 : 9) - 4;
            break;
        }
        case 0xa3: case 0xab: case 0xb3: case 0xba: case 0xbb: {
            const auto modrm = fetch();
            auto rm = decode(modrm);
            unsigned kind;
            uint32_t bit;
            if (op == 0xba) {
                kind = (modrm >> 3) & 7;
                if (kind < 4) throw Fault{6, 0};
                bit = fetch();
            } else {
                kind = op == 0xa3 ? 4 : op == 0xab ? 5 : op == 0xb3 ? 6 : 7;
                bit = getReg((modrm >> 3) & 7, width);
                if (!rm.reg) {
                    const auto position = signedValue(bit, width);
                    const auto bits = width * 8;
                    const auto words = position >= 0 ? position / bits : (position + 1) / bits - 1;
                    rm.offset = (rm.offset + uint32_t(words * width)) & mask(addressBytes);
                }
            }
            if (lock && (rm.reg || kind == 4)) throw Fault{6, 0};
            const auto selected = uint32_t(1) << (bit % (width * 8));
            const auto value = get(rm, width, kind != 4);
            setFlag(CF, value & selected);
            if (kind == 5) put(rm, width, value | selected);
            if (kind == 6) put(rm, width, value & ~selected);
            if (kind == 7) put(rm, width, value ^ selected);
            break;
        }
        case 0xa4: case 0xa5: case 0xac: case 0xad: {
            const auto modrm = fetch();
            const auto dst = decode(modrm);
            const unsigned count = (op & 1 ? getReg(ECX, 1) : fetch()) & 31;
            auto old = get(dst, width, true);
            if (count == 0) {
                put(dst, width, old);
                break;
            }
            const unsigned bits = width * 8;
            auto src = getReg((modrm >> 3) & 7, width);
            // Counts 17..31 on words are undefined. Continue around the 32-bit pair.
            const auto shift = count > bits ? count - bits : count;
            if (count > bits) std::swap(old, src);
            const bool right = op & 8;
            const uint64_t combined = right ? (uint64_t(src) << bits) | old : (uint64_t(old) << bits) | src;
            const uint32_t result = uint32_t(right ? combined >> shift : combined >> (bits - shift));
            setFlag(CF, (old >> (right ? shift - 1 : bits - shift)) & 1);
            if (count == 1) setFlag(OF, (old ^ result) & sign(width));
            setSzp(result, width);
            put(dst, width, result);
            break;
        }
        case 0xaf: {
            const auto modrm = fetch();
            const auto src = decode(modrm);
            const auto reg = (modrm >> 3) & 7;
            const auto product = signedValue(getReg(reg, width), width) * signedValue(get(src, width), width);
            const auto value = uint32_t(product) & mask(width);
            setReg(reg, width, value);
            setFlag(CF | OF, product != signedValue(value, width));
            break;
        }
        case 0xb0: case 0xb1: case 0xc0: case 0xc1: {
            if (model != Model::i486) throw Fault{6, 0};
            const unsigned bytes = op & 1 ? width : 1;
            const auto modrm = fetch();
            const auto dst = decode(modrm);
            if (lock && dst.reg) throw Fault{6, 0};
            const auto src = (modrm >> 3) & 7;
            const auto value = get(dst, bytes, true);
            const auto rhs = getReg(src, bytes);
            if (op >= 0xc0) {
                const auto sum = alu(0, bytes, value, rhs);
                setReg(src, bytes, value);
                put(dst, bytes, sum);
            } else {
                const auto acc = getReg(EAX, bytes);
                alu(7, bytes, acc, value);
                if (acc == value) put(dst, bytes, rhs);
                else {
                    if (!dst.reg) put(dst, bytes, value);
                    setReg(EAX, bytes, value);
                }
            }
            break;
        }
        case 0xb2: case 0xb4: case 0xb5: {
            const auto modrm = fetch();
            auto rm = decode(modrm);
            if (rm.reg) throw Fault{6, 0};
            const auto value = get(rm, width);
            rm.offset += width;
            const unsigned segment = op == 0xb2 ? SS : op == 0xb4 ? FS : GS;
            loadSegment(segment, uint16_t(get(rm, 2)));
            setReg((modrm >> 3) & 7, width, value);
            break;
        }
        case 0xb6: case 0xb7: case 0xbe: case 0xbf: {
            const auto modrm = fetch();
            const auto src = decode(modrm);
            const unsigned bytes = op & 1 ? 2 : 1;
            const auto value = get(src, bytes);
            setReg((modrm >> 3) & 7, width, op & 8 ? extend(value, bytes) : value);
            break;
        }
        case 0xbc: case 0xbd: {
            const auto modrm = fetch();
            const auto value = get(decode(modrm), width);
            setFlag(ZF, value == 0);
            if (value) {
                unsigned index = op == 0xbc ? 0 : width * 8 - 1;
                while ((value & (1u << index)) == 0) index = op == 0xbc ? index + 1 : index - 1;
                setReg((modrm >> 3) & 7, width, index);
            }
            break;
        }
        case 0x0b: throw Fault{6, 0};
        default: return false;
    }
    return true;
}
