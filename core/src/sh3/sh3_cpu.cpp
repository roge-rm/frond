#include "sh3_cpu.h"

#include "sh3_decode.h"

#include <algorithm>
#include <cstring>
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

// Physical addresses outside area 1 and area 7, which hold the on-chip modules.
constexpr bool offChip(uint32_t address) { return address < 0x1c000000 && (address < 0x04000000 || address >= 0x08000000); }
constexpr bool bankOne(uint32_t sr) { return (sr & (srMD | srRB)) == (srMD | srRB); }

using Dynarmic::SH3::decode;
using Dynarmic::SH3::Op;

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
        case Op::storeControl: case Op::storeGbrRegister: return {noSource, Effect::readControl};
        case Op::storeControlMemory: return {sourceN, Effect::readControlMemory};
        case Op::loadControl: case Op::loadGbrRegister: return {sourceN, Effect::writeControl};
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
            if (t != Dynarmic::SH3::branchesOnT(op)) timing.cycles = 1;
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

void Cpu::forgetBlocks() {
    blocks.reset();
    blockRecent.reset();
    blockSeen.reset();
    blockMissPc = 1;
    lastBlock = nullptr;
    runningBlock = nullptr;
}

CpuState Cpu::checkpoint() {
    forgetBlocks();
    return *this;
}

void Cpu::restore(const CpuState& saved) {
    static_cast<CpuState&>(*this) = saved;
    forgetBlocks();
}

void Cpu::debugRegisters(const Registers& registers) {
    if (registers.pc != state.pc) {
        delay = {};
        memory.clearFetchPair();
    }
    const auto sr = state.sr;
    state = registers;
    state.sr = sr;
    state.ssr &= srMask;
    setStatus(registers.sr);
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

bool Cpu::interruptReady() const {
    if (!interrupt.event || delay.active) return false;
    const bool nmi = interrupt.event == nmiEvent;
    if ((state.sr & srBL) && !powerDown && !(nmi && interrupt.ignoreBlock)) return false;
    return nmi || interrupt.priority > ((state.sr >> 4) & 0xf);
}

bool Cpu::acceptInterrupt() {
    if (!interruptReady()) return false;
    lastEventCode = interrupt.event;
    memory.setInterruptEvent(interrupt.event, interrupt.event2);
    enterException(state.pc, interruptVector);
    return true;
}

void Cpu::branchDelayed(uint32_t target) { delay = {instructionPc, target, true, privileged()}; }

uint32_t Cpu::literalBase() const { return delay.active ? delay.target + 2 : instructionPc + 4; }

template <Access access>
bool Cpu::read(uint32_t address, unsigned size, uint32_t& value, bool inPrivilegedMode) {
    if constexpr (access == Access::read) {
        // translate() and accountBusAccess() have nothing to do for a quiet MRU read.
        if (quietAccess.valid && quietAccess.address == address && quietAccess.size == size &&
            quietAccess.access == Access::read) {
            quietAccess.valid = false;
            return bus.readMap->read(quietAccess.physical, size, value);
        }
    }
    if (!(address & (size - 1))) {
        if constexpr (access == Access::fetch) {
            uint32_t physical;
            if (bus.readMap && bus.fault && !*bus.fault &&
                memory.directFetchHit(address, inPrivilegedMode, physical) &&
                bus.readMap->read(physical, 2, value)) {
                if (bus.transfer) memory.clearFetchPair();
                return true;
            }
        }
        const auto result = memory.translate(address, access, inPrivilegedMode);
        if (result.event) {
            fault(result.event, result.vector);
            return false;
        }
        if (result.internal && memory.readInternal(result.address, size, value)) return true;
        memory.accountBusAccess(bus, address, result, size, access);
        if (bus.readMap && bus.fault && !*bus.fault && offChip(result.address) &&
            bus.readMap->read(result.address, size, value))
            return true;
        if (bus.read && bus.read(bus.context, result.address, size, value)) return true;
    }
    memory.addressError(address);
    fault(readAddressError, generalVector);
    return false;
}

bool Cpu::write(uint32_t address, unsigned size, uint32_t value) {
    if (size < 4) value &= (1u << (size * 8)) - 1;
    if (quietAccess.valid && quietAccess.address == address && quietAccess.size == size &&
        quietAccess.access == Access::write) {
        quietAccess.valid = false;
        if (memory.storeMru(address, quietAccess.physical) &&
            bus.readMap->write(quietAccess.physical, size, value))
            return true;
    }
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
        if (bus.readMap && bus.fault && !*bus.fault && offChip(result.address) &&
            bus.readMap->write(result.address, size, value))
            return true;
        if (bus.write && bus.write(bus.context, result.address, size, value)) return true;
    }
    memory.addressError(address);
    fault(writeAddressError, generalVector);
    return false;
}

void Cpu::load(uint32_t address, unsigned size, uint32_t& value) {
    uint32_t raw;
    if (read<Access::read>(address, size, raw, privileged()))
        value = size < 4 ? signExtend(raw, size * 8) : raw;
}

StepResult Cpu::step(bool fast, RunBudget budget) {
    lastEventCode = 0;
    fastCycles = retired = shortRetired = interpretedRetired = 0;
    fastExecuted = false;
    if (acceptInterrupt()) {
        if (modelPipeline) pipeline.exception();
        return StepResult::exception;
    }
    if (powerDown) {
        if (modelPipeline) pipeline.idle();
        return StepResult::sleeping;
    }
    if (!delay.active) {
        if (budget.loop == RomLoop::delay && skipDelayLoop(budget)) return StepResult::retired;
        if (budget.loop == RomLoop::fill && skipFillLoop(budget)) return StepResult::retired;
    }

    // Fast blocks and quiet instructions make no bus transfer, device access or
    // interrupt change, so they share this step's clock boundary until the next
    // device event. The device clocks advance once, after the step.
    const bool chain = modelPipeline && budget.chain && budget.available && bus.readMap && bus.fault;
    unsigned available = 0;
    for (;;) {
        uint32_t word = UINT32_MAX;
        if (!delay.active) {
            if (retired && interruptReady()) return StepResult::retired;
            if (fast && runFast(budget, available, word)) {
                do {
                    word = UINT32_MAX;
                } while (budget.chain && available > 1 && state.pc != blockMissPc && runFast(budget, available, word));
                if (!chain || !available) return StepResult::retired;
            }
        }

        instructionPc = state.pc;
        const bool wasSlot = delay.active;
        const bool fetchPrivileged = wasSlot ? delay.fetchPrivileged : privileged();
        bool quiet = false;
        Pipeline issued;
        quietAccess.valid = false;
        if (chain && !*bus.fault) {
            uint32_t physical, next = word;
            // An MRU hit makes read<fetch> only clear the fetch pair, so the word is used as is.
            const bool direct = next == UINT32_MAX && !(instructionPc & 1) &&
                                memory.directFetchHit(instructionPc, fetchPrivileged, physical) &&
                                bus.readMap->read(physical, 2, next);
            bool mru = direct;
            if (next != UINT32_MAX ||
                (memory.quietHit(instructionPc, 2, Access::fetch, fetchPrivileged, physical) &&
                 bus.readMap->read(physical, 2, next) && ((mru = memory.mruLine(instructionPc, physical)), true))) {
                if (quietInstruction(uint16_t(next), issued)) {
                    if (!available) available = budget.available(budget.context);
                    quiet = issued.cycles() <= available;
                    if (quiet && mru) word = next;
                }
            }
        }
        if (!quiet && retired) return StepResult::retired;

        // A fetch through read() can reorder the data access's set.
        if (word == UINT32_MAX) quietAccess.valid = false;
        if (word != UINT32_MAX) {
            // The Fast preflight already read this word from the MRU cache line.
            memory.clearFetchPair();
        } else if (!read<Access::fetch>(instructionPc, 2, word, fetchPrivileged)) {
            if (modelPipeline) {
                pipeline.exception();
                // A chained step keeps the cycles of the instructions before it.
                if (fastCycles) fastCycles += pipeline.cycles();
            }
            return StepResult::exception;
        }
        state.pc = instructionPc + 2;
        if (!quiet) quietAccess.valid = false;
        execute(uint16_t(word), quiet ? &issued : nullptr);
        quietAccess.valid = false;
        if (lastEventCode) {
            if (modelPipeline) {
                if (lastEventCode == trapEvent) pipeline.flush();
                else pipeline.exception();
                if (fastCycles) fastCycles += pipeline.cycles();
            }
            return StepResult::exception;
        }
        if (wasSlot) {
            state.pc = delay.target;
            delay = {};
            if (bus.transfer) memory.clearFetchPair();
        }
        if (!quiet) {
            lastWord = uint16_t(word);
            retired = 1;
            return StepResult::retired;
        }
        ++retired;
        ++interpretedRetired;
        fastCycles += pipeline.cycles();
        available -= pipeline.cycles();
        if (!available) return StepResult::retired;
    }
}

bool Cpu::illegalInstruction(Op op, unsigned m) const {
    const bool controlLoad = op == Op::loadControl || op == Op::loadControlMemory;
    const bool control = controlLoad || op == Op::storeControl || op == Op::storeControlMemory;
    return op == Op::illegal || (delay.active && (op >= Op::bt || (controlLoad && m == 0))) ||
           (!privileged() && ((control && m != 1) || op == Op::rte || op == Op::sleep || op == Op::loadTlb));
}

bool Cpu::quietData(uint32_t address, unsigned size, Access access) {
    // An exception or MMU register goes through translate() and readInternal() or writeInternal()
    // with no bus cycles, as it does in a step of its own.
    if (address >= 0xe0000000) return privileged() && Mmu::stateRegister(address, size);
    uint32_t physical;
    if (!memory.quietHit(address, size, access, privileged(), physical) ||
        !bus.readMap->contains(physical, size, access == Access::write))
        return false;
    if (memory.mruLine(address, physical)) quietAccess = {address, physical, size, access, true};
    return true;
}

// Leaves out exceptions, sleep, device and uncached accesses and cache misses. SR, TLB and MMU
// register changes are quiet: they don't change device state, and the chain checks interrupts
// against the new SR before the next instruction.
bool Cpu::quietInstruction(uint16_t instruction, Pipeline& issued) {
    const auto op = (*decodeTable[instruction >> 12])[instruction & 0xfff];
    const unsigned n = (instruction >> 8) & 0xf;
    const unsigned m = (instruction >> 4) & 0xf;
    if (illegalInstruction(op, m)) return false;
    const auto& rn = state.r[n];
    const auto& rm = state.r[m];
    const auto r0 = state.r[0];
    const uint32_t immediate = instruction & 0xff, disp4 = instruction & 0xf;
    bool quiet = true;
    switch (op) {
        case Op::sleep: case Op::trapa: case Op::prefetch:
        case Op::tas: case Op::testMemory: case Op::andMemory: case Op::xorMemory: case Op::orMemory:
        case Op::macLong: case Op::macWord:
            return false;
        case Op::loadControlMemory: quiet = quietData(rn, 4, Access::read); break;
        case Op::storeIndexed: quiet = quietData(rn + r0, memSize(instruction), Access::write); break;
        case Op::loadIndexed: quiet = quietData(rm + r0, memSize(instruction), Access::read); break;
        case Op::storeDisplacement: quiet = quietData(rn + disp4 * 4, 4, Access::write); break;
        case Op::loadDisplacement: quiet = quietData(rm + disp4 * 4, 4, Access::read); break;
        case Op::storeIndirect: quiet = quietData(rn, memSize(instruction), Access::write); break;
        case Op::storePredecrement:
            quiet = quietData(rn - memSize(instruction), memSize(instruction), Access::write);
            break;
        case Op::loadIndirect: case Op::loadPostincrement:
            quiet = quietData(rm, memSize(instruction), Access::read);
            break;
        case Op::storeR0Displacement: quiet = quietData(rm + disp4 * memSize(n), memSize(n), Access::write); break;
        case Op::loadR0Displacement: quiet = quietData(rm + disp4 * memSize(n), memSize(n), Access::read); break;
        case Op::storeGbr: quiet = quietData(state.gbr + immediate * memSize(n), memSize(n), Access::write); break;
        case Op::loadGbr: quiet = quietData(state.gbr + immediate * memSize(n), memSize(n), Access::read); break;
        case Op::loadPcWord: quiet = quietData(literalBase() + immediate * 2, 2, Access::read); break;
        case Op::loadPcLong: quiet = quietData((literalBase() & ~3u) + immediate * 4, 4, Access::read); break;
        case Op::storeControlMemory: case Op::storeSystemMemory: quiet = quietData(rn - 4, 4, Access::write); break;
        case Op::loadSystemMemory: quiet = quietData(rn, 4, Access::read); break;
        default: break;
    }
    if (!quiet) return false;
    issued = pipeline;
    issue(issued, op, m, n, t());
    return true;
}

bool Cpu::skipDelayLoop(RunBudget budget) {
    // ADD #1,R1; CMP/GE R4,R1; BF back to the ADD. Leave the exiting iteration to step().
    if (!modelPipeline || !budget.available) return false;
    const auto remaining = signedValue(state.r[4]) - signedValue(state.r[1]) - 1;
    if (remaining < 2) return false;
    uint32_t physical;
    if (!memory.hotLine<Access::fetch>(state.pc, privileged(), physical)) return false;
    Pipeline next = pipeline;
    issue(next, Op::addImmediate, 0, 1, false);
    const unsigned first = next.cycles();
    issue(next, Op::cmpGe, 4, 1, false);
    issue(next, Op::bf, 0, 0, false);
    constexpr unsigned cyclesPerIteration = 5;
    const unsigned available = budget.available(budget.context);
    if (available < 2 * cyclesPerIteration + first - 1) return false;
    const unsigned iterations = unsigned(std::min<int64_t>(remaining, (available - (first - 1)) / cyclesPerIteration));
    state.r[1] += iterations;
    setT(false);
    pipeline = next;
    memory.clearFetchPair();
    retired = iterations * 3;
    fastCycles = iterations * cyclesPerIteration + first - 1;
    return true;
}

bool Cpu::skipFillLoop(RunBudget budget) {
    const uint32_t address = state.r[4], bytes = state.r[6];
    // The board selects this loop only for its immutable, verified ROM body.
    // Restrict each batch to one write-back DRAM line without a bus transaction.
    if (!modelPipeline || !budget.available || !bus.fillWords || (address & 3) || (bytes & 3) ||
        !bytes || !memory.isDirectWriteBackHit(address, state.pc))
        return false;
    uint32_t physical;
    if (!memory.hotLine<Access::fetch>(state.pc, privileged(), physical)) return false;

    Pipeline next = pipeline;
    issue(next, Op::test, 6, 6, false);
    const unsigned stall = next.cycles() - 1;
    constexpr unsigned cyclesPerIteration = 9;
    const unsigned available = budget.available(budget.context);
    if (available < cyclesPerIteration + stall) return false;
    const unsigned iterations = std::min({(available - stall) / cyclesPerIteration, bytes / 4,
                                          (16 - (address & 15)) / 4});
    const auto target = memory.translate(address, Access::write, true);
    if (!bus.fillWords(bus.context, target.address, iterations, state.r[8])) return false;
    memory.accountBusAccess(bus, address, target, 4, Access::write);

    issue(next, Op::bt, 0, 0, false);
    issue(next, Op::movRegister, 4, 1, false);
    issue(next, Op::addImmediate, 0, 4, false);
    issue(next, Op::storeIndirect, 8, 1, false);
    issue(next, Op::addImmediate, 0, 6, false);
    issue(next, Op::bra, 0, 0, false);
    issue(next, Op::nop, 0, 0, false);
    pipeline = next;
    state.r[4] += iterations * 4;
    state.r[1] = state.r[4] - 4;
    state.r[6] -= iterations * 4;
    setT(false);
    memory.clearFetchPair();
    retired = iterations * 8;
    fastCycles = iterations * cyclesPerIteration + stall;
    return true;
}

bool Cpu::blockEligible(Op op, unsigned m, bool slot) const {
    if (illegalInstruction(op, m) || (slot && (op >= Op::bt || Dynarmic::SH3::isPcRelative(op)))) return false;
    switch (op) {
        // Exceptions, SR and TLB changes, sleep, bus side effects and double accesses stay with step().
        case Op::sleep: case Op::rte: case Op::trapa: case Op::loadTlb: case Op::prefetch:
        case Op::tas: case Op::testMemory: case Op::andMemory: case Op::xorMemory: case Op::orMemory:
        case Op::macLong: case Op::macWord:
            return false;
        case Op::loadControl: case Op::loadControlMemory: return m != 0;
        default: return true;
    }
}

// Each op checks its data access first and leaves the state untouched when it can't run quietly.
// A quiet access is a cache hit; one outside the most recently used way reorders its set as
// accountBusAccess would, and the next fetch is checked again.
template <Op op>
bool Cpu::runBlockOp(Cpu& cpu, const BlockOp& block, uint16_t word) {
    const unsigned n = (word >> 8) & 15, m = (word >> 4) & 15;
    auto& r = cpu.state.r;
    uint32_t address{};
    unsigned size{};
    Access access = Access::read;
    switch (op) {
        case Op::storeIndexed: address = r[n] + r[0]; size = memSize(word); access = Access::write; break;
        case Op::storeDisplacement: address = r[n] + (word & 15) * 4; size = 4; access = Access::write; break;
        case Op::storeIndirect: address = r[n]; size = memSize(word); access = Access::write; break;
        case Op::storePredecrement: size = memSize(word); address = r[n] - size; access = Access::write; break;
        case Op::storeR0Displacement:
            size = memSize(n); address = r[m] + (word & 15) * size; access = Access::write;
            break;
        case Op::storeGbr: size = memSize(n); address = cpu.state.gbr + (word & 255) * size; access = Access::write; break;
        case Op::storeControlMemory: case Op::storeSystemMemory:
            address = r[n] - 4; size = 4; access = Access::write;
            break;
        case Op::loadIndexed: address = r[m] + r[0]; size = memSize(word); break;
        case Op::loadDisplacement: address = r[m] + (word & 15) * 4; size = 4; break;
        case Op::loadIndirect: case Op::loadPostincrement: address = r[m]; size = memSize(word); break;
        case Op::loadR0Displacement: size = memSize(n); address = r[m] + (word & 15) * size; break;
        case Op::loadGbr: size = memSize(n); address = cpu.state.gbr + (word & 255) * size; break;
        case Op::loadPcWord: address = block.value; size = 2; break;
        case Op::loadPcLong: address = block.value; size = 4; break;
        case Op::loadControlMemory: case Op::loadSystemMemory: address = r[n]; size = 4; break;
        default: break;
    }
    if constexpr (Dynarmic::SH3::hasJitDelaySlot(op) || Dynarmic::SH3::isJitConditional(op)) {
        cpu.instructionPc = block.value;
        cpu.blockBranchT = cpu.t();
        cpu.executeDecoded<op>(op, word, 0);
    } else if (size) {
        if (address & (size - 1)) return false;
        uint32_t physical;
        if (access == Access::write) {
            const uint8_t* bytes;
            if (!cpu.memory.template quietLine<Access::write>(address, cpu.privileged(), physical) ||
                !(bytes = cpu.bus.readMap->writableAt(physical, size)))
                return false;
            const unsigned hit = cpu.memory.touchHit(address, physical, true);
            if (!hit) return false;
            cpu.blockReordered |= hit > 1;
            cpu.quietAccess = {address, physical, size, access, true};
            cpu.executeDecoded<op>(op, word, 0);
            // A store into one of the block's code lines (through any alias) ends the block after it,
            // so later ops are decoded again from the new bytes.
            const auto* line = bytes - (physical & 15);
            const auto& running = *cpu.runningBlock;
            for (unsigned i = 0; i < running.lineCount; ++i) {
                if (running.lineBytes[i] == line) cpu.blockCodeStore = cpu.blockReordered = true;
            }
        } else {
            uint32_t value;
            if (!cpu.memory.template quietLine<Access::read>(address, cpu.privileged(), physical) ||
                !cpu.bus.readMap->read(physical, size, value))
                return false;
            const unsigned hit = cpu.memory.touchHit(address, physical, false);
            if (!hit) return false;
            cpu.blockReordered |= hit > 1;
            if constexpr (op == Op::loadControlMemory || op == Op::loadSystemMemory) {
                cpu.quietAccess = {address, physical, size, access, true};
                cpu.executeDecoded<op>(op, word, 0);
            } else {
                cpu.executeDecoded<op>(op, word, size < 4 ? signExtend(value, size * 8) : value);
            }
        }
    } else {
        cpu.executeDecoded<op>(op, word, block.value);
    }
    return true;
}

template <std::size_t... index>
constexpr auto Cpu::blockOpTable(std::index_sequence<index...>) {
    return std::array<bool (*)(Cpu&, const BlockOp&, uint16_t), sizeof...(index)>{&Cpu::runBlockOp<Op(index)>...};
}

bool Cpu::buildBlock(Block& block, uint32_t pc, uint32_t physical, const uint8_t* lineBytes) {
    constexpr unsigned wordsPerLine = Bus::CodeLine{}.size();
    const bool inPrivilegedMode = privileged();
    // Only the header is reset: ops and lines past count are never read.
    block.rejected = block.alternateOnT = false;
    block.count = 0;
    block.alternateCycles = 0;
    block.otherPages = 0;
    block.next = nullptr;
    block.pc = pc;
    block.privileged = inPrivilegedMode;
    block.linePhysical[0] = physical & ~15u;
    block.lineBytes[0] = lineBytes;
    block.lineCount = 1;
    const unsigned offset = (pc / 2) % wordsPerLine;
    const auto fetch = [&](unsigned index, uint16_t& word) {
        const unsigned position = offset + index;
        const unsigned line = position / wordsPerLine;
        if (line >= block.lineCount) {
            uint32_t linePhysical;
            const uint32_t lineVa = (pc & ~15u) + 16 * line;
            if (line >= blockLines || !memory.quietLine<Access::fetch>(lineVa, inPrivilegedMode, linePhysical))
                return false;
            const auto* bytes = bus.readMap->bytesAt(linePhysical & ~15u, 16);
            if (!bytes) return false;
            block.linePhysical[line] = linePhysical & ~15u;
            block.lineBytes[line] = bytes;
            block.lineCount = uint8_t(line + 1);
        }
        const auto* bytes = block.lineBytes[line] + 2 * (position % wordsPerLine);
        word = uint16_t(bytes[0] | (bytes[1] << 8));
        return true;
    };
    const auto decodeWord = [](uint16_t word) { return (*decodeTable[word >> 12])[word & 4095]; };

    unsigned count = 0, sides = 0;
    block.branchIndex = blockLimit;
    while (count < blockLimit) {
        uint16_t word;
        if (!fetch(count, word)) break;
        const auto op = decodeWord(word);
        const unsigned m = (word >> 4) & 15;
        if (!blockEligible(op, m, false)) break;
        const uint32_t address = pc + 2 * count;
        uint32_t value = 0;
        if (op == Op::loadPcWord) value = address + 4 + (word & 255) * 2;
        else if (op == Op::loadPcLong || op == Op::mova) value = ((address + 4) & ~3u) + (word & 255) * 4;

        const bool delayed = Dynarmic::SH3::hasJitDelaySlot(op);
        const bool conditional = Dynarmic::SH3::isJitConditional(op);
        if (conditional && !delayed && sides < blockSideExits && count + 1 < blockLimit) {
            // Decoding goes on past it; timeBlock() makes it a side exit unless it ends the block.
            ++sides;
            block.words[count] = word;
            block.ops[count] = {address, 0, uint8_t(op)};
            ++count;
            continue;
        }
        if (delayed || conditional) {
            uint16_t slotWord = 0;
            auto slotOp = Op::illegal;
            if (delayed) {
                if (count + 1 >= blockLimit || !fetch(count + 1, slotWord)) break;
                slotOp = decodeWord(slotWord);
                if (!blockEligible(slotOp, (slotWord >> 4) & 15, true)) break;
            }
            block.branchIndex = uint8_t(count);
            block.words[count] = word;
            block.ops[count] = {address, 0, uint8_t(op)};
            ++count;
            if (delayed) {
                block.words[count] = slotWord;
                block.ops[count] = {0, 0, uint8_t(slotOp)};
                ++count;
            }
            break;
        }
        block.words[count] = word;
        block.ops[count] = {value, 0, uint8_t(op)};
        ++count;
    }
    if (!count) {
        // Only the first word decided this unless it was a branch with an unusable slot.
        uint16_t word = 0;
        fetch(0, word);
        if (Dynarmic::SH3::hasJitDelaySlot(decodeWord(word)) && blockEligible(decodeWord(word), (word >> 4) & 15, false))
            return false;
        block.rejected = true;
        block.words[0] = word;
        return false;
    }
    if (block.branchIndex == blockLimit) {
        // A BT or BF that ends up last is the block's own branch.
        const auto last = decodeWord(block.words[count - 1]);
        const bool lastBranch = Dynarmic::SH3::isJitConditional(last) && !Dynarmic::SH3::hasJitDelaySlot(last);
        block.branchIndex = uint8_t(lastBranch ? count - 1 : count);
    }
    block.count = uint8_t(count);
    timeBlock(block);
    // Leave out code lines the block doesn't reach.
    block.lineCount = uint8_t((offset + count - 1) / wordsPerLine + 1);
    for (unsigned line = 1; line < block.lineCount; ++line) {
        block.lineStart[line] = uint8_t(line * wordsPerLine - offset);
        if ((((pc & ~15u) + 16 * line) ^ pc) & ~1023u) block.otherPages |= uint8_t(1u << line);
    }
    block.lineStart[block.lineCount] = uint8_t(count);
    return true;
}

// The pipeline cycles of a decoded block from the current pipeline state, through each op and
// both outcomes of a conditional branch, with the same issue() calls step() makes.
void Cpu::timeBlock(Block& block) {
    const auto decodeWord = [](uint16_t word) { return (*decodeTable[word >> 12])[word & 4095]; };
    Pipeline next = pipeline;
    unsigned cycles = 0, worst = 0, sides = 0;
    block.alternateCycles = 0;
    block.alternateOnT = false;
    block.sideMask = 0;
    for (unsigned index = 0; index < block.count; ++index) {
        const uint16_t word = block.words[index];
        const auto op = decodeWord(word);
        const unsigned m = (word >> 4) & 15, n = (word >> 8) & 15;
        const bool delayed = Dynarmic::SH3::hasJitDelaySlot(op);
        const bool conditional = Dynarmic::SH3::isJitConditional(op);
        if (conditional && !delayed && index != block.branchIndex) {
            auto& side = block.sides[sides++];
            side.taken = next;
            issue(side.taken, op, m, n, Dynarmic::SH3::branchesOnT(op));
            side.cycles = uint16_t(cycles + side.taken.cycles());
            side.index = uint8_t(index);
            worst = std::max(worst, unsigned(side.cycles));
            block.sideMask |= 1u << index;
            issue(next, op, m, n, !Dynarmic::SH3::branchesOnT(op));
            cycles += next.cycles();
            block.ops[index].cycles = uint16_t(std::max(cycles, worst));
            continue;
        }
        if (delayed || conditional) {
            const uint16_t slotWord = delayed ? block.words[index + 1] : 0;
            const auto branchCycles = [&](Pipeline& path, bool t) {
                issue(path, op, m, n, t);
                unsigned total = path.cycles();
                if (delayed) {
                    issue(path, decodeWord(slotWord), (slotWord >> 4) & 15, (slotWord >> 8) & 15, false);
                    total += path.cycles();
                }
                return total;
            };
            const bool takenOnT = Dynarmic::SH3::branchesOnT(op);
            if (conditional) {
                auto taken = next;
                block.alternateCycles = uint16_t(cycles + branchCycles(taken, takenOnT));
                block.alternate = taken;
                block.alternateOnT = takenOnT;
            }
            cycles += branchCycles(next, !takenOnT);
            block.ops[index].cycles = uint16_t(cycles);
            if (delayed) block.ops[index + 1].cycles = uint16_t(cycles);
            break;
        }
        issue(next, op, m, n, false);
        cycles += next.cycles();
        block.ops[index].cycles = uint16_t(std::max(cycles, worst));
    }
    block.cycles = uint16_t(cycles);
    block.worstCycles = uint16_t(std::max({cycles, unsigned(block.alternateCycles), worst}));
    block.input = pipeline;
    block.end = next;
}

// The fetch of an op in this code line: a cache hit that moves the line to the front, as read<fetch> does.
// A line in the first line's 1 KB page has its translation; MMU pages are 1 KB or 4 KB.
[[gnu::always_inline]] inline unsigned Cpu::fetchLine(const Block& block, unsigned line, Mmu::TouchUndo& undo) {
    const uint32_t va = (block.pc & ~15u) + 16 * line;
    uint32_t physical = block.linePhysical[line];
    if (block.otherPages & (1u << line)) {
        if (!memory.quietLine<Access::fetch>(va, block.privileged, physical) ||
            (physical & ~15u) != block.linePhysical[line])
            return 0;
    }
    return memory.touchHit(va, physical, false, &undo);
}

namespace {

// The block's code words against the bytes in memory, little-endian like the words.
[[gnu::always_inline]] inline bool sameCode(const uint8_t* bytes, const uint16_t* words, unsigned count) {
    for (; count >= 4; count -= 4, bytes += 8, words += 4) {
        uint64_t memory, block;
        std::memcpy(&memory, bytes, 8);
        std::memcpy(&block, words, 8);
        if (memory != block) return false;
    }
    for (; count; --count, bytes += 2, ++words) {
        uint16_t memory;
        std::memcpy(&memory, bytes, 2);
        if (memory != *words) return false;
    }
    return true;
}

}  // namespace

bool Cpu::runFast(RunBudget budget, unsigned& available, uint32_t& fetchedWord) {
    static constexpr auto table = blockOpTable(std::make_index_sequence<unsigned(Op::trapa) + 1>{});
    static_assert(table.size() <= 256);
    if (delay.active) return false;
    if (!modelPipeline || !budget.available || !bus.readMap || !bus.fault || *bus.fault) return false;
    const auto pc = state.pc;
    if (pc == blockMissPc) {
        // Its first op just failed here and nothing that decides it has run since.
        blockMissPc = 1;
        return false;
    }
    blockMissPc = 1;
    const bool inPrivilegedMode = privileged();
    uint32_t physical;
    if (!memory.quietLine<Access::fetch>(pc, inPrivilegedMode, physical)) return false;
    constexpr unsigned wordsPerLine = Bus::CodeLine{}.size();
    const unsigned offset = (pc / 2) % wordsPerLine;

    if (!blocks) {
        blocks = std::make_unique<Block[]>(2 * blockSets);
        blockRecent = std::make_unique<uint8_t[]>(blockSets);
        blockSeen = std::make_unique<uint32_t[]>(blockSets);
    }
    const unsigned set = ((pc >> 1) ^ (pc >> 13)) % blockSets;
    const auto matches = [&](const Block& block) __attribute__((always_inline)) {
        return block.pc == pc && block.privileged == inPrivilegedMode && block.linePhysical[0] == (physical & ~15u) &&
               (block.count || block.rejected);
    };
    unsigned way = blockRecent[set];
    if (!matches(blocks[2 * set + way])) way ^= 1;
    auto* block = &blocks[2 * set + way];
    const uint8_t* lineBytes;
    if (matches(*block)) {
        blockRecent[set] = uint8_t(way);
        lineBytes = block->lineBytes[0];
    } else {
        // Code that runs once stays with step(): a block is made when its start misses twice in a row.
        if (blockSeen[set] != pc) {
            blockSeen[set] = pc;
            return false;
        }
        way = blockRecent[set] ^ 1;
        blockRecent[set] = uint8_t(way);
        block = &blocks[2 * set + way];
        lineBytes = bus.readMap->bytesAt(physical & ~15u, 16);
        if (!lineBytes) return false;
        if (!buildBlock(*block, pc, physical, lineBytes)) return false;
    }
    if (block->rejected) {
        if (block->words[0] == uint16_t(lineBytes[2 * offset] | (lineBytes[2 * offset + 1] << 8))) return false;
        if (!buildBlock(*block, pc, physical, lineBytes) || block->rejected) return false;
    }

    // Recheck the code, including RAM changed through an alias or DMA.
    for (unsigned line = 0; line < block->lineCount; ++line) {
        const unsigned firstIndex = block->lineStart[line], lastIndex = block->lineStart[line + 1];
        const unsigned start = line ? 0 : 2 * offset;
        if (!sameCode(block->lineBytes[line] + start, &block->words[firstIndex], lastIndex - firstIndex)) {
            if (!buildBlock(*block, pc, physical, lineBytes) || block->rejected) return false;
            line = ~0u;
        }
    }
    // Entered after another pipeline state: work the cycles out again from this one.
    if (!block->input.sameDependencies(pipeline)) timeBlock(*block);

    if (!available) available = budget.available(budget.context);
    if (available < 2) return false;
    const unsigned count = block->count;
    unsigned limit = count;
    if (available < block->worstCycles) {
        // Run the straight-line part that fits, up to the branch.
        limit = block->branchIndex;
        while (limit && block->ops[limit - 1].cycles > available) --limit;
        if (!limit) return false;
    }
    // Start loading the block that followed this one last time while this one runs.
    if (const auto* next = reinterpret_cast<const char*>(block->next)) {
        __builtin_prefetch(next);
        __builtin_prefetch(next + 64);
        __builtin_prefetch(next + 128);
    }
    if (lastBlock) lastBlock->next = block;
    lastBlock = block;

    state.pc = pc + 2 * count;
    unsigned index = 0, line = 0;
    blockReordered = blockCodeStore = false;
    runningBlock = block;
    // The fetch of the first op, translated above. A fetch that reordered its set is taken back
    // when its op can't run, as step() won't fetch that op before an interrupt or device step.
    Mmu::TouchUndo undo;
    const unsigned firstHit = memory.touchHit(pc, physical, false, &undo);
    bool opFailed = false;  // The op at index can't run quietly now
    unsigned sideTaken = blockLimit;
    if (firstHit) {
        unsigned touched = firstHit > 1 ? 0 : ~0u;
        for (; index < limit; ++index) {
            if (index == block->lineStart[line + 1] || blockReordered) {
                if (blockCodeStore) break;
                if (index == block->lineStart[line + 1]) ++line;
                const unsigned hit = fetchLine(*block, line, undo);
                if (!hit) {
                    opFailed = true;
                    break;
                }
                if (hit > 1) touched = index;
                blockReordered = false;
            }
            const auto& op = block->ops[index];
            if (!table[op.run](*this, op, block->words[index])) {
                if (touched == index) memory.undoTouch(undo);
                opFailed = true;
                break;
            }
            if ((block->sideMask >> index) & 1) {
                // A taken side exit has set the PC to its target.
                if (blockBranchT == Dynarmic::SH3::branchesOnT(Op(op.run))) {
                    sideTaken = index++;
                    break;
                }
            }
        }
    }
    quietAccess.valid = false;

    unsigned cycles;
    if (sideTaken != blockLimit) {
        const auto* side = &block->sides[0];
        while (side->index != sideTaken) ++side;
        cycles = side->cycles;
        pipeline = side->taken;
    } else if (index == count) {
        if (delay.active) {
            state.pc = delay.target;
            delay = {};
        }
        const bool alternate = block->alternateCycles && blockBranchT == block->alternateOnT;
        cycles = alternate ? block->alternateCycles : block->cycles;
        pipeline = alternate ? block->alternate : block->end;
    } else {
        if (!index) {
            state.pc = pc;
            blockMissPc = pc;
            // An MRU fetch changed nothing, so step() can take the word without fetching it again.
            if (firstHit == 1) fetchedWord = block->words[0];
            return false;
        }
        // Stopped before op index: a delayed branch before it leaves its slot pending for step().
        state.pc = pc + 2 * index;
        // A block starting at the op that failed would fail the same way, so step() takes it next.
        if (opFailed) blockMissPc = state.pc;
        pipeline = block->input;
        cycles = 0;
        for (unsigned i = 0; i < index; ++i) {
            const uint16_t word = block->words[i];
            const auto op = (*decodeTable[word >> 12])[word & 4095];
            // Side exits before index weren't taken; T may have changed since.
            const bool branchT = (block->sideMask >> i) & 1 ? !Dynarmic::SH3::branchesOnT(op) : t();
            issue(pipeline, op, (word >> 4) & 15, (word >> 8) & 15, branchT);
            cycles += pipeline.cycles();
        }
    }
    memory.clearFetchPair();
    available -= cycles;
    retired += index;
    fastExecuted = true;
    fastCycles += cycles;
    return true;
}

Mmu::Peek Cpu::peek(uint32_t address, uint8_t* out, uint32_t size, uint32_t& missing) {
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t physical, value;
        missing = address + i;
        const auto found = memory.peek(missing, privileged(), physical);
        if (found != Mmu::Peek::ok) return found;
        if (!bus.readMap || !offChip(physical) || !bus.readMap->read(physical, 1, value)) return Mmu::Peek::bad;
        out[i] = uint8_t(value);
    }
    return Mmu::Peek::ok;
}

Cpu::Instruction Cpu::lastInstruction() const {
    const auto op = (*decodeTable[lastWord >> 12])[lastWord & 0xfff];
    Instruction result{};
    switch (op) {
        case Op::loadIndexed: case Op::loadDisplacement: case Op::loadIndirect: case Op::loadPostincrement:
        case Op::loadR0Displacement: case Op::loadGbr: case Op::loadPcWord: case Op::loadPcLong:
        case Op::loadControlMemory: case Op::loadSystemMemory: case Op::testMemory:
            result.loads = 1;
            break;
        case Op::macLong: case Op::macWord: result.loads = 2; break;
        case Op::tas: case Op::andMemory: case Op::xorMemory: case Op::orMemory: result.loads = result.stores = 1; break;
        case Op::storeIndexed: case Op::storeDisplacement: case Op::storeIndirect: case Op::storePredecrement:
        case Op::storeR0Displacement: case Op::storeGbr: case Op::storeControlMemory: case Op::storeSystemMemory:
            result.stores = 1;
            break;
        default: break;
    }
    if (pipelineForms[unsigned(op)].effect == Effect::conditional) {
        // A conditional branch never stalls, and its cost depends on the T bit it saw.
        result.issueCycles = pipelineCycles();
    } else {
        Pipeline fresh;
        issue(fresh, op, (lastWord >> 4) & 0xf, (lastWord >> 8) & 0xf, false);
        result.issueCycles = fresh.cycles();
    }
    return result;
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
    if (!read<Access::read>(rn, size, left, privileged()) ||
        !read<Access::read>(rm, size, right, privileged()))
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

void Cpu::execute(uint16_t instruction, const Pipeline* issued) {
    const auto op = (*decodeTable[instruction >> 12])[instruction & 0xfff];
    const unsigned n = (instruction >> 8) & 0xf;
    const unsigned m = (instruction >> 4) & 0xf;
    if (illegalInstruction(op, m)) {
        if (hostCall && instruction == hostCallWord && !delay.active && hostCall(hostCallContext, instruction, state)) {
            if (modelPipeline) pipeline.issue({});
            return;
        }
        illegal();
        return;
    }

    if (issued) pipeline = *issued;
    else if (modelPipeline) issue(pipeline, op, m, n, t());

    executeDecoded<Op::illegal>(op, instruction, 0);
}

template <Op operation>
void Cpu::executeDecoded(Op op, uint16_t instruction, uint32_t literal) {
    constexpr bool shortPlan = operation != Op::illegal;
    if constexpr (shortPlan) op = operation;
    const unsigned n = (instruction >> 8) & 0xf;
    const unsigned m = (instruction >> 4) & 0xf;
    const uint32_t immediate = instruction & 0xff;
    const uint32_t disp4 = instruction & 0xf;
    auto& rn = state.r[n];
    auto& rm = state.r[m];
    auto& r0 = state.r[0];

    switch (op) {
        case Op::storeIndexed: write(rn + r0, memSize(instruction), rm); break;
        case Op::loadIndexed:
            if constexpr (shortPlan) rn = literal;
            else load(rm + r0, memSize(instruction), rn);
            break;
        case Op::storeDisplacement: write(rn + disp4 * 4, 4, rm); break;
        case Op::loadDisplacement:
            if constexpr (shortPlan) rn = literal;
            else load(rm + disp4 * 4, 4, rn);
            break;
        case Op::storeIndirect: write(rn, memSize(instruction), rm); break;
        case Op::storePredecrement: {
            const auto size = memSize(instruction);
            const auto address = rn - size;
            if (write(address, size, rm)) rn = address;
            break;
        }
        case Op::loadIndirect:
            if constexpr (shortPlan) rn = literal;
            else load(rm, memSize(instruction), rn);
            break;
        case Op::loadPostincrement: {
            const auto size = memSize(instruction);
            uint32_t value;
            if constexpr (shortPlan) {
                rn = literal;
                if (n != m) rm += size;
            } else if (read<Access::read>(rm, size, value, privileged())) {
                rn = size < 4 ? signExtend(value, size * 8) : value;
                if (n != m) rm += size;
            }
            break;
        }
        case Op::storeR0Displacement: write(rm + disp4 * memSize(n), memSize(n), r0); break;
        case Op::loadR0Displacement:
            if constexpr (shortPlan) r0 = literal;
            else load(rm + disp4 * memSize(n), memSize(n), r0);
            break;
        case Op::storeGbr: write(state.gbr + immediate * memSize(n), memSize(n), r0); break;
        case Op::loadGbr:
            if constexpr (shortPlan) r0 = literal;
            else load(state.gbr + immediate * memSize(n), memSize(n), r0);
            break;
        case Op::loadPcWord:
            if constexpr (shortPlan) rn = literal;
            else load(literalBase() + immediate * 2, 2, rn);
            break;
        case Op::loadPcLong:
            if constexpr (shortPlan) rn = literal;
            else load((literalBase() & ~3u) + immediate * 4, 4, rn);
            break;
        case Op::mova:
            if constexpr (shortPlan) r0 = literal;
            else r0 = (literalBase() & ~3u) + immediate * 4;
            break;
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
            if (!read<Access::read>(address, 1, value, privileged())) break;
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
            if (read<Access::read>(rn, 1, value, privileged()) && write(rn, 1, value | 0x80))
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
        case Op::storeGbrRegister: rn = state.gbr; break;
        case Op::storeControlMemory: {
            const auto address = rn - 4;
            if (write(address, 4, readControl(m))) rn = address;
            break;
        }
        case Op::loadControl: writeControl(m, rn); break;
        case Op::loadGbrRegister: state.gbr = rn; break;
        case Op::loadControlMemory: {
            uint32_t value;
            if (read<Access::read>(rn, 4, value, privileged())) {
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
            if (read<Access::read>(rn, 4, value, privileged())) {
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
        case Op::prefetch:
            memory.prefetch(bus, rn, privileged());
            if (hostCall) hostCall(hostCallContext, instruction, state);
            break;
        case Op::sleep: enterSleep(); break;

        case Op::bt: case Op::bf:
            if (t() == (op == Op::bt)) {
                state.pc = instructionPc + 4 + signExtend(immediate, 8) * 2;
                if constexpr (!shortPlan) {
                    if (bus.transfer) memory.clearFetchPair();
                }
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
