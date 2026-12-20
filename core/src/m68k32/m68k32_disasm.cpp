#include "m68k32_disasm.h"

#include <cstdio>

namespace M68k32 {
namespace {

std::string hex(uint32_t value) {
    char text[12];
    std::snprintf(text, sizeof(text), "$%x", static_cast<unsigned>(value));
    return text;
}

std::string reg(unsigned index) {
    return std::string(index & 8 ? "a" : "d") + std::to_string(index & 7);
}

std::string sized(const char* name, unsigned size) {
    return std::string(name) + '.' + "bwl"[size];
}

constexpr const char* names[] = {
    "t", "f", "hi", "ls", "cc", "cs", "ne", "eq",
    "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le",
};

struct Trace {
    uint32_t pc;
    PeekWord peek;
    void* context;

    uint16_t word() {
        const uint16_t value = peek(context, pc);
        pc += 2;
        return value;
    }

    uint32_t longWord() {
        const uint32_t high = word();
        return (high << 16) | word();
    }

    std::string immediate(unsigned size) {
        if (size == 2) return "#" + hex(longWord());
        const unsigned value = word();
        return "#" + hex(size == 0 ? value & 0xff : value);
    }

    std::string index(std::string base) {
        const uint16_t extension = word();
        const unsigned scale = 1u << ((extension >> 9) & 3);
        std::string indexReg = reg(extension >> 12) + (extension & 0x0800 ? ".l" : ".w");
        if (scale != 1) indexReg += "*" + std::to_string(scale);
        if (!(extension & 0x0100)) {
            return std::to_string(static_cast<int8_t>(extension)) + "(" + base + "," + indexReg + ")";
        }
        if (extension & 0x0080) base = "z" + base;
        if (extension & 0x0040) indexReg = "z" + indexReg;
        std::string displacement;
        if ((extension & 0x0030) == 0x0020) displacement = hex(word());
        if ((extension & 0x0030) == 0x0030) displacement = hex(longWord());
        return displacement + "(" + base + "," + indexReg + ")";
    }

    std::string ea(unsigned encoded, unsigned size) {
        const unsigned mode = (encoded >> 3) & 7;
        const unsigned number = encoded & 7;
        const std::string address = reg(number + 8);
        switch (mode) {
            case 0: return reg(number);
            case 1: return address;
            case 2: return "(" + address + ")";
            case 3: return "(" + address + ")+";
            case 4: return "-(" + address + ")";
            case 5: return std::to_string(static_cast<int16_t>(word())) + "(" + address + ")";
            case 6: return index(address);
            case 7:
                switch (number) {
                    case 0: return hex(word()) + ".w";
                    case 1: return hex(longWord()) + ".l";
                    case 2: return std::to_string(static_cast<int16_t>(word())) + "(pc)";
                    case 3: return index("pc");
                    case 4: return immediate(size);
                }
        }
        return "<invalid ea>";
    }

    std::string groupZero(uint16_t op) {
        const unsigned operand = op & 63;
        const unsigned size = (op >> 6) & 3;
        if ((op & 0xf138) == 0x0108) {
            const auto address = std::to_string(static_cast<int16_t>(word())) +
                                 "(" + reg((op & 7) + 8) + ")";
            const auto data = reg((op >> 9) & 7);
            const auto name = sized("movep", op & 0x40 ? 2 : 1);
            return name + " " + (op & 0x80 ? data + "," + address : address + "," + data);
        }
        if ((op & 0x0100) || (op & 0xff00) == 0x0800) {
            constexpr const char* bits[] = {"btst", "bchg", "bclr", "bset"};
            const auto source = op & 0x0100 ? reg((op >> 9) & 7) : immediate(0);
            return std::string(bits[size]) + " " + source + "," + ea(operand, 0);
        }
        if ((op & 0xf9c0) == 0x00c0 && ((op >> 9) & 3) != 3) {
            const uint16_t extension = word();
            const unsigned width = (op >> 9) & 3;
            return sized(extension & 0x0800 ? "chk2" : "cmp2", width) + " " +
                   ea(operand, width) + "," + reg(extension >> 12);
        }
        if (size == 3) return "dc.w " + hex(op);
        if ((op & 0xff00) == 0x0e00) {
            const uint16_t extension = word();
            const auto data = reg(extension >> 12);
            const auto address = ea(operand, size);
            return sized("moves", size) + " " +
                   (extension & 0x0800 ? data + "," + address : address + "," + data);
        }
        constexpr const char* immediateNames[] = {
            "ori", nullptr, "andi", nullptr, "subi", nullptr, "addi", nullptr,
            nullptr, nullptr, "eori", nullptr, "cmpi", nullptr, nullptr, nullptr,
        };
        const auto name = immediateNames[(op >> 8) & 15];
        if (!name) return "dc.w " + hex(op);
        const auto source = immediate(size);
        return sized(name, size) + " " + source + "," +
               (operand == 0x3c ? (size == 0 ? "ccr" : "sr") : ea(operand, size));
    }

    std::string groupFour(uint16_t op) {
        const unsigned operand = op & 63;
        const unsigned size = (op >> 6) & 3;
        const auto data = reg((op >> 9) & 7);
        const auto address = reg((op & 7) + 8);
        if ((op & 0xfff0) == 0x4e40) return "trap #" + std::to_string(op & 15);
        if ((op & 0xfff8) == 0x4e50) return "link.w " + address + "," + immediate(1);
        if ((op & 0xfff8) == 0x4808) return "link.l " + address + "," + immediate(2);
        if ((op & 0xfff8) == 0x4e58) return "unlk " + address;
        if ((op & 0xfff0) == 0x4e60)
            return op & 8 ? "move usp," + address : "move " + address + ",usp";
        if ((op & 0xfff8) == 0x4848) return "bkpt #" + std::to_string(op & 7);
        switch (op) {
            case 0x4afa: return "bgnd";
            case 0x4afc: return "illegal";
            case 0x4e70: return "reset";
            case 0x4e71: return "nop";
            case 0x4e72: return "stop " + immediate(1);
            case 0x4e73: return "rte";
            case 0x4e74: return "rtd " + immediate(1);
            case 0x4e75: return "rts";
            case 0x4e76: return "trapv";
            case 0x4e77: return "rtr";
            case 0x4e7a:
            case 0x4e7b: {
                const uint16_t extension = word();
                const auto general = reg(extension >> 12);
                std::string special;
                switch (extension & 0xfff) {
                    case 0: special = "sfc"; break;
                    case 1: special = "dfc"; break;
                    case 0x800: special = "usp"; break;
                    case 0x801: special = "vbr"; break;
                    default: special = hex(extension & 0xfff); break;
                }
                return "movec " + (op & 1 ? general + "," + special : special + "," + general);
            }
        }
        if ((op & 0xff80) == 0x4e80)
            return std::string(op & 0x40 ? "jmp " : "jsr ") + ea(operand, 2);
        if ((op & 0xf1c0) == 0x4180 || (op & 0xf1c0) == 0x4100)
            return sized("chk", op & 0x80 ? 1 : 2) + " " + ea(operand, op & 0x80 ? 1 : 2) + "," + data;
        if ((op & 0xff80) == 0x4c00) {
            const auto extension = word();
            const bool divide = op & 0x40;
            const auto low = reg((extension >> 12) & 7);
            const auto high = reg(extension & 7);
            const bool pair = (extension & 0x0400) || (divide && high != low);
            const auto name = std::string(divide ? "div" : "mul") + (extension & 0x0800 ? "s.l " : "u.l ");
            return name + ea(operand, 2) + "," + (pair ? high + ":" + low : low);
        }
        if ((op & 0xfff8) == 0x4840) return "swap " + reg(op & 7);
        if ((op & 0xffc0) == 0x4840) return "pea " + ea(operand, 2);
        if ((op & 0xfff8) == 0x4880) return "ext.w " + reg(op & 7);
        if ((op & 0xfff8) == 0x48c0) return "ext.l " + reg(op & 7);
        if ((op & 0xfff8) == 0x49c0) return "extb.l " + reg(op & 7);
        if ((op & 0xf1c0) == 0x41c0)
            return "lea " + ea(operand, 2) + "," + reg(((op >> 9) & 7) + 8);
        if ((op & 0xfb80) == 0x4880) {
            const auto list = "#" + hex(word());
            const auto addressOperand = ea(operand, op & 0x40 ? 2 : 1);
            return sized("movem", op & 0x40 ? 2 : 1) + " " +
                   (op & 0x0400 ? addressOperand + "," + list : list + "," + addressOperand);
        }
        if ((op & 0xf9c0) == 0x40c0) {
            const unsigned type = (op >> 9) & 3;
            const std::string status = type == 0 || type == 3 ? "sr" : "ccr";
            const auto argument = ea(operand, 1);
            return "move " + (type < 2 ? status + "," + argument : argument + "," + status);
        }
        if ((op & 0xffc0) == 0x4800) return "nbcd " + ea(operand, 0);
        if ((op & 0xffc0) == 0x4ac0) return "tas " + ea(operand, 0);
        constexpr const char* unary[] = {"negx", "clr", "neg", "not", nullptr, "tst"};
        const unsigned operation = (op >> 8) & 15;
        if (size < 3 && operation <= 10 && !(operation & 1) && unary[operation >> 1])
            return sized(unary[operation >> 1], size) + " " + ea(operand, size);
        return "dc.w " + hex(op);
    }

    std::string binary(uint16_t op) {
        const unsigned family = op >> 12;
        const unsigned operand = op & 63;
        const unsigned opmode = (op >> 6) & 7;
        const unsigned size = opmode & 3;
        const unsigned dest = (op >> 9) & 7;
        const bool bcd = (op & 0xf1f0) == 0x8100 || (op & 0xf1f0) == 0xc100;
        const bool extended = size != 3 &&
                              ((op & 0xf130) == 0x9100 || (op & 0xf130) == 0xd100);
        if (bcd || extended) {
            const unsigned sourceEa = (op & 7) | (op & 8 ? 0x20 : 0);
            const unsigned destEa = dest | (op & 8 ? 0x20 : 0);
            const auto name = bcd ? (family == 8 ? "sbcd" : "abcd") :
                                   (family == 9 ? "subx" : "addx");
            return sized(name, bcd ? 0 : size) + " " + ea(sourceEa, 0) + "," + ea(destEa, 0);
        }
        if ((op & 0xf1f8) == 0xc140) return "exg " + reg(dest) + "," + reg(op & 7);
        if ((op & 0xf1f8) == 0xc148) return "exg " + reg(dest + 8) + "," + reg((op & 7) + 8);
        if ((op & 0xf1f8) == 0xc188) return "exg " + reg(dest) + "," + reg((op & 7) + 8);
        if (family == 11 && size != 3 && (op & 0xf138) == 0xb108)
            return sized("cmpm", size) + " " + ea(0x18 | (op & 7), size) + "," + ea(0x18 | dest, size);
        if (size == 3) {
            if (family == 8 || family == 12) {
                const std::string name = family == 8 ? "div" : "mul";
                return name + (opmode == 7 ? "s.w " : "u.w ") + ea(operand, 1) + "," + reg(dest);
            }
            const char* name = family == 9 ? "suba" : family == 11 ? "cmpa" : "adda";
            const unsigned width = opmode == 3 ? 1 : 2;
            return sized(name, width) + " " + ea(operand, width) + "," + reg(dest + 8);
        }
        const bool toEa = opmode >= 4;
        const char* name = family == 8 ? "or" : family == 9 ? "sub" :
                           family == 11 ? (toEa ? "eor" : "cmp") : family == 12 ? "and" : "add";
        const auto argument = ea(operand, size);
        return sized(name, size) + " " +
               (toEa ? reg(dest) + "," + argument : argument + "," + reg(dest));
    }

    std::string decode(uint16_t op) {
        const unsigned operand = op & 63;
        const unsigned size = (op >> 6) & 3;
        const unsigned cc = (op >> 8) & 15;
        switch (op >> 12) {
            case 0: return groupZero(op);
            case 1:
            case 2:
            case 3: {
                const unsigned width = (op >> 12) == 1 ? 0 : (op >> 12) == 2 ? 2 : 1;
                const unsigned dest = ((op >> 3) & 0x38) | ((op >> 9) & 7);
                const auto source = ea(operand, width);
                return sized((dest & 0x38) == 8 ? "movea" : "move", width) + " " + source + "," + ea(dest, width);
            }
            case 4: return groupFour(op);
            case 5:
                if (size != 3) {
                    const unsigned encoded = (op >> 9) & 7;
                    return sized(op & 0x100 ? "subq" : "addq", size) + " #" +
                           std::to_string(encoded ? encoded : 8) + "," + ea(operand, size);
                }
                if ((operand & 0x38) == 8) {
                    const auto base = pc;
                    return std::string("db") + (cc == 1 ? "ra" : names[cc]) + " " +
                           reg(op & 7) + "," + hex(base + static_cast<int16_t>(word()));
                }
                if (operand >= 0x3a && operand <= 0x3c) {
                    const auto name = std::string("trap") + names[cc];
                    if (operand == 0x3c) return name;
                    return name + " " + immediate(operand == 0x3a ? 1 : 2);
                }
                return std::string("s") + names[cc] + " " + ea(operand, 0);
            case 6: {
                const auto base = pc;
                uint32_t displacement = static_cast<int8_t>(op);
                if ((op & 0xff) == 0) displacement = static_cast<int16_t>(word());
                else if ((op & 0xff) == 0xff) displacement = longWord();
                const auto name = cc == 0 ? "bra" : cc == 1 ? "bsr" : std::string("b") + names[cc];
                return name + " " + hex(base + displacement);
            }
            case 7:
                if (!(op & 0x0100)) {
                    return "moveq #" + std::to_string(static_cast<int8_t>(op)) + "," + reg((op >> 9) & 7);
                }
                break;
            case 8:
            case 9:
            case 11:
            case 12:
            case 13: return binary(op);
            case 14: {
                const bool memory = size == 3;
                if (memory && (op & 0x0800)) break;
                constexpr const char* right[] = {"asr", "lsr", "roxr", "ror"};
                constexpr const char* left[] = {"asl", "lsl", "roxl", "rol"};
                const unsigned type = memory ? (op >> 9) & 3 : (op >> 3) & 3;
                const auto name = sized((op & 0x100 ? left : right)[type], memory ? 1 : size);
                if (memory) return name + " " + ea(operand, 1);
                const unsigned encoded = (op >> 9) & 7;
                const auto count = op & 0x20 ? reg(encoded) : "#" + std::to_string(encoded ? encoded : 8);
                return name + " " + count + "," + reg(op & 7);
            }
            case 15:
                if ((op & 0xffc0) == 0xf800) {
                    const auto extension = word();
                    if (op == 0xf800 && extension == 0x01c0) return "lpstop " + immediate(1);
                    const unsigned width = (extension >> 6) & 3;
                    const bool memory = extension & 0x0100;
                    if (width < 3 && !(extension & (memory ? 0x823f : 0x8238))) {
                        const auto name = sized(extension & 0x0800 ?
                            (extension & 0x0400 ? "tblsn" : "tbls") :
                            (extension & 0x0400 ? "tblun" : "tblu"), width);
                        const auto source = memory ? ea(operand, width) : reg(op & 7) + ":" + reg(extension & 7);
                        return name + " " + source + "," + reg((extension >> 12) & 7);
                    }
                }
                break;
        }
        return "dc.w " + hex(op);
    }
};

}  // namespace

std::string disassemble(uint32_t pc, PeekWord peek, void* context) {
    Trace trace{pc, peek, context};
    const uint16_t instruction = trace.word();
    return trace.decode(instruction);
}

}  // namespace M68k32
