#include "hplx_machine.h"

#include <cassert>
#include <cstdio>

namespace {

constexpr uint32_t resetVector = 0xa0000000;
constexpr uint32_t dramAddress = 0x0c4f8200;
constexpr uint32_t kernelData = 0xcedb3601;
constexpr uint32_t exceptionEvent = 0xffffffd4;

std::vector<uint8_t> testRom() {
    // MOV.L R0,@R1 followed by NOP.
    return {0x02, 0x21, 0x09, 0x00};
}

void writeRam(HpLx::Machine& machine, uint32_t value) {
    auto regs = machine.soc().cpu().registers();
    regs.pc = resetVector;
    regs.r[0] = value;
    regs.r[1] = dramAddress | 0xa0000000;
    machine.soc().cpu().setRegisters(regs);
    assert(machine.step() == Sh7707::Soc::Step::retired);
}

void expectRam(HpLx::Machine& machine, uint32_t expected) {
    uint32_t value{};
    assert(machine.readPhysical(dramAddress, 4, value) && value == expected);
    assert(machine.readPhysical(dramAddress + HpLx::Machine::ramBytes, 4, value) && value == expected);
}

void expectReset(HpLx::Machine& machine, bool warm) {
    auto& cpu = machine.soc().cpu();
    uint32_t event{};
    assert(cpu.registers().pc == resetVector);
    assert(cpu.mmu().readInternal(exceptionEvent, 4, event) && event == (warm ? 0x20 : 0));
}

void sessionsAndResets() {
    HpLx::Machine source(HpLx::Board::spitfire, testRom());
    writeRam(source, kernelData);
    const auto sourceTicks = source.ticks();

    std::string why;
    std::vector<uint8_t> state;
    assert(source.saveState(state, why));
    assert(source.soc().cpu().registers().pc == resetVector + 2);
    assert(source.ticks() == sourceTicks);

    HpLx::Machine fresh(HpLx::Board::spitfire, testRom());
    expectRam(fresh, 0);
    assert(fresh.loadState(state.data(), state.size(), why));
    expectReset(fresh, true);
    expectRam(fresh, kernelData);

    source.softReset();
    expectReset(source, true);
    expectRam(source, kernelData);
    assert(source.ticks() == sourceTicks);
    source.hardReset();
    expectReset(source, false);
    expectRam(source, 0);
    assert(source.ticks() == sourceTicks);

    writeRam(fresh, ~kernelData);
    const auto beforePc = fresh.soc().cpu().registers().pc;
    const auto beforeTicks = fresh.ticks();
    assert(!fresh.loadState(state.data(), state.size() - 1, why));
    assert(!fresh.loadState(nullptr, state.size(), why));
    auto damaged = state;
    damaged[damaged.size() / 2] ^= 1;
    assert(!fresh.loadState(damaged.data(), damaged.size(), why));
    expectRam(fresh, ~kernelData);
    assert(fresh.soc().cpu().registers().pc == beforePc && fresh.ticks() == beforeTicks);
    assert(fresh.loadState(state.data(), state.size(), why));
    expectRam(fresh, kernelData);
    expectReset(fresh, true);
    assert(fresh.ticks() == beforeTicks);

    HpLx::Machine luke(HpLx::Board::luke, testRom());
    assert(!luke.loadState(state.data(), state.size(), why));
    expectRam(luke, 0);
    expectReset(luke, false);

    auto otherRom = testRom();
    otherRom.back() ^= 1;
    HpLx::Machine other(HpLx::Board::spitfire, std::move(otherRom));
    assert(!other.loadState(state.data(), state.size(), why));
    expectRam(other, 0);
    expectReset(other, false);
}

void originalClock(HpLx::Board board, uint16_t frqcr, unsigned slowTicks, unsigned fastTicks,
                   uint32_t busHz, uint32_t peripheralHz) {
    // MOV.W R0,@R1 followed by NOP, both fetched uncached from 16-bit flash.
    HpLx::Machine machine(board, {0x01, 0x21, 0x09, 0x00});
    const auto writeCpg = [&](uint32_t address, uint16_t value) {
        auto regs = machine.soc().cpu().registers();
        regs.pc = resetVector;
        regs.r[0] = value;
        regs.r[1] = address;
        machine.soc().cpu().setRegisters(regs);
        assert(machine.step() == Sh7707::Soc::Step::retired);
    };
    writeCpg(0xffffff86, 0xa587);
    assert(machine.ticks() == slowTicks);
    writeCpg(0xffffff80, frqcr);
    assert(machine.ticks() == 2 * slowTicks);
    const auto clocks = machine.soc().clocks();
    assert(clocks.cpu == machine.clockHz() && clocks.bus == busHz && clocks.peripheral == peripheralHz);
    auto& cpu = machine.soc().cpu();
    cpu.setRegisters(cpu.registers());
    assert(machine.step() == Sh7707::Soc::Step::retired);
    assert(machine.ticks() == 2 * slowTicks + fastTicks);
}

void wizardInputs() {
    constexpr uint32_t pbControl = 0x04000102;
    constexpr uint32_t pbData = 0x04000122;
    constexpr uint32_t phData = 0x0400012e;
    constexpr uint32_t pkControl = 0x04000112;
    constexpr uint32_t pkData = 0x04000132;
    constexpr uint32_t adcStatus = 0x04000090;

    HpLx::Machine machine(HpLx::Board::spitfire, testRom());
    auto& io = machine.soc().io();
    uint32_t value{};
    assert(io.write(pbControl, 2, (1u << 10) | (2u << 4)));
    machine.setEnter(true);
    assert(io.read(pbData, 1, value) && !(value & 4));
    assert(io.write(pbData, 1, 1u << 5));
    assert(io.read(pbData, 1, value) && (value & 4));
    assert(io.write(pbData, 1, 0));
    machine.setEnter(false);
    assert(io.read(pbData, 1, value) && (value & 4));

    const auto sample = [&](unsigned channel) {
        uint32_t high{}, low{};
        assert(io.write(adcStatus, 1, 0x20 | channel));
        io.advance(266);
        assert(io.read(0x04000080 + channel * 4, 1, high));
        assert(io.read(0x04000082 + channel * 4, 1, low));
        return (high << 2) | (low >> 6);
    };
    machine.setPen(true, HpLx::Machine::screenWidth / 2, HpLx::Machine::screenHeight / 4);
    assert(sample(0) == 1023 && sample(1) == 0);
    assert(io.write(0x0400010e, 2, 1u << 14));
    assert(io.write(phData, 1, 1u << 7));
    assert(io.write(pkControl, 2, (1u << 4) | 1u));
    assert(io.write(pkData, 1, 1u << 2));
    assert(sample(0) == 512 && sample(1) == 0);
    assert(io.write(pkData, 1, 1));
    assert(sample(0) == 0 && sample(1) == 288);
    machine.setPen(false);
    assert(sample(1) == 0 && sample(2) == 0x3a0);
}

}  // namespace

int main() {
    sessionsAndResets();
    wizardInputs();
    originalClock(HpLx::Board::spitfire, 0x0012, 50, 25, 30'000'000, 15'000'000);
    originalClock(HpLx::Board::luke, 0x00e0, 100, 49, 11'000'000, 11'000'000);
    std::puts("HP LX sessions, resets and wizard inputs passed");
}
