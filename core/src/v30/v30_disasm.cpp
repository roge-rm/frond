#include "v30_disasm.h"

#include <cstdio>

namespace v30 {
namespace {

constexpr const char* byteRegs[] = {"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"};
constexpr const char* wordRegs[] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
constexpr const char* segRegs[] = {"es", "cs", "ss", "ds"};
constexpr const char* arithmetic[] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
constexpr const char* condition[] = {"jo", "jno", "jb", "jae", "je", "jne", "jbe", "ja",
                                     "js", "jns", "jp", "jnp", "jl", "jge", "jle", "jg"};
constexpr const char* reg(unsigned index, bool word) {
    return word ? wordRegs[index] : byteRegs[index];
}

std::string hex(unsigned value, bool word = false) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), word ? "0x%04x" : "0x%02x", value);
    return buf;
}

std::string instruction(std::string mnemonic, const std::string& dest, const std::string& src) {
    return mnemonic + " " + dest + ", " + src;
}

struct ModRM {
    unsigned group;
    std::string rm;
    bool memory;
};

struct Decoder {
    const uint8_t* bytes;
    size_t size;
    uint16_t ip;
    size_t pos = 0;
    bool truncated = false;

    unsigned byte() {
        if (pos < size) return bytes[pos++];
        truncated = true;
        return 0;
    }

    unsigned word() {
        unsigned low = byte();
        return low | (byte() << 8);
    }

    std::string imm(bool wide) {
        return hex(wide ? word() : byte(), wide);
    }

    std::string target(bool wide) {
        int displacement = wide ? int16_t(word()) : int8_t(byte());
        return hex(uint16_t(ip + pos + displacement), true);
    }

    std::string farAddress() {
        auto offset = imm(true);
        return imm(true) + ":" + offset;
    }

    ModRM operand(bool wide, bool showWidth = true) {
        static constexpr const char* base[] = {
            "bx+si", "bx+di", "bp+si", "bp+di", "si", "di", "bp", "bx"
        };
        unsigned modrm = byte();
        unsigned mod = modrm >> 6, group = (modrm >> 3) & 7, rm = modrm & 7;
        if (mod == 3) return {group, reg(rm, wide), false};
        std::string address;
        if (mod == 0 && rm == 6) {
            address = imm(true);
        } else {
            address = base[rm];
            int disp = 0;
            if (mod == 1) disp = int8_t(byte());
            if (mod == 2) disp = int16_t(word());
            if (disp) address += (disp < 0 ? "-" : "+") + hex(unsigned(disp < 0 ? -disp : disp));
        }
        std::string prefix = showWidth ? (wide ? "word " : "byte ") : "";
        return {group, prefix + "[" + address + "]", true};
    }

    std::string pair(const char* name, bool wide, bool toReg) {
        auto op = operand(wide);
        const char* r = reg(op.group, wide);
        return toReg ? instruction(name, r, op.rm) : instruction(name, op.rm, r);
    }

    std::string extended() {
        unsigned op = byte();
        if (op >= 0x10 && op <= 0x1f) {
            static constexpr const char* names[] = {"test1", "clr1", "set1", "not1"};
            auto arg = operand(op & 1);
            return instruction(names[(op >> 1) & 3], arg.rm, op & 8 ? imm(false) : "cl");
        }
        switch (op) {
            case 0x20: return "add4s";
            case 0x22: return "sub4s";
            case 0x26: return "cmp4s";
            case 0x28: return "rol4 " + operand(false).rm;
            case 0x2a: return "ror4 " + operand(false).rm;
            case 0x31: case 0x33: case 0x39: case 0x3b: {
                auto arg = operand(false);
                return instruction(op & 2 ? "ext" : "ins", arg.rm,
                                   op & 8 ? imm(false) : byteRegs[arg.group]);
            }
            case 0xff: return "brkem " + imm(false);
            default: return "db 0x0f, " + hex(op);
        }
    }

    std::string decode(unsigned op);
};

std::string Decoder::decode(unsigned op) {
    bool wide = op & 1;
    if (op < 0x40 && (op & 7) <= 5) {
        const char* name = arithmetic[op >> 3];
        if (op & 4) return instruction(name, reg(0, wide), imm(wide));
        return pair(name, wide, op & 2);
    }
    if (op >= 0x40 && op < 0x60) {
        static constexpr const char* ops[] = {"inc ", "dec ", "push ", "pop "};
        return std::string(ops[(op - 0x40) >> 3]) + wordRegs[op & 7];
    }
    if (op >= 0x70 && op < 0x80)
        return std::string(condition[op & 15]) + " " + target(false);
    if (op >= 0x80 && op < 0x84) {
        auto arg = operand(wide);
        auto value = op == 0x83 ? hex(uint16_t(int8_t(byte())), true) : imm(op == 0x81);
        return instruction(arithmetic[arg.group], arg.rm, value);
    }
    if (op > 0x90 && op < 0x98) return instruction("xchg", "ax", wordRegs[op & 7]);
    if (op >= 0xb0 && op < 0xc0) return instruction("mov", reg(op & 7, op & 8), imm(op & 8));
    if (op >= 0xd8 && op < 0xe0) {
        auto arg = operand(true, false);
        return instruction("esc", hex(((op & 7) << 3) | arg.group), arg.rm);
    }

    switch (op) {
        case 0x06: case 0x0e: case 0x16: case 0x1e:
            return std::string("push ") + segRegs[op >> 3];
        case 0x07: case 0x17: case 0x1f:
            return std::string("pop ") + segRegs[op >> 3];
        case 0x0f: return extended();
        case 0x27: return "daa";
        case 0x2f: return "das";
        case 0x37: return "aaa";
        case 0x3f: return "aas";
        case 0x60: return "pusha";
        case 0x61: return "popa";
        case 0x62: case 0x8d: case 0xc4: case 0xc5: {
            auto arg = operand(true, false);
            const char* name = op == 0x62 ? "bound" : op == 0x8d ? "lea" : op == 0xc4 ? "les" : "lds";
            return instruction(name, wordRegs[arg.group], arg.rm);
        }
        case 0x63: return "undef " + operand(true).rm;
        case 0x66: case 0x67: return "fpo2 " + operand(true).rm;
        case 0x68: return "push " + imm(true);
        case 0x6a: return "push " + hex(uint16_t(int8_t(byte())), true);
        case 0x69: case 0x6b: {
            auto arg = operand(true);
            auto value = op == 0x69 ? imm(true) : hex(uint16_t(int8_t(byte())), true);
            return instruction("imul", wordRegs[arg.group], arg.rm) + ", " + value;
        }
        case 0x6c: return "insb";
        case 0x6d: return "insw";
        case 0x6e: return "outsb";
        case 0x6f: return "outsw";
        case 0x84: case 0x85: return pair("test", wide, false);
        case 0x86: case 0x87: return pair("xchg", wide, false);
        case 0x88: case 0x89: case 0x8a: case 0x8b: return pair("mov", wide, op & 2);
        case 0x8c: case 0x8e: {
            auto arg = operand(true);
            const char* segment = segRegs[arg.group & 3];
            return op == 0x8c ? instruction("mov", arg.rm, segment) : instruction("mov", segment, arg.rm);
        }
        case 0x8f: return "pop " + operand(true).rm;
        case 0x90: return "nop";
        case 0x98: return "cbw";
        case 0x99: return "cwd";
        case 0x9a: return "call far " + farAddress();
        case 0x9b: return "poll";
        case 0x9c: return "pushf";
        case 0x9d: return "popf";
        case 0x9e: return "sahf";
        case 0x9f: return "lahf";
        case 0xa0: case 0xa1: case 0xa2: case 0xa3: {
            auto address = "[" + imm(true) + "]";
            const char* acc = reg(0, wide);
            return op & 2 ? instruction("mov", address, acc) : instruction("mov", acc, address);
        }
        case 0xa4: return "movsb";
        case 0xa5: return "movsw";
        case 0xa6: return "cmpsb";
        case 0xa7: return "cmpsw";
        case 0xa8: case 0xa9: return instruction("test", reg(0, wide), imm(wide));
        case 0xaa: return "stosb";
        case 0xab: return "stosw";
        case 0xac: return "lodsb";
        case 0xad: return "lodsw";
        case 0xae: return "scasb";
        case 0xaf: return "scasw";
        case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
            static constexpr const char* ops[] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "shl", "sar"};
            auto arg = operand(wide);
            return instruction(ops[arg.group], arg.rm, op < 0xd0 ? imm(false) : op & 2 ? "cl" : "1");
        }
        case 0xc2: return "ret " + imm(true);
        case 0xc3: return "ret";
        case 0xc6: case 0xc7: {
            auto arg = operand(wide);
            return instruction("mov", arg.rm, imm(wide));
        }
        case 0xc8: {
            auto frame = imm(true);
            return instruction("enter", frame, imm(false));
        }
        case 0xc9: return "leave";
        case 0xca: return "retf " + imm(true);
        case 0xcb: return "retf";
        case 0xcc: return "int3";
        case 0xcd: return "int " + imm(false);
        case 0xce: return "into";
        case 0xcf: return "iret";
        case 0xd4: return "aam " + imm(false);
        case 0xd5: return "aad " + imm(false);
        case 0xd6: case 0xd7: return "xlat";
        case 0xe0: return "loopne " + target(false);
        case 0xe1: return "loope " + target(false);
        case 0xe2: return "loop " + target(false);
        case 0xe3: return "jcxz " + target(false);
        case 0xe4: case 0xe5: return instruction("in", reg(0, wide), imm(false));
        case 0xe6: case 0xe7: return instruction("out", imm(false), reg(0, wide));
        case 0xe8: return "call " + target(true);
        case 0xe9: return "jmp " + target(true);
        case 0xea: return "jmp far " + farAddress();
        case 0xeb: return "jmp " + target(false);
        case 0xec: case 0xed: return instruction("in", reg(0, wide), "dx");
        case 0xee: case 0xef: return instruction("out", "dx", reg(0, wide));
        case 0xf4: return "hlt";
        case 0xf5: return "cmc";
        case 0xf6: case 0xf7: {
            static constexpr const char* ops[] = {"test", "test", "not", "neg", "mul", "imul", "div", "idiv"};
            auto arg = operand(wide);
            if (arg.group < 2) return instruction("test", arg.rm, imm(wide));
            return std::string(ops[arg.group]) + " " + arg.rm;
        }
        case 0xf8: return "clc";
        case 0xf9: return "stc";
        case 0xfa: return "cli";
        case 0xfb: return "sti";
        case 0xfc: return "cld";
        case 0xfd: return "std";
        case 0xfe: case 0xff: {
            static constexpr const char* ops[] = {"inc", "dec", "call", "call far", "jmp", "jmp far", "push", "push"};
            auto arg = operand(wide, false);
            if (op == 0xfe && arg.group > 1) return "undefined";
            std::string width;
            if (arg.memory && arg.group != 3 && arg.group != 5) width = wide ? "word " : "byte ";
            return std::string(ops[arg.group]) + " " + width + arg.rm;
        }
        default: return "db " + hex(op);
    }
}

const char* prefix(unsigned op) {
    switch (op) {
        case 0x26: return "es:";
        case 0x2e: return "cs:";
        case 0x36: return "ss:";
        case 0x3e: return "ds:";
        case 0x64: return "repnc";
        case 0x65: return "repc";
        case 0xf0: case 0xf1: return "lock";
        case 0xf2: return "repne";
        case 0xf3: return "rep";
        default: return nullptr;
    }
}

}  // namespace

Disassembly disassemble(const uint8_t* bytes, size_t size, uint16_t ip) {
    Decoder decoder{bytes, size, ip};
    std::string text;
    while (decoder.pos < size) {
        unsigned op = decoder.byte();
        if (const char* p = prefix(op)) {
            text += p;
            text += " ";
            continue;
        }
        text += decoder.decode(op);
        if (!decoder.truncated) return {text, decoder.pos};
        break;
    }
    return {"<truncated>", 0};
}

}  // namespace v30
