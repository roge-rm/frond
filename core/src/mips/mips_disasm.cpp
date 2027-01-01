#include "mips_disasm.h"

#include "mips16_decode.h"

#include <cstdio>

namespace {
std::string hex(uint32_t n) {
    char text[11];
    snprintf(text, sizeof(text), "0x%08x", n);
    return text;
}
std::string reg(unsigned n) { return "r" + std::to_string(n); }
}  // namespace

std::string mipsDisassemble(uint32_t pc, uint32_t bits, unsigned& bytes) {
    using namespace mips16;
    bool compact = pc & 1;
    bytes = compact && !pair(bits) ? 2 : 4;
    pc &= ~1u;
    auto d = compact ? decode(bits) : Decoded{Normal, bits};
    unsigned op = d.op, m = op >> 26, fn = op & 63;
    unsigned rs = op >> 21 & 31, rt = op >> 16 & 31, rd = op >> 11 & 31, sa = op >> 6 & 31;
    auto a = reg(rs), b = reg(rt), c = reg(rd);
    auto imm = std::to_string(int16_t(op));
    auto destination = hex(pc + bytes + int16_t(op) * (compact ? 2 : 4));
    if (d.kind == Invalid) return ".half " + hex(uint16_t(bits));
    if (d.kind == Branch) {
        if (!rs) return "b " + destination;
        if (rs == 24) return (m == 4 ? "bteqz " : "btnez ") + destination;
        return (m == 4 ? "beqz " : "bnez ") + a + ", " + destination;
    }
    if (m == 2 || m == 3 || m == 29)
        return (m == 2 ? "j " : m == 3 ? "jal " : "jalx ") +
               hex(((pc + 4) & 0xf0000000) | ((op & 0x3ffffff) << 2));
    if (compact && m == 13) return "li " + b + ", " + std::to_string(uint16_t(op));
    if (compact && m == 14) return "cmpi " + a + ", " + std::to_string(uint16_t(op));
    if (d.kind == PcRelative) a = "pc";
    if (!m) {
        static constexpr const char* special[] = {
            "sll","","srl","sra","sllv","","srlv","srav",
            "jr","jalr","","","syscall","break","","sync",
            "mfhi","mthi","mflo","mtlo","dsllv","","dsrlv","dsrav",
            "mult","multu","div","divu","dmult","dmultu","ddiv","ddivu",
            "add","addu","sub","subu","and","or","xor","nor",
            "macc","dmacc","slt","sltu","dadd","daddu","dsub","dsubu",
            "tge","tgeu","tlt","tltu","teq","","tne","",
            "dsll","","dsrl","dsra","dsll32","","dsrl32","dsra32"
        };
        std::string name = special[fn];
        if (name.empty()) return ".word " + hex(bits);
        if (compact && fn == 37 && !rt) return "move " + c + ", " + a;
        if (compact && fn == 38 && rd == 24) return "cmp " + a + ", " + b;
        if (compact && fn == 39) return "not " + c + ", " + b;
        if (compact && fn == 35 && !rs) return "neg " + c + ", " + b;
        if (fn == 12 || fn == 13 || fn == 15) return name;
        name += " ";
        if (fn < 4 || fn >= 56) return name + c + ", " + b + ", " + std::to_string(sa);
        if (fn == 8 || fn == 17 || fn == 19) return name + a;
        if (fn == 9) return name + c + ", " + a;
        if (fn == 16 || fn == 18) return name + c;
        if (fn < 8 || (fn >= 20 && fn < 24)) return name + c + ", " + b + ", " + a;
        if (fn < 32 || fn >= 48) return name + a + ", " + b;
        if (fn == 40 || fn == 41) return name + c + ", " + a + ", " + b + ", " + std::to_string(sa);
        return name + c + ", " + a + ", " + b;
    }
    if (m == 1) {
        static constexpr const char* types[] = {
            "bltz","bgez","bltzl","bgezl","","","","",
            "tgei","tgeiu","tlti","tltiu","teqi","","tnei","",
            "bltzal","bgezal","bltzall","bgezall"
        };
        if (rt < 20 && types[rt][0])
            return types[rt] + (" " + a + ", ") + (rt >= 8 && rt < 16 ? imm : destination);
        return ".word " + hex(bits);
    }
    static constexpr const char* primary[] = {
        "","","","","beq","bne","blez","bgtz",
        "addi","addiu","slti","sltiu","andi","ori","xori","lui",
        "cop0","cop1","cop2","","beql","bnel","blezl","bgtzl",
        "daddi","daddiu","ldl","ldr","","","","",
        "lb","lh","lwl","lw","lbu","lhu","lwr","lwu",
        "sb","sh","swl","sw","sdl","sdr","swr","cache",
        "ll","lwc1","lwc2","","lld","ldc1","ldc2","ld",
        "sc","swc1","swc2","","scd","sdc1","sdc2","sd"
    };
    std::string name = primary[m];
    if (name.empty()) return ".word " + hex(bits);
    name += " ";
    if (m < 8 || (m >= 20 && m < 24))
        return name + a + ", " + (m & 2 ? "" : b + ", ") + destination;
    if (m >= 16 && m <= 18) {
        if (rs == 0 || rs == 4)
            return (rs ? "mtc" : "mfc") + std::to_string(m - 16) + " " + b + ", " + c;
        return name + hex(op & 0x3ffffff);
    }
    if (m >= 26) return name + b + ", " + imm + "(" + a + ")";
    if (m >= 12 && m <= 15) imm = std::to_string(uint16_t(op));
    return name + b + ", " + (m == 15 ? "" : a + ", ") + imm;
}
