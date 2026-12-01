#include "sh3_cpu.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace Sh3 {

namespace {

constexpr uint32_t signBit = 0x80000000;
constexpr uint32_t srT = 0x1;
constexpr uint32_t srS = 0x2;
constexpr uint32_t srQ = 0x100;
constexpr uint32_t srM = 0x200;
constexpr uint32_t srBL = 0x10000000;
constexpr uint32_t srRB = 0x20000000;
constexpr uint32_t srMD = 0x40000000;
constexpr uint32_t srMask = 0x700003f3;
constexpr uint32_t resetStatus = srMD | srRB | srBL | 0xf0;
constexpr uint32_t resetVector = 0xa0000000;
constexpr uint16_t generalVector = 0x100;
constexpr uint16_t interruptVector = 0x600;
constexpr uint16_t readAddressError = 0x0e0;
constexpr uint16_t writeAddressError = 0x100;
constexpr uint16_t trapEvent = 0x160;
constexpr uint16_t illegalEvent = 0x180;
constexpr uint16_t slotIllegalEvent = 0x1a0;
constexpr uint16_t nmiEvent = 0x1c0;

constexpr unsigned memSize(unsigned instruction) { return 1u << (instruction & 3); }

constexpr uint32_t signExtend(uint32_t value, unsigned bits) {
    const uint32_t sign = 1u << (bits - 1);
    return ((value & (2 * sign - 1)) ^ sign) - sign;
}

constexpr int64_t signedValue(uint32_t value) {
    return int64_t(value) - ((value & signBit) ? (int64_t{1} << 32) : 0);
}

constexpr uint32_t arithmeticRight(uint32_t value, unsigned distance) {
    if (distance == 32) return 0u - (value >> 31);
    return ((value ^ signBit) >> distance) - (signBit >> distance);
}

constexpr bool bankOne(uint32_t sr) { return (sr & (srMD | srRB)) == (srMD | srRB); }

constexpr bool validControlRegister(unsigned reg) { return reg <= 4 || reg >= 8; }

enum class Op : uint8_t {
    illegal,
    storeIndexed, loadIndexed, storeDisplacement, loadDisplacement,
    storeIndirect, storePredecrement, loadIndirect, loadPostincrement,
    storeR0Displacement, loadR0Displacement, storeGbr, loadGbr,
    loadPcWord, loadPcLong, mova, movImmediate, movRegister, movT,
    addImmediate, add, addC, addV, sub, subC, subV, neg, negC,
    cmpEq, cmpHs, cmpGe, cmpHi, cmpGt, cmpStr, cmpPz, cmpPl, cmpImmediate,
    test, bitAnd, bitXor, bitOr, bitNot, testImmediate, andImmediate, xorImmediate, orImmediate,
    testMemory, andMemory, xorMemory, orMemory, tas,
    div0s, div0u, div1, mulLong, mulUnsignedWord, mulSignedWord, dmulUnsigned, dmulSigned, macLong, macWord,
    decrementTest, extract, swapByte, swapWord, zeroByte, zeroWord, extendByte, extendWord,
    rotateLeft, rotateRight, rotateCarryLeft, rotateCarryRight,
    shiftLeft, shiftRight, shiftArithmeticRight, shiftLeft2, shiftLeft8, shiftLeft16,
    shiftRight2, shiftRight8, shiftRight16, shiftArithmeticDynamic, shiftLogicalDynamic,
    storeControl, storeControlMemory, loadControl, loadControlMemory,
    storeSystem, storeSystemMemory, loadSystem, loadSystemMemory,
    clearMac, clearS, setS, clearT, setT, loadTlb, nop, prefetch, sleep,
    // PC-changing instructions are forbidden in a taken delay slot.
    bt, bf, btDelay, bfDelay, bra, bsr, braf, bsrf, jmp, jsr, rts, rte, trapa,
};

// SH7707 hardware manual §2.4.2, excluding unused encodings.
constexpr Op decode(uint16_t ins) {
    const auto low = ins & 0xf;
    const auto fields = ins & 0xff;
    const unsigned reg = (ins >> 4) & 0xf;
    switch (ins >> 12) {
        case 0:
            switch (low) {
                case 2: return validControlRegister(reg) ? Op::storeControl : Op::illegal;
                case 3:
                    switch (reg) {
                        case 0: return Op::bsrf;
                        case 2: return Op::braf;
                        case 8: return Op::prefetch;
                        default: return Op::illegal;
                    }
                case 4: case 5: case 6: return Op::storeIndexed;
                case 7: return Op::mulLong;
                case 9:
                    if (reg == 2) return Op::movT;
                    if (ins == 0x0009) return Op::nop;
                    if (ins == 0x0019) return Op::div0u;
                    return Op::illegal;
                case 10: return reg <= 2 ? Op::storeSystem : Op::illegal;
                case 12: case 13: case 14: return Op::loadIndexed;
                case 15: return Op::macLong;
                default: break;
            }
            switch (ins) {
                case 0x0008: return Op::clearT;
                case 0x0018: return Op::setT;
                case 0x0028: return Op::clearMac;
                case 0x0038: return Op::loadTlb;
                case 0x0048: return Op::clearS;
                case 0x0058: return Op::setS;
                case 0x000b: return Op::rts;
                case 0x001b: return Op::sleep;
                case 0x002b: return Op::rte;
                default: return Op::illegal;
            }
        case 1: return Op::storeDisplacement;
        case 2:
            switch (low) {
                case 0: case 1: case 2: return Op::storeIndirect;
                case 4: case 5: case 6: return Op::storePredecrement;
                case 7: return Op::div0s;
                case 8: return Op::test;
                case 9: return Op::bitAnd;
                case 10: return Op::bitXor;
                case 11: return Op::bitOr;
                case 12: return Op::cmpStr;
                case 13: return Op::extract;
                case 14: return Op::mulUnsignedWord;
                case 15: return Op::mulSignedWord;
                default: return Op::illegal;
            }
        case 3:
            switch (low) {
                case 0: return Op::cmpEq;
                case 2: return Op::cmpHs;
                case 3: return Op::cmpGe;
                case 4: return Op::div1;
                case 5: return Op::dmulUnsigned;
                case 6: return Op::cmpHi;
                case 7: return Op::cmpGt;
                case 8: return Op::sub;
                case 10: return Op::subC;
                case 11: return Op::subV;
                case 12: return Op::add;
                case 13: return Op::dmulSigned;
                case 14: return Op::addC;
                case 15: return Op::addV;
                default: return Op::illegal;
            }
        case 4:
            switch (low) {
                case 2: return reg <= 2 ? Op::storeSystemMemory : Op::illegal;
                case 3: return validControlRegister(reg) ? Op::storeControlMemory : Op::illegal;
                case 6: return reg <= 2 ? Op::loadSystemMemory : Op::illegal;
                case 7: return validControlRegister(reg) ? Op::loadControlMemory : Op::illegal;
                case 10: return reg <= 2 ? Op::loadSystem : Op::illegal;
                case 12: return Op::shiftArithmeticDynamic;
                case 13: return Op::shiftLogicalDynamic;
                case 14: return validControlRegister(reg) ? Op::loadControl : Op::illegal;
                case 15: return Op::macWord;
                default: break;
            }
            switch (fields) {
                case 0x00: case 0x20: return Op::shiftLeft;
                case 0x01: return Op::shiftRight;
                case 0x04: return Op::rotateLeft;
                case 0x05: return Op::rotateRight;
                case 0x08: return Op::shiftLeft2;
                case 0x09: return Op::shiftRight2;
                case 0x0b: return Op::jsr;
                case 0x10: return Op::decrementTest;
                case 0x11: return Op::cmpPz;
                case 0x15: return Op::cmpPl;
                case 0x18: return Op::shiftLeft8;
                case 0x19: return Op::shiftRight8;
                case 0x1b: return Op::tas;
                case 0x21: return Op::shiftArithmeticRight;
                case 0x24: return Op::rotateCarryLeft;
                case 0x25: return Op::rotateCarryRight;
                case 0x28: return Op::shiftLeft16;
                case 0x29: return Op::shiftRight16;
                case 0x2b: return Op::jmp;
                default: return Op::illegal;
            }
        case 5: return Op::loadDisplacement;
        case 6:
            switch (low) {
                case 0: case 1: case 2: return Op::loadIndirect;
                case 3: return Op::movRegister;
                case 4: case 5: case 6: return Op::loadPostincrement;
                case 7: return Op::bitNot;
                case 8: return Op::swapByte;
                case 9: return Op::swapWord;
                case 10: return Op::negC;
                case 11: return Op::neg;
                case 12: return Op::zeroByte;
                case 13: return Op::zeroWord;
                case 14: return Op::extendByte;
                case 15: return Op::extendWord;
            }
            return Op::illegal;
        case 7: return Op::addImmediate;
        case 8:
            switch ((ins >> 8) & 0xf) {
                case 0: case 1: return Op::storeR0Displacement;
                case 4: case 5: return Op::loadR0Displacement;
                case 8: return Op::cmpImmediate;
                case 9: return Op::bt;
                case 11: return Op::bf;
                case 13: return Op::btDelay;
                case 15: return Op::bfDelay;
                default: return Op::illegal;
            }
        case 9: return Op::loadPcWord;
        case 10: return Op::bra;
        case 11: return Op::bsr;
        case 12:
            switch ((ins >> 8) & 0xf) {
                case 0: case 1: case 2: return Op::storeGbr;
                case 3: return Op::trapa;
                case 4: case 5: case 6: return Op::loadGbr;
                case 7: return Op::mova;
                case 8: return Op::testImmediate;
                case 9: return Op::andImmediate;
                case 10: return Op::xorImmediate;
                case 11: return Op::orImmediate;
                case 12: return Op::testMemory;
                case 13: return Op::andMemory;
                case 14: return Op::xorMemory;
                case 15: return Op::orMemory;
            }
            return Op::illegal;
        case 13: return Op::loadPcLong;
        case 14: return Op::movImmediate;
        default: return Op::illegal;
    }
}

template <unsigned Major>
constexpr auto decodePage = [] {
    std::array<Op, 4096> page{};
    for (unsigned low = 0; low < page.size(); ++low) page[low] = decode((Major << 12) | low);
    return page;
}();

constexpr const std::array<Op, 4096>* decodeTable[] = {
    &decodePage<0>, &decodePage<1>, &decodePage<2>, &decodePage<3>,
    &decodePage<4>, &decodePage<5>, &decodePage<6>, &decodePage<7>,
    &decodePage<8>, &decodePage<9>, &decodePage<10>, &decodePage<11>,
    &decodePage<12>, &decodePage<13>, &decodePage<14>, &decodePage<15>,
};

enum Source { noSource = 0, sourceN = 1, sourceM = 2, sourceR0 = 4, sourceGbr = 8, sourcePr = 16 };
enum class Effect {
    none, loadN, loadR0, updateStatus, conditional,
    readControl, readControlMemory, writeControl, loadControl,
    readSystem, storeSystem, writeSystem, loadSystem,
    wordProduct, longProduct, clearMac, returnException, trap,
};

struct CostForm {
    uint8_t sources{};
    Effect effect{};
    uint8_t cycles{1};
};

// SH-3 software manual §7.2 and §10.4, with dependencies on the EX operands.
constexpr CostForm costForm(Op op) {
    switch (op) {
        case Op::storeIndexed: return {sourceN | sourceM | sourceR0};
        case Op::loadIndexed: return {sourceM | sourceR0, Effect::loadN};
        case Op::storeDisplacement: case Op::storeIndirect:
        case Op::storePredecrement: return {sourceN | sourceM};
        case Op::loadDisplacement: case Op::loadIndirect:
        case Op::loadPostincrement: return {sourceM, Effect::loadN};
        case Op::storeR0Displacement: return {sourceM | sourceR0};
        case Op::loadR0Displacement: return {sourceM, Effect::loadR0};
        case Op::storeGbr: return {sourceGbr | sourceR0};
        case Op::loadGbr: return {sourceGbr, Effect::loadR0};
        case Op::loadPcWord: case Op::loadPcLong: return {noSource, Effect::loadN};
        case Op::addImmediate: case Op::shiftLeft2: case Op::shiftLeft8: case Op::shiftLeft16:
        case Op::shiftRight2: case Op::shiftRight8: case Op::shiftRight16:
        case Op::prefetch: return {sourceN};
        case Op::movRegister: case Op::neg: case Op::bitNot: case Op::swapByte: case Op::swapWord:
        case Op::zeroByte: case Op::zeroWord: case Op::extendByte: case Op::extendWord:
            return {sourceM};
        case Op::andImmediate: case Op::xorImmediate: case Op::orImmediate: return {sourceR0};
        case Op::add: case Op::sub: case Op::bitAnd: case Op::bitXor: case Op::bitOr:
        case Op::extract: case Op::shiftArithmeticDynamic: case Op::shiftLogicalDynamic:
            return {sourceM | sourceN};
        case Op::addC: case Op::addV: case Op::subC: case Op::subV:
        case Op::cmpEq: case Op::cmpHs: case Op::cmpGe: case Op::cmpHi: case Op::cmpGt: case Op::cmpStr:
        case Op::test: case Op::div0s: case Op::div1:
            return {sourceM | sourceN, Effect::updateStatus};
        case Op::mulUnsignedWord: case Op::mulSignedWord:
            return {sourceM | sourceN, Effect::wordProduct};
        case Op::mulLong: case Op::dmulUnsigned: case Op::dmulSigned:
            return {sourceM | sourceN, Effect::longProduct, 2};
        case Op::macLong: case Op::macWord:
            // MAC reads Rm late enough to bypass the preceding load.
            return {sourceN, Effect::longProduct, 2};
        case Op::negC: return {sourceM, Effect::updateStatus};
        case Op::cmpImmediate: case Op::testImmediate: return {sourceR0, Effect::updateStatus};
        case Op::cmpPz: case Op::cmpPl: case Op::decrementTest:
        case Op::rotateLeft: case Op::rotateRight: case Op::rotateCarryLeft: case Op::rotateCarryRight:
        case Op::shiftLeft: case Op::shiftRight: case Op::shiftArithmeticRight:
            return {sourceN, Effect::updateStatus};
        case Op::testMemory: return {sourceGbr | sourceR0, Effect::updateStatus, 3};
        case Op::andMemory: case Op::xorMemory: case Op::orMemory:
            return {sourceGbr | sourceR0, Effect::none, 3};
        case Op::tas: return {sourceN, Effect::updateStatus, 3};
        case Op::div0u: case Op::clearS: case Op::setS: case Op::clearT: case Op::setT:
            return {noSource, Effect::updateStatus};
        case Op::storeControl: return {noSource, Effect::readControl};
        case Op::storeControlMemory: return {sourceN, Effect::readControlMemory};
        case Op::loadControl: return {sourceN, Effect::writeControl};
        case Op::loadControlMemory: return {sourceN, Effect::loadControl};
        case Op::storeSystem: return {noSource, Effect::readSystem};
        case Op::storeSystemMemory: return {sourceN, Effect::storeSystem};
        case Op::loadSystem: return {sourceN, Effect::writeSystem};
        case Op::loadSystemMemory: return {sourceN, Effect::loadSystem};
        case Op::clearMac: return {noSource, Effect::clearMac};
        case Op::bt: case Op::bf: return {noSource, Effect::conditional, 3};
        case Op::btDelay: case Op::bfDelay: return {noSource, Effect::conditional, 2};
        case Op::bra: case Op::bsr: return {noSource, Effect::none, 2};
        case Op::braf: case Op::bsrf: case Op::jmp: case Op::jsr: return {sourceN, Effect::none, 2};
        case Op::rts: return {sourcePr, Effect::none, 2};
        case Op::rte: return {noSource, Effect::returnException, 4};
        case Op::sleep: return {noSource, Effect::none, 4};
        case Op::trapa: return {noSource, Effect::trap, 6};
        default: return {};
    }
}

constexpr auto pipelineForms = [] {
    std::array<CostForm, unsigned(Op::trapa) + 1> forms{};
    for (unsigned i = 0; i < forms.size(); ++i) forms[i] = costForm(Op(i));
    return forms;
}();

constexpr uint32_t registerBit(unsigned index) { return uint32_t{1} << index; }
constexpr uint32_t prBit = registerBit(16);
constexpr uint32_t controlBit(unsigned reg) { return registerBit(17 + (reg < 8 ? reg : reg - 3)); }

void issue(Pipeline& pipeline, Op op, unsigned m, unsigned n, bool t) {
    using Status = PipelineInstruction::Status;
    using Multiplier = PipelineInstruction::Multiplier;

    const auto form = pipelineForms[unsigned(op)];
    PipelineInstruction timing;
    timing.cycles = form.cycles;
    if (form.sources & sourceN) timing.sources |= registerBit(n);
    if (form.sources & sourceM) timing.sources |= registerBit(m);
    if (form.sources & sourceR0) timing.sources |= registerBit(0);
    if (form.sources & sourceGbr) timing.sources |= controlBit(1);
    if (form.sources & sourcePr) timing.sources |= prBit;

    switch (form.effect) {
        case Effect::none: break;
        case Effect::loadN: timing.loadTarget = registerBit(n); break;
        case Effect::loadR0: timing.loadTarget = registerBit(0); break;
        case Effect::updateStatus: timing.status = Status::update; break;
        case Effect::conditional:
            if (t != (op == Op::bt || op == Op::btDelay)) timing.cycles = 1;
            break;
        case Effect::readControlMemory:
            if (m >= 8) timing.cycles = 2;
            [[fallthrough]];
        case Effect::readControl:
            timing.sources |= controlBit(m);
            if (!m) timing.status = Status::read;
            break;
        case Effect::writeControl:
            if (!m) timing.cycles = 5;
            break;
        case Effect::loadControl:
            if (!m) timing.cycles = 7;
            else timing.loadTarget = controlBit(m);
            break;
        case Effect::readSystem:
            if (m < 2) timing.loadTarget = registerBit(n);
            [[fallthrough]];
        case Effect::storeSystem:
            if (m < 2) timing.multiplier = Multiplier::read;
            else timing.sources |= prBit;
            break;
        case Effect::loadSystem:
            if (m == 2) timing.loadTarget = prBit;
            [[fallthrough]];
        case Effect::writeSystem:
            if (m < 2) timing.multiplier = Multiplier::write;
            break;
        case Effect::clearMac: timing.multiplier = Multiplier::write; break;
        case Effect::wordProduct: timing.multiplier = Multiplier::wordProduct; break;
        case Effect::longProduct: timing.multiplier = Multiplier::longProduct; break;
        case Effect::returnException: timing.sources |= controlBit(3) | controlBit(4); break;
        case Effect::trap:
            timing.sources |= controlBit(2);
            timing.status = Status::read;
            break;
    }
    pipeline.issue(timing);
}

}  // namespace

Cpu::Cpu(Bus bus, bool modelPipeline) : bus(bus), modelPipeline(modelPipeline) { reset(); }

void Cpu::reset(uint32_t pc, bool powerOn) {
    memory.reset(powerOn);
    memory.clearFetchPair();
    state = {};
    state.pc = pc;
    state.sr = resetStatus;
    delay = {};
    interrupt = {};
    instructionPc = pc;
    lastEventCode = 0;
    powerDown = false;
    pipeline = {};
}

void Cpu::setRegisters(const Registers& registers) {
    state = registers;
    state.sr &= srMask;
    state.ssr &= srMask;
    delay = {};
    powerDown = false;
    pipeline = {};
    memory.clearFetchPair();
}

bool Cpu::privileged() const { return state.sr & srMD; }

bool Cpu::t() const { return state.sr & srT; }

void Cpu::setT(bool value) { state.sr = (state.sr & ~srT) | value; }

void Cpu::setStatus(uint32_t value) {
    value &= srMask;
    if (bankOne(state.sr) != bankOne(value))
        std::swap_ranges(state.bank.begin(), state.bank.end(), state.r.begin());
    state.sr = value;
}

void Cpu::setInterrupt(uint16_t event, unsigned priority) { setInterrupt(event, event, priority); }

void Cpu::setInterrupt(uint16_t event, uint16_t event2, unsigned priority, bool ignoreBlock) {
    interrupt = {event, event2, priority, ignoreBlock};
}

void Cpu::clearInterrupt() { interrupt = {}; }

void Cpu::enterException(uint32_t savedPc, uint32_t vector) {
    state.spc = savedPc;
    state.ssr = state.sr;
    setStatus(state.sr | srMD | srRB | srBL);
    state.pc = state.vbr + vector;
    delay = {};
    powerDown = false;
    if (bus.transfer) memory.clearFetchPair();
}

void Cpu::fault(uint16_t event, uint16_t vector) {
    lastEventCode = event;
    memory.setExceptionEvent(event);
    if (state.sr & srBL) {
        // A fault in a blocked handler restarts at the reset vector.
        setStatus(resetStatus);
        state.pc = resetVector;
        state.vbr = 0;
        delay = {};
        powerDown = false;
        if (bus.transfer) memory.clearFetchPair();
        return;
    }
    enterException(delay.active ? delay.origin : instructionPc, vector);
}

void Cpu::illegal() { fault(delay.active ? slotIllegalEvent : illegalEvent, generalVector); }

bool Cpu::acceptInterrupt() {
    if (!interrupt.event || delay.active) return false;
    const bool nmi = interrupt.event == nmiEvent;
    if ((state.sr & srBL) && !powerDown && !(nmi && interrupt.ignoreBlock)) return false;
    if (!nmi && interrupt.priority <= ((state.sr >> 4) & 0xf)) return false;
    lastEventCode = interrupt.event;
    memory.setInterruptEvent(interrupt.event, interrupt.event2);
    enterException(state.pc, interruptVector);
    return true;
}

void Cpu::branchDelayed(uint32_t target) { delay = {instructionPc, target, true, privileged()}; }

uint32_t Cpu::literalBase() const { return delay.active ? delay.target + 2 : instructionPc + 4; }

bool Cpu::read(uint32_t address, unsigned size, uint32_t& value, Access access, bool inPrivilegedMode) {
    if (!(address & (size - 1))) {
        const auto result = memory.translate(address, access, inPrivilegedMode);
        if (result.event) {
            fault(result.event, result.vector);
            return false;
        }
        if (result.internal && memory.readInternal(result.address, size, value)) return true;
        memory.accountBusAccess(bus, address, result, size, access);
        if (bus.read && bus.read(bus.context, result.address, size, value)) return true;
    }
    memory.addressError(address);
    fault(readAddressError, generalVector);
    return false;
}

bool Cpu::write(uint32_t address, unsigned size, uint32_t value) {
    if (size < 4) value &= (1u << (size * 8)) - 1;
    if (!(address & (size - 1))) {
        const auto result = memory.translate(address, Access::write, privileged());
        if (result.event) {
            fault(result.event, result.vector);
            return false;
        }
        if (result.internal) {
            Translation internalFault;
            if (memory.writeInternal(result.address, size, value, bus, internalFault)) {
                if (!internalFault.event) return true;
                fault(internalFault.event, internalFault.vector);
                return false;
            }
        }
        memory.accountBusAccess(bus, address, result, size, Access::write);
        if (bus.write && bus.write(bus.context, result.address, size, value)) return true;
    }
    memory.addressError(address);
    fault(writeAddressError, generalVector);
    return false;
}

void Cpu::load(uint32_t address, unsigned size, uint32_t& value) {
    uint32_t raw;
    if (read(address, size, raw, Access::read, privileged()))
        value = size < 4 ? signExtend(raw, size * 8) : raw;
}

StepResult Cpu::step() {
    lastEventCode = 0;
    if (acceptInterrupt()) {
        if (modelPipeline) pipeline.exception();
        return StepResult::exception;
    }
    if (powerDown) {
        if (modelPipeline) pipeline.idle();
        return StepResult::sleeping;
    }

    instructionPc = state.pc;
    const bool wasSlot = delay.active;
    uint32_t word;
    if (!read(instructionPc, 2, word, Access::fetch, wasSlot ? delay.fetchPrivileged : privileged())) {
        if (modelPipeline) pipeline.exception();
        return StepResult::exception;
    }
    state.pc = instructionPc + 2;
    execute(uint16_t(word));
    if (lastEventCode) {
        if (modelPipeline) {
            if (lastEventCode == trapEvent) pipeline.flush();
            else pipeline.exception();
        }
        return StepResult::exception;
    }
    if (wasSlot) {
        state.pc = delay.target;
        delay = {};
        if (bus.transfer) memory.clearFetchPair();
    }
    return StepResult::retired;
}

uint32_t Cpu::readControl(unsigned reg) const {
    switch (reg) {
        case 0: return state.sr;
        case 1: return state.gbr;
        case 2: return state.vbr;
        case 3: return state.ssr;
        case 4: return state.spc;
        default: return state.bank[reg - 8];
    }
}

void Cpu::writeControl(unsigned reg, uint32_t value) {
    switch (reg) {
        case 0: setStatus(value); break;
        case 1: state.gbr = value; break;
        case 2: state.vbr = value; break;
        case 3: state.ssr = value & srMask; break;
        case 4: state.spc = value; break;
        default: state.bank[reg - 8] = value; break;
    }
}

uint32_t& Cpu::systemRegister(unsigned reg) {
    switch (reg) {
        case 0: return state.mach;
        case 1: return state.macl;
        default: return state.pr;
    }
}

void Cpu::multiplyAccumulate(unsigned m, unsigned n, unsigned size) {
    uint32_t left, right;
    const auto rn = state.r[n];
    const auto rm = state.r[m] + (m == n ? size : 0);
    if (!read(rn, size, left, Access::read, privileged()) ||
        !read(rm, size, right, Access::read, privileged()))
        return;

    state.r[n] += size;
    state.r[m] += size;
    if (size == 2) {
        left = signExtend(left, 16);
        right = signExtend(right, 16);
    }
    const int64_t product = signedValue(left) * signedValue(right);
    if (!(state.sr & srS)) {
        const uint64_t accumulator = (uint64_t(state.mach) << 32) | state.macl;
        const uint64_t result = accumulator + uint64_t(product);
        state.mach = uint32_t(result >> 32);
        state.macl = uint32_t(result);
    } else if (size == 2) {
        const auto sum = signedValue(state.macl) + product;
        const auto bound = std::clamp(sum, int64_t(std::numeric_limits<int32_t>::min()),
                                      int64_t(std::numeric_limits<int32_t>::max()));
        state.macl = uint32_t(bound);
        if (sum != bound) state.mach |= 1;
    } else {
        constexpr auto limit = int64_t{1} << 47;
        const int64_t upper = signedValue(signExtend(state.mach, 16));
        const int64_t accumulator = upper * (int64_t{1} << 32) + state.macl;
        const uint64_t result = uint64_t(std::clamp(accumulator + product, -limit, limit - 1));
        state.mach = uint32_t(result >> 32);
        state.macl = uint32_t(result);
    }
}

void Cpu::divideStep(unsigned m, unsigned n) {
    const bool oldQ = state.sr & srQ;
    const bool mode = state.sr & srM;
    const bool sign = state.r[n] & signBit;
    const uint32_t shifted = (state.r[n] << 1) | t();
    const uint32_t divisor = m == n ? shifted : state.r[m];
    const bool subtract = oldQ == mode;
    const uint32_t result = subtract ? shifted - divisor : shifted + divisor;
    const bool carryOrBorrow = subtract ? result > shifted : result < shifted;
    const bool q = sign ^ carryOrBorrow ^ mode;
    state.r[n] = result;
    state.sr = (state.sr & ~srQ) | (q ? srQ : 0);
    setT(q == mode);
}

void Cpu::execute(uint16_t instruction) {
    const auto op = (*decodeTable[instruction >> 12])[instruction & 0xfff];
    const unsigned n = (instruction >> 8) & 0xf;
    const unsigned m = (instruction >> 4) & 0xf;
    const uint32_t immediate = instruction & 0xff;
    const uint32_t disp4 = instruction & 0xf;
    auto& rn = state.r[n];
    auto& rm = state.r[m];
    auto& r0 = state.r[0];

    const bool controlLoad = op == Op::loadControl || op == Op::loadControlMemory;
    const bool control = controlLoad || op == Op::storeControl || op == Op::storeControlMemory;
    if (op == Op::illegal || (delay.active && (op >= Op::bt || (controlLoad && m == 0))) ||
        (!privileged() && ((control && m != 1) || op == Op::rte || op == Op::sleep || op == Op::loadTlb))) {
        illegal();
        return;
    }

    if (modelPipeline) issue(pipeline, op, m, n, t());

    switch (op) {
        case Op::storeIndexed: write(rn + r0, memSize(instruction), rm); break;
        case Op::loadIndexed: load(rm + r0, memSize(instruction), rn); break;
        case Op::storeDisplacement: write(rn + disp4 * 4, 4, rm); break;
        case Op::loadDisplacement: load(rm + disp4 * 4, 4, rn); break;
        case Op::storeIndirect: write(rn, memSize(instruction), rm); break;
        case Op::storePredecrement: {
            const auto size = memSize(instruction);
            const auto address = rn - size;
            if (write(address, size, rm)) rn = address;
            break;
        }
        case Op::loadIndirect: load(rm, memSize(instruction), rn); break;
        case Op::loadPostincrement: {
            const auto size = memSize(instruction);
            uint32_t value;
            if (read(rm, size, value, Access::read, privileged())) {
                rn = size < 4 ? signExtend(value, size * 8) : value;
                if (n != m) rm += size;
            }
            break;
        }
        case Op::storeR0Displacement: write(rm + disp4 * memSize(n), memSize(n), r0); break;
        case Op::loadR0Displacement: load(rm + disp4 * memSize(n), memSize(n), r0); break;
        case Op::storeGbr: write(state.gbr + immediate * memSize(n), memSize(n), r0); break;
        case Op::loadGbr: load(state.gbr + immediate * memSize(n), memSize(n), r0); break;
        case Op::loadPcWord: load(literalBase() + immediate * 2, 2, rn); break;
        case Op::loadPcLong: load((literalBase() & ~3u) + immediate * 4, 4, rn); break;
        case Op::mova: r0 = (literalBase() & ~3u) + immediate * 4; break;
        case Op::movImmediate: rn = signExtend(immediate, 8); break;
        case Op::movRegister: rn = rm; break;
        case Op::movT: rn = t(); break;

        case Op::addImmediate: rn += signExtend(immediate, 8); break;
        case Op::add: rn += rm; break;
        case Op::addC: {
            const uint64_t result = uint64_t(rn) + rm + t();
            rn = uint32_t(result);
            setT(result >> 32);
            break;
        }
        case Op::addV: {
            const auto result = rn + rm;
            setT((~(rn ^ rm) & (rn ^ result) & signBit) != 0);
            rn = result;
            break;
        }
        case Op::sub: rn -= rm; break;
        case Op::subC: {
            const uint64_t rhs = uint64_t(rm) + t();
            setT(rn < rhs);
            rn -= uint32_t(rhs);
            break;
        }
        case Op::subV: {
            const auto result = rn - rm;
            setT(((rn ^ rm) & (rn ^ result) & signBit) != 0);
            rn = result;
            break;
        }
        case Op::neg: rn = 0u - rm; break;
        case Op::negC: {
            const uint64_t rhs = uint64_t(rm) + t();
            setT(rhs != 0);
            rn = 0u - uint32_t(rhs);
            break;
        }
        case Op::cmpEq: setT(rn == rm); break;
        case Op::cmpHs: setT(rn >= rm); break;
        case Op::cmpGe: setT(signedValue(rn) >= signedValue(rm)); break;
        case Op::cmpHi: setT(rn > rm); break;
        case Op::cmpGt: setT(signedValue(rn) > signedValue(rm)); break;
        case Op::cmpStr: {
            const auto differences = rn ^ rm;
            setT((differences & 0xff) == 0 || (differences & 0xff00) == 0 ||
                 (differences & 0xff0000) == 0 || (differences & 0xff000000) == 0);
            break;
        }
        case Op::cmpPz: setT(!(rn & signBit)); break;
        case Op::cmpPl: setT(rn && !(rn & signBit)); break;
        case Op::cmpImmediate: setT(r0 == signExtend(immediate, 8)); break;

        case Op::test: setT(!(rn & rm)); break;
        case Op::bitAnd: rn &= rm; break;
        case Op::bitXor: rn ^= rm; break;
        case Op::bitOr: rn |= rm; break;
        case Op::bitNot: rn = ~rm; break;
        case Op::testImmediate: setT(!(r0 & immediate)); break;
        case Op::andImmediate: r0 &= immediate; break;
        case Op::xorImmediate: r0 ^= immediate; break;
        case Op::orImmediate: r0 |= immediate; break;
        case Op::testMemory: case Op::andMemory: case Op::xorMemory: case Op::orMemory: {
            const auto address = state.gbr + r0;
            uint32_t value;
            if (!read(address, 1, value, Access::read, privileged())) break;
            switch (op) {
                case Op::testMemory: setT(!(value & immediate)); break;
                case Op::andMemory: write(address, 1, value & immediate); break;
                case Op::xorMemory: write(address, 1, value ^ immediate); break;
                case Op::orMemory: write(address, 1, value | immediate); break;
                default: break;
            }
            break;
        }
        case Op::tas: {
            uint32_t value;
            if (read(rn, 1, value, Access::read, privileged()) && write(rn, 1, value | 0x80))
                setT((value & 0xff) == 0);
            break;
        }

        case Op::div0s:
            state.sr = (state.sr & ~(srM | srQ)) | ((rm & signBit) ? srM : 0) | ((rn & signBit) ? srQ : 0);
            setT(((rm ^ rn) & signBit) != 0);
            break;
        case Op::div0u: state.sr &= ~(srM | srQ | srT); break;
        case Op::div1: divideStep(m, n); break;
        case Op::mulLong: state.macl = rn * rm; break;
        case Op::mulUnsignedWord: state.macl = (rn & 0xffff) * (rm & 0xffff); break;
        case Op::mulSignedWord: state.macl = signExtend(rn, 16) * signExtend(rm, 16); break;
        case Op::dmulUnsigned: case Op::dmulSigned: {
            const uint64_t result = op == Op::dmulSigned ? uint64_t(signedValue(rn) * signedValue(rm)) :
                                                           uint64_t(rn) * rm;
            state.mach = uint32_t(result >> 32);
            state.macl = uint32_t(result);
            break;
        }
        case Op::macLong: multiplyAccumulate(m, n, 4); break;
        case Op::macWord: multiplyAccumulate(m, n, 2); break;
        case Op::decrementTest: setT(--rn == 0); break;
        case Op::extract: rn = (rm << 16) | (rn >> 16); break;
        case Op::swapByte: rn = (rm & 0xffff0000) | ((rm & 0xff) << 8) | ((rm >> 8) & 0xff); break;
        case Op::swapWord: rn = (rm << 16) | (rm >> 16); break;
        case Op::zeroByte: rn = rm & 0xff; break;
        case Op::zeroWord: rn = rm & 0xffff; break;
        case Op::extendByte: rn = signExtend(rm, 8); break;
        case Op::extendWord: rn = signExtend(rm, 16); break;

        case Op::rotateLeft: {
            const auto bit = rn >> 31;
            rn = (rn << 1) | bit;
            setT(bit);
            break;
        }
        case Op::rotateRight: {
            const auto bit = rn & 1;
            rn = (rn >> 1) | (bit << 31);
            setT(bit);
            break;
        }
        case Op::rotateCarryLeft: {
            const auto bit = rn >> 31;
            rn = (rn << 1) | t();
            setT(bit);
            break;
        }
        case Op::rotateCarryRight: {
            const auto bit = rn & 1;
            rn = (rn >> 1) | (uint32_t(t()) << 31);
            setT(bit);
            break;
        }
        case Op::shiftLeft: setT(rn >> 31); rn <<= 1; break;
        case Op::shiftRight: setT(rn & 1); rn >>= 1; break;
        case Op::shiftArithmeticRight: setT(rn & 1); rn = arithmeticRight(rn, 1); break;
        case Op::shiftLeft2: rn <<= 2; break;
        case Op::shiftLeft8: rn <<= 8; break;
        case Op::shiftLeft16: rn <<= 16; break;
        case Op::shiftRight2: rn >>= 2; break;
        case Op::shiftRight8: rn >>= 8; break;
        case Op::shiftRight16: rn >>= 16; break;
        case Op::shiftArithmeticDynamic: case Op::shiftLogicalDynamic:
            if (rm & signBit) {
                const unsigned distance = 32 - (rm & 31);
                if (op == Op::shiftArithmeticDynamic) rn = arithmeticRight(rn, distance);
                else rn = distance == 32 ? 0 : (rn >> distance);
            } else {
                rn <<= rm & 31;
            }
            break;

        case Op::storeControl: rn = readControl(m); break;
        case Op::storeControlMemory: {
            const auto address = rn - 4;
            if (write(address, 4, readControl(m))) rn = address;
            break;
        }
        case Op::loadControl: writeControl(m, rn); break;
        case Op::loadControlMemory: {
            uint32_t value;
            if (read(rn, 4, value, Access::read, privileged())) {
                rn += 4;
                writeControl(m, value);
            }
            break;
        }
        case Op::storeSystem: rn = systemRegister(m); break;
        case Op::storeSystemMemory: {
            const auto address = rn - 4;
            if (write(address, 4, systemRegister(m))) rn = address;
            break;
        }
        case Op::loadSystem: systemRegister(m) = rn; break;
        case Op::loadSystemMemory: {
            uint32_t value;
            if (read(rn, 4, value, Access::read, privileged())) {
                rn += 4;
                systemRegister(m) = value;
            }
            break;
        }
        case Op::clearMac: state.mach = state.macl = 0; break;
        case Op::clearS: state.sr &= ~srS; break;
        case Op::setS: state.sr |= srS; break;
        case Op::clearT: setT(false); break;
        case Op::setT: setT(true); break;
        case Op::loadTlb: memory.loadTlb(); break;
        case Op::nop: break;
        case Op::prefetch: memory.prefetch(bus, rn, privileged()); break;
        case Op::sleep: enterSleep(); break;

        case Op::bt: case Op::bf:
            if (t() == (op == Op::bt)) {
                state.pc = instructionPc + 4 + signExtend(immediate, 8) * 2;
                if (bus.transfer) memory.clearFetchPair();
            }
            break;
        case Op::btDelay: case Op::bfDelay:
            if (t() == (op == Op::btDelay)) branchDelayed(instructionPc + 4 + signExtend(immediate, 8) * 2);
            break;
        case Op::bsr: state.pr = instructionPc + 4; [[fallthrough]];
        case Op::bra: branchDelayed(instructionPc + 4 + signExtend(instruction, 12) * 2); break;
        case Op::bsrf: state.pr = instructionPc + 4; [[fallthrough]];
        case Op::braf: branchDelayed(instructionPc + 4 + rn); break;
        case Op::jsr: state.pr = instructionPc + 4; [[fallthrough]];
        case Op::jmp: branchDelayed(rn); break;
        case Op::rts: branchDelayed(state.pr); break;
        case Op::rte:
            // The slot is fetched before RTE restores SR and executed after it.
            branchDelayed(state.spc);
            setStatus(state.ssr);
            break;
        case Op::trapa:
            memory.setTrap(immediate * 4);
            if (state.sr & srBL) {
                fault(trapEvent, generalVector);
            } else {
                lastEventCode = trapEvent;
                memory.setExceptionEvent(trapEvent);
                enterException(state.pc, generalVector);
            }
            break;
        case Op::illegal: break;
    }
}

}  // namespace Sh3
