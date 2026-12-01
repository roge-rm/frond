#include "sh3_cpu.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <initializer_list>

void testBusCost();

namespace {

constexpr uint32_t pc = 0x80000000;
constexpr uint32_t privileged = 0x40000000;

struct Fixture {
    std::array<uint8_t, 512> bytes{};
    unsigned transfers{};
    Sh3::Cpu cpu;

    explicit Fixture(std::initializer_list<uint16_t> program, bool timing = true, bool busTiming = false)
        : cpu({this, &Fixture::read, nullptr, busTiming ? &Fixture::transfer : nullptr}, timing) {
        unsigned address = 0;
        for (auto opcode : program) {
            write(address, 2, opcode);
            address += 2;
        }
        auto state = cpu.registers();
        state.pc = pc;
        state.sr = privileged;
        state.r[1] = pc + 0x100;
        state.r[3] = pc + 0x108;
        cpu.setRegisters(state);
        write(0x100, 4, pc + 0x104);
        write(0x104, 4, 2);
        write(0x108, 4, 3);
    }

    void write(uint32_t address, unsigned size, uint32_t value) {
        for (unsigned i = 0; i < size; ++i) bytes[address + i] = value >> (8 * i);
    }

    static bool read(void* context, uint32_t address, unsigned size, uint32_t& value) {
        const auto& bytes = static_cast<Fixture*>(context)->bytes;
        if (uint64_t(address) + size > bytes.size()) return false;
        value = 0;
        for (unsigned i = 0; i < size; ++i) value |= uint32_t(bytes[address + i]) << (8 * i);
        return true;
    }

    static void transfer(void* context, uint32_t, unsigned, bool) {
        ++static_cast<Fixture*>(context)->transfers;
    }

    void step(unsigned expected, Sh3::StepResult result = Sh3::StepResult::retired) {
        assert(cpu.step() == result);
        assert(cpu.pipelineCycles() == expected);
    }
};

void loadUse() {
    // MOV.L @R1,R2; ADD R2,R3; MOV.L @R1,R2; MOV #0,R2; ADD R2,R3.
    Fixture adjacent{0x6212, 0x332c, 0x6212, 0xe200, 0x332c};
    for (unsigned cycles : {1, 2, 1, 1, 1}) adjacent.step(cycles);

    // The next instruction after a NOP can already use the loaded register.
    Fixture independent{0x6212, 0x0009, 0x332c};
    for (unsigned i = 0; i < 3; ++i) independent.step(1);

    // LDS.L @R1+,PR; RTS; NOP.
    Fixture pr{0x4126, 0x000b, 0x0009};
    pr.step(1);
    pr.step(3);
    pr.step(1);
    assert(pr.cpu.registers().pc == pc + 0x104);

    // LDC.L @R1+,GBR; MOV.L @(0,GBR),R0.
    Fixture gbr{0x4117, 0xc600};
    gbr.step(1);
    gbr.step(2);
    assert(gbr.cpu.registers().r[0] == 2);

    Fixture disabled({0x6212, 0x332c, 0x000b, 0x0009}, false);
    for (unsigned i = 0; i < 4; ++i) disabled.step(1);
}

void statusUse() {
    // SETT; STC SR,R1; CLRT; NOP; STC SR,R2; SETT; TRAPA #5.
    Fixture f{0x0018, 0x0102, 0x0008, 0x0009, 0x0202, 0x0018, 0xc305};
    for (unsigned cycles : {1, 3, 1, 1, 2, 1}) f.step(cycles);
    assert(f.cpu.registers().r[1] == (privileged | 1));
    assert(f.cpu.registers().r[2] == privileged);
    f.step(8, Sh3::StepResult::exception);
    assert(f.cpu.lastEvent() == 0x160);
}

void multiplyUse() {
    // MULU.W R1,R2; MULS.W R1,R2; STS MACL,R4; ADD R4,R5.
    Fixture word{0x221e, 0x221f, 0x041a, 0x354c};
    for (unsigned cycles : {1, 3, 4, 2}) word.step(cycles);

    // DMULU.L R1,R2; DMULS.L R1,R2; NOP; STS MACH,R4.
    Fixture longProduct{0x3215, 0x321d, 0x0009, 0x040a};
    for (unsigned cycles : {2, 5, 1, 4}) longProduct.step(cycles);

    // MAC.L @R1+,@R3+; MAC.L @R1+,@R3+; CLRMAC.
    Fixture mac{0x031f, 0x031f, 0x0028};
    for (unsigned cycles : {2, 5, 4}) mac.step(cycles);

    // MAC's late Rm read bypasses a load, its Rn read still stalls.
    Fixture lateOperand{0x6212, 0x032f};
    lateOperand.step(1);
    lateOperand.step(2);
    Fixture earlyOperand{0x6212, 0x023f};
    earlyOperand.step(1);
    earlyOperand.step(3);
}

void branchesAndExceptions() {
    // BT branches to the next instruction. BF falls through.
    Fixture conditional{0x0018, 0x89ff, 0x8b01};
    conditional.step(1);
    conditional.step(3);
    assert(conditional.cpu.registers().pc == pc + 4);
    conditional.step(1);

    // BF/S; load in the slot; consumer at the branch target.
    Fixture delayed{0x8f01, 0x6212, 0x0009, 0x332c};
    delayed.step(2);
    assert(delayed.cpu.inDelaySlot());
    delayed.step(1);
    assert(delayed.cpu.registers().pc == pc + 6);
    delayed.step(2);

    Fixture untaken{0x8d01, 0x0009};
    untaken.step(1);
    assert(!untaken.cpu.inDelaySlot());
    untaken.step(1);

    Fixture slotIllegal{0xa001, 0x8900};
    slotIllegal.step(2);
    slotIllegal.step(6, Sh3::StepResult::exception);
    assert(slotIllegal.cpu.lastEvent() == 0x1a0);
    assert(slotIllegal.cpu.registers().spc == pc);

    Fixture ret{0x002b, 0x0009};
    auto regs = ret.cpu.registers();
    regs.ssr = privileged;
    regs.spc = pc + 4;
    ret.cpu.setRegisters(regs);
    ret.step(4);
    ret.step(1);
    assert(ret.cpu.registers().pc == pc + 4);

    Fixture sleeping{0x001b};
    sleeping.step(4);
    sleeping.step(1, Sh3::StepResult::sleeping);
    sleeping.cpu.setInterrupt(0x400, 5);
    sleeping.step(6, Sh3::StepResult::exception);
    assert(!sleeping.cpu.sleeping());
    assert(sleeping.cpu.lastEvent() == 0x400);
}

void branchFetch() {
    // BT -1 reaches PC+2 in both cases, only the taken branch discards the fetched word.
    Fixture untaken({0x89ff, 0x0009}, true, true);
    untaken.step(1);
    untaken.step(1);
    assert(untaken.transfers == 1);

    Fixture taken({0x89ff, 0x0009}, true, true);
    auto state = taken.cpu.registers();
    state.sr |= 1;
    taken.cpu.setRegisters(state);
    taken.step(3);
    taken.step(1);
    assert(taken.transfers == 2);

    Fixture delayed({0x0009, 0xa000, 0x0009, 0x0009}, true, true);
    delayed.step(1);
    delayed.step(2);
    delayed.step(1);
    assert(delayed.transfers == 2);
    delayed.step(1);
    assert(delayed.transfers == 3);
}

}  // namespace

int main() {
    loadUse();
    statusUse();
    multiplyUse();
    branchesAndExceptions();
    branchFetch();
    testBusCost();
}
