#include "m68k32_cpu.h"

#include <algorithm>
#include <limits>

namespace M68k32 {
namespace {

constexpr uint16_t carry = 1;
constexpr uint16_t overflow = 2;
constexpr uint16_t zero = 4;
constexpr uint16_t negative = 8;
constexpr uint16_t extend = 16;
constexpr uint16_t supervisor = 0x2000;
constexpr uint16_t traceFlow = 0x4000;
constexpr uint16_t traceAll = 0x8000;
constexpr uint16_t statusMask = 0xe71f;

constexpr unsigned bytes(Size size) { return static_cast<unsigned>(size); }
constexpr uint32_t mask(Size size) {
    return size == Size::longWord ? UINT32_MAX : (1u << (bytes(size) * 8)) - 1;
}
constexpr uint32_t signBit(Size size) { return 1u << (bytes(size) * 8 - 1); }
constexpr uint32_t signExtend(uint32_t value, Size size) {
    return ((value & mask(size)) ^ signBit(size)) - signBit(size);
}
constexpr Size sizeCode(unsigned code) { return static_cast<Size>(1u << code); }
constexpr unsigned modeOf(unsigned ea) { return (ea >> 3) & 7; }
constexpr unsigned regOf(unsigned ea) { return ea & 7; }
constexpr bool validEa(unsigned ea) { return modeOf(ea) != 7 || regOf(ea) <= 4; }
constexpr bool dataEa(unsigned ea) { return validEa(ea) && modeOf(ea) != 1; }
constexpr bool alterable(unsigned ea) { return modeOf(ea) < 7 || regOf(ea) < 2; }
constexpr bool dataAlterable(unsigned ea) { return dataEa(ea) && alterable(ea); }
constexpr bool memoryAlterable(unsigned ea) { return modeOf(ea) >= 2 && alterable(ea); }
constexpr bool control(unsigned ea) {
    return modeOf(ea) == 2 || modeOf(ea) == 5 || modeOf(ea) == 6 ||
           (modeOf(ea) == 7 && regOf(ea) <= 3);
}
constexpr unsigned increment(unsigned reg, Size size) {
    return reg == 7 && size == Size::byte ? 2 : bytes(size);
}

}  // namespace

bool Cpu::reset() {
    state = {};
    stopped = debug = halted = levelSeven = cachedFetch = false;
    interrupt = 0;
    clocks = 0;
    try {
        state.a[7] = transfer({0, 0, Size::longWord, Space::supervisorProgram, Cycle::fetch, false});
        state.pc = transfer({4, 0, Size::longWord, Space::supervisorProgram, Cycle::fetch, false});
        if (state.pc & 1) halted = true;
    } catch (const Fault&) {
        halted = true;
    }
    return !halted;
}

void Cpu::setRegisters(const Registers& registers) {
    state = registers;
    state.sr &= statusMask;
    state.sfc &= 7;
    state.dfc &= 7;
}

void Cpu::setInterrupt(unsigned level) {
    level = std::min(level, 7u);
    if (level == 7 && interrupt != 7) levelSeven = true;
    interrupt = level;
}

Space Cpu::dataSpace() const {
    return state.sr & supervisor ? Space::supervisorData : Space::userData;
}

Space Cpu::programSpace() const {
    return state.sr & supervisor ? Space::supervisorProgram : Space::userProgram;
}

uint32_t Cpu::transfer(Access access) {
    if (access.size != Size::byte && (access.address & 1)) {
        if (model != Model::cpu32Plus || access.cycle != Cycle::data)
            throw Fault{access, 3};

        // CPU32+ splits an odd operand across the adjacent bus words.
        const bool word = access.size == Size::word;
        const auto high = transfer({access.address, access.value >> (word ? 8 : 24),
                                    Size::byte, access.space, access.cycle, access.write});
        if (word)
            return (high << 8) |
                   transfer({access.address + 1, access.value & 0xff,
                             Size::byte, access.space, access.cycle, access.write});
        const auto middle = transfer({access.address + 1, (access.value >> 8) & 0xffff,
                                      Size::word, access.space, access.cycle, access.write});
        return (high << 24) | (middle << 8) |
               transfer({access.address + 3, access.value & 0xff,
                         Size::byte, access.space, access.cycle, access.write});
    }

    const BusResult result = bus.transfer(bus.context, access);
    // MC68340 timing tables use two clocks per 16-bit transfer before board waits.
    const unsigned busWords = access.size == Size::longWord ? 2 : 1;
    clocks += (access.cycle == Cycle::fetch && cachedFetch ? 1 : 2) * busWords +
              result.waitCycles;
    if (result.status != BusStatus::ok) throw Fault{access, 2};
    return result.value & mask(access.size);
}

uint16_t Cpu::fetchWord() {
    const auto value = transfer({state.pc, 0, Size::word, programSpace(), Cycle::fetch, false});
    state.pc += 2;
    return static_cast<uint16_t>(value);
}

uint32_t Cpu::fetchLong() {
    const uint32_t high = fetchWord();
    return (high << 16) | fetchWord();
}

uint32_t Cpu::immediate(Size size) {
    if (size == Size::longWord) return fetchLong();
    return fetchWord() & mask(size);
}

uint32_t Cpu::indexedAddress(uint32_t base) {
    const uint16_t word = fetchWord();
    const unsigned indexReg = (word >> 12) & 7;
    uint32_t index = word & 0x8000 ? state.a[indexReg] : state.d[indexReg];
    if (!(word & 0x0800)) index = signExtend(index, Size::word);
    index <<= (word >> 9) & 3;
    if (!(word & 0x0100)) return base + index + signExtend(word, Size::byte);

    // Full extension words allow base and index suppression, with no memory indirect.
    if ((word & 0x000f) || !(word & 0x0030)) illegal();
    if (word & 0x0080) base = 0;
    if (word & 0x0040) index = 0;
    uint32_t displacement = 0;
    if ((word & 0x0030) == 0x0020) displacement = signExtend(fetchWord(), Size::word);
    if ((word & 0x0030) == 0x0030) displacement = fetchLong();
    return base + index + displacement;
}

Cpu::Operand Cpu::effectiveAddress(unsigned mode, unsigned reg, Size size) {
    switch (mode) {
        case 0: return {OperandKind::data, reg};
        case 1: return {OperandKind::address, reg};
        case 2: return {OperandKind::memory, state.a[reg]};
        case 3: return {OperandKind::memory, state.a[reg], reg, increment(reg, size)};
        case 4:
            state.a[reg] -= increment(reg, size);
            return {OperandKind::memory, state.a[reg]};
        case 5: {
            const auto offset = signExtend(fetchWord(), Size::word);
            return {OperandKind::memory, state.a[reg] + offset};
        }
        case 6: return {OperandKind::memory, indexedAddress(state.a[reg])};
        case 7:
            switch (reg) {
                case 0: return {OperandKind::memory, signExtend(fetchWord(), Size::word)};
                case 1: return {OperandKind::memory, fetchLong()};
                case 2: {
                    const auto base = state.pc;
                    return {OperandKind::memory, base + signExtend(fetchWord(), Size::word), 8, 0, true};
                }
                case 3: return {OperandKind::memory, indexedAddress(state.pc), 8, 0, true};
                case 4: return {OperandKind::immediate, immediate(size)};
            }
    }
    illegal();
}

uint32_t Cpu::readOperand(const Operand& op, Size size) {
    switch (op.kind) {
        case OperandKind::data: return state.d[op.value] & mask(size);
        case OperandKind::address: return state.a[op.value] & mask(size);
        case OperandKind::memory:
            return transfer({op.value, 0, size, op.programRelative ? programSpace() : dataSpace(),
                             Cycle::data, false});
        case OperandKind::immediate: return op.value;
    }
    illegal();
}

void Cpu::writeOperand(const Operand& op, Size size, uint32_t value) {
    value &= mask(size);
    switch (op.kind) {
        case OperandKind::data:
            state.d[op.value] = (state.d[op.value] & ~mask(size)) | value;
            return;
        case OperandKind::address:
            state.a[op.value] = signExtend(value, size);
            return;
        case OperandKind::memory:
            transfer({op.value, value, size, dataSpace(), Cycle::data, true});
            return;
        case OperandKind::immediate: illegal();
    }
}

void Cpu::finishOperand(const Operand& op) {
    if (op.postRegister < 8) state.a[op.postRegister] += op.postAmount;
}

uint32_t Cpu::readEa(unsigned ea, Size size) {
    const auto op = effectiveAddress(modeOf(ea), regOf(ea), size);
    const auto value = readOperand(op, size);
    finishOperand(op);
    return value;
}

void Cpu::push(Size size, uint32_t value) {
    state.a[7] -= bytes(size);
    transfer({state.a[7], value, size, dataSpace(), Cycle::data, true});
}

uint32_t Cpu::pop(Size size) {
    const auto value = transfer({state.a[7], 0, size, dataSpace(), Cycle::data, false});
    state.a[7] += bytes(size);
    return value;
}

void Cpu::setStatus(uint16_t sr) {
    if ((state.sr ^ sr) & supervisor) {
        if (state.sr & supervisor) {
            state.ssp = state.a[7];
            state.a[7] = state.usp;
        } else {
            state.usp = state.a[7];
            state.a[7] = state.ssp;
        }
    }
    state.sr = sr & statusMask;
}

void Cpu::branch(uint32_t address) {
    state.pc = address;
    flowChanged = true;
}

void Cpu::enterException(Trap trap, const Fault* fault, unsigned level) {
    const uint16_t oldStatus = state.sr;
    setStatus((oldStatus | supervisor) & ~(traceAll | traceFlow));
    if (level) setStatus((state.sr & ~0x0700) | (level << 8));
    stopped = false;
    enteredException = true;
    const auto originalSp = state.a[7];
    try {
        if (fault) {
            const auto access = fault->access;
            const bool instructionAccess = access.cycle == Cycle::fetch;
            const unsigned size = access.size == Size::longWord ? 0 : bytes(access.size);
            const uint16_t special = (movemActive ? 0x4000 : 0) |
                                     (instructionAccess ? 0x0080 : 0) |
                                     (modifyCycle ? 0x0100 : 0) |
                                     (movemActive && access.write ? 0x0200 : 0) |
                                     (access.write ? 0 : 0x0040) |
                                     (access.size == Size::longWord ? 0x0020 : 0) |
                                     (size << 3) | static_cast<unsigned>(access.space);
            push(Size::word, special);
            const unsigned operandBytes = bytes(access.size);
            const auto nextAddress = modeOf(instruction) == 4 ? access.address - operandBytes :
                                                                access.address + operandBytes;
            push(Size::word, movemActive ? 15 - movemTransfers : 0);
            push(Size::longWord, instructionPc);
            push(Size::longWord, access.value);
            push(Size::longWord, movemActive ? nextAddress : access.address);
        } else if (trap.format == 2) {
            push(Size::longWord, instructionPc);
        }
        push(Size::word, (trap.format << 12) | (trap.vector * 4));
        push(Size::longWord, trap.returnPc);
        push(Size::word, oldStatus);
        state.pc = transfer({state.vbr + trap.vector * 4, 0, Size::longWord,
                             Space::supervisorData, Cycle::data, false});
        // Section 5.7.3.13 includes two words of handler prefetch.
        const unsigned prefetch = cachedFetch ? 2 : 4;
        if (trap.format == 12) clocks += 8 + prefetch;
        else if (level) clocks += 12 + prefetch;
        else if (trap.format == 2) clocks += 16 + prefetch;
        else clocks += (trap.vector >= 32 ? 11 : 9) + prefetch;
    } catch (const Fault& stackingFault) {
        if (fault) {
            halted = true;
            return;
        }
        // Format C also saves the interrupted exception when a vector fetch or stack write faults.
        const auto access = stackingFault.access;
        const unsigned size = access.size == Size::longWord ? 0 : bytes(access.size);
        const uint16_t special = 0x8000 | (access.write ? 0 : 0x0040) |
                                 (access.size == Size::longWord ? 0x0020 : 0) |
                                 (size << 3) | static_cast<unsigned>(access.space);
        state.a[7] = originalSp;
        try {
            push(Size::word, special);
            push(Size::word, 0);
            if (trap.format == 2) push(Size::longWord, instructionPc);
            push(Size::word, (trap.format << 12) | (trap.vector * 4));
            push(Size::word, oldStatus);
            push(Size::longWord, access.address);
            push(Size::word, 0xc000 | (stackingFault.vector * 4));
            push(Size::longWord, trap.returnPc);
            push(Size::word, state.sr);
            state.pc = transfer({state.vbr + stackingFault.vector * 4, 0, Size::longWord,
                                 Space::supervisorData, Cycle::data, false});
        } catch (const Fault&) {
            halted = true;
        }
    }
}

void Cpu::takeInterrupt() {
    const unsigned level = levelSeven ? 7 : interrupt;
    levelSeven = false;
    const BusResult result = bus.transfer(
        bus.context, {0xfffffff1u | (level << 1), 0, Size::byte, Space::cpu,
                      Cycle::acknowledge, false});
    clocks += 2 + result.waitCycles;
    unsigned vector = 24;
    if (result.status == BusStatus::autovector) vector += level;
    if (result.status == BusStatus::ok) {
        vector = result.value & 0xff;
        if (vector == 0) vector = 15;
    }
    enterException({vector, 0, state.pc}, nullptr, level);
}

Step Cpu::step() {
    if (halted) return {StepResult::halted, 0};
    if (debug) return {StepResult::debugStop, 0};
    clocks = 0;
    flowChanged = returning = enteredException = false;
    movemActive = modifyCycle = false;
    movemTransfers = 0;
    instruction = 0;
    instructionPc = state.pc;
    if (levelSeven || (interrupt && interrupt > ((state.sr >> 8) & 7u))) {
        takeInterrupt();
        return {halted ? StepResult::halted : StepResult::exception, clocks};
    }
    if (stopped) return {StepResult::sleeping, 0};

    const Registers initial = state;
    try {
        instruction = fetchWord();
        execute(instruction);
        if (flowChanged && (state.pc & 1))
            throw Fault{{state.pc, 0, Size::word, programSpace(), Cycle::fetch, false}, 3};
        const bool trace = (initial.sr & traceAll) || ((initial.sr & traceFlow) && flowChanged);
        if (trace && !debug && !enteredException) enterException({9, 2, state.pc});
    } catch (const Trap& trap) {
        enterException(trap);
    } catch (const Fault& fault) {
        if (returning) {
            halted = true;
        } else {
            const bool oddBranch = flowChanged && fault.vector == 3 &&
                                   fault.access.cycle == Cycle::fetch;
            if (!movemActive && !oddBranch) state = initial;
            enterException({fault.vector, 12, oddBranch ? fault.access.address : instructionPc},
                           &fault);
        }
    }
    if (halted) return {StepResult::halted, clocks};
    if (debug) return {StepResult::debugStop, clocks};
    return {enteredException ? StepResult::exception : StepResult::retired, clocks};
}

[[noreturn]] void Cpu::illegal() const { throw Trap{4, 0, instructionPc}; }

void Cpu::requireSupervisor() const {
    if (!(state.sr & supervisor)) throw Trap{8, 0, instructionPc};
}

bool Cpu::condition(unsigned cc) const {
    const bool n = state.sr & negative;
    const bool z = state.sr & zero;
    const bool v = state.sr & overflow;
    const bool c = state.sr & carry;
    switch (cc) {
        case 0: return true;
        case 1: return false;
        case 2: return !c && !z;
        case 3: return c || z;
        case 4: return !c;
        case 5: return c;
        case 6: return !z;
        case 7: return z;
        case 8: return !v;
        case 9: return v;
        case 10: return !n;
        case 11: return n;
        case 12: return n == v;
        case 13: return n != v;
        case 14: return !z && n == v;
        default: return z || n != v;
    }
}

void Cpu::logicFlags(uint32_t value, Size size) {
    state.sr &= ~(negative | zero | overflow | carry);
    if (!(value & mask(size))) state.sr |= zero;
    if (value & signBit(size)) state.sr |= negative;
}

uint32_t Cpu::arithmetic(uint32_t dst, uint32_t src, Size size, bool subtract,
                         bool extended, bool compare) {
    const uint32_t widthMask = mask(size);
    dst &= widthMask;
    src &= widthMask;
    const unsigned extra = extended && (state.sr & extend);
    const uint64_t rhs = uint64_t{src} + extra;
    const uint64_t wide = subtract ? uint64_t{dst} - rhs : uint64_t{dst} + rhs;
    const uint32_t result = static_cast<uint32_t>(wide) & widthMask;
    const bool c = subtract ? uint64_t{dst} < rhs : wide > widthMask;
    const bool v = ((dst ^ result) & (subtract ? dst ^ src : ~(dst ^ src)) &
                    signBit(size)) != 0;
    const bool z = result == 0 && (!extended || (state.sr & zero));
    state.sr &= ~(negative | zero | overflow | carry | (compare ? 0 : extend));
    if (result & signBit(size)) state.sr |= negative;
    if (z) state.sr |= zero;
    if (v) state.sr |= overflow;
    if (c) state.sr |= carry | (compare ? 0 : extend);
    return result;
}

uint32_t Cpu::bcd(uint32_t dst, uint32_t src, bool subtract) {
    const int x = (state.sr & extend) != 0;
    const int low = subtract ? int(dst & 15) - int(src & 15) - x
                             : int(dst & 15) + int(src & 15) + x;
    const int raw = subtract ? int(dst) - int(src) - x : int(dst) + int(src) + x;
    const int correction = subtract ? (low < 0 ? -6 : 0) : (low > 9 ? 6 : 0);
    const int adjusted = raw + correction;
    const bool c = subtract ? raw < 0 : adjusted > 0x99;
    const uint32_t result = (adjusted + (c ? (subtract ? -0x60 : 0x60) : 0)) & 0xff;
    state.sr &= ~(carry | extend | negative | overflow);
    if (c) state.sr |= carry | extend;
    if (result) state.sr &= ~zero;
    if (result & 0x80) state.sr |= negative;
    if (subtract ? ((raw & 0x80) && !(result & 0x80))
                 : (!(raw & 0x80) && (result & 0x80))) state.sr |= overflow;
    return result;
}

void Cpu::groupZero(uint16_t op) {
    const unsigned ea = op & 63;
    const unsigned mode = modeOf(ea);
    const unsigned reg = regOf(ea);
    const unsigned sizeIndex = (op >> 6) & 3;
    if ((op & 0xf138) == 0x0108) {
        const unsigned dataReg = (op >> 9) & 7;
        const uint32_t address = state.a[reg] + signExtend(fetchWord(), Size::word);
        const unsigned count = op & 0x40 ? 4 : 2;
        if (op & 0x80) {
            for (unsigned i = 0; i < count; ++i) {
                const auto value = (state.d[dataReg] >> ((count - i - 1) * 8)) & 0xff;
                transfer({address + i * 2, value, Size::byte, dataSpace(), Cycle::data, true});
            }
        } else {
            uint32_t value = 0;
            for (unsigned i = 0; i < count; ++i) {
                value = (value << 8) |
                        transfer({address + i * 2, 0, Size::byte, dataSpace(), Cycle::data, false});
            }
            writeOperand({OperandKind::data, dataReg}, count == 4 ? Size::longWord : Size::word, value);
        }
        return;
    }
    if ((op & 0xf100) == 0x0100 || (op & 0xff00) == 0x0800) {
        const bool modify = sizeIndex != 0;
        if (!dataEa(ea) || (modify && !dataAlterable(ea))) illegal();
        const Size size = mode == 0 ? Size::longWord : Size::byte;
        const unsigned number = op & 0x0100 ? state.d[(op >> 9) & 7] : fetchWord();
        const uint32_t bit = 1u << (number % (bytes(size) * 8));
        const auto target = effectiveAddress(mode, reg, size);
        modifyCycle = modify && mode != 0;
        const auto value = readOperand(target, size);
        state.sr = (state.sr & ~zero) | (value & bit ? 0 : zero);
        if (modify) {
            const uint32_t result = sizeIndex == 1 ? value ^ bit :
                                    sizeIndex == 2 ? value & ~bit : value | bit;
            writeOperand(target, size, result);
        }
        finishOperand(target);
        return;
    }
    if ((op & 0xff00) == 0x0e00 && sizeIndex != 3) {
        if (!memoryAlterable(ea)) illegal();
        requireSupervisor();
        const Size size = sizeCode(sizeIndex);
        const uint16_t extension = fetchWord();
        const unsigned number = (extension >> 12) & 7;
        const bool address = extension & 0x8000;
        const auto target = effectiveAddress(mode, reg, size);
        if (extension & 0x0800) {
            const auto value = (address ? state.a[number] : state.d[number]) & mask(size);
            transfer({target.value, value, size, static_cast<Space>(state.dfc),
                      Cycle::data, true});
        } else {
            const auto value = transfer({target.value, 0, size, static_cast<Space>(state.sfc),
                                         Cycle::data, false});
            writeOperand({address ? OperandKind::address : OperandKind::data, number}, size, value);
        }
        finishOperand(target);
        return;
    }
    if ((op & 0xf9c0) == 0x00c0 && ((op >> 9) & 3) != 3) {
        if (!control(ea)) illegal();
        const Size size = sizeCode((op >> 9) & 3);
        const uint16_t extension = fetchWord();
        const unsigned number = (extension >> 12) & 7;
        const auto bounds = effectiveAddress(mode, reg, size);
        const auto space = bounds.programRelative ? programSpace() : dataSpace();
        const int32_t low = static_cast<int32_t>(signExtend(
            transfer({bounds.value, 0, size, space, Cycle::data, false}), size));
        const int32_t high = static_cast<int32_t>(signExtend(
            transfer({bounds.value + bytes(size), 0, size, space, Cycle::data, false}), size));
        clocks += 12;
        const int32_t value = static_cast<int32_t>(extension & 0x8000 ? state.a[number] :
                                                  signExtend(state.d[number], size));
        const bool outside = low <= high ? value < low || value > high :
                                           value > high && value < low;
        state.sr &= ~(zero | carry);
        if (value == low || value == high) state.sr |= zero;
        if (outside) {
            state.sr |= carry;
            if (extension & 0x0800) throw Trap{6, 2, state.pc};
        }
        return;
    }

    const unsigned operation = (op >> 8) & 15;
    if (sizeIndex == 3 || (operation != 0 && operation != 2 && operation != 4 &&
                           operation != 6 && operation != 10 && operation != 12))
        illegal();
    const Size size = sizeCode(sizeIndex);
    if (ea == 0x3c && (operation == 0 || operation == 2 || operation == 10)) {
        if (size == Size::longWord) illegal();
        if (size == Size::word) requireSupervisor();
        const uint16_t value = static_cast<uint16_t>(immediate(size));
        const uint16_t sr = size == Size::byte ? state.sr & 0x1f : state.sr;
        const uint16_t result = operation == 0 ? sr | value :
                                operation == 2 ? sr & value : sr ^ value;
        setStatus(size == Size::byte ? (state.sr & ~0x1f) | (result & 0x1f) : result);
        return;
    }
    if (!dataAlterable(ea) && !(operation == 12 && dataEa(ea) && ea != 0x3c)) illegal();
    const uint32_t source = immediate(size);
    const auto target = effectiveAddress(mode, reg, size);
    modifyCycle = operation != 12 && mode != 0;
    const uint32_t dest = readOperand(target, size);
    uint32_t result;
    switch (operation) {
        case 0: result = dest | source; break;
        case 2: result = dest & source; break;
        case 4: result = arithmetic(dest, source, size, true); break;
        case 6: result = arithmetic(dest, source, size, false); break;
        case 10: result = dest ^ source; break;
        default:
            arithmetic(dest, source, size, true, false, true);
            finishOperand(target);
            return;
    }
    if (operation == 0 || operation == 2 || operation == 10) logicFlags(result, size);
    writeOperand(target, size, result);
    finishOperand(target);
}

void Cpu::movem(uint16_t op, const MovemRestart* restart) {
    const unsigned ea = op & 63;
    const unsigned mode = modeOf(ea);
    const unsigned eaReg = regOf(ea);
    const bool load = op & 0x0400;
    if (load ? !(control(ea) || mode == 3)
             : !(mode == 4 || (control(ea) && alterable(ea))))
        illegal();
    const Size size = op & 0x0040 ? Size::longWord : Size::word;
    const unsigned list = fetchWord();
    const auto operand = mode == 4 ? Operand{OperandKind::memory, state.a[eaReg]} :
                                     effectiveAddress(mode, eaReg, size);
    const auto space = operand.programRelative ? programSpace() : dataSpace();
    uint32_t address = operand.value;
    unsigned skipped = restart ? restart->attempted - 1 : 0;
    movemTransfers = skipped;
    if (restart) address = mode == 4 ? restart->nextAddress + 2 * bytes(size) :
                                       restart->nextAddress - bytes(size);
    movemActive = true;
    for (unsigned bit = 0; bit < 16; ++bit) {
        if (!(list & (1u << bit))) continue;
        if (skipped) {
            --skipped;
            continue;
        }
        const unsigned reg = mode == 4 ? 15 - bit : bit;
        uint32_t& value = reg < 8 ? state.d[reg] : state.a[reg - 8];
        if (mode == 4) address -= bytes(size);
        if (load) {
            value = signExtend(transfer({address, 0, size, space, Cycle::data, false}), size);
        } else {
            auto stored = mode == 4 && reg == eaReg + 8 ? state.a[eaReg] - bytes(size) : value;
            if (restart && restart->write && movemTransfers + 1 == restart->attempted)
                stored = restart->value;
            transfer({address, stored & mask(size), size, space, Cycle::data, true});
        }
        if (mode != 4) address += bytes(size);
        ++movemTransfers;
    }
    movemActive = false;
    if (mode == 3 || mode == 4) state.a[eaReg] = address;
}

void Cpu::longMultiplyDivide(uint16_t op) {
    const unsigned ea = op & 63;
    if (!dataEa(ea)) illegal();
    const uint16_t extension = fetchWord();
    const unsigned low = (extension >> 12) & 7;
    const unsigned high = extension & 7;
    const bool signedOp = extension & 0x0800;
    const bool wide = extension & 0x0400;
    const uint32_t source = readEa(ea, Size::longWord);
    if (!(op & 0x0040)) {
        const uint64_t product = signedOp ?
            static_cast<uint64_t>(int64_t{static_cast<int32_t>(source)} *
                                  static_cast<int32_t>(state.d[low])) :
            uint64_t{source} * state.d[low];
        state.d[low] = static_cast<uint32_t>(product);
        logicFlags(state.d[low], Size::longWord);
        if (wide) {
            state.d[high] = static_cast<uint32_t>(product >> 32);
            state.sr &= ~(negative | zero);
            if (product == 0) state.sr |= zero;
            if (product >> 63) state.sr |= negative;
        } else if (signedOp ? static_cast<int64_t>(product) != static_cast<int32_t>(product)
                            : (product >> 32) != 0) {
            state.sr |= overflow;
        }
        clocks += wide ? 42 : 44;
        return;
    }
    state.sr &= ~carry;
    if (source == 0) throw Trap{5, 2, state.pc};
    uint32_t quotient = 0;
    uint32_t remainder = 0;
    bool fits = false;
    if (signedOp) {
        const int64_t dividend = wide ?
            static_cast<int64_t>((uint64_t{state.d[high]} << 32) | state.d[low]) :
            static_cast<int32_t>(state.d[low]);
        const int64_t divisor = static_cast<int32_t>(source);
        if (dividend != std::numeric_limits<int64_t>::min() || divisor != -1) {
            const int64_t result = dividend / divisor;
            fits = result >= INT32_MIN && result <= INT32_MAX;
            quotient = static_cast<uint32_t>(result);
            remainder = static_cast<uint32_t>(dividend % divisor);
        }
    } else {
        const uint64_t dividend = wide ? (uint64_t{state.d[high]} << 32) | state.d[low] :
                                        state.d[low];
        fits = dividend / source <= UINT32_MAX;
        quotient = static_cast<uint32_t>(dividend / source);
        remainder = static_cast<uint32_t>(dividend % source);
    }
    if (fits) {
        state.d[high] = remainder;
        state.d[low] = quotient;
        logicFlags(quotient, Size::longWord);
    } else {
        state.sr |= overflow;
    }
    clocks += signedOp ? 58 : 42;
}

void Cpu::returnFromException() {
    requireSupervisor();
    returning = true;
    const auto stack = state.a[7];
    const auto word = [this, stack](unsigned offset) {
        return transfer({stack + offset, 0, Size::word, dataSpace(), Cycle::data, false});
    };
    const auto longWord = [this, stack](unsigned offset) {
        return transfer({stack + offset, 0, Size::longWord, dataSpace(), Cycle::data, false});
    };

    const auto sr = static_cast<uint16_t>(word(0));
    const auto pc = longWord(2);
    const auto format = word(6) >> 12;
    unsigned frameBytes = 8;
    if (format == 2) {
        frameBytes = 12;
    } else if (format == 12) {
        // In a faulted format-0 exception the shorter format-C frame puts the SSW at $12.
        const uint16_t firstSpecial = static_cast<uint16_t>(word(18));
        const uint32_t originalVector = word(14);
        const bool shortFrame = (firstSpecial & 0x8000) && originalVector < 0x400 &&
                                originalVector >= 8 && (originalVector & 3) == 0 && word(16) == 0;
        const auto special = shortFrame ? firstSpecial : word(22);
        frameBytes = shortFrame ? 20 : 24;
        if (special & 0x8000) {
            const auto previousSr = static_cast<uint16_t>(word(12));
            const auto previous = originalVector;
            const unsigned previousFormat = previous >> 12;
            if ((previousFormat != 0 && previousFormat != 2) ||
                (shortFrame != (previousFormat == 0))) throw Trap{14, 0, instructionPc};
            if (previousFormat == 2) instructionPc = longWord(16);
            state.a[7] = stack + frameBytes;
            setStatus(previousSr);
            returning = false;
            const unsigned previousLevel = ((sr ^ previousSr) & 0x0700) ? (sr >> 8) & 7 : 0;
            enterException({(previous & 0x0fff) / 4, previousFormat, pc},
                           nullptr, previousLevel);
            return;
        }
        if (special & 0x4000) {
            const unsigned attempted = 16 - word(20);
            if (attempted < 1 || attempted > 16) throw Trap{14, 0, instructionPc};
            const MovemRestart restart{longWord(8), longWord(12), attempted,
                                      (special & 0x0200) != 0};
            state.a[7] = stack + frameBytes;
            setStatus(sr);
            state.pc = pc;
            instructionPc = pc;
            returning = false;
            instruction = fetchWord();
            if ((instruction & 0xfb80) != 0x4880) illegal();
            movem(instruction, &restart);
            flowChanged = true;
            return;
        }
    } else if (format != 0) {
        throw Trap{14, 0, instructionPc};
    }
    state.a[7] = stack + frameBytes;
    setStatus(sr);
    returning = false;
    branch(pc);
}

void Cpu::groupFour(uint16_t op) {
    const unsigned ea = op & 63;
    const unsigned mode = modeOf(ea);
    const unsigned reg = regOf(ea);
    if ((op & 0xfff0) == 0x4e40) throw Trap{32u + (op & 15u), 0, state.pc};
    if ((op & 0xfff8) == 0x4e50 || (op & 0xfff8) == 0x4808) {
        const uint32_t offset = (op & 0xfff8) == 0x4808 ? fetchLong() :
                                signExtend(fetchWord(), Size::word);
        const uint32_t saved = state.a[reg];
        push(Size::longWord, saved);
        state.a[reg] = state.a[7];
        state.a[7] += offset;
        return;
    }
    if ((op & 0xfff8) == 0x4e58) {
        state.a[7] = state.a[reg];
        const uint32_t saved = pop(Size::longWord);
        state.a[reg] = saved;
        return;
    }
    if ((op & 0xfff0) == 0x4e60) {
        requireSupervisor();
        if (op & 8) state.a[reg] = state.usp;
        else state.usp = state.a[reg];
        return;
    }
    switch (op) {
        case 0x4e70:
            requireSupervisor();
            if (bus.resetDevices) bus.resetDevices(bus.context);
            clocks += 516;
            return;
        case 0x4e71: return;
        case 0x4e72:
            requireSupervisor();
            setStatus(fetchWord());
            clocks += 8;
            stopped = true;
            return;
        case 0x4e73: returnFromException(); return;
        case 0x4e74: {
            const uint32_t offset = signExtend(fetchWord(), Size::word);
            branch(pop(Size::longWord));
            state.a[7] += offset;
            return;
        }
        case 0x4e75: branch(pop(Size::longWord)); return;
        case 0x4e76:
            if (state.sr & overflow) throw Trap{7, 2, state.pc};
            return;
        case 0x4e77: {
            const uint16_t ccr = static_cast<uint16_t>(pop(Size::word));
            setStatus((state.sr & ~0x1f) | (ccr & 0x1f));
            branch(pop(Size::longWord));
            return;
        }
        case 0x4e7a:
        case 0x4e7b: {
            requireSupervisor();
            const uint16_t extension = fetchWord();
            const unsigned number = (extension >> 12) & 7;
            uint32_t& target = extension & 0x8000 ? state.a[number] : state.d[number];
            uint32_t value;
            switch (extension & 0x0fff) {
                case 0: value = state.sfc; break;
                case 1: value = state.dfc; break;
                case 0x800: value = state.usp; break;
                case 0x801: value = state.vbr; break;
                default: illegal();
            }
            if (op == 0x4e7a) target = value;
            else {
                switch (extension & 0x0fff) {
                    case 0: state.sfc = target & 7; break;
                    case 1: state.dfc = target & 7; break;
                    case 0x800: state.usp = target; break;
                    case 0x801: state.vbr = target; break;
                }
            }
            return;
        }
        case 0x4afa:
            if (!backgroundDebug) illegal();
            debug = true;
            return;
        case 0x4afc: illegal();
    }
    if ((op & 0xff80) == 0x4e80) {
        if (!control(ea)) illegal();
        const uint32_t target = effectiveAddress(mode, reg, Size::longWord).value;
        if (!(op & 0x40)) push(Size::longWord, state.pc);
        branch(target);
        return;
    }
    if ((op & 0xfff8) == 0x4848) {
        const BusResult result = bus.transfer(
            bus.context, {reg * 4, 0, Size::word, Space::cpu, Cycle::breakpoint, false});
        clocks += 2 + result.waitCycles;
        if (result.status != BusStatus::ok || (result.value & 0xfff8) == 0x4848) illegal();
        execute(static_cast<uint16_t>(result.value));
        return;
    }
    if ((op & 0xf1c0) == 0x4180 || (op & 0xf1c0) == 0x4100) {
        if (!dataEa(ea)) illegal();
        const Size size = op & 0x80 ? Size::word : Size::longWord;
        const int32_t bound = static_cast<int32_t>(signExtend(readEa(ea, size), size));
        const int32_t value = static_cast<int32_t>(signExtend(state.d[(op >> 9) & 7], size));
        clocks += 6;
        if (value < 0 || value > bound) {
            state.sr = (state.sr & ~negative) | (value < 0 ? negative : 0);
            throw Trap{6, 2, state.pc};
        }
        return;
    }
    if ((op & 0xff80) == 0x4c00) {
        longMultiplyDivide(op);
        return;
    }
    if ((op & 0xfff8) == 0x4840) {
        const uint32_t value = state.d[reg];
        state.d[reg] = (value >> 16) | (value << 16);
        logicFlags(state.d[reg], Size::longWord);
        return;
    }
    if ((op & 0xffc0) == 0x4840) {
        if (!control(ea)) illegal();
        push(Size::longWord, effectiveAddress(mode, reg, Size::longWord).value);
        return;
    }
    if ((op & 0xfff8) == 0x4880 || (op & 0xfff8) == 0x48c0 ||
        (op & 0xfff8) == 0x49c0) {
        const Size size = (op & 0x00c0) == 0x0080 ? Size::word : Size::longWord;
        const Size source = (op & 0x0100) || size == Size::word ? Size::byte : Size::word;
        const uint32_t value = signExtend(state.d[reg], source);
        writeOperand({OperandKind::data, reg}, size, value);
        logicFlags(value, size);
        return;
    }
    if ((op & 0xf1c0) == 0x41c0) {
        if (!control(ea)) illegal();
        state.a[(op >> 9) & 7] = effectiveAddress(mode, reg, Size::longWord).value;
        return;
    }
    if ((op & 0xfb80) == 0x4880) {
        movem(op);
        return;
    }
    if ((op & 0xf9c0) == 0x40c0) {
        const unsigned type = (op >> 9) & 3;
        const bool fromStatus = type < 2;
        if (fromStatus ? !dataAlterable(ea) : !dataEa(ea)) illegal();
        if (type == 0 || type == 3) requireSupervisor();
        if (fromStatus) {
            const auto dest = effectiveAddress(mode, reg, Size::word);
            writeOperand(dest, Size::word, type == 0 ? state.sr : state.sr & 0x1f);
            finishOperand(dest);
        } else {
            const uint16_t value = static_cast<uint16_t>(readEa(ea, Size::word));
            setStatus(type == 3 ? value : (state.sr & ~0x1f) | (value & 0x1f));
        }
        return;
    }
    const unsigned sizeIndex = (op >> 6) & 3;
    const unsigned operation = (op >> 8) & 15;
    const bool nbcd = (op & 0xffc0) == 0x4800;
    const bool tas = (op & 0xffc0) == 0x4ac0;
    const bool tst = operation == 10 && sizeIndex != 3;
    const Size size = nbcd || tas ? Size::byte : sizeCode(sizeIndex);
    if (tst ? (!validEa(ea) || (mode == 1 && size == Size::byte)) : !dataAlterable(ea))
        illegal();
    if (!nbcd && !tas && !tst &&
        (sizeIndex == 3 || (operation != 0 && operation != 2 && operation != 4 && operation != 6)))
        illegal();
    const auto dest = effectiveAddress(mode, reg, size);
    modifyCycle = !tst && operation != 2 && mode != 0;
    const uint32_t value = operation == 2 ? 0 : readOperand(dest, size);
    uint32_t result = value;
    if (nbcd) result = bcd(0, value, true);
    else if (tas) {
        logicFlags(value, size);
        result |= 0x80;
    } else if (operation == 0 || operation == 4) {
        result = arithmetic(0, value, size, true, operation == 0);
    } else {
        if (operation == 6) result = ~value;
        logicFlags(result, size);
    }
    if (!tst) writeOperand(dest, size, result);
    finishOperand(dest);
}

void Cpu::groupFive(uint16_t op) {
    const unsigned ea = op & 63;
    const unsigned code = (op >> 8) & 15;
    const unsigned sizeIndex = (op >> 6) & 3;
    if (sizeIndex == 3) {
        if (modeOf(ea) == 1) {
            const uint32_t base = state.pc;
            const uint32_t displacement = signExtend(fetchWord(), Size::word);
            if (!condition(code)) {
                const auto reg = regOf(ea);
                const uint16_t counter = static_cast<uint16_t>(state.d[reg] - 1);
                writeOperand({OperandKind::data, reg}, Size::word, counter);
                if (counter != 0xffff) {
                    branch(base + displacement);
                    clocks += 6;
                } else {
                    clocks += 2;
                }
            }
            return;
        }
        if (ea >= 0x3a && ea <= 0x3c) {
            if (ea == 0x3a) fetchWord();
            if (ea == 0x3b) fetchLong();
            if (ea == 0x3c) clocks += 2;
            if (condition(code)) throw Trap{7, 2, state.pc};
            return;
        }
        if (!dataAlterable(ea)) illegal();
        const auto dest = effectiveAddress(modeOf(ea), regOf(ea), Size::byte);
        writeOperand(dest, Size::byte, condition(code) ? 0xff : 0);
        finishOperand(dest);
        clocks += 2;
        return;
    }
    if (!alterable(ea) || (modeOf(ea) == 1 && sizeIndex == 0)) illegal();
    const bool subtract = op & 0x0100;
    const unsigned encoded = (op >> 9) & 7;
    const unsigned value = encoded ? encoded : 8;
    if (modeOf(ea) == 1) {
        auto& address = state.a[regOf(ea)];
        address = subtract ? address - value : address + value;
        return;
    }
    const Size size = sizeCode(sizeIndex);
    const auto dest = effectiveAddress(modeOf(ea), regOf(ea), size);
    modifyCycle = modeOf(ea) != 0;
    const auto prior = readOperand(dest, size);
    writeOperand(dest, size, arithmetic(prior, value, size, subtract));
    finishOperand(dest);
}

void Cpu::groupSix(uint16_t op) {
    const unsigned code = (op >> 8) & 15;
    const uint32_t base = state.pc;
    uint32_t offset = signExtend(op, Size::byte);
    unsigned extensionClocks = 0;
    if ((op & 0xff) == 0) {
        offset = signExtend(fetchWord(), Size::word);
        extensionClocks = 2;
    } else if ((op & 0xff) == 0xff) {
        offset = fetchLong();
        extensionClocks = 4;
    }
    if (code == 1) push(Size::longWord, state.pc);
    if (code == 1 || condition(code)) {
        branch(base + offset);
        clocks += 6 - extensionClocks;
    } else if (!extensionClocks) {
        clocks += 2;
    }
}

void Cpu::binary(uint16_t op) {
    const unsigned family = op >> 12;
    const unsigned ea = op & 63;
    const unsigned reg = regOf(ea);
    const unsigned dataReg = (op >> 9) & 7;
    const unsigned opmode = (op >> 6) & 7;
    const unsigned sizeIndex = opmode & 3;
    const bool subtract = family == 9;
    const bool bcdOperation = (op & 0xf1f0) == 0x8100 || (op & 0xf1f0) == 0xc100;
    const bool extendOperation = sizeIndex != 3 &&
                                 ((op & 0xf130) == 0x9100 || (op & 0xf130) == 0xd100);
    if (bcdOperation || extendOperation) {
        const Size size = bcdOperation ? Size::byte : sizeCode(sizeIndex);
        const unsigned mode = op & 8 ? 4 : 0;
        const uint32_t src = readOperand(effectiveAddress(mode, reg, size), size);
        const Operand dest = effectiveAddress(mode, dataReg, size);
        modifyCycle = mode == 4;
        const uint32_t value = readOperand(dest, size);
        const uint32_t result = bcdOperation ? bcd(value, src, family == 8) :
                                               arithmetic(value, src, size, subtract, true);
        writeOperand(dest, size, result);
        clocks += (bcdOperation ? 2 : 0) + (mode == 4 ? 2 : 0);
        return;
    }
    if ((op & 0xf1f8) == 0xc140) {
        std::swap(state.d[dataReg], state.d[reg]);
        return;
    }
    if ((op & 0xf1f8) == 0xc148) {
        std::swap(state.a[dataReg], state.a[reg]);
        return;
    }
    if ((op & 0xf1f8) == 0xc188) {
        std::swap(state.d[dataReg], state.a[reg]);
        return;
    }
    if (family == 11 && sizeIndex != 3 && (op & 0xf138) == 0xb108) {
        const Size size = sizeCode(sizeIndex);
        const uint32_t source = readEa(0x18 | reg, size);
        const uint32_t dest = readEa(0x18 | dataReg, size);
        arithmetic(dest, source, size, true, false, true);
        clocks += 2;
        return;
    }
    if (sizeIndex == 3) {
        if (family == 8 || family == 12) {
            if (!dataEa(ea)) illegal();
            const uint32_t source = readEa(ea, Size::word);
            const bool signedOp = opmode == 7;
            if (family == 12) {
                const uint32_t multiplier = state.d[dataReg] & 0xffff;
                const uint32_t result = signedOp ?
                    static_cast<uint32_t>(static_cast<int32_t>(signExtend(source, Size::word)) *
                                          static_cast<int32_t>(signExtend(multiplier, Size::word))) :
                    source * multiplier;
                state.d[dataReg] = result;
                logicFlags(result, Size::longWord);
                clocks += 24;
                return;
            }
            state.sr &= ~carry;
            if (!source) throw Trap{5, 2, state.pc};
            int64_t quotient;
            int64_t remainder;
            if (signedOp) {
                const int64_t dividend = static_cast<int32_t>(state.d[dataReg]);
                const int32_t divisor = static_cast<int32_t>(signExtend(source, Size::word));
                quotient = dividend / divisor;
                remainder = dividend % divisor;
            } else {
                quotient = state.d[dataReg] / source;
                remainder = state.d[dataReg] % source;
            }
            if (signedOp ? quotient < INT16_MIN || quotient > INT16_MAX : quotient > UINT16_MAX) {
                state.sr |= overflow;
            } else {
                state.d[dataReg] = (static_cast<uint32_t>(remainder) << 16) |
                                   (static_cast<uint32_t>(quotient) & 0xffff);
                logicFlags(static_cast<uint32_t>(quotient), Size::word);
            }
            clocks += signedOp ? 40 : 30;
            return;
        }
        if (!validEa(ea)) illegal();
        const Size size = opmode == 3 ? Size::word : Size::longWord;
        const uint32_t source = signExtend(readEa(ea, size), size);
        if (family == 11) arithmetic(state.a[dataReg], source, Size::longWord, true, false, true);
        else state.a[dataReg] = subtract ? state.a[dataReg] - source : state.a[dataReg] + source;
        return;
    }

    const Size size = sizeCode(sizeIndex);
    const bool toEa = opmode >= 4;
    if (toEa) {
        if (family == 11 ? !dataAlterable(ea) : !memoryAlterable(ea)) illegal();
    } else if (!dataEa(ea) && !(modeOf(ea) == 1 && size != Size::byte &&
                                (family == 9 || family == 11 || family == 13))) {
        illegal();
    }
    const Operand data{OperandKind::data, dataReg};
    if (!toEa && family == 11) {
        const uint32_t source = readEa(ea, size);
        arithmetic(readOperand(data, size), source, size, true, false, true);
        return;
    }
    const auto memoryOrRegister = effectiveAddress(modeOf(ea), reg, size);
    const auto source = readOperand(toEa ? data : memoryOrRegister, size);
    if (!toEa) finishOperand(memoryOrRegister);
    const Operand dest = toEa ? memoryOrRegister : data;
    modifyCycle = dest.kind == OperandKind::memory;
    const auto prior = readOperand(dest, size);
    uint32_t result;
    switch (family) {
        case 8: result = prior | source; break;
        case 9: result = arithmetic(prior, source, size, true); break;
        case 11: result = prior ^ source; break;
        case 12: result = prior & source; break;
        default: result = arithmetic(prior, source, size, false); break;
    }
    if (family == 8 || family == 11 || family == 12) logicFlags(result, size);
    writeOperand(dest, size, result);
    if (toEa) finishOperand(dest);
}

void Cpu::shift(uint16_t op) {
    const bool memory = (op & 0x00c0) == 0x00c0;
    const unsigned ea = op & 63;
    const unsigned reg = regOf(op);
    const bool left = op & 0x0100;
    if (memory && ((op & 0x0800) || !memoryAlterable(ea))) illegal();
    const Size size = memory ? Size::word : sizeCode((op >> 6) & 3);
    const unsigned type = memory ? (op >> 9) & 3 : (op >> 3) & 3;
    const unsigned encoded = (op >> 9) & 7;
    const unsigned count = memory ? 1 : op & 0x20 ? state.d[encoded] & 63 :
                                             encoded ? encoded : 8;
    const auto dest = effectiveAddress(memory ? modeOf(ea) : 0, reg, size);
    modifyCycle = memory;
    uint32_t value = readOperand(dest, size);
    const auto top = signBit(size);
    bool x = state.sr & extend;
    bool c = false;
    bool v = false;
    for (unsigned i = 0; i < count; ++i) {
        const bool sign = (value & top) != 0;
        c = value & (left ? top : 1u);
        value = left ? (value << 1) & mask(size) : value >> 1;
        const bool fill = type == 0 ? !left && sign : type == 2 ? x : type == 3 ? c : false;
        if (fill) value |= left ? 1u : top;
        if (type == 0 && left && sign != ((value & top) != 0)) v = true;
        if (type != 3) x = c;
    }
    logicFlags(value, size);
    if (count && type != 3) state.sr = (state.sr & ~extend) | (x ? extend : 0);
    if (count ? c : type == 2 && x) state.sr |= carry;
    if (v) state.sr |= overflow;
    writeOperand(dest, size, value);
    finishOperand(dest);
    if (memory) {
        clocks += 2;
    } else {
        // MC68340 table 5.7.3.9, less the opcode fetch already charged.
        unsigned execution = 0;
        if (type < 2) {
            const unsigned groups = count / 4 + count % 4;
            execution = std::max(3 + groups + (groups + 1) % 2, 6u);
        } else if (op & 0x20) {
            execution = std::max(3 + count + (count + 1) % 2, 6u);
        } else {
            execution = std::max(2 + count + count % 2, 6u);
        }
        clocks += execution - 2;
    }
}

void Cpu::cpu32(uint16_t op) {
    const unsigned ea = op & 63;
    if ((op & 0xffc0) != 0xf800 || (modeOf(ea) != 0 && !control(ea)))
        throw Trap{11, 0, instructionPc};
    const uint16_t extension = fetchWord();
    if (op == 0xf800 && extension == 0x01c0) {
        requireSupervisor();
        const uint16_t sr = fetchWord();
        if (!(sr & supervisor)) throw Trap{8, 0, instructionPc};
        transfer({0x0003fffe, static_cast<uint32_t>((sr >> 8) & 7), Size::word,
                  Space::cpu, Cycle::stopBroadcast, true});
        setStatus(sr);
        clocks += 17;
        stopped = true;
        return;
    }
    const bool memory = extension & 0x0100;
    const unsigned sizeIndex = (extension >> 6) & 3;
    if (sizeIndex == 3 || (extension & (memory ? 0x823f : 0x8238)) ||
        (memory ? !control(ea) : modeOf(ea) != 0))
        throw Trap{11, 0, instructionPc};
    const Size size = sizeCode(sizeIndex);
    const bool signedOp = extension & 0x0800;
    const bool round = !(extension & 0x0400);
    const unsigned dest = (extension >> 12) & 7;
    const uint32_t input = state.d[dest];
    uint32_t low;
    uint32_t high;
    if (memory) {
        const auto table = effectiveAddress(modeOf(ea), regOf(ea), size);
        const auto space = table.programRelative ? programSpace() : dataSpace();
        const uint32_t address = table.value + ((input >> 8) & 0xff) * bytes(size);
        low = transfer({address, 0, size, space, Cycle::data, false});
        high = transfer({address + bytes(size), 0, size, space, Cycle::data, false});
    } else {
        low = state.d[regOf(ea)] & mask(size);
        high = state.d[extension & 7] & mask(size);
    }
    const int64_t a = signedOp ? int64_t{static_cast<int32_t>(signExtend(low, size))} : low;
    const int64_t b = signedOp ? int64_t{static_cast<int32_t>(signExtend(high, size))} : high;
    int64_t value = a * 256 + (b - a) * (input & 0xff);
    if (round) {
        // CPU32 rounds halves towards positive infinity, including negative results.
        value += 128;
        value = value < 0 ? -((-value + 255) / 256) : value / 256;
    }
    const Size resultSize = round ? size : Size::longWord;
    writeOperand({OperandKind::data, dest}, resultSize, static_cast<uint32_t>(value));
    logicFlags(static_cast<uint32_t>(value), resultSize);
    const unsigned execution = round ? 30 : signedOp ? 34 : 40;
    clocks += execution - 4 + (memory ? 2 : 0);
}

void Cpu::execute(uint16_t op) {
    const unsigned ea = op & 63;
    switch (op >> 12) {
        case 0: groupZero(op); return;
        case 1:
        case 2:
        case 3: {
            const Size size = (op >> 12) == 1 ? Size::byte :
                              (op >> 12) == 2 ? Size::longWord : Size::word;
            const unsigned dest = ((op >> 3) & 0x38) | ((op >> 9) & 7);
            if (!validEa(ea) || !alterable(dest) ||
                (size == Size::byte && (modeOf(ea) == 1 || modeOf(dest) == 1))) illegal();
            const uint32_t source = readEa(ea, size);
            const auto target = effectiveAddress(modeOf(dest), regOf(dest), size);
            writeOperand(target, size, source);
            finishOperand(target);
            if (modeOf(dest) != 1) logicFlags(source, size);
            return;
        }
        case 4: groupFour(op); return;
        case 5: groupFive(op); return;
        case 6: groupSix(op); return;
        case 7:
            if (op & 0x0100) illegal();
            state.d[(op >> 9) & 7] = signExtend(op, Size::byte);
            logicFlags(op, Size::byte);
            return;
        case 8:
        case 9:
        case 11:
        case 12:
        case 13: binary(op); return;
        case 10: throw Trap{10, 0, instructionPc};
        case 14: shift(op); return;
        case 15: cpu32(op); return;
    }
}

}  // namespace M68k32
