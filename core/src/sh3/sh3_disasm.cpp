#include "sh3_disasm.h"

#include <cstdio>

namespace Sh3 {
namespace {
template <typename... Args>
std::string format(const char* pattern, Args... args) {
    char text[64];
    std::snprintf(text, sizeof(text), pattern, args...);
    return text;
}

int signedField(unsigned value, unsigned bits) {
    const unsigned sign = 1u << (bits - 1);
    return int(value ^ sign) - int(sign);
}

std::string controlRegister(unsigned encoded) {
    static constexpr const char* names[] = {"sr", "gbr", "vbr", "ssr", "spc"};
    if (encoded < sizeof(names) / sizeof(*names)) return names[encoded];
    if (encoded >= 8) return format("r%u_bank", encoded - 8);
    return {};
}

const char* systemRegister(unsigned encoded) {
    static constexpr const char* names[] = {"mach", "macl", "pr"};
    return encoded < sizeof(names) / sizeof(*names) ? names[encoded] : nullptr;
}
}  // namespace

std::string disassemble(uint16_t instruction, uint32_t pc) {
    const unsigned n = (instruction >> 8) & 15;
    const unsigned m = (instruction >> 4) & 15;
    const unsigned low = instruction & 15;
    const unsigned imm = instruction & 255;
    const auto regs = [=](const char* op) { return format("%s r%u,r%u", op, m, n); };
    const auto reg = [=](const char* op) { return format("%s r%u", op, n); };
    const auto branch = [=](const char* op, unsigned offset, unsigned bits) {
        return format("%s 0x%08x", op, pc + 4 + uint32_t(signedField(offset, bits) * 2));
    };

    switch (instruction >> 12) {
        case 0x0:
            switch (instruction) {
                case 0x0008: return "clrt";
                case 0x0009: return "nop";
                case 0x000b: return "rts";
                case 0x0018: return "sett";
                case 0x0019: return "div0u";
                case 0x001b: return "sleep";
                case 0x0028: return "clrmac";
                case 0x002b: return "rte";
                case 0x0038: return "ldtlb";
                case 0x0048: return "clrs";
                case 0x0058: return "sets";
            }
            switch (imm) {
                case 0x03: return reg("bsrf");
                case 0x23: return reg("braf");
                case 0x29: return reg("movt");
                case 0x83: return format("pref @r%u", n);
            }
            switch (low) {
                case 2: {
                    const auto name = controlRegister(m);
                    if (!name.empty()) return format("stc %s,r%u", name.c_str(), n);
                    break;
                }
                case 4: return format("mov.b r%u,@(r0,r%u)", m, n);
                case 5: return format("mov.w r%u,@(r0,r%u)", m, n);
                case 6: return format("mov.l r%u,@(r0,r%u)", m, n);
                case 7: return regs("mul.l");
                case 10:
                    if (const char* name = systemRegister(m)) return format("sts %s,r%u", name, n);
                    break;
                case 12: return format("mov.b @(r0,r%u),r%u", m, n);
                case 13: return format("mov.w @(r0,r%u),r%u", m, n);
                case 14: return format("mov.l @(r0,r%u),r%u", m, n);
                case 15: return format("mac.l @r%u+,@r%u+", m, n);
            }
            break;
        case 0x1:
            return format("mov.l r%u,@(0x%x,r%u)", m, low * 4, n);
        case 0x2: {
            if (low < 3) return format("mov.%c r%u,@r%u", "bwl"[low], m, n);
            if (low >= 4 && low <= 6) return format("mov.%c r%u,@-r%u", "bwl"[low - 4], m, n);
            static constexpr const char* ops[] = {
                "div0s", "tst", "and", "xor", "or", "cmp/str", "xtrct", "mulu.w", "muls.w",
            };
            if (low >= 7) return regs(ops[low - 7]);
            break;
        }
        case 0x3: {
            static constexpr const char* ops[] = {
                "cmp/eq", nullptr, "cmp/hs", "cmp/ge", "div1", "dmulu.l", "cmp/hi", "cmp/gt",
                "sub", nullptr, "subc", "subv", "add", "dmuls.l", "addc", "addv",
            };
            if (ops[low]) return regs(ops[low]);
            break;
        }
        case 0x4: {
            switch (imm) {
                case 0x00: return reg("shll");
                case 0x01: return reg("shlr");
                case 0x04: return reg("rotl");
                case 0x05: return reg("rotr");
                case 0x08: return reg("shll2");
                case 0x09: return reg("shlr2");
                case 0x0b: return format("jsr @r%u", n);
                case 0x10: return reg("dt");
                case 0x11: return reg("cmp/pz");
                case 0x15: return reg("cmp/pl");
                case 0x18: return reg("shll8");
                case 0x19: return reg("shlr8");
                case 0x1b: return format("tas.b @r%u", n);
                case 0x20: return reg("shal");
                case 0x21: return reg("shar");
                case 0x24: return reg("rotcl");
                case 0x25: return reg("rotcr");
                case 0x28: return reg("shll16");
                case 0x29: return reg("shlr16");
                case 0x2b: return format("jmp @r%u", n);
            }
            switch (low) {
                case 2:
                    if (const char* name = systemRegister(m))
                        return format("sts.l %s,@-r%u", name, n);
                    break;
                case 3: {
                    const auto name = controlRegister(m);
                    if (!name.empty()) return format("stc.l %s,@-r%u", name.c_str(), n);
                    break;
                }
                case 6:
                    if (const char* name = systemRegister(m))
                        return format("lds.l @r%u+,%s", n, name);
                    break;
                case 7: {
                    const auto name = controlRegister(m);
                    if (!name.empty()) return format("ldc.l @r%u+,%s", n, name.c_str());
                    break;
                }
                case 10:
                    if (const char* name = systemRegister(m)) return format("lds r%u,%s", n, name);
                    break;
                case 12: return regs("shad");
                case 13: return regs("shld");
                case 14: {
                    const auto name = controlRegister(m);
                    if (!name.empty()) return format("ldc r%u,%s", n, name.c_str());
                    break;
                }
                case 15: return format("mac.w @r%u+,@r%u+", m, n);
            }
            break;
        }
        case 0x5:
            return format("mov.l @(0x%x,r%u),r%u", low * 4, m, n);
        case 0x6: {
            if (low < 3) return format("mov.%c @r%u,r%u", "bwl"[low], m, n);
            if (low >= 4 && low <= 6) return format("mov.%c @r%u+,r%u", "bwl"[low - 4], m, n);
            static constexpr const char* ops[] = {
                "not", "swap.b", "swap.w", "negc", "neg", "extu.b", "extu.w", "exts.b", "exts.w",
            };
            if (low == 3) return regs("mov");
            return regs(ops[low - 7]);
        }
        case 0x7:
            return format("add #%d,r%u", signedField(imm, 8), n);
        case 0x8:
            switch (n) {
                case 0: return format("mov.b r0,@(0x%x,r%u)", low, m);
                case 1: return format("mov.w r0,@(0x%x,r%u)", low * 2, m);
                case 4: return format("mov.b @(0x%x,r%u),r0", low, m);
                case 5: return format("mov.w @(0x%x,r%u),r0", low * 2, m);
                case 8: return format("cmp/eq #%d,r0", signedField(imm, 8));
                case 9: return branch("bt", imm, 8);
                case 11: return branch("bf", imm, 8);
                case 13: return branch("bt/s", imm, 8);
                case 15: return branch("bf/s", imm, 8);
            }
            break;
        case 0x9:
            return format("mov.w @(0x%x,pc),r%u", imm * 2, n);
        case 0xa:
            return branch("bra", instruction & 0xfff, 12);
        case 0xb:
            return branch("bsr", instruction & 0xfff, 12);
        case 0xc: {
            if (n < 3) return format("mov.%c r0,@(0x%x,gbr)", "bwl"[n], imm << n);
            if (n >= 4 && n <= 6)
                return format("mov.%c @(0x%x,gbr),r0", "bwl"[n - 4], imm << (n - 4));
            if (n == 3) return format("trapa #0x%x", imm);
            if (n == 7) return format("mova @(0x%x,pc),r0", imm * 4);
            static constexpr const char* ops[] = {"tst", "and", "xor", "or"};
            if (n < 12) return format("%s #0x%x,r0", ops[n & 3], imm);
            return format("%s.b #0x%x,@(r0,gbr)", ops[n & 3], imm);
        }
        case 0xd:
            return format("mov.l @(0x%x,pc),r%u", imm * 4, n);
        case 0xe:
            return format("mov #%d,r%u", signedField(imm, 8), n);
    }

    return format(".word 0x%04x", unsigned(instruction));
}
}  // namespace Sh3
