#include "sh3_debug.h"

#include "sh3_decode.h"
#include "sh3_disasm.h"

namespace Sh3 {
namespace {
constexpr uint32_t bankOneBits = 0x60000000;  // SR.MD and SR.RB
constexpr uint32_t ptehAddress = 0xfffffff0, teaAddress = 0xfffffffc;
constexpr unsigned ssrNumber = 41, spcNumber = 42, bank0Number = 43, bank1Number = 51;
constexpr uint32_t blockBit = 0x10000000;    // SR.BL
constexpr uint32_t ldtlbWord = 0x0038, rteWord = 0x002b;
constexpr uint16_t trapEvent = 0x160, nmiEvent = 0x1c0, firstInterrupt = 0x200;

// GDB's numbers for the SH-3. The gaps are floating point and DSP registers of other SH parts.
template <typename State>
auto registerAt(State& state, unsigned number) -> decltype(&state.pc) {
    if (number < 16) return &state.r[number];
    switch (number) {
        case 16: return &state.pc;
        case 17: return &state.pr;
        case 18: return &state.gbr;
        case 19: return &state.vbr;
        case 20: return &state.mach;
        case 21: return &state.macl;
        case 22: return &state.sr;
        case ssrNumber: return &state.ssr;
        case spcNumber: return &state.spc;
        default: break;
    }
    if (number < bank0Number || number >= bank1Number + 8) return nullptr;
    const unsigned bank = number >= bank1Number, index = (number - bank0Number) & 7;
    const bool active = ((state.sr & bankOneBits) == bankOneBits) == bool(bank);
    return active ? &state.r[index] : &state.bank[index];
}

bool interrupt(uint32_t event) { return event == nmiEvent || event >= firstInterrupt; }

// The bytes an instruction loads and stores, in order. PREF isn't an access and TRAPA makes none.
unsigned dataAccesses(const Registers& state, uint16_t word, uint32_t literalBase, std::array<Debug::MemoryAccess, 2>& out) {
    using Dynarmic::SH3::Op;
    const unsigned n = (word >> 8) & 15, m = (word >> 4) & 15;
    const uint32_t rn = state.r[n], rm = state.r[m], r0 = state.r[0];
    const uint32_t immediate = word & 255, disp4 = word & 15;
    const auto size = uint8_t(1u << (word & 3)), sizeN = uint8_t(1u << (n & 3));
    unsigned count = 0;
    const auto read = [&](uint32_t address, uint8_t bytes) { out[count++] = {address, bytes, false}; };
    const auto write = [&](uint32_t address, uint8_t bytes) { out[count++] = {address, bytes, true}; };
    switch (Dynarmic::SH3::decode(word)) {
        case Op::storeIndexed: write(rn + r0, size); break;
        case Op::loadIndexed: read(rm + r0, size); break;
        case Op::storeDisplacement: write(rn + disp4 * 4, 4); break;
        case Op::loadDisplacement: read(rm + disp4 * 4, 4); break;
        case Op::storeIndirect: write(rn, size); break;
        case Op::storePredecrement: write(rn - size, size); break;
        case Op::loadIndirect: case Op::loadPostincrement: read(rm, size); break;
        case Op::storeR0Displacement: write(rm + disp4 * sizeN, sizeN); break;
        case Op::loadR0Displacement: read(rm + disp4 * sizeN, sizeN); break;
        case Op::storeGbr: write(state.gbr + immediate * sizeN, sizeN); break;
        case Op::loadGbr: read(state.gbr + immediate * sizeN, sizeN); break;
        case Op::loadPcWord: read(literalBase + immediate * 2, 2); break;
        case Op::loadPcLong: read((literalBase & ~3u) + immediate * 4, 4); break;
        case Op::testMemory: read(state.gbr + r0, 1); break;
        case Op::andMemory: case Op::xorMemory: case Op::orMemory:
            read(state.gbr + r0, 1);
            write(state.gbr + r0, 1);
            break;
        case Op::tas: read(rn, 1); write(rn, 1); break;
        case Op::macLong: case Op::macWord: {
            const uint8_t bytes = Dynarmic::SH3::decode(word) == Op::macLong ? 4 : 2;
            read(rn, bytes);
            // With one register for both, the second read follows the first one's increment.
            read(n == m ? rn + bytes : rm, bytes);
            break;
        }
        case Op::storeControlMemory: case Op::storeSystemMemory: write(rn - 4, 4); break;
        case Op::loadControlMemory: case Op::loadSystemMemory: read(rn, 4); break;
        default: break;
    }
    return count;
}
}  // namespace

std::optional<uint32_t> DebugTarget::readRegister(unsigned number) const {
    const auto* value = registerAt(cpu.registers(), number);
    return value ? std::optional(*value) : std::nullopt;
}

bool DebugTarget::writeRegister(unsigned number, uint32_t value) {
    auto state = cpu.registers();
    auto* target = registerAt(state, number);
    if (!target) return false;
    *target = value;
    cpu.debugRegisters(state);
    return true;
}

uint32_t DebugTarget::addressSpace() const {
    uint32_t pteh = 0;
    cpu.mmu().readInternal(ptehAddress, 4, pteh);
    return pteh & 0xff;
}

bool DebugTarget::physical(uint32_t address, uint32_t& result) const {
    return cpu.mmu().peekEntry(address, cpu.registers().sr & 0x40000000, result);
}

size_t DebugTarget::readMemory(uint32_t address, uint8_t* bytes, size_t size) const {
    for (size_t i = 0; i < size; ++i) {
        const auto at = uint32_t(address + i);
        uint32_t word, mapped;
        // The CPU's own registers, TLB and cache arrays read as whole words.
        if (at >= 0xe0000000) {
            if (!cpu.mmu().readInternal(at & ~3u, 4, word)) return i;
            bytes[i] = uint8_t(word >> (at & 3) * 8);
        } else if (!physical(at, mapped) || !readPhysical(mapped, bytes[i])) return i;
    }
    return size;
}

size_t DebugTarget::writeMemory(uint32_t address, const uint8_t* bytes, size_t size) {
    uint32_t mapped;
    for (size_t i = 0; i < size; ++i)
        if (!physical(uint32_t(address + i), mapped) || !writablePhysical(mapped)) return i;
    for (size_t i = 0; i < size; ++i)
        if (physical(uint32_t(address + i), mapped)) writePhysical(mapped, bytes[i]);
    return size;
}

std::string DebugTarget::disassemble(uint32_t opcode, uint32_t pc) const {
    return Sh3::disassemble(uint16_t(opcode), pc);
}

const std::vector<Debug::FaultClass>& DebugTarget::faults() const {
    static const std::vector<Debug::FaultClass> classes{
        {"address", "address error on a load or store", 10},
        {"fetch-address", "address error on an instruction fetch, which Windows CE system calls use", 10},
        {"illegal", "illegal instruction", 4},
        {"tlb-miss", "no valid TLB entry, normal running under Windows CE", 11},
        {"protection", "page protection", 11},
        {"first-write", "first write to a page", 11},
        {"trap", "TRAPA", 5},
        {"unresolved-miss", "TLB miss the refill handler passed on, demand paging included", 11},
    };
    return classes;
}

uint32_t DebugTarget::classify(const Debug::Instruction& in) {
    if (in.passedOn.event) return 128;
    switch (in.event) {
        case 0x0e0: return in.opcode && !(in.pc & 1) ? 1 : 2;
        case 0x100: return 1;
        case 0x180: case 0x1a0: return 4;
        case 0x040: case 0x060: return 8;
        case 0x0a0: case 0x0c0: return 16;
        case 0x080: return 32;
        case trapEvent: return 64;
        default: return 0;
    }
}

Debug::Instruction DebugTarget::before() const {
    Debug::Instruction in;
    const auto& state = cpu.registers();
    in.cycle = cycles();
    in.pc = state.pc;
    in.stack = state.r[15];
    in.status = state.sr;
    in.addressSpace = addressSpace();
    uint8_t word[2];
    const bool userFault = !(state.sr & 0x40000000) && state.pc >= 0x80000000;
    if (!(state.pc & 1) && state.pc < 0xe0000000 && !userFault && readMemory(state.pc, word, 2) == 2) {
        in.opcode = word[0] | word[1] << 8;
        const auto base = cpu.inDelaySlot() ? cpu.delayTarget() + 2 : state.pc + 4;
        in.accessCount = dataAccesses(state, uint16_t(*in.opcode), base, in.accesses);
    }
    return in;
}

void DebugTarget::after(Debug::Instruction& in, bool exception) {
    in.event = exception ? cpu.lastEvent() : 0;
    in.retired = !exception || in.event == trapEvent;
    if (in.event && in.event != trapEvent && !interrupt(in.event)) cpu.mmu().readInternal(teaAddress, 4, in.faultAddress);

    // A refill loads an entry and returns with exceptions still blocked. Unblocking them first means the kernel took
    // the miss on as an exception.
    if (in.event == 0x040 || in.event == 0x060) miss = {in.event, in.pc, in.faultAddress};
    else if (miss.event && in.retired) {
        if (in.opcode == ldtlbWord || in.opcode == rteWord) miss = {};
        else if (!(cpu.registers().sr & blockBit)) {
            in.passedOn = miss;
            miss = {};
        }
    }
}

}  // namespace Sh3
