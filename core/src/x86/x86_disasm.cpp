#include "x86_cpu.h"

#include <iomanip>
#include <sstream>

namespace frond::x86 {
namespace {

const char* registerName(unsigned index, unsigned width) {
    constexpr const char* names[3][8] = {
        {"al","cl","dl","bl","ah","ch","dh","bh"},
        {"ax","cx","dx","bx","sp","bp","si","di"},
        {"eax","ecx","edx","ebx","esp","ebp","esi","edi"}
    };
    return names[width == 1 ? 0 : width == 2 ? 1 : 2][index & 7];
}

constexpr const char* segments[] = {"es","cs","ss","ds","fs","gs","?","?"};
constexpr const char* conditions[] = {
    "o","no","b","ae","e","ne","be","a","s","ns","p","np","l","ge","le","g"
};

std::string hex(uint32_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

class Decode {
public:
    Decode(const uint8_t* data, unsigned size, bool wide)
        : data(data), size(size), operandBytes(wide ? 4 : 2), addressBytes(operandBytes) {}

    std::string instruction();

private:
    const uint8_t* data;
    unsigned size;
    unsigned operandBytes, addressBytes, pos = 0;
    const char* segment = nullptr;
    bool valid = true;

    unsigned next() {
        if (pos < size) return data[pos++];
        valid = false;
        return 0;
    }

    uint32_t immediate(unsigned bytes) {
        uint32_t value = 0;
        for (unsigned i = 0; i < bytes; ++i) value |= next() << (8 * i);
        return value;
    }

    std::string target(unsigned bytes) {
        const auto value = immediate(bytes);
        const auto sign = uint32_t(1) << (bytes * 8 - 1);
        const uint32_t delta = value & sign ? uint32_t(0) - ((value ^ sign) - sign) : value;
        return std::string(value & sign ? "$-" : "$+") + hex(delta);
    }

    std::string rm(unsigned modrm, unsigned width);
    std::string body(unsigned op);
    std::string extended(unsigned op);
};

std::string Decode::rm(unsigned modrm, unsigned width) {
    const auto mode = modrm >> 6, index = modrm & 7;
    if (mode == 3) return registerName(index, width);
    std::string address;
    if (addressBytes == 2) {
        constexpr const char* bases[] = {"bx+si","bx+di","bp+si","bp+di","si","di","bp","bx"};
        if (mode || index != 6) address = bases[index];
    } else {
        auto base = index;
        if (index == 4) {
            const auto sib = next(), scaled = (sib >> 3) & 7;
            base = sib & 7;
            if (scaled != 4) {
                address = registerName(scaled, 4);
                if (sib >> 6) address += "*" + std::to_string(1u << (sib >> 6));
            }
        }
        if (mode || base != 5) {
            if (!address.empty()) address += "+";
            address += registerName(base, 4);
        } else if (!address.empty()) {
            address += "+" + hex(immediate(4));
        }
    }
    if (address.empty()) address = hex(immediate(addressBytes));
    else if (mode == 1 || mode == 2) {
        const unsigned bytes = mode == 1 ? 1 : addressBytes;
        const auto disp = immediate(bytes);
        const auto sign = uint32_t(1) << (bytes * 8 - 1);
        if (disp & sign) address += "-" + hex(uint32_t(0) - ((disp ^ sign) - sign));
        else if (disp) address += "+" + hex(disp);
    }
    return (segment ? std::string(segment) + ":" : "") + "[" + address + "]";
}

std::string Decode::instruction() {
    const auto baseWidth = operandBytes;
    std::string prefixes;
    while (pos < size) {
        switch (const auto op = next()) {
            case 0x26: segment = "es"; break;
            case 0x2e: segment = "cs"; break;
            case 0x36: segment = "ss"; break;
            case 0x3e: segment = "ds"; break;
            case 0x64: segment = "fs"; break;
            case 0x65: segment = "gs"; break;
            case 0x66: operandBytes = baseWidth == 2 ? 4 : 2; break;
            case 0x67: addressBytes = baseWidth == 2 ? 4 : 2; break;
            case 0xf0: prefixes += "lock "; break;
            case 0xf2: prefixes += "repne "; break;
            case 0xf3: prefixes += "rep "; break;
            default: {
                const auto text = op == 0x0f ? extended(next()) : body(op);
                return valid ? prefixes + text : "incomplete instruction";
            }
        }
    }
    return "incomplete instruction";
}

std::string Decode::body(unsigned op) {
    constexpr const char* alu[] = {"add","or","adc","sbb","and","sub","xor","cmp"};
    const auto width = op & 1 ? operandBytes : 1;
    const auto pair = [this](const char* mnemonic, unsigned width, bool direction) {
        const auto modrm = next();
        const std::string reg = registerName(modrm >> 3, width), other = rm(modrm, width);
        return std::string(mnemonic) + " " + (direction ? reg + ", " + other : other + ", " + reg);
    };
    if (op < 0x40 && (op & 7) < 6) {
        if (!(op & 4)) return pair(alu[op >> 3], width, op & 2);
        return std::string(alu[op >> 3]) + " " + registerName(0, width) + ", " + hex(immediate(width));
    }
    if (op >= 0x40 && op <= 0x5f) {
        constexpr const char* names[] = {"inc","dec","push","pop"};
        return std::string(names[(op - 0x40) / 8]) + " " + registerName(op, operandBytes);
    }
    if (op >= 0x70 && op <= 0x7f) return std::string("j") + conditions[op & 15] + " " + target(1);
    if (op >= 0x90 && op <= 0x97 && op != 0x90)
        return std::string("xchg ") + registerName(0, operandBytes) + ", " + registerName(op, operandBytes);
    if (op >= 0xb0 && op <= 0xbf) {
        const auto bytes = op & 8 ? operandBytes : 1;
        return std::string("mov ") + registerName(op, bytes) + ", " + hex(immediate(bytes));
    }
    switch (op) {
        case 0x27: return "daa";
        case 0x2f: return "das";
        case 0x37: return "aaa";
        case 0x3f: return "aas";
        case 0x60: return operandBytes == 2 ? "pusha" : "pushad";
        case 0x61: return operandBytes == 2 ? "popa" : "popad";
        case 0x62: return pair("bound", operandBytes, true);
        case 0x63: return pair("arpl", 2, false);
        case 0x68: case 0x6a: return "push " + hex(immediate(op == 0x68 ? operandBytes : 1));
        case 0x80: case 0x81: case 0x82: case 0x83: {
            const auto modrm = next();
            const auto dest = rm(modrm, width);
            return std::string(alu[(modrm >> 3) & 7]) + " " + dest + ", " + hex(immediate(op == 0x83 ? 1 : width));
        }
        case 0x84: case 0x85: return pair("test", width, false);
        case 0x86: case 0x87: return pair("xchg", width, false);
        case 0x88: case 0x89: case 0x8a: case 0x8b: return pair("mov", width, op & 2);
        case 0x8c: case 0x8e: {
            const auto modrm = next();
            const std::string reg = segments[(modrm >> 3) & 7], other = rm(modrm, 2);
            return "mov " + (op == 0x8e ? reg + ", " + other : other + ", " + reg);
        }
        case 0x8d: return pair("lea", operandBytes, true);
        case 0x8f: return "pop " + rm(next(), operandBytes);
        case 0x90: return "nop";
        case 0x9a: case 0xea: {
            const auto offset = immediate(operandBytes), selector = immediate(2);
            return std::string(op == 0x9a ? "call far " : "jmp far ") + hex(selector) + ":" + hex(offset);
        }
        case 0x9b: return "wait";
        case 0x9c: return operandBytes == 2 ? "pushf" : "pushfd";
        case 0x9d: return operandBytes == 2 ? "popf" : "popfd";
        case 0xa0: case 0xa1: case 0xa2: case 0xa3: {
            const std::string reg = registerName(0, width);
            const auto other = (segment ? std::string(segment) + ":" : "") + "[" + hex(immediate(addressBytes)) + "]";
            return "mov " + (op & 2 ? other + ", " + reg : reg + ", " + other);
        }
        case 0x6c: case 0x6d: case 0x6e: case 0x6f:
        case 0xa4: case 0xa5: case 0xa6: case 0xa7: case 0xaa: case 0xab:
        case 0xac: case 0xad: case 0xae: case 0xaf: {
            constexpr const char* names[] = {"movs","cmps","?","stos","lods","scas"};
            const auto name = op < 0xa0 ? (op & 2 ? "outs" : "ins") : names[(op - 0xa4) >> 1];
            return std::string(name) + (width == 1 ? "b" : width == 2 ? "w" : "d");
        }
        case 0xc2: case 0xca: return std::string(op & 8 ? "retf " : "ret ") + hex(immediate(2));
        case 0xc3: return "ret";
        case 0xcb: return "retf";
        case 0xc6: case 0xc7: {
            const auto dest = rm(next(), width);
            return "mov " + dest + ", " + hex(immediate(width));
        }
        case 0xc9: return "leave";
        case 0xcc: return "int3";
        case 0xcd: return "int " + hex(next());
        case 0xcf: return operandBytes == 2 ? "iret" : "iretd";
        case 0xe0: case 0xe1: case 0xe2: case 0xe3: {
            constexpr const char* names[] = {"loopne","loope","loop","jcxz"};
            return std::string(op == 0xe3 && addressBytes == 4 ? "jecxz" : names[op & 3]) + " " + target(1);
        }
        case 0xe4: case 0xe5: case 0xe6: case 0xe7: case 0xec: case 0xed: case 0xee: case 0xef: {
            const std::string reg = registerName(0, width), port = op & 8 ? "dx" : hex(next());
            return op & 2 ? "out " + port + ", " + reg : "in " + reg + ", " + port;
        }
        case 0xe8: case 0xe9: case 0xeb:
            return std::string(op == 0xe8 ? "call " : "jmp ") + target(op == 0xeb ? 1 : operandBytes);
        case 0xf4: return "hlt";
        case 0xf8: return "clc";
        case 0xf9: return "stc";
        case 0xfa: return "cli";
        case 0xfb: return "sti";
        case 0xfc: return "cld";
        case 0xfd: return "std";
        default: return "opcode " + hex(op);
    }
}

std::string Decode::extended(unsigned op) {
    if (op >= 0x80 && op <= 0x8f) return std::string("j") + conditions[op & 15] + " " + target(operandBytes);
    if (op >= 0x90 && op <= 0x9f) return std::string("set") + conditions[op & 15] + " " + rm(next(), 1);
    if (op >= 0xc8 && op <= 0xcf) return std::string("bswap ") + registerName(op, 4);
    switch (op) {
        case 0x00: case 0x01: {
            constexpr const char* names[][8] = {
                {"sldt","str","lldt","ltr","verr","verw","?","?"},
                {"sgdt","sidt","lgdt","lidt","smsw","?","lmsw","invlpg"}
            };
            const auto modrm = next();
            return std::string(names[op][(modrm >> 3) & 7]) + " " + rm(modrm, 2);
        }
        case 0x06: return "clts";
        case 0x08: return "invd";
        case 0x09: return "wbinvd";
        case 0x0b: return "ud2";
        case 0x20: case 0x21: case 0x22: case 0x23: {
            const auto modrm = next();
            const std::string reg = registerName(modrm, 4);
            const auto control = std::string(op & 1 ? "dr" : "cr") + std::to_string((modrm >> 3) & 7);
            return "mov " + (op & 2 ? control + ", " + reg : reg + ", " + control);
        }
        case 0xb0: case 0xb1: case 0xc0: case 0xc1: {
            const auto modrm = next(), bytes = op & 1 ? operandBytes : 1;
            return std::string(op >= 0xc0 ? "xadd " : "cmpxchg ") + rm(modrm, bytes) + ", " +
                   registerName(modrm >> 3, bytes);
        }
        case 0xb6: case 0xb7: case 0xbe: case 0xbf: {
            const auto modrm = next();
            return std::string(op & 8 ? "movsx " : "movzx ") + registerName(modrm >> 3, operandBytes) +
                   ", " + rm(modrm, op & 1 ? 2 : 1);
        }
        default: return "opcode " + hex(0x0f00 | op);
    }
}

}

std::string Cpu::disassembleLast() const {
    if (!fetched) return {};
    std::ostringstream line;
    line << std::hex << std::setfill('0') << std::setw(8) << instructionAddress << "  ";
    for (unsigned i = 0; i < fetched; ++i) line << std::setw(2) << unsigned(instructionBytes[i]) << ' ';
    line << " " << Decode(instructionBytes.data(), fetched, instructionWide).instruction();
    return line.str();
}

}
