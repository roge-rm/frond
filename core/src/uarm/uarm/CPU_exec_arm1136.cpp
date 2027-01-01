//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "CPU_exec.inc"
#include "cortex_a8_jit.h"

#include <type_traits>

namespace {
constexpr int arm1136 = ARM_MEMORY_SYSTEM_ARM1136JFS;

template <bool thumb = false>
static void undefined(ArmCpu* cpu, uint32_t instr) {
    execFn_invalid<arm1136, thumb>(cpu, instr);
}

static bool validMode(unsigned mode) {
    switch (mode) {
        case ARM_SR_MODE_USR: case ARM_SR_MODE_FIQ: case ARM_SR_MODE_IRQ:
        case ARM_SR_MODE_SVC: case ARM_SR_MODE_ABT: case ARM_SR_MODE_UND: case ARM_SR_MODE_SYS:
            return true;
        default:
            return false;
    }
}

static void setEndian(ArmCpu* cpu, bool big) {
    cpu->armv6Status = (cpu->armv6Status & ~ARM_SR_E) | (big ? ARM_SR_E : 0);
}

static void changeProcessorState(ArmCpu* cpu, uint32_t instr) {
    if (!cpu->privileged) return;
    const unsigned effect = (instr >> 18) & 3;
    const bool changeMode = instr & (1u << 17);
    const unsigned masks = instr & (ARM_SR_A | ARM_SR_I | ARM_SR_F);
    if (effect == 1 || (effect == 0 && (masks || !changeMode)) ||
        (effect && !masks) || (!changeMode && (instr & ARM_SR_M)) ||
        (changeMode && !validMode(instr & ARM_SR_M)))
        return undefined(cpu, instr);

    auto status = cpuPrvMaterializeCPSR(cpu);
    if (effect == 2) status &= ~masks;
    if (effect == 3) status |= masks;
    if (changeMode) status = (status & ~ARM_SR_M) | (instr & ARM_SR_M);
    cpuPrvRestoreCpsr<arm1136>(cpu, status);
}

static void armSetEndian(ArmCpu* cpu, uint32_t instr) {
    setEndian(cpu, instr & (1u << 9));
}

static void thumbControl(ArmCpu* cpu, uint32_t instr) {
    if ((instr & 0xfff7u) == 0xb650u) {
        setEndian(cpu, instr & 8);
        return;
    }
    if (!cpu->privileged) return;
    const unsigned masks = (instr & 7) << 6;
    if (!masks) return undefined<true>(cpu, instr);
    const auto status = cpuPrvMaterializeCPSR(cpu);
    cpuPrvRestoreCpsr<arm1136>(cpu, (instr & 16) ? status | masks : status & ~masks);
}

template <bool write>
static bool wordAccess(ArmCpu* cpu, uint32_t address, uint32_t& value) {
    uint_fast8_t fault = 1;
    if (!(address & 3) && cpuPrvMemOp<arm1136, 4, write>(cpu, &value, address, cpu->privileged, &fault))
        return true;
    cpuPrvHandleMemErr<arm1136>(cpu, address, write, false, fault);
    return false;
}

template <bool store>
static void returnOrSaveState(ArmCpu* cpu, uint32_t instr) {
    const unsigned reg = (instr >> 16) & 15;
    const unsigned mode = instr & ARM_SR_M;
    if (!cpu->privileged ||
        (store && (!validMode(mode) || cpu->M == ARM_SR_MODE_SYS)) ||
        (!store && reg == REG_NO_PC))
        return undefined(cpu, instr);

    uint32_t& base = store
        ? ((mode == cpu->M || (mode == ARM_SR_MODE_USR && cpu->M == ARM_SR_MODE_SYS) ||
            (mode == ARM_SR_MODE_SYS && cpu->M == ARM_SR_MODE_USR))
                ? cpu->regs[REG_NO_SP] : cpuPrvModeToBankedRegsPtr(cpu, mode)->R13)
        : cpu->regs[reg];
    const bool increment = instr & (1u << 23);
    const bool before = instr & (1u << 24);
    const uint32_t address = base - (increment ? 0 : 8) + (before == increment ? 4 : 0);
    uint32_t returnPc = cpu->regs[REG_NO_LR], status = cpu->SPSR;
    if (!wordAccess<store>(cpu, address, returnPc) || !wordAccess<store>(cpu, address + 4, status))
        return;
    if constexpr (!store) {
        if (!validMode(status & ARM_SR_M)) return undefined(cpu, instr);
        if (instr & (1u << 21)) base += increment ? 8 : -8;
        cpuPrvRestoreCpsr<arm1136>(cpu, status);
        cpu->a8ItRestored = true;
        cpu->regs[REG_NO_PC] = returnPc & (cpu->T ? ~1u : ~3u);
    } else {
        if (instr & (1u << 21)) base += increment ? 8 : -8;
    }
}

static void waitForInterrupt(ArmCpu* cpu, uint32_t instr) {
    if (!cpuPrvConditionFails(cpu, instr) && cpu->armv6k) cpuArm920BeginWait(cpu);
}

static void clearExclusive(ArmCpu* cpu, uint32_t instr) {
    if (!cpu->armv6k) return undefined(cpu, instr);
    cpu->armv6ExclusiveSize = 0;
}

template <unsigned size, bool write>
static void exclusiveAccess(ArmCpu* cpu, uint32_t address, unsigned statusReg, unsigned valueReg, unsigned pairReg) {
    if (address & (size - 1)) {
        cpuPrvHandleMemErr<arm1136>(cpu, address, write, false, 1);
        return;
    }
    auto* mmu = cpu->memorySystem.mmu;
    const auto translation = mmuTranslate(mmu, mmuIsOn(mmu) ? cpuPrvMva(cpu, address) : address,
                                          cpu->privileged, write);
    if (!MMU_TRANSLATE_RESULT_OK(translation)) {
        cpuPrvHandleMemErr<arm1136>(cpu, address, write, false, MMU_TRANSLATE_RESULT_FSR(translation));
        return;
    }
    const uint32_t physical = MMU_TRANSLATE_RESULT_PA(translation);
    if constexpr (write) {
        const bool reserved = cpu->armv6ExclusiveSize == size && cpu->armv6ExclusiveAddress == physical;
        cpu->armv6ExclusiveSize = 0;
        if (!reserved) {
            cpu->regs[statusReg] = 1;
            return;
        }
    }

    using Value = std::conditional_t<size == 1, uint8_t, std::conditional_t<size == 2, uint16_t, uint32_t>>;
    Value value[2] = {};
    if constexpr (write) {
        value[0] = cpu->regs[valueReg];
        if constexpr (size == 8) value[1] = cpu->regs[pairReg];
    }
    uint_fast8_t fault = 0;
    if (!cpuPrvMemOp<arm1136, size, write>(cpu, value, address, cpu->privileged, &fault)) {
        cpuPrvHandleMemErr<arm1136>(cpu, address, write, false, fault);
        return;
    }
    if constexpr (write) {
        cpu->regs[statusReg] = 0;
    } else {
        cpu->regs[valueReg] = value[0];
        if constexpr (size == 8) cpu->regs[pairReg] = value[1];
        cpu->armv6ExclusiveAddress = physical;
        cpu->armv6ExclusiveSize = size;
#ifdef FROND_DYNARMIC
        // Route stores to the reserved page and its aliases through the monitor.
        if (cpu->jit) {
            const auto& region = cpu->mem->regions[REGION_RAM];
            if ((physical & ~4095u) >= region.pa && physical < region.ub) {
                auto* ram = static_cast<ArmRam*>(region.uD);
                jitArm1136ReservePage(cpu->jit, ram->buf.buffer + ((physical & ~4095u) - ram->adr));
            }
        }
#endif
    }
}

template <unsigned size, bool write>
static void exclusive(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    if constexpr (size != 4)
        if (!cpu->armv6k) return undefined(cpu, instr);
    const unsigned base = (instr >> 16) & 15;
    const unsigned status = (instr >> 12) & 15;
    const unsigned reg = write ? instr & 15 : status;
    if (base == 15 || reg == 15 || (size == 8 && (reg & 1)) ||
        (write && (status == base || status == reg || status == 15 ||
                   (size == 8 && status == reg + 1))))
        return undefined(cpu, instr);
    exclusiveAccess<size, write>(cpu, cpu->regs[base], status, reg, reg + 1);
}

static uint32_t extendByte(uint32_t value, bool positive) {
    return positive ? uint8_t(value) : uint32_t(int8_t(value));
}

static uint32_t extendHalf(uint32_t value, bool positive) {
    return positive ? uint16_t(value) : uint32_t(int16_t(value));
}

static void extend(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned source = instr & 15, dest = (instr >> 12) & 15, add = (instr >> 16) & 15;
    if (source == REG_NO_PC || dest == REG_NO_PC) return undefined(cpu, instr);
    const unsigned rotation = (instr >> 10) & 3;
    const uint32_t value = rotation ? cpuPrvROR(cpu->regs[source], rotation * 8) : cpu->regs[source];
    const uint32_t acc = add == REG_NO_PC ? 0 : cpu->regs[add];
    const bool positive = instr & (1u << 22);
    switch ((instr >> 20) & 3) {
        case 0: {
            const auto lo = uint16_t(acc + extendByte(value, positive));
            const auto hi = uint16_t((acc >> 16) + extendByte(value >> 16, positive));
            cpu->regs[dest] = (uint32_t(hi) << 16) | lo;
            break;
        }
        case 2: cpu->regs[dest] = acc + extendByte(value, positive); break;
        case 3: cpu->regs[dest] = acc + extendHalf(value, positive); break;
    }
}

static uint32_t reversed(uint32_t source, unsigned kind) {
    if (kind == 0) return __builtin_bswap32(source);
    if (kind == 1) return ((__builtin_bswap32(source) << 16) | (__builtin_bswap32(source) >> 16));
    return uint32_t(int16_t(__builtin_bswap16(uint16_t(source))));
}

static void reversal(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned source = instr & 15, dest = (instr >> 12) & 15;
    if (source == REG_NO_PC || dest == REG_NO_PC) return undefined(cpu, instr);
    const unsigned kind = (instr >> 7 & 1) + (instr >> 21 & 2);
    cpu->regs[dest] = reversed(cpu->regs[source], kind);
}

static void thumbExtendOrReverse(ArmCpu* cpu, uint32_t instr) {
    const auto value = cpu->regs[(instr >> 3) & 7];
    const unsigned kind = (instr >> 6) & 3;
    uint32_t& dest = cpu->regs[instr & 7];
    if ((instr & 0xff00) == 0xba00) {
        if (kind == 2) return undefined<true>(cpu, instr);
        dest = reversed(value, kind);
    } else {
        dest = (kind & 1) ? extendByte(value, kind & 2) : extendHalf(value, kind & 2);
    }
}

static void packHalf(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned lhs = (instr >> 16) & 15, rhs = instr & 15, dest = (instr >> 12) & 15;
    if (lhs == REG_NO_PC || rhs == REG_NO_PC || dest == REG_NO_PC) return undefined(cpu, instr);
    const unsigned shift = (instr >> 7) & 31;
    if (instr & (1u << 6)) {
        const auto low = int32_t(cpu->regs[rhs]) >> (shift ? shift : 31);
        cpu->regs[dest] = (cpu->regs[lhs] & 0xffff0000u) | uint16_t(low);
    } else {
        cpu->regs[dest] = (cpu->regs[lhs] & 0xffffu) | ((cpu->regs[rhs] << shift) & 0xffff0000u);
    }
}

static int64_t clampTo(int64_t value, unsigned width, bool positive) {
    const int64_t limit = int64_t(1) << (width - (positive ? 0 : 1));
    return std::clamp(value, positive ? 0 : -limit, limit - 1);
}

template <bool pair>
static void saturate(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned dest = (instr >> 12) & 15, src = instr & 15;
    if (dest == REG_NO_PC || src == REG_NO_PC) return undefined(cpu, instr);
    const bool positive = instr & (1u << 22);
    const unsigned width = ((instr >> 16) & (pair ? 15 : 31)) + !positive;
    auto limit = [&](int32_t value) {
        const auto saturated = clampTo(value, width, positive);
        if (saturated != value) cpu->Q = true;
        return uint32_t(saturated);
    };
    const uint32_t value = cpu->regs[src];
    if constexpr (pair) {
        cpu->regs[dest] = uint16_t(limit(int16_t(value))) | (limit(int16_t(value >> 16)) << 16);
    } else {
        const unsigned shift = (instr >> 7) & 31;
        const auto shifted = (instr & (1 << 6))
            ? int32_t(value) >> (shift ? shift : 31) : int32_t(value << shift);
        cpu->regs[dest] = limit(shifted);
    }
}

static void selectBytes(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned lhs = (instr >> 16) & 15, rhs = instr & 15, dest = (instr >> 12) & 15;
    if (lhs == REG_NO_PC || rhs == REG_NO_PC || dest == REG_NO_PC) return undefined(cpu, instr);
    uint32_t selected = 0;
    for (unsigned byte = 0; byte < 4; ++byte) {
        const auto value = cpu->regs[(cpu->armv6Status & (1u << (16 + byte))) ? lhs : rhs];
        selected |= value & (0xffu << (8 * byte));
    }
    cpu->regs[dest] = selected;
}

static void parallel(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned lhs = (instr >> 16) & 15, rhs = instr & 15, dest = (instr >> 12) & 15;
    if (lhs == REG_NO_PC || rhs == REG_NO_PC || dest == REG_NO_PC) return undefined(cpu, instr);
    const unsigned family = (instr >> 20) & 3;
    const unsigned operation = (instr >> 5) & 7;
    const unsigned bits = (operation & 4) ? 8 : 16;
    const unsigned mask = (1u << bits) - 1;
    const bool positive = instr & (1u << 22);
    const bool exchange = operation == 1 || operation == 2;
    uint32_t result = 0, ge = 0;
    for (unsigned offset = 0; offset < 32; offset += bits) {
        const auto a = (cpu->regs[lhs] >> offset) & mask;
        const auto b = (cpu->regs[rhs] >> (exchange ? offset ^ 16 : offset)) & mask;
        const int32_t left = positive ? a : (bits == 8 ? int8_t(a) : int16_t(a));
        const int32_t right = positive ? b : (bits == 8 ? int8_t(b) : int16_t(b));
        const bool subtract = operation == 3 || operation == 7 || (operation == 1 && !offset) ||
                              (operation == 2 && offset);
        int32_t lane = subtract ? left - right : left + right;
        if (family == 1) {
            const bool pass = positive && !subtract ? unsigned(lane) > mask : lane >= 0;
            if (pass) ge |= (bits == 8 ? 1u : 3u) << (offset / 8);
        } else if (family == 2) {
            lane = clampTo(lane, bits, positive);
        } else {
            lane >>= 1;
        }
        result |= (uint32_t(lane) & mask) << offset;
    }
    if (family == 1) cpu->armv6Status = (cpu->armv6Status & ~ARM_SR_GE) | (ge << 16);
    cpu->regs[dest] = result;
}

static void dualMultiply(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned lhs = instr & 15, rhs = (instr >> 8) & 15, acc = (instr >> 12) & 15, dest = (instr >> 16) & 15;
    const bool wide = instr & (1u << 22);
    if (lhs == REG_NO_PC || rhs == REG_NO_PC || dest == REG_NO_PC || (wide && (acc == REG_NO_PC || acc == dest)))
        return undefined(cpu, instr);
    const uint32_t a = cpu->regs[lhs], b = (instr & (1u << 5)) ? cpuPrvROR(cpu->regs[rhs], 16) : cpu->regs[rhs];
    const int64_t low = int16_t(a) * int16_t(b), high = int16_t(a >> 16) * int16_t(b >> 16);
    const int64_t product = low + ((instr & (1u << 6)) ? -high : high);
    if (wide) {
        const uint64_t out = ((uint64_t(cpu->regs[dest]) << 32) | cpu->regs[acc]) + uint64_t(product);
        cpu->regs[acc] = out;
        cpu->regs[dest] = out >> 32;
    } else {
        const int64_t out = product + (acc == REG_NO_PC ? 0 : int32_t(cpu->regs[acc]));
        if (int64_t(int32_t(product)) != product || int64_t(int32_t(out)) != out) cpu->Q = true;
        cpu->regs[dest] = out;
    }
}

static void mostSignificantMultiply(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned lhs = instr & 15, rhs = (instr >> 8) & 15, acc = (instr >> 12) & 15, dest = (instr >> 16) & 15;
    const bool subtract = instr & (1u << 7);
    if (lhs == REG_NO_PC || rhs == REG_NO_PC || dest == REG_NO_PC || (subtract && acc == REG_NO_PC))
        return undefined(cpu, instr);
    const uint64_t product = int64_t(int32_t(cpu->regs[lhs])) * int32_t(cpu->regs[rhs]);
    const uint64_t addend = acc == REG_NO_PC ? 0 : uint64_t(cpu->regs[acc]) << 32;
    const uint64_t sum = (subtract ? addend - product : addend + product) + ((instr & 32) ? 0x80000000u : 0);
    cpu->regs[dest] = sum >> 32;
}

static void unsignedMultiplyAccumulate(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned lhs = instr & 15, rhs = (instr >> 8) & 15, lo = (instr >> 12) & 15, hi = (instr >> 16) & 15;
    if (lhs == REG_NO_PC || rhs == REG_NO_PC || lo == REG_NO_PC || hi == REG_NO_PC || lo == hi)
        return undefined(cpu, instr);
    const uint64_t result = uint64_t(cpu->regs[lhs]) * cpu->regs[rhs] + cpu->regs[lo] + cpu->regs[hi];
    cpu->regs[lo] = result;
    cpu->regs[hi] = result >> 32;
}

static void sumDifferences(ArmCpu* cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    const unsigned lhs = instr & 15, rhs = (instr >> 8) & 15, acc = (instr >> 12) & 15, dest = (instr >> 16) & 15;
    if (lhs == REG_NO_PC || rhs == REG_NO_PC || dest == REG_NO_PC) return undefined(cpu, instr);
    uint32_t result = acc == REG_NO_PC ? 0 : cpu->regs[acc];
    for (unsigned offset = 0; offset < 32; offset += 8)
        result += std::abs(int(uint8_t(cpu->regs[lhs] >> offset)) - int(uint8_t(cpu->regs[rhs] >> offset)));
    cpu->regs[dest] = result;
}

}  // namespace

template <bool thumb>
static ExecFn cpuPrvArmv6Decode(uint32_t instr) {
    if constexpr (thumb) {
        if ((instr & 0xfff7u) == 0xb650u || (instr & 0xffe8u) == 0xb660u)
            return PREFIX_EXEC_FN(thumbControl);
        if ((instr & 0xff00u) == 0xb200u || (instr & 0xff00u) == 0xba00u)
            return PREFIX_EXEC_FN(thumbExtendOrReverse);
        return nullptr;
    }
    if ((instr >> 28) == 15) {
        if ((instr & 0xfff1fe20u) == 0xf1000000u) return PREFIX_EXEC_FN(changeProcessorState);
        if ((instr & 0xfffffdffu) == 0xf1010000u) return PREFIX_EXEC_FN(armSetEndian);
        if ((instr & 0xfe50ffffu) == 0xf8100a00u) return PREFIX_EXEC_FN(returnOrSaveState<false>);
        if ((instr & 0xfe5fffe0u) == 0xf84d0500u) return PREFIX_EXEC_FN(returnOrSaveState<true>);
        if (instr == 0xf57ff01fu) return PREFIX_EXEC_FN(clearExclusive);
        return nullptr;
    }
    switch (instr & 0x0ff00fffu) {
        case 0x01900f9fu: return PREFIX_EXEC_FN(exclusive<4, false>);
        case 0x01b00f9fu: return PREFIX_EXEC_FN(exclusive<8, false>);
        case 0x01d00f9fu: return PREFIX_EXEC_FN(exclusive<1, false>);
        case 0x01f00f9fu: return PREFIX_EXEC_FN(exclusive<2, false>);
    }
    switch (instr & 0x0ff00ff0u) {
        case 0x01800f90u: return PREFIX_EXEC_FN(exclusive<4, true>);
        case 0x01a00f90u: return PREFIX_EXEC_FN(exclusive<8, true>);
        case 0x01c00f90u: return PREFIX_EXEC_FN(exclusive<1, true>);
        case 0x01e00f90u: return PREFIX_EXEC_FN(exclusive<2, true>);
    }
    if ((instr & 0x0f8003f0u) == 0x06800070u && ((instr >> 20) & 3) != 1)
        return PREFIX_EXEC_FN(extend);
    switch (instr & 0x0fff0ff0u) {
        case 0x06bf0f30u: case 0x06bf0fb0u: case 0x06ff0fb0u:
            return PREFIX_EXEC_FN(reversal);
    }
    if ((instr & 0x0ff00030u) == 0x06800010u) return PREFIX_EXEC_FN(packHalf);
    if ((instr & 0x0fb00ff0u) == 0x06a00f30u) return PREFIX_EXEC_FN(saturate<true>);
    if ((instr & 0x0fa00030u) == 0x06a00010u) return PREFIX_EXEC_FN(saturate<false>);
    if ((instr & 0x0ff00ff0u) == 0x06800fb0u) return PREFIX_EXEC_FN(selectBytes);
    if ((instr & 0x0f800f10u) == 0x06000f10u && (instr & 0x00300000u)) {
        const unsigned op = (instr >> 5) & 7;
        if (op <= 4 || op == 7) return PREFIX_EXEC_FN(parallel);
    }
    if ((instr & 0x0fb00090u) == 0x07000010u) return PREFIX_EXEC_FN(dualMultiply);
    if ((instr & 0x0ff000d0u) == 0x07500010u || (instr & 0x0ff000d0u) == 0x075000d0u)
        return PREFIX_EXEC_FN(mostSignificantMultiply);
    if ((instr & 0x0ff000f0u) == 0x00400090u) return PREFIX_EXEC_FN(unsignedMultiplyAccumulate);
    if ((instr & 0x0ff000f0u) == 0x07800010u) return PREFIX_EXEC_FN(sumDifferences);
    if ((instr & 0x0fffffffu) == 0x0320f003u) return PREFIX_EXEC_FN(waitForInterrupt);
    if ((instr & 0x0fff0000u) == 0x03200000u && (instr & 0xf000u) == 0xf000u)
        return PREFIX_EXEC_FN(execFn_noop<arm1136, false>);
    return nullptr;
}

#ifdef FROND_DYNARMIC
bool cpuArm1136JitPlain(uint32_t word, bool thumb, uint32_t pc) {
    if (thumb) {
        const uint16_t half = uint16_t(word >> ((pc & 2) * 8));
        if (jitArm926Plain(word, true, pc)) return true;
        // Single transfers, SP/PC arithmetic, extend/reverse, and short branches.
        return (half >= 0x4800u && half < 0xb000u) ||
               ((half & 0xff00u) == 0x4600u && ((half >> 3) & 15u) != 15) ||
               (((half & 0xfe00u) == 0xb400u || (half & 0xfe00u) == 0xbc00u) && (half & 0x1ffu)) ||
               (half & 0xff00u) == 0xb200u ||
               ((half & 0xff00u) == 0xba00u && (half & 0xc0u) != 0x80u) ||
               (half >= 0xd000u && half < 0xde00u) ||
               (half & 0xf800u) == 0xe000u;
    }
    // The ARMv6 PLD hint consumes one slot without a data access in both engines.
    if (word >> 28 == 15)
        return (word & 0x0f70f000u) == 0x0550f000u || (word & 0x0f70f010u) == 0x0750f000u;
    if ((word & 0x0e000010u) == 0x06000010u || (word & 0x0ff000f0u) == 0x00400090u)
        return cpuPrvArmv6Decode<false>(word) != nullptr;
    if ((word & 0x0fc000f0u) == 0x00000090u) {
        const unsigned rd = (word >> 16) & 15, ra = (word >> 12) & 15;
        const bool accumulate = word & (1u << 21);
        return rd != 15 && ((word >> 8) & 15) != 15 && (word & 15) != 15 &&
               (accumulate ? ra != 15 : ra == 0);
    }
    // Dynarmic writes the base after the last access. A refused RAM transfer
    // can restart at the original base, with the same registers already loaded.
    if ((word & 0x0e400000u) == 0x08000000u) {
        const unsigned base = (word >> 16) & 15;
        const unsigned list = word & 0xffff;
        return base != 15 && list && (!(word & (1u << 21)) || !(list & (1u << base)));
    }
    if ((word & 0x0fff0fffu) == 0x010f0000u) return ((word >> 12) & 15) != 15;  // MRS CPSR
    // MOV pc,Rm and ADD pc,pc,Rm keep ARM state and discard both low bits.
    if ((word & 0x0ffffff0u) == 0x01a0f000u || (word & 0x0ffff010u) == 0x008ff000u)
        return (word & 15) != 15;
    if ((word & 0x0ffffff0u) == 0x012fff30u) return (word & 15) != 15;  // BLX Rm
    if ((word & 0x0ffff000u) == 0x0240f000u) return true;  // SUB pc,r0,#imm
    if ((word & 0x0fff0ff0u) == 0x016f0f10u)
        return ((word >> 12) & 15) != 15 && (word & 15) != 15;  // CLZ
    if ((word & 0x0c50f000u) == 0x0410f000u) {
        // LDR pc uses the same offset and writeback rules as a word load.
        const auto other = ((word >> 16) & 15) == 0 ? 1u : 0u;
        return cpuArm926JitPlain((word & ~0xf000u) | (other << 12));
    }
    return cpuArm926JitPlain(word);
}
#endif

void cpuArm1136SetExactOptimisations(ArmCpu* cpu, bool on) {
#ifdef FROND_DYNARMIC
    if (cpu->jit) on = false;
#endif
    cpu->arm1136ExactOptimisations = on && cpu->model == ArmCpuModel::arm1136jfs;
}

void cpuArm1136SetCallStop(ArmCpu* cpu, uint32_t pc) {
    if (cpu->model != ArmCpuModel::arm1136jfs) return;
    cpu->arm1136CallStop = pc | 1;
    cpuDropTranslatedCode(cpu);
}

bool cpuArm1136FetchPending(const ArmCpu* cpu) { return cpu->ic->arm920ContinuationCount != 0; }

// Resolve a span within an already live RAM page without walking the MMU
// or touching a device. Preserve the lookup order of the ordinary load path.
static const uint8_t* arm1136CrcRam(ArmCpu* cpu, uint32_t va, unsigned bytes, uint8_t& slot) {
    const auto& ram = cpu->mem->regions[REGION_RAM];
    auto* mmu = cpu->memorySystem.mmu;
    const bool enabled = mmuIsOn(mmu);
    uint32_t pa = va;
    if (enabled) {
        const auto mva = cpuPrvMva(cpu, va);
        const auto& state = mmu->arm1136;
        if (!arm1136TlbMatches(state.tlb[slot], mva, state.asid))
            slot = state.pageHint[(mva >> 12) & 1023];
        const auto& entry = state.tlb[slot];
        if (!arm1136TlbMatches(entry, mva, state.asid) || entry.offsetMask < 4095 || entry.subpageShift)
            return nullptr;
        const auto result = arm1136Result(mmu, entry, mva, cpu->privileged, false, false, true);
        if (!MMU_TRANSLATE_RESULT_OK(result)) return nullptr;
        pa = MMU_TRANSLATE_RESULT_PA(result);
    }
    if (pa < ram.pa || uint64_t(pa) + bytes > ram.ub) return nullptr;
    const auto* memory = static_cast<const ArmRam*>(ram.uD);
    return memory->buf.buffer + (pa - memory->adr);
}

uint32_t cpuArm1136Crc(ArmCpu* cpu, uint32_t* regs, uint32_t& cpsr, uint32_t budget) {
    constexpr uint32_t clocksPerWord = arm1136CrcWords.size();
    const uint32_t pc = regs[15];
    const uint32_t input = regs[1] + 4, table = regs[12];
    auto* mmu = cpu->memorySystem.mmu;
    if (cpu->model != ArmCpuModel::arm1136jfs || !cpu->privileged || (cpsr & (ARM_SR_T | ARM_SR_E)) ||
        !(*cpu->cp15ControlWord & 0x1000) || budget < clocksPerWord || !regs[2] || ((pc | input | table) & 3) || !input ||
        pc > UINT32_MAX - clocksPerWord * 4 || (table & 4095) > 4096 - 1024 ||
        cpu->debugStub || cpu->codeHookCount || cpu->exactStopCount || cpu->nativeCallDepth || cpu->nativePc[0] ||
        cpu->jitNativePcBreak || cpu->costMemory || cpu->ic->costOn || cpu->slowPath ||
        (cpu->waitingIrqs && !(cpsr & ARM_SR_I)) || (cpu->waitingFiqs && !(cpsr & ARM_SR_F)))
        return 0;

    // Read only resident instructions. In particular, never fetch the next
    // cache line early when some instructions would have fit the current slice.
    for (unsigned i = 0; i < arm1136CrcWords.size();) {
        const uint32_t address = pc + i * 4;
        const unsigned words = std::min<unsigned>((32 - (address & 31)) / 4, arm1136CrcWords.size() - i);
        const auto* ic = cpu->ic;
        const auto& line = ic->cache[calculateIndex(address)];
        if (line.revision != ic->revision || line.tag != calculateTag(address) ||
            line.fetchKey != icacheFetchKey(ic, cpu->privileged))
            return 0;
        if (std::memcmp(line.data + (address & 31), arm1136CrcWords.data() + i, words * 4)) return 0;
        i += words;
    }

    const uint32_t passes = std::min({regs[2], budget / clocksPerWord, (4096u - (input & 4095)) / 4});
    uint8_t dataSlot = mmu->arm1136.recent[0];
    const auto* data = arm1136CrcRam(cpu, input, passes * 4, dataSlot);
    uint8_t tableSlot = dataSlot;
    const auto* lookup = arm1136CrcRam(cpu, table, 1024, tableSlot);
    if (!data || !lookup) return 0;
    // A lookup has just made the table's entry recent. Requiring the same
    // input mapping again excludes overlapping TLB entries that switch priority.
    uint8_t nextDataSlot = tableSlot;
    if (passes > 1 && (!arm1136CrcRam(cpu, input, passes * 4, nextDataSlot) || nextDataSlot != dataSlot)) return 0;

    uint32_t crc = regs[0], entry = 0;
    for (uint32_t i = 0; i < passes; ++i) {
        uint32_t word;
        std::memcpy(&word, data + i * 4, sizeof(word));
        crc ^= le32toh(word);
        for (unsigned byte = 0; byte < 4; ++byte) {
            std::memcpy(&entry, lookup + (crc & 255) * 4, sizeof(entry));
            entry = le32toh(entry);
            crc = entry ^ (crc >> 8);
        }
    }
    mmu->arm1136.recent[0] = tableSlot;
    regs[0] = crc;
    regs[1] += passes * 4;
    regs[2] -= passes;
    regs[3] = entry;
    regs[15] = regs[2] ? pc : pc + clocksPerWord * 4;
    cpsr = (cpsr & 0x0fffffffu) | (regs[2] & ARM_SR_N) | (regs[2] ? 0 : ARM_SR_Z) | ARM_SR_C |
           (regs[2] == 0x7fffffffu ? ARM_SR_V : 0);
    return passes * clocksPerWord;
}

#include "cortex_a8_exec.ipp"

template uint32_t cpuDecodeArm<arm1136>(uint32_t);
template uint32_t cpuDecodeThumb<arm1136>(uint16_t, uint32_t&);
template uint32_t cpuCycle<arm1136, false>(ArmCpu*, uint32_t);
template uint32_t cpuPrvCycleOne<arm1136, false>(ArmCpu*);
template uint32_t cpuPrvCycleOne<arm1136, true>(ArmCpu*);
