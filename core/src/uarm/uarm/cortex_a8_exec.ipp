// Cortex-A8 uses the ARM11 instruction handlers for their shared encodings.
// Thumb-2 keeps the architectural instruction width and IT state at retirement.
namespace {

constexpr uint32_t itMask = 0x0600fc00;

CortexA8L1Cache::Line* cortexA8CachedLine(ArmCpu* cpu, uint32_t va, uint32_t pa) {
    auto& cache = cpu->a8Icache;
    if (auto* line = cache.find(va, pa)) return line;

    const auto start = cache.lineAddress(pa);
    std::array<uint32_t, CortexA8L1Cache::lineBytes / 4> words;
    if (!memInstructionFetch<CortexA8L1Cache::lineBytes>(cpu->mem, start, words.data())) return nullptr;
    auto& line = cache.select(va);
    line.physical = start;
    line.dirty = false;
    line.words = words;
    return &line;
}

bool cortexA8CacheFetch(const ArmCpu* cpu, uint64_t translation) {
    return (*cpu->cp15ControlWord & (1u << 12)) &&
           (!mmuIsOn(cpu->memorySystem.mmu) || MMU_TRANSLATE_RESULT_CACHEABLE(translation));
}

struct A8FetchLine {
    const CortexA8L1Cache::Line* line = nullptr;
    unsigned set = 0;
};

static FORCE_INLINE MMUTranslateResult cortexA8TranslateFetch(ArmMmu* mmu, uint32_t va, bool privileged) {
    if (mmu->transTablPA == MMU_DISABLED_TTP) return va;
    const auto& state = mmu->arm1136;
    const auto& entry = state.tlb[state.recent[1]];
    if (arm1136TlbMatches(entry, va, state.asid))
        return arm1136Result(mmu, entry, va, privileged, false, true, true);
    return mmuTranslateFetch(mmu, va, privileged);
}

template <unsigned size>
static FORCE_INLINE bool cortexA8Fetch(ArmCpu* cpu, uint32_t va, uint_fast8_t& fault, uint32_t& value,
                                     A8FetchLine& last) {
    if (va & (size - 1)) {
        fault = 1;
        return false;
    }
    auto* mmu = cpu->memorySystem.mmu;
    const auto translation = cortexA8TranslateFetch(mmu, va, cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(translation)) {
        fault = MMU_TRANSLATE_RESULT_FSR(translation);
        return false;
    }
    const auto pa = MMU_TRANSLATE_RESULT_PA(translation);
    uint32_t word = 0;
    if (cortexA8CacheFetch(cpu, translation)) {
        const auto set = cpu->a8Icache.setIndex(va);
        if (!last.line || last.set != set || last.line->physical != cpu->a8Icache.lineAddress(pa)) {
            last.line = cortexA8CachedLine(cpu, va, pa);
            last.set = set;
        }
        const auto* line = last.line;
        if (!line) {
            fault = 8;
            return false;
        }
        word = line->words[(pa & (CortexA8L1Cache::lineBytes - 1u)) / 4];
        if constexpr (size == 2) word = uint16_t(word >> ((pa & 2) * 8));
    } else {
        last.line = nullptr;
        if (!memInstructionFetch<size>(cpu->mem, pa, &word)) {
            fault = 8;
            return false;
        }
    }
    value = word;
    return true;
}

uint8_t cortexA8It(const ArmCpu* cpu) {
    return ((cpu->armv6Status >> 8) & 0xfc) | ((cpu->armv6Status >> 25) & 3);
}

void cortexA8SetIt(ArmCpu* cpu, uint8_t it) {
    cpu->armv6Status = (cpu->armv6Status & ~itMask) |
                     (uint32_t(it & 0xfc) << 8) | (uint32_t(it & 3) << 25);
}

uint8_t cortexA8AdvanceIt(uint8_t it) {
    return (it & 7) == 0 ? 0 : (it & 0xe0) | ((it << 1) & 0x1f);
}

uint32_t signExtend(uint32_t value, unsigned bits) {
    const uint32_t sign = 1u << (bits - 1);
    return (value ^ sign) - sign;
}

uint32_t rotateRight(uint32_t value, unsigned shift) {
    return shift ? (value >> shift) | (value << (32 - shift)) : value;
}

uint32_t reverseBits(uint32_t value) {
    value = ((value >> 1) & 0x55555555) | ((value & 0x55555555) << 1);
    value = ((value >> 2) & 0x33333333) | ((value & 0x33333333) << 2);
    value = ((value >> 4) & 0x0f0f0f0f) | ((value & 0x0f0f0f0f) << 4);
    return __builtin_bswap32(value);
}

uint32_t bitfieldMask(unsigned width) {
    return width == 32 ? ~0u : (1u << width) - 1;
}

bool bitfield(ArmCpu* cpu, unsigned kind, unsigned rd, unsigned rn, unsigned lsb, unsigned end) {
    if (rd == 15) return false;
    if (kind == 1) {
        if (end < lsb) return false;
        const uint32_t mask = bitfieldMask(end - lsb + 1) << lsb;
        const uint32_t source = rn == 15 ? 0 : cpu->regs[rn] << lsb;
        cpu->regs[rd] = (cpu->regs[rd] & ~mask) | (source & mask);
    } else {
        const unsigned width = end + 1;
        if (rn == 15 || lsb + width > 32) return false;
        const uint32_t bits = (cpu->regs[rn] >> lsb) & bitfieldMask(width);
        cpu->regs[rd] = kind == 0 ? signExtend(bits, width) : bits;
    }
    return true;
}

bool cortexA8ArmExtra(ArmCpu* cpu, uint32_t word) {
    const uint32_t op = word & 0x0fffffffu;
    const bool uncond = word >> 28 == 15;
    if (uncond) {
        // NEON element and structure loads have bit 20 clear; with it set, F4 is PLI (immediate).
        if ((word & 0xfe000000) == 0xf2000000 || (word & 0xff100000) == 0xf4000000) {
            if (!armNeonV7Execute(cpu, cpu->vfpV2, word)) undefined(cpu, word);
            return true;
        }
        if ((op & 0x0ffffff0) == 0x057ff040 || (op & 0x0ffffff0) == 0x057ff050 ||
            (op & 0x0ffffff0) == 0x057ff060 || (op & 0x0ffffff0) == 0x057ff010) {
            // Accesses in this memory model complete in program order.
            if ((op & 0xf0) == 0x10) cpu->armv6ExclusiveSize = 0;
            if ((op & 0xf0) == 0x60) cpuDropPrefetch(cpu);
            return true;
        }
        if ((op & 0x0d70f000) == 0x0550f000 || (op & 0x0d70f000) == 0x0450f000)
            return true;  // Preload data or instructions.
        return false;
    }
    const unsigned rd = (op >> 12) & 15;
    const unsigned rm = op & 15;
    if ((op & 0x0ffffff0) == 0x01600070) {
        if (!cpu->privileged || !cpu->a8SecureCall || !cpu->a8SecureCall(cpu->a8SecureContext, cpu, rm))
            undefined(cpu, word);
        return true;
    }
    if ((op & 0x0fb00000) == 0x03000000) {
        if (rd == 15) return false;
        const uint32_t imm16 = ((op >> 4) & 0xf000) | (op & 0xfff);
        cpu->regs[rd] = (op & 0x00400000) ? (cpu->regs[rd] & 0xffff) | (imm16 << 16) : imm16;
        return true;
    }
    switch (op & 0x0fe00070) {
        case 0x07a00050: return bitfield(cpu, 0, rd, rm, (op >> 7) & 31, (op >> 16) & 31);
        case 0x07c00010: return bitfield(cpu, 1, rd, rm, (op >> 7) & 31, (op >> 16) & 31);
        case 0x07e00050: return bitfield(cpu, 2, rd, rm, (op >> 7) & 31, (op >> 16) & 31);
    }
    if ((op & 0x0fff0ff0) == 0x06ff0f30) {
        if (rd == 15 || rm == 15) return false;
        cpu->regs[rd] = reverseBits(cpu->regs[rm]);
        return true;
    }
    if ((op & 0x0ff000f0) == 0x00600090) {
        const unsigned dest = (op >> 16) & 15;
        const unsigned rs = (op >> 8) & 15;
        if (dest == 15 || rd == 15 || rs == 15 || rm == 15) return false;
        cpu->regs[dest] = cpu->regs[rd] - cpu->regs[rm] * cpu->regs[rs];
        return true;
    }
    return false;
}

struct ShiftedWord {
    uint32_t value;
    bool carry;
};

ShiftedWord shiftWord(uint32_t value, unsigned type, unsigned by, bool carry, bool immediate) {
    if (by == 0) {
        if (!immediate || type == 0) return {value, carry};
        if (type == 3) return {(uint32_t(carry) << 31) | (value >> 1), bool(value & 1)};
        by = 32;
    }
    if (type == 0) return {by < 32 ? value << by : 0, by <= 32 && bool(value & (1u << (32 - by)))};
    if (type == 1) return {by < 32 ? value >> by : 0, by <= 32 && bool((value >> (by - 1)) & 1)};
    if (type == 2) {
        by = std::min(by, 32u);
        return {uint32_t(int32_t(value) >> std::min(by, 31u)), bool((value >> (by - 1)) & 1)};
    }
    value = rotateRight(value, by & 31);
    return {value, bool(value >> 31)};
}

void setNz(ArmCpu* cpu, uint32_t value) {
    cpu->flags = (cpu->flags & ~(ARM_SR_N | ARM_SR_Z)) |
                 (value & ARM_SR_N) | (value == 0 ? ARM_SR_Z : 0);
}

bool thumbData(ArmCpu* cpu, unsigned op, unsigned rd, unsigned rn, ShiftedWord operand, bool flags,
               bool shiftedReg) {
    const uint32_t first = cpu->regs[rn];
    uint32_t value;
    bool arithmetic = false;
    bool overflow = false;
    if ((rd == 15 && (!flags || (op != 0 && op != 4 && op != 8 && op != 13))) ||
        (rn == 15 && op != 2 && op != 3))
        return false;
    switch (op) {
        case 0: value = first & operand.value; break;
        case 1: value = first & ~operand.value; break;
        case 2: value = (rn == 15 ? 0 : first) | operand.value; break;
        case 3: value = (rn == 15 ? 0 : first) | ~operand.value; break;
        case 4: value = first ^ operand.value; break;
        case 6:
            if (!shiftedReg || rd == 15) return false;
            value = (operand.value & 0xffff0000u) | (first & 0xffffu);
            break;
        case 8: case 10: case 11: case 13: case 14: {
            uint32_t left = first, right = operand.value;
            if (op == 14) std::swap(left, right);
            const bool minus = op == 11 || op == 13 || op == 14;
            const bool carryIn = op == 10 || op == 11 ? bool(cpu->flags & ARM_SR_C) : minus;
            if (minus) right = ~right;
            const uint64_t sum = uint64_t(left) + right + carryIn;
            value = uint32_t(sum);
            operand.carry = sum >> 32;
            overflow = (~(left ^ right) & (left ^ value)) >> 31;
            arithmetic = true;
            break;
        }
        default: return false;
    }
    if (rd != 15) cpu->regs[rd] = value;
    if (flags) {
        setNz(cpu, value);
        cpu->flags = (cpu->flags & ~ARM_SR_C) | (operand.carry ? ARM_SR_C : 0);
        if (arithmetic) cpu->flags = (cpu->flags & ~ARM_SR_V) | (overflow ? ARM_SR_V : 0);
    }
    return true;
}

bool thumbImmediate(ArmCpu* cpu, unsigned imm, ShiftedWord& result) {
    const uint32_t byte = imm & 255;
    if ((imm & 0xc00) == 0) {
        if (imm > 255 && byte == 0) return false;
        switch (imm >> 8) {
            case 0: result.value = byte; break;
            case 1: result.value = byte * 0x00010001; break;
            case 2: result.value = byte * 0x01000100; break;
            case 3: result.value = byte * 0x01010101; break;
            default: return false;
        }
        result.carry = bool(cpu->flags & ARM_SR_C);
    } else {
        result.value = rotateRight(0x80 | (imm & 127), imm >> 7);
        result.carry = result.value >> 31;
    }
    return true;
}

template <typename T, bool write, bool unaligned = false>
bool thumbMem(ArmCpu* cpu, uint32_t address, T& word, bool privileged) {
    uint_fast8_t fsr = 0;
    if (cpuPrvMemOp<arm1136, sizeof(T), write, unaligned>(cpu, &word, address, privileged, &fsr))
        return true;
    cpuPrvHandleMemErr<arm1136>(cpu, address, write, false, fsr);
    return false;
}

bool thumbSingleTransfer(ArmCpu* cpu, uint16_t first, uint16_t second) {
    const unsigned kind = (first >> 5) & 3;
    const unsigned base = first & 15;
    const unsigned target = second >> 12;
    const bool load = first & 16;
    const bool sign = first & 0x100;
    if (kind == 3 || (sign && (!load || kind > 1)) || (!load && (target == 15 || base == 15)))
        return false;
    if (load && target == 15 && kind != 2) return true;  // PLD or PLI.

    uint32_t address = base == 15 ? (cpu->curInstrPC + 4) & ~3u : cpu->regs[base];
    uint32_t finalBase = address;
    bool writeBack = false;
    bool privileged = cpu->privileged;
    if (base == 15) {
        address += first & 0x80 ? second & 0xfff : -(second & 0xfff);
    } else if (first & 0x80) {
        address += second & 0xfff;
    } else if (second & 0x800) {
        const bool pre = second & 0x400;
        const bool up = second & 0x200;
        writeBack = second & 0x100;
        if (!pre && !writeBack) return false;
        if (writeBack && base == target) return false;
        if ((second & 0xf00) == 0xe00) privileged = false;
        finalBase += up ? second & 255 : -(second & 255);
        if (pre) address = finalBase;
    } else {
        const unsigned index = second & 15;
        if ((second & 0xfc0) || index == 15) return false;
        address += cpu->regs[index] << ((second >> 4) & 3);
    }
    uint32_t word = cpu->regs[target];
    uint16_t half = uint16_t(word);
    uint8_t byte = uint8_t(word);
    if (load) {
        if (kind == 0) {
            if (!thumbMem<uint8_t, false>(cpu, address, byte, privileged)) return true;
            word = sign ? signExtend(byte, 8) : byte;
        } else if (kind == 1) {
            if (!thumbMem<uint16_t, false, true>(cpu, address, half, privileged)) return true;
            word = sign ? signExtend(half, 16) : half;
        } else if (!thumbMem<uint32_t, false, true>(cpu, address, word, privileged)) return true;
        if (target == 15) cpuPrvSetPC<arm1136>(cpu, word);
        else cpu->regs[target] = word;
    } else {
        if (kind == 0 && !thumbMem<uint8_t, true>(cpu, address, byte, privileged)) return true;
        if (kind == 1 && !thumbMem<uint16_t, true, true>(cpu, address, half, privileged)) return true;
        if (kind == 2 && !thumbMem<uint32_t, true, true>(cpu, address, word, privileged)) return true;
    }
    if (writeBack) cpu->regs[base] = finalBase;
    return true;
}

bool cortexA8Thumb32(ArmCpu* cpu, uint16_t first, uint16_t second) {
    const unsigned rn = first & 15;
    const unsigned rd = (second >> 8) & 15;
    const unsigned rm = second & 15;
    const unsigned imm12 = ((first >> 10) & 1) << 11 | ((second >> 12) & 7) << 8 | (second & 255);
    if ((first & 0xf800) == 0xf000 && (second & 0x8000)) {
        if ((first & 0xfff0) == 0xf7f0 && second == 0x8000)
            return cpu->privileged && cpu->a8SecureCall && cpu->a8SecureCall(cpu->a8SecureContext, cpu, rn);
        if (first == 0xf3bf && (second & 0xff00) == 0x8f00) {
            switch ((second >> 4) & 15) {
                case 2: cpu->armv6ExclusiveSize = 0; return true;
                case 4: case 5: return true;
                case 6: cpuDropPrefetch(cpu); return true;
                default: return false;
            }
        }
        if (first == 0xf3af && (second & 0xf800) == 0x8000) {
            if (second == 0x8003) cpuArm920BeginWait(cpu);
            else if (second & 0x700)
                changeProcessorState(cpu, 0xf1000000u | ((second >> 9) & 3) << 18 |
                                     ((second >> 8) & 1) << 17 | (second & 0xe0) << 1 | (second & 31));
            return true;
        }
        if ((first & 0xffef) == 0xf3ef && (second & 0xf0ff) == 0x8000) {
            if (rd == 15 || ((first & 16) && (!cpu->privileged || cpu->M == ARM_SR_MODE_SYS)))
                return false;
            cpu->regs[rd] = first & 16 ? cpu->SPSR : cpuPrvMaterializeCPSR(cpu);
            return true;
        }
        if ((first & 0xffe0) == 0xf380 && (second & 0xf0ff) == 0x8000) {
            if (rn == 15) return false;
            const unsigned mask = (second >> 8) & 15;
            if (first & 16) cpuPrvSetPSR<true, arm1136>(cpu, mask, cpu->regs[rn]);
            else cpuPrvSetPSR<false, arm1136>(cpu, mask, cpu->regs[rn]);
            return true;
        }
        if (first == 0xf3de && (second & 0xff00) == 0x8f00) {
            if (!cpu->privileged || cpu->M == ARM_SR_MODE_SYS) return false;
            const uint32_t target = cpu->regs[14] - (second & 255);
            cpuPrvRestoreCpsr<arm1136>(cpu, cpu->SPSR);
            cpu->a8ItRestored = true;
            cpu->regs[15] = target & (cpu->T ? ~1u : ~3u);
            return true;
        }
        const unsigned sign = (first >> 10) & 1, j1 = (second >> 13) & 1, j2 = (second >> 11) & 1;
        const uint32_t pc = cpu->curInstrPC + 4;
        const bool link = second & 0x4000;
        const bool thumb = (second & 0x1000) || !link;
        if (!link && !(second & 0x1000)) {
            const unsigned cond = (first >> 6) & 15;
            if (cond > 13 || cortexA8It(cpu)) return false;
            if (!cpuPrvConditionFails(cpu, cond << 28)) {
                const unsigned imm = sign << 20 | j2 << 19 | j1 << 18 | (first & 63) << 12 |
                                     (second & 2047) << 1;
                cpu->regs[15] = pc + signExtend(imm, 21);
            }
        } else {
            if (!thumb && (second & 1)) return false;
            const unsigned imm = sign << 24 | (!(j1 ^ sign)) << 23 | (!(j2 ^ sign)) << 22 |
                                 (first & 1023) << 12 | (second & 2047) << 1;
            if (link) cpu->regs[14] = pc | 1;
            const uint32_t base = thumb ? pc : pc & ~3u;
            cpuPrvSetPC<arm1136>(cpu, (base + signExtend(imm, 25)) | uint32_t(thumb));
        }
        return true;
    }
    if ((first & 0xfa00) == 0xf000 && !(second & 0x8000)) {
        ShiftedWord rhs{};
        if (!thumbImmediate(cpu, imm12, rhs)) return false;
        return thumbData(cpu, (first >> 5) & 15, rd, rn, rhs, first & 16, false);
    }
    if ((first & 0xfe00) == 0xea00 && !(second & 0x8000)) {
        if (rm == 15) return false;
        const unsigned shift = ((second >> 12) & 7) * 4 + ((second >> 6) & 3);
        const unsigned type = (second >> 4) & 3;
        const unsigned op = (first >> 5) & 15;
        const bool flags = first & 16;
        if (op == 6 && type == 2) {
            if (rd == 15 || rn == 15 || flags) return false;
            const uint32_t arg = shiftWord(cpu->regs[rm], 2, shift, false, true).value;
            cpu->regs[rd] = (cpu->regs[rn] & 0xffff0000u) | (arg & 0xffffu);
            return true;
        }
        return thumbData(cpu, op, rd, rn, shiftWord(cpu->regs[rm], type, shift, cpu->flags & ARM_SR_C, true),
                         flags, true);
    }
    if ((first & 0xfa00) == 0xf200 && !(second & 0x8000)) {
        if (rd == 15) return false;
        if ((first & 0xff50) == 0xf300 && !(second & 0x20)) {
            if (rn == 15) return false;
            const unsigned shift = ((second >> 12) & 7) * 4 + ((second >> 6) & 3);
            const bool asr = first & 0x20;
            const bool pair = asr && !shift;
            const uint32_t canonical = 0xe6a00010u | (uint32_t(first & 128) << 15) |
                                       (uint32_t(second & 31) << 16) | (rd << 12) | rn;
            if (pair && !(second & 16)) saturate<true>(cpu, canonical);
            else if (!pair) saturate<false>(cpu, canonical | shift << 7 | (asr ? 64 : 0));
            else return false;
            return true;
        }
        switch (first & 0xfbf0) {
            case 0xf200: case 0xf2a0: {
                const uint32_t base = rn == 15 ? (cpu->curInstrPC + 4) & ~3u : cpu->regs[rn];
                cpu->regs[rd] = first & 0x80 ? base - imm12 : base + imm12;
                return true;
            }
            case 0xf240: case 0xf2c0: {
                const uint32_t imm16 = (rn << 12) | imm12;
                cpu->regs[rd] = first & 0x80 ? (cpu->regs[rd] & 65535) | (imm16 << 16) : imm16;
                return true;
            }
            case 0xf340: case 0xf360: case 0xf3c0:
                return bitfield(cpu, first & 0x80 ? 2 : (first >> 5) & 1, rd, rn,
                                ((second >> 12) & 7) * 4 + ((second >> 6) & 3), second & 31);
        }
    }
    if ((first & 0xef00) == 0xef00 || (first & 0xff10) == 0xf900) {
        const uint32_t vector = (first & 0xff10) == 0xf900 ? 0xf4000000 :
                               0xf2000000 | (uint32_t(first & 0x1000) << 12);
        return armNeonV7Execute(cpu, cpu->vfpV2, vector | (uint32_t(first & 255) << 16) | second);
    }
    if ((first & 0xfe00) == 0xf800) return thumbSingleTransfer(cpu, first, second);
    if ((first & 0xff80) == 0xfa00 && (second & 0xf0f0) == 0xf000) {
        if (rn == 15 || rd == 15 || rm == 15) return false;
        const bool flags = first & 16;
        const auto shifted = shiftWord(cpu->regs[rn], (first >> 5) & 3, cpu->regs[rm] & 255,
                                       cpu->flags & ARM_SR_C, false);
        cpu->regs[rd] = shifted.value;
        if (flags) {
            setNz(cpu, shifted.value);
            cpu->flags = (cpu->flags & ~ARM_SR_C) | (shifted.carry ? ARM_SR_C : 0);
        }
        return true;
    }
    if ((first & 0xff80) == 0xfa00 && (second & 0xf0c0) == 0xf080) {
        const unsigned kind = (first >> 4) & 7;
        if (kind > 5 || rd == 15 || rm == 15) return false;
        constexpr unsigned operation[] = {3, 7, 0, 4, 2, 6};
        extend(cpu, 0xe6800070 | operation[kind] << 20 |
                    rn << 16 | rd << 12 | ((second >> 4) & 3) << 10 | rm);
        return true;
    }
    if ((first & 0xfff0) == 0xfa90 && (second & 0xf0c0) == 0xf080 && rn == rm && rm != 15 && rd != 15) {
        const uint32_t value = cpu->regs[rm];
        switch ((second >> 4) & 3) {
            case 0: cpu->regs[rd] = __builtin_bswap32(value); break;
            case 1: cpu->regs[rd] = ((value & 0xff00ffu) << 8) | ((value >> 8) & 0xff00ffu); break;
            case 2: cpu->regs[rd] = reverseBits(value); break;
            case 3: cpu->regs[rd] = signExtend(__builtin_bswap32(value) >> 16, 16); break;
        }
        return true;
    }
    if ((first & 0xfff0) == 0xfab0 && (second & 0xf0f0) == 0xf080 && rn == rm && rd != 15 && rm != 15) {
        cpu->regs[rd] = cpu->regs[rm] ? __builtin_clz(cpu->regs[rm]) : 32;
        return true;
    }
    if ((first & 0xff80) == 0xfa80 && (second & 0xf0f0) <= 0xf060 && (second & 0xf000) == 0xf000) {
        constexpr unsigned op[] = {4, 0, 1, 8, 7, 3, 2, 8};
        const unsigned kind = op[(first >> 4) & 7];
        const unsigned family = (second >> 4) & 7;
        if (kind == 8 || family == 3 || family == 7 || rn == 15 || rm == 15 || rd == 15) return false;
        parallel(cpu, 0xe6000f10 | ((family + 1) << 20) | rn << 16 | rd << 12 | kind << 5 | rm);
        return true;
    }
    if ((first & 0xfff0) == 0xfaa0 && (second & 0xf0f0) == 0xf080 && rn != 15 && rm != 15 && rd != 15) {
        selectBytes(cpu, 0xe6800fb0 | rn << 16 | rd << 12 | rm);
        return true;
    }
    if ((first & 0xfff0) == 0xfa80 && (second & 0xf0c0) == 0xf080) {
        if (rn == 15 || rm == 15 || rd == 15) return false;
        const unsigned kind = (second >> 4) & 3;
        const int32_t lhs = int32_t(cpu->regs[rm]), rhs = int32_t(cpu->regs[rn]);
        const auto saturated = [&](int64_t value) {
            const auto result = clampTo(value, 32, false);
            if (result != value) cpu->Q = true;
            return result;
        };
        const auto right = kind & 1 ? saturated(int64_t(rhs) * 2) : rhs;
        cpu->regs[rd] = uint32_t(saturated(int64_t(lhs) + ((kind & 2) ? -right : right)));
        return true;
    }
    if ((first & 0xfff0) == 0xfb00 && ((second >> 4) & 15) <= 1) {
        if (rn == 15 || rd == 15 || rm == 15) return false;
        const unsigned ra = second >> 12;
        const uint32_t product = cpu->regs[rn] * cpu->regs[rm];
        if (second & 16) {
            if (ra == 15) return false;
            cpu->regs[rd] = cpu->regs[ra] - product;
        } else cpu->regs[rd] = product + (ra == 15 ? 0 : cpu->regs[ra]);
        return true;
    }
    if ((first & 0xff00) == 0xfb00) {
        if (rn == 15 || rm == 15 || rd == 15) return false;
        const unsigned kind = (first >> 4) & 15, variant = (second >> 4) & 15;
        const unsigned ra = second >> 12;
        const uint32_t binary = 0xe0000000 | rd << 16 | ra << 12 | rm << 8 | rn;
        if (kind == 2 || kind == 4) {
            if (variant > 1) return false;
            dualMultiply(cpu, binary | 0x07000010 | (kind == 4 ? 64 : 0) | (variant & 1) << 5);
        } else if (kind == 5 || kind == 6) {
            if (variant > 1 || (kind == 6 && ra == 15)) return false;
            mostSignificantMultiply(cpu, binary | 0x07500010 | (kind == 6 ? 0xc0 : 0) | (variant & 1) << 5);
        } else if (kind == 7 && !variant) sumDifferences(cpu, binary | 0x07800010);
        else if (kind == 1 || kind == 3) {
            if ((kind == 1 && variant > 3) || (kind == 3 && variant > 1)) return false;
            const int32_t a = kind == 1 ? int16_t(cpu->regs[rn] >> (variant & 2 ? 16 : 0))
                                        : int32_t(cpu->regs[rn]);
            const int16_t b = int16_t(cpu->regs[rm] >> (variant & 1 ? 16 : 0));
            const int64_t raw = int64_t(a) * b;
            const int64_t out = (kind == 3 ? raw >> 16 : raw) + (ra == 15 ? 0 : int32_t(cpu->regs[ra]));
            if (out != int32_t(out)) cpu->Q = true;
            cpu->regs[rd] = uint32_t(out);
        } else if (kind >= 8) {
            if (ra == 15 || rd == ra) return false;
            if (variant == 0 && (kind == 8 || kind == 10 || kind == 12 || kind == 14)) {
                uint64_t product = kind & 2 ? uint64_t(cpu->regs[rn]) * cpu->regs[rm] :
                    uint64_t(int64_t(int32_t(cpu->regs[rn])) * int32_t(cpu->regs[rm]));
                if (kind & 4) product += (uint64_t(cpu->regs[rd]) << 32) | cpu->regs[ra];
                cpu->regs[ra] = product;
                cpu->regs[rd] = product >> 32;
            } else if (kind == 14 && variant == 6) unsignedMultiplyAccumulate(cpu, binary | 0x00400090);
            else if ((kind == 12 || kind == 13) && (variant & 14) == 12)
                dualMultiply(cpu, binary | 0x07400010 | (kind == 13 ? 64 : 0) | (variant & 1) << 5);
            else if (kind == 12 && (variant & 12) == 8) {
                const int16_t a = int16_t(cpu->regs[rn] >> (variant & 2 ? 16 : 0));
                const int16_t b = int16_t(cpu->regs[rm] >> (variant & 1 ? 16 : 0));
                const uint64_t out = ((uint64_t(cpu->regs[rd]) << 32) | cpu->regs[ra]) + uint64_t(int64_t(a) * b);
                cpu->regs[ra] = out;
                cpu->regs[rd] = out >> 32;
            } else return false;
        } else return false;
        return true;
    }
    if ((first & 0xfe40) == 0xe800) {
        const bool load = first & 16, writeBack = first & 32;
        const unsigned mode = (first >> 7) & 3;
        if (mode == 0 || mode == 3) {
            if ((second & 0xffe0) != 0xc000 || (load ? bool(second & 31) : rn != 13)) return false;
            const uint32_t canonical = 0xf8000000 | (mode == 3 ? 0x00800000 : 0x01000000) |
                (uint32_t(writeBack) << 21) | rn << 16 | (second & 31);
            if (load) returnOrSaveState<false>(cpu, canonical);
            else returnOrSaveState<true>(cpu, canonical);
            return true;
        }
        if (rn == 15 || !second || (writeBack && (second & (1u << rn)))) return false;
        const uint32_t canonical = 0xe8000000 | (mode == 2 ? 0x01000000u : 0x00800000u) |
                                   (uint32_t(writeBack) << 21) | (uint32_t(load) << 20) | rn << 16 | second;
        cpuPrvDecoderArm<arm1136, false>(canonical)(cpu, canonical);
        return true;
    }
    if ((first & 0xfe40) == 0xe840) {
        const unsigned target = second >> 12;
        if ((first & 0xfff0) == 0xe8d0 && (second & 0xffe0) == 0xf000) {
            // TBB/TBH read the PC unaligned, unlike LDRD and the literal loads.
            const uint32_t base = rn == 15 ? cpu->curInstrPC + 4 : cpu->regs[rn];
            if (rm == 15) return false;
            uint32_t index;
            if (second & 16) {
                uint16_t half = 0;
                if (!thumbMem<uint16_t, false>(cpu, base + cpu->regs[rm] * 2, half, cpu->privileged))
                    return true;
                index = half;
            } else {
                uint8_t byte = 0;
                if (!thumbMem<uint8_t, false>(cpu, base + cpu->regs[rm], byte, cpu->privileged))
                    return true;
                index = byte;
            }
            cpu->regs[15] = cpu->curInstrPC + 4 + index * 2;
            return true;
        }
        const bool pre = first & 0x100, up = first & 0x80, writeBack = first & 32, load = first & 16;
        if (pre || writeBack) {
            const unsigned other = (second >> 8) & 15;
            if (target == 15 || other == 15 || (load && target == other) ||
                (writeBack && (rn == target || rn == other || rn == 15)) || (!load && rn == 15))
                return false;
            const uint32_t base = rn == 15 ? (cpu->curInstrPC + 4) & ~3u : cpu->regs[rn];
            const uint32_t offset = (second & 255) * 4;
            const uint32_t final = up ? base + offset : base - offset;
            const uint32_t addr = pre ? final : base;
            if (load) {
                // Both words load before either register changes, so an abort on the second
                // restarts from the same address.
                uint32_t low, high;
                if (!thumbMem<uint32_t, false>(cpu, addr, low, cpu->privileged) ||
                    !thumbMem<uint32_t, false>(cpu, addr + 4, high, cpu->privileged))
                    return true;
                cpu->regs[target] = low;
                cpu->regs[other] = high;
            } else if (!thumbMem<uint32_t, true>(cpu, addr, cpu->regs[target], cpu->privileged) ||
                       !thumbMem<uint32_t, true>(cpu, addr + 4, cpu->regs[other], cpu->privileged))
                return true;
            if (writeBack) cpu->regs[rn] = final;
            return true;
        }
        // LDREX/STREX word use a byte offset scaled by four.
        if ((first & 0xffe0) == 0xe840 && rn != 15 && target != 15) {
            const unsigned status = (second >> 8) & 15;
            if ((load && status != 15) || (!load && (status == 15 || status == rn || status == target))) return false;
            const uint32_t addr = cpu->regs[rn] + (second & 255) * 4;
            if (load) exclusiveAccess<4, false>(cpu, addr, status, target, 0);
            else exclusiveAccess<4, true>(cpu, addr, status, target, 0);
            return true;
        }
        if ((first & 0xffe0) == 0xe8c0 && rn != 15 && target != 15) {
            const unsigned size = (second >> 4) & 15, pair = (second >> 8) & 15, status = second & 15;
            if (load ? status != 15 : (status == 15 || status == rn || status == target || status == pair))
                return false;
            if (size <= 5 && pair != 15) return false;
            if (size == 7 && (pair == 15 || pair == target)) return false;
            const uint32_t addr = cpu->regs[rn];
            if (size == 4) {
                if (load) exclusiveAccess<1, false>(cpu, addr, status, target, 0);
                else exclusiveAccess<1, true>(cpu, addr, status, target, 0);
            } else if (size == 5) {
                if (load) exclusiveAccess<2, false>(cpu, addr, status, target, 0);
                else exclusiveAccess<2, true>(cpu, addr, status, target, 0);
            } else if (size == 7) {
                if (load) exclusiveAccess<8, false>(cpu, addr, status, target, pair);
                else exclusiveAccess<8, true>(cpu, addr, status, target, pair);
            } else return false;
            return true;
        }
    }
    if ((first & 0xec00) == 0xec00) {
        const uint32_t word = 0xe0000000u | (uint32_t(first & 0x0fff) << 16) | second;
        if (((second >> 8) & 14) == 10) return armVfpV2Execute(cpu, cpu->vfpV2, word);
        cpuPrvDecoderArm<arm1136, false>(word)(cpu, word);
        return true;
    }
    return false;
}

bool cortexA8Thumb16(ArmCpu* cpu, uint16_t half, bool inIt) {
    if ((half & 0xff00) == 0xbf00) {
        if (half & 15) {
            if (inIt || ((half >> 4) & 15) > 14 || ((half >> 4) == 0xbfe && (half & 15) != 8))
                return false;
            cortexA8SetIt(cpu, uint8_t(half));
        } else if (half == 0xbf30)
            cpuArm920BeginWait(cpu);
        return true;
    }
    if ((half & 0xf500) == 0xb100) {
        if (inIt) return false;
        const bool nonzero = half & 0x800;
        if ((cpu->regs[half & 7] != 0) == nonzero)
            cpu->regs[15] = cpu->curInstrPC + 4 + ((half >> 3) & 31) * 2 + ((half >> 9) & 1) * 64;
        return true;
    }
    const uint32_t flags = cpu->flags;
    const auto exceptions = cpu->exceptionSequence;
    uint32_t translated;
    const int decode = cpuDecodeThumb<arm1136>(half, translated);
    cpuPrvDecompressExecFn(decode)(cpu, translated);
    // Thumb-1 encodings with implicit flag writes suppress them in IT blocks.
    const unsigned alu = (half >> 6) & 15;
    const bool implicit = half < 0x4000 ? (half & 0xf800) != 0x2800 :
        half < 0x4400 && alu != 8 && alu != 10 && alu != 11;
    if (inIt && implicit && exceptions == cpu->exceptionSequence) cpu->flags = flags;
    return true;
}

}  // namespace

#include "cortex_a8_timing.ipp"

namespace {

auto& cortexA8Decode(ArmCpu* cpu, uint32_t word) {
    auto& slot = cpu->a8ArmDecode[(word * 0x9e3779b1u) >> 22];
    if (slot.word != word || !slot.execute) {
        slot.execute = cpuPrvDecoderArm<arm1136, false>(word);
        slot.word = word;
        // Ordinary ARM data processing cannot change the checked fetch mapping.
        // Exclude PSR writes, special encodings, PC destinations and the delay fold.
        const bool data = (word & 0x0c000000) == 0 && ((word & 0x02000000) || !(word & 0x10));
        slot.sequential = data && (word & 0x01900000) != 0x01000000 &&
                          (word & 0xf000) != 0xf000 && word != cortexA8DelaySubtract;
        const auto use = cortexA8SimpleAlu(word, 0, false, false);
        slot.read = use.read;
        slot.write = use.write;
    }
    return slot;
}

void cortexA8ArmExecute(ArmCpu* cpu, uint32_t word) {
    const auto group = (word >> 25) & 7;
    if ((word >> 28 == 15 || group == 0 || group == 1 || group == 3) && cortexA8ArmExtra(cpu, word)) return;
    cortexA8Decode(cpu, word).execute(cpu, word);
}

// Only use resident lines. A miss needs the ordinary fault, refill and eviction path.
bool cortexA8ResidentTransfer(ArmCpu* cpu, uint32_t word, unsigned& extra) {
    const bool multiple = (word & 0x0e400000) == 0x08000000;
    const bool single = (word & 0x0e200000) == 0x04000000;  // Immediate, ordinary privilege.
    if ((!multiple && !single) || !(*cpu->cp15ControlWord & 4) || (cpu->armv6Status & ARM_SR_E))
        return false;

    const unsigned base = (word >> 16) & 15;
    const unsigned dest = (word >> 12) & 15;
    const bool load = word & (1u << 20);
    const bool up = word & (1u << 23);
    const bool before = word & (1u << 24);
    const bool byte = single && (word & (1u << 22));
    const bool writeback = multiple ? word & (1u << 21) : !before;
    unsigned list = word & 65535;
    unsigned count = 1;
    unsigned bytes;
    uint32_t address, updated;
    if (multiple) {
        if (!list || base == 15 || (writeback && (list & (1u << base)))) return false;
        count = __builtin_popcount(list);
        bytes = count * 4;
        const auto original = cpu->regs[base];
        updated = up ? original + bytes : original - bytes;
        address = up ? original : updated;
        if (before == up) address += 4;
    } else {
        // Keep patch dispatch and PC loads in the regular handler.
        if (dest == 15 || (writeback && (base == 15 || base == dest)) ||
            (load && base == 9 && dest == 12)) return false;
        const auto original = base == 15 ? cpu->curInstrPC + 8 : cpu->regs[base];
        const unsigned offset = word & 4095;
        updated = up ? original + offset : original - offset;
        address = before ? updated : original;
        bytes = byte ? 1 : 4;
    }
    if ((!byte && (address & 3)) || (address & 4095) > 4096 - bytes) return false;
    auto* mmu = cpu->memorySystem.mmu;
    if (mmu->transTablPA == MMU_DISABLED_TTP) return false;
    const uint32_t mva = cpuPrvMva(cpu, address);
    uint8_t slot;
    const auto* entry = cpuPrvArm1136DataEntry(mmu->arm1136, mva, slot);
    if (!entry || entry->offsetMask < 4095 || entry->subpageShift) return false;
    const auto mapping = arm1136Result(mmu, *entry, mva, cpu->privileged, !load, false, true);
    if (!MMU_TRANSLATE_RESULT_OK(mapping) || !MMU_TRANSLATE_RESULT_CACHEABLE(mapping) ||
        (!load && !MMU_TRANSLATE_RESULT_BUFFERABLE(mapping))) return false;

    const auto pa = MMU_TRANSLATE_RESULT_PA(mapping);
    auto* first = cpu->a8Dcache.find(pa, pa);
    if (!first) return false;
    auto* last = first;
    if ((pa & 63) + bytes > 64) {
        const auto lastAddress = pa + bytes - 4;
        last = cpu->a8Dcache.find(lastAddress, lastAddress);
        if (!last) return false;
    }

    mmu->arm1136.recent[0] = slot;
    cpu->regs[15] = cpu->curInstrPC + 4;
    if (single) {
        if (byte) {
            auto& value = reinterpret_cast<uint8_t*>(first->words.data())[pa & 63];
            if (load) cpu->regs[dest] = value;
            else value = uint8_t(cpu->regs[dest]);
        } else {
            auto& value = first->words[(pa & 63) / 4];
            if (load) cpu->regs[dest] = value;
            else value = cpu->regs[dest];
        }
    } else {
        unsigned index = (pa & 63) / 4;
        do {
            const unsigned reg = __builtin_ctz(list);
            auto& value = (index < 16 ? first : last)->words[index & 15];
            if (load) {
                if (reg == REG_NO_PC) cpuPrvSetRegK<arm1136>(cpu, reg, cpuPrvLoadedPc<arm1136>(cpu, value));
                else cpu->regs[reg] = value;
            } else {
                value = cpuPrvGetReg<false>(cpu, reg);
            }
            ++index;
            list &= list - 1;
        } while (list);
    }
    if (!load) {
        first->dirty = last->dirty = true;
        const auto exclusive = cpu->armv6ExclusiveAddress;
        if (cpu->armv6ExclusiveSize && uint64_t(pa) + bytes > exclusive &&
            pa < uint64_t(exclusive) + cpu->armv6ExclusiveSize)
            cpu->armv6ExclusiveSize = 0;
    }
    if (writeback) cpu->regs[base] = updated;
    extra = multiple ? std::max(2u, (count + 1) / 2) - 1 : 0;
    return true;
}

// Handle unshifted register and immediate operations without an indirect call.
// The issue masks still come from the same rules as the single instruction path.
static FORCE_INLINE bool cortexA8SequenceAlu(ArmCpu* cpu, uint32_t word, A8RegisterUse& use) {
    const unsigned op = (word >> 20) & 31;
    const unsigned rd = (word >> 12) & 15;
    const unsigned rn = (word >> 16) & 15;
    const unsigned rm = word & 15;
    const bool immediate = word & (1u << 25);
    if (rd == 15 || rn == 15 || (!immediate && ((word & 0xff0) || rm == 15))) return false;
    const auto rhs = immediate ? rotateRight(word & 255, (word >> 7) & 30) : cpu->regs[rm];
    const auto lhs = cpu->regs[rn];
    switch (op) {
        case 26: cpu->regs[rd] = rhs; break;        // MOV
        case 8: cpu->regs[rd] = lhs + rhs; break;   // ADD
        case 4: cpu->regs[rd] = lhs - rhs; break;   // SUB
        case 21: {                                  // CMP
            const auto result = lhs - rhs;
            cpu->flags = (cpu->flags & 0x0fffffff) | (result & ARM_SR_N) |
                         (!result ? ARM_SR_Z : 0) | (lhs >= rhs ? ARM_SR_C : 0) |
                         (cpuPrvSignedSubtractionOverflows(lhs, rhs, result) ? ARM_SR_V : 0);
            return true;
        }
        default: return false;
    }
    if (word >> 28 == 14) {
        use.write = 1u << rd;
        use.read = (op == 26 ? 0 : 1u << rn) | (immediate ? 0 : 1u << rm);
    }
    return true;
}

// Execute a prefix of the resident line. A branch following a compare can use
// the new flags directly. Each instruction still observes its own issue budget.
bool cortexA8ArmSequence(ArmCpu* cpu, const CortexA8L1Cache::Line& line, uint32_t& pc,
                         uint32_t& word, uint32_t& elapsed, uint32_t budget) {
    auto& timing = cpu->a8Timing;
    for (;;) {
        if (word >> 28 == 15) return false;
        if (cpuPrvConditionFails(cpu, word)) {
            cpu->regs[15] = pc + 4;
            timing.write = 0;
        } else if ((word & 0x0e000000) == 0x0a000000) {
            execFn_bl<arm1136, false, false>(cpu, word);
            timing.write = 0;
            timing.nextPc = pc + 4;
            timing.issueClock = cpu->costClock + elapsed;
        } else if (word & 0x0c000000) {
            unsigned extra;
            if (!cortexA8ResidentTransfer(cpu, word, extra)) return false;
            timing.write = 0;
            timing.nextPc = pc + 4;
            timing.issueClock = cpu->costClock + elapsed;
            const unsigned issued = std::min(extra, budget - elapsed);
            timing.debt = extra - issued;
            elapsed += issued;
            if (cpu->slowPath) return true;
        } else {
            A8RegisterUse use;
            cpu->regs[15] = pc + 4;
            if (!cortexA8SequenceAlu(cpu, word, use)) {
                const auto& slot = cortexA8Decode(cpu, word);
                if (!slot.sequential) {
                    cpu->regs[15] = pc;
                    return false;
                }
                slot.execute(cpu, word);
                use = {slot.read, slot.write};
            }
            const uint64_t now = cpu->costClock + elapsed;
            if (use.write && timing.write && now == timing.issueClock + 1 &&
                pc == timing.nextPc && !(timing.write & (use.read | use.write))) {
                timing.write = 0;
                --elapsed;
            } else {
                timing.write = use.write;
                timing.nextPc = pc + 4;
                timing.issueClock = now;
            }
        }
        if (elapsed >= budget || ((pc ^ cpu->regs[15]) & ~63u)) return true;
        pc = cpu->curInstrPC = cpu->regs[15];
        word = line.words[(pc & 63u) >> 2];
        ++elapsed;
    }
}

}  // namespace

#ifdef FROND_DYNARMIC
#include "cortex_a8_jit.h"

CortexA8JitState cpuCortexA8JitState(ArmCpu* cpu) {
    return {cpu->regs, cpu->vfpV2.singles.data(), &cpu->vfpV2.fpscr, cpuPrvMaterializeCPSR(cpu)};
}

void cpuCortexA8JitSetCpsr(ArmCpu* cpu, uint32_t cpsr) {
    cpuPrvSetPSRhi8(cpu, cpsr);
    cpu->armv6Status = (cpu->armv6Status & ~ARM_SR_GE) | (cpsr & ARM_SR_GE);
    if (cpu->T != bool(cpsr & ARM_SR_T)) {
        cpu->T = !cpu->T;
        cpuSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);
    }
}

bool cpuCortexA8JitFpEnabled(const ArmCpu* cpu, bool neon) {
    const auto cpacr = cp15MMUArm1136CoprocessorAccess(cpu->cp15.cp15mmu);
    const uint32_t access = (cpacr >> 20) & 15;
    if ((cpu->vfpV2.fpexc & 0xc0000000) != 0x40000000 ||
        (access != 15 && !(access == 5 && cpu->privileged)) || (cpacr & (1u << 30)))
        return false;
    if (neon) return !(cpacr & (1u << 31));
    return !(cpu->vfpV2.fpscr & 0x00379f00);  // Scalar mode and no enabled FP traps.
}

bool cpuCortexA8JitLine(ArmCpu* cpu, uint32_t pc, uint32_t* words) {
    if (pc & (cpu->T ? 1u : 3u)) return false;
    auto* mmu = cpu->memorySystem.mmu;
    const auto translation = mmuTranslateFetch(mmu, pc, cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(translation)) return false;
    const auto pa = MMU_TRANSLATE_RESULT_PA(translation);
    const auto base = cpu->a8Icache.lineAddress(pa);
    if (!memIsBufferRange(cpu->mem, base, CortexA8L1Cache::lineBytes, false)) return false;
    if (!cortexA8CacheFetch(cpu, translation))
        return memInstructionFetch<CortexA8L1Cache::lineBytes>(cpu->mem, base, words);
    const auto* line = cortexA8CachedLine(cpu, pc, pa);
    if (!line) return false;
    std::copy(line->words.begin(), line->words.end(), words);
    return true;
}

template <unsigned size>
static bool cortexA8JitMemory(ArmCpu* cpu, uint32_t address, void* value, bool write) {
    if (address & (size - 1)) return false;
    return write ? cpuPrvArm1136MemOp<size, true, false, true, true>(cpu, value, address, cpu->privileged, nullptr)
                 : cpuPrvArm1136MemOp<size, false, false, true, true>(cpu, value, address, cpu->privileged, nullptr);
}

bool cpuCortexA8JitMemory(ArmCpu* cpu, uint32_t address, unsigned size, void* value, bool write) {
    // Faults and device accesses use the interpreter's precise PC and clock.
    switch (size) {
        case 1: return cortexA8JitMemory<1>(cpu, address, value, write);
        case 2: return cortexA8JitMemory<2>(cpu, address, value, write);
        case 4: return cortexA8JitMemory<4>(cpu, address, value, write);
        default: return false;
    }
}

bool cpuCortexA8JitBlockFits(ArmCpu* cpu, const CortexA8JitOp* ops, unsigned count,
                           uint32_t elapsed, uint32_t budget) {
    if (count == 1) return true;
    const auto timing = cpu->a8Timing;
    const auto pc = cpu->curInstrPC;
    bool fits = true;
    for (unsigned i = 0; i + 1 < count; ++i) {
        const auto& op = ops[i];
        cpu->curInstrPC = op.pc;
        const auto extra = cortexA8ExtraIssue(cpu, op.word, op.second, op.thumb, op.wide, false, ++elapsed, true);
        if (extra == UINT32_MAX) --elapsed;
        else elapsed += extra;
        if (elapsed >= budget) {
            fits = false;
            break;
        }
    }
    cpu->curInstrPC = pc;
    cpu->a8Timing = timing;
    return fits;
}

void cpuCortexA8JitCharge(ArmCpu* cpu, const CortexA8JitOp* ops, unsigned count,
                        uint32_t& elapsed, uint32_t budget) {
    for (unsigned i = 0; i < count; ++i) {
        const auto& op = ops[i];
        cpu->curInstrPC = op.pc;
        const bool retire = op.thumb || op.word >> 28 == 15 || !cpuPrvConditionFails(cpu, op.word);
        const auto extra = cortexA8ExtraIssue(cpu, op.word, op.second, op.thumb, op.wide, false, ++elapsed, retire);
        if (extra == UINT32_MAX) --elapsed;
        else {
            const auto within = std::min(extra, budget - elapsed);
            cpu->a8Timing.debt = extra - within;
            elapsed += within;
        }
    }
}
#endif

void cpuCortexA8SetDelayFold(ArmCpu* cpu, bool on) { cpu->a8FoldDelay = on; }

uint64_t cpuCortexA8FoldedDelayClocks(const ArmCpu* cpu) { return cpu->a8DelayClocks; }

bool cpuCortexA8FoldDelay(ArmCpu* cpu, uint32_t& elapsed, uint32_t budget) {
    if (!cpu->a8FoldDelay || cpu->regs[0] <= 1) return false;
    // Retire whole taken SUBS/BHI pairs. Leave the final pair and any partial budget to normal execution.
    const uint32_t pairs = std::min(cpu->regs[0] - 1, (budget - elapsed) / 2);
    if (!pairs) return false;
    const uint32_t remaining = cpu->regs[0] -= pairs;
    cpu->flags = ARM_SR_C | (remaining & ARM_SR_N) | (remaining == INT32_MAX ? ARM_SR_V : 0);
    elapsed += 2 * pairs;
    cpu->a8DelayClocks += 2 * pairs;
    cpu->curInstrPC = cpu->regs[15] + 4;
    cpu->a8Timing.write = 0;
    cpu->a8Timing.nextPc = cpu->curInstrPC + 4;
    cpu->a8Timing.issueClock = cpu->costClock + elapsed;
    return true;
}

uint32_t cpuCycleCortexA8(ArmCpu* cpu, uint32_t cycles, bool singleStep) {
    FROND_COST_GRANT();
    if (!cycles) return 0;
    const uint32_t debt = !singleStep ? std::min(cycles, cpu->a8Timing.debt) : 0;
    cpu->a8Timing.debt -= debt;
    if (debt == cycles || cpu->arm920Waiting) return cpuPrvEndBatch(cpu, debt);
    if (!singleStep) {
        cpuProcessPendingInterrupts(cpu);
        cp15MMUCycle(cpu->cp15.cp15mmu);
        patchOnBeforeExecute(cpu->patchDispatch, cpu->regs);
    }
    cpuClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                              SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE);
    uint32_t elapsed = debt;
    A8FetchLine last;
    const bool sequences = !singleStep && !cpu->debugStub
#ifdef FROND_DYNARMIC
                           && !cpu->jit
#endif
        ;
    {
        CycleProgress progress(cpu, &elapsed);
        do {
#ifdef FROND_DYNARMIC
            if (!singleStep && cpu->jit && !cpu->slowPath && !cpu->debugStub && !cpu->modePace &&
                !cpu->nativePc[0] && !cpu->nativeCallDepth && !patchDispatchTailpatchPending(cpu->patchDispatch) &&
                jitCortexA8Run(cpu->jit, elapsed, cycles))
                continue;
#endif
            const bool thumb = cpu->T;
            uint32_t pc = cpu->curInstrPC = cpu->regs[15];
            if (cpu->debugStub) {
                gdbStubReportPc(cpu->debugStub, pc, thumb);
                if (cpu->T != thumb || cpu->regs[15] != pc) break;
            }
            ++elapsed;
            uint32_t word, second = 0;
            const auto before = cpu->exceptionSequence;
            bool retires = true, wide = false, inIt = false;
            uint_fast8_t fsr = 0;
            if (!thumb) {
                if (!cortexA8Fetch<4>(cpu, pc, fsr, word, last)) {
                    cpuPrvHandleMemErr<arm1136>(cpu, pc, false, true, fsr);
                    break;
                }
                if (sequences && last.line && !cpu->slowPath &&
                    cortexA8ArmSequence(cpu, *last.line, pc, word, elapsed, cycles))
                    continue;
                if (!singleStep && cpu->a8FoldDelay && !cpu->debugStub && word == cortexA8DelaySubtract &&
                    (pc & 63u) != 60 && cycles > elapsed) {
                    auto progress = elapsed - 1;
                    const auto translation = mmuTranslateFetch(cpu->memorySystem.mmu, pc, cpu->privileged);
                    if (MMU_TRANSLATE_RESULT_OK(translation) && cortexA8CacheFetch(cpu, translation)) {
                        const auto pa = MMU_TRANSLATE_RESULT_PA(translation);
                        const auto* line = cpu->a8Icache.find(pc, pa);
                        if (line && line->words[((pc & 63u) / 4) + 1] == cortexA8DelayBranch &&
                            cpuCortexA8FoldDelay(cpu, progress, cycles)) {
                            elapsed = progress;
                            continue;
                        }
                    }
                }
                cpu->regs[15] = pc + 4;
                retires = word >> 28 == 15 || !cpuPrvConditionFails(cpu, word);
                if (retires) cortexA8ArmExecute(cpu, word);
            } else {
                if (!cortexA8Fetch<2>(cpu, pc, fsr, word, last)) {
                    cpuPrvHandleMemErr<arm1136>(cpu, pc, false, true, fsr);
                    break;
                }
                wide = word >= 0xe800;
                if (wide && !cortexA8Fetch<2>(cpu, pc + 2, fsr, second, last)) {
                    cpuPrvHandleMemErr<arm1136>(cpu, pc + 2, false, true, fsr);
                    break;
                }
                cpu->regs[15] = pc + (wide ? 4 : 2);
                const auto it = cortexA8It(cpu);
                inIt = it & 15;
                retires = !inIt || !cpuPrvConditionFails(cpu, uint32_t(it >> 4) << 28);
                bool advanced = false;
                if (retires) {
                    if (inIt) {
                        // SVC saves the IT state after its own advance in SPSR.
                        advanced = !wide && (word & 0xff00) == 0xdf00;
                        if (advanced) cortexA8SetIt(cpu, cortexA8AdvanceIt(it));
                        cpu->a8ItRestored = false;
                    }
                    const bool handled = wide ? cortexA8Thumb32(cpu, word, second)
                                              : cortexA8Thumb16(cpu, word, it & 15);
                    // LR_und is the instruction address plus 2 for 16- and 32-bit Thumb alike.
                    if (!handled) undefined<true>(cpu, wide ? word << 16 | second : word);
                }
                if (inIt && !advanced && !(retires && cpu->a8ItRestored) && before == cpu->exceptionSequence)
                    cortexA8SetIt(cpu, cortexA8AdvanceIt(it));
            }
            if (!singleStep) {
                const uint32_t extra = cortexA8ExtraIssue(cpu, word, second, thumb, wide, inIt, elapsed,
                                                        retires && before == cpu->exceptionSequence);
                if (extra == UINT32_MAX) --elapsed;
                else {
                    const uint32_t issued = std::min(extra, cycles - elapsed);
                    cpu->a8Timing.debt = extra - issued;
                    elapsed += issued;
                }
            }
            if (cpu->debugStub) gdbStubInstructionExecuted(cpu->debugStub);
        } while (!singleStep && elapsed < cycles && !cpu->slowPath);
    }
    return singleStep ? elapsed : cpuPrvEndBatch(cpu, elapsed);
}
