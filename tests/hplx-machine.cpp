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

void physicalReads() {
    HpLx::Machine machine(HpLx::Board::spitfire, {0x02, 0x21, 0x09, 0x00, 0x66});
    writeRam(machine, kernelData);
    uint32_t value{};
    assert(machine.readPhysical(1, 1, value) && value == 0x21);
    assert(machine.readPhysical(2, 2, value) && value == 0x0009);
    assert(machine.readPhysical(0, 4, value) && value == 0x00092102);
    assert(machine.readPhysical(4, 4, value) && value == 0xffffff66);
    assert(machine.readPhysical(4, 2, value) && value == 0xff66);
    assert(machine.readPhysical(8, 4, value) && value == 0xffffffff);
    assert(machine.readPhysical(dramAddress + HpLx::Machine::ramBytes + 2, 2, value) && value == 0xcedb);
    assert(!machine.readPhysical(1, 2, value));
    assert(!machine.readPhysical(0, 3, value));
    assert(!machine.readPhysical(0x02000000, 1, value));
}

void timedReads() {
    using Step = Sh7707::Soc::Step;
    // MOV.L R0,@R1, MOV.L @R1,R2 and one byte of flash data.
    HpLx::Machine machine(HpLx::Board::spitfire, {0x02, 0x21, 0x12, 0x62, 0x66});
    auto& cpu = machine.soc().cpu();
    const auto read = [&](uint32_t address) {
        auto regs = cpu.registers();
        regs.pc = resetVector + 2;
        regs.r[1] = address | resetVector;
        cpu.setRegisters(regs);
        return machine.step();
    };

    for (uint32_t value : {kernelData, ~kernelData}) {
        writeRam(machine, value);
        assert(read(dramAddress + HpLx::Machine::ramBytes) == Step::retired);
        assert(cpu.registers().r[2] == value);
        assert(machine.soc().busCycles() > 0);
    }
    assert(read(4) == Step::retired && cpu.registers().r[2] == 0xffffff66);
    assert(read(0x14000000) == Step::retired && cpu.registers().r[2] == 0xffffffff);
    assert(read(0x02000000) == Step::busFault);
    auto regs = cpu.registers();
    regs.pc = resetVector + 2;
    regs.r[1] = dramAddress | resetVector;
    cpu.setRegisters(regs);
    assert(cpu.step() == Sh3::StepResult::exception);
    assert(machine.soc().busFault()->address == 0x02000000);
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

void runningClockWindows() {
    using Step = Sh7707::Soc::Step;
    std::vector<uint8_t> rom(0x800);
    for (size_t i = 0; i < rom.size(); i += 2) rom[i] = 0x09;  // NOP
    rom[0] = 0x00; rom[1] = 0x21;  // MOV.B R0,@R1
    rom[2] = 0x01; rom[3] = 0x21;  // MOV.W R0,@R1
    rom[4] = 0x02; rom[5] = 0x21;  // MOV.L R0,@R1
    rom[6] = 0x12; rom[7] = 0x60;  // MOV.L @R1,R0
    rom[0x26] = 0x32; rom[0x27] = 0x64;  // Uncached read
    rom[0x4a] = 0x52; rom[0x4b] = 0x66;  // TMU counter read
    rom[0xfe] = 0x1b; rom[0xff] = 0x00;  // SLEEP

    HpLx::Machine single(HpLx::Board::spitfire, rom);
    HpLx::Machine batched(HpLx::Board::spitfire, rom);
    const auto write = [](HpLx::Machine& machine, unsigned size, uint32_t address, uint32_t value) {
        auto& cpu = machine.soc().cpu();
        auto regs = cpu.registers();
        regs.pc = resetVector + (size == 4 ? 4 : size == 2 ? 2 : 0);
        regs.r[0] = value;
        regs.r[1] = address;
        cpu.setRegisters(regs);
        assert(machine.step() == Step::retired);
    };
    for (auto* machine : {&single, &batched}) {
        write(*machine, 2, 0xfffffee2, 0xc000);      // TMU0 priority.
        write(*machine, 4, 0xfffffe94, 95);          // Underflow after several MD cycles.
        write(*machine, 4, 0xfffffe98, 95);
        write(*machine, 2, 0xfffffe9c, 0x20);
        write(*machine, 1, 0xfffffe92, 1);
        write(*machine, 2, 0xffffff60, 0x10);       // Area 3 DRAM.
        write(*machine, 2, 0xffffff68, 4);          // CAS-before-RAS.
        write(*machine, 2, 0xffffff72, 0xa50d);
        write(*machine, 2, 0xffffff6e, 0xa508);
        auto& cpu = machine->soc().cpu();
        Sh3::Registers regs{};
        regs.pc = 0x80000010;
        regs.sr = 0x50000000;
        regs.r[3] = 0xa0000000;
        regs.r[5] = 0xfffffe98;
        cpu.setRegisters(regs);
        Sh3::Translation fault;
        assert(cpu.mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
    }
    for (unsigned step = 0; step < 130; ++step) {
        if (step == 10) {
            // An external input must see all earlier pin clocks before it changes.
            single.soc().setIrq(0, false);
            batched.soc().setIrq(0, false);
        }
        if (step == 20) {
            for (auto* machine : {&single, &batched}) {
                const auto saved = machine->soc().cpu().registers();
                write(*machine, 4, 0xa4000020, 0x16);
                write(*machine, 4, 0xa4000024, dramAddress);
                write(*machine, 4, 0xa4000028, 1);
                write(*machine, 4, 0xa400002c, 0x401);
                write(*machine, 2, 0xa4000060, 1);
                machine->soc().cpu().setRegisters(saved);
            }
        }
        assert(single.step() == batched.step(1, true));
        assert(single.ticks() == batched.ticks());
        uint32_t singleDma{}, batchDma{};
        assert(single.readPhysical(dramAddress, 1, singleDma));
        assert(batched.readPhysical(dramAddress, 1, batchDma));
        assert(singleDma == batchDma);
        const auto a = single.soc().cpu().registers();
        const auto b = batched.soc().cpu().registers();
        assert(a.pc == b.pc && a.r == b.r && a.sr == b.sr && a.spc == b.spc);
        assert(single.soc().cpu().lastEvent() == batched.soc().cpu().lastEvent());
    }
    assert(batched.batchedClockSteps() > 3 && batched.clockBatches() > 1);
    batched.flushClocks();
    uint32_t dma{};
    assert(batched.readPhysical(dramAddress, 1, dma) && dma == 0x09);
    uint32_t singleRefresh{}, batchRefresh{};
    assert(single.soc().busController().read(0xffffff74, 2, singleRefresh));
    assert(batched.soc().busController().read(0xffffff74, 2, batchRefresh));
    assert(singleRefresh == batchRefresh && singleRefresh != 0);
}

void clockWindowsKeepCmtDma() {
    using Step = Sh7707::Soc::Step;
    std::vector<uint8_t> rom(0x2000);
    for (size_t i = 0; i < rom.size(); i += 2) rom[i] = 0x09;
    for (size_t i = 0x2a; i < 0x1f0; i += 0x24) {
        rom[i] = 0x31;
        rom[i + 1] = 0x64;  // MOV.W @R3,R4, uncached DRAM.
    }
    rom[0] = 0x01; rom[1] = 0x21;
    rom[2] = 0x02; rom[3] = 0x21;
    rom[4] = 0x11; rom[5] = 0x60;  // MOV.W @R1,R0.
    rom[0x1fc] = 0x08; rom[0x1fd] = 0xaf;  // BRA 0x10.
    constexpr uint32_t dataAddress = 0x900;
    rom[dataAddress] = 0x31; rom[dataAddress + 1] = 0x52;
    rom[dataAddress + 2] = 0x73; rom[dataAddress + 3] = 0x94;
    for (unsigned phase = 0; phase < 4; ++phase) {
        HpLx::Machine single(HpLx::Board::luke, rom);
        HpLx::Machine batched(HpLx::Board::luke, rom);
        for (auto* machine : {&single, &batched}) {
            auto& cpu = machine->soc().cpu();
            const auto write = [&](unsigned size, uint32_t address, uint32_t value) {
                Sh3::Registers regs{};
                regs.pc = resetVector + (size == 4 ? 2 : 0);
                regs.sr = 0x400000f0;
                regs.r[0] = value;
                regs.r[1] = address;
                cpu.setRegisters(regs);
                assert(machine->step() == Step::retired);
            };
            write(2, 0xffffff86, 0xa587);
            write(2, 0xffffff80, 0x00e0);  // 44 MHz CPU, 11 MHz peripheral and bus.
            write(2, 0xffffff60, 0x10);    // Area 3 DRAM.
            write(2, 0xffffff68, 4);      // CAS-before-RAS.
            write(2, 0xffffff72, 0xa514);
            write(2, 0xffffff6e, 0xa508);
            write(2, 0xa400001a, 0xf000); // DMAC priority.
            write(4, 0xa4000020, dataAddress);
            write(4, 0xa4000024, dramAddress);
            write(4, 0xa4000028, 4);
            write(4, 0xa400002c, 0x5f05);
            write(2, 0xa4000060, 1);
            write(2, 0xa4000072, 1);      // One CMT tick per eight peripheral clocks.
            write(2, 0xa4000076, 63);
            write(2, 0xa4000070, 1);
            Sh3::Translation fault;
            assert(cpu.mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
            Sh3::Registers regs{};
            regs.pc = 0x80000010;
            regs.sr = 0x40000080;  // Mask the board IRQ on IRL.
            regs.vbr = 0x80000000;
            regs.r[3] = dramAddress | resetVector;
            cpu.setRegisters(regs);
            for (unsigned i = 0; i < phase; ++i) assert(machine->step() == Step::retired);
        }
        uint32_t previous = 0;
        unsigned transfers = 0;
        bool interrupted = false;
        for (unsigned i = 0; i < 16000; ++i) {
            if (i == 45) {
                single.soc().setDreq(0, false);
                batched.soc().setDreq(0, false);
            }
            if (i == 74) {
                single.soc().setDreq(0, true);
                batched.soc().setDreq(0, true);
            }
            const auto expected = single.step();
            assert(batched.step(1, true) == expected);
            assert(single.ticks() == batched.ticks());
            assert(single.soc().busCycles() == batched.soc().busCycles());
            uint32_t a{}, b{};
            assert(single.readPhysical(dramAddress, 4, a));
            assert(batched.readPhysical(dramAddress, 4, b) && a == b);
            if (a != previous) {
                ++transfers;
                previous = a;
            }
            const auto& lhs = single.soc().cpu().registers();
            const auto& rhs = batched.soc().cpu().registers();
            assert(lhs.pc == rhs.pc && lhs.r == rhs.r && lhs.spc == rhs.spc && lhs.sr == rhs.sr);
            if (expected == Step::exception) {
                uint32_t firstEvent{}, secondEvent{};
                assert(single.soc().cpu().mmu().readInternal(0x04000000, 2, firstEvent));
                assert(batched.soc().cpu().mmu().readInternal(0x04000000, 2, secondEvent));
                assert(firstEvent == 0x800 && secondEvent == firstEvent);
                interrupted = true;
                break;
            }
            assert(expected == Step::retired);
        }
        assert(interrupted && transfers == 4 && previous == 0x94735231);
        assert(batched.batchedClockSteps() != 0 && batched.clockBatches() > 1);
        uint32_t a{}, b{};
        assert(single.soc().busController().read(0xffffff74, 2, a));
        assert(batched.soc().busController().read(0xffffff74, 2, b) && a == b && a != 0);
        for (auto* machine : {&single, &batched}) {
            auto& cpu = machine->soc().cpu();
            auto regs = cpu.registers();
            regs.pc = resetVector + 4;
            regs.r[1] = 0xa4000072;
            cpu.setRegisters(regs);
            assert(machine->step() == Step::retired);
            assert(cpu.registers().r[0] & 0x80);
        }
    }
}

void clockWindowsKeepMaskedIrq() {
    using Step = Sh7707::Soc::Step;
    std::vector<uint8_t> rom(0x800);
    for (size_t i = 0; i < rom.size(); i += 2) rom[i] = 0x09;  // NOP
    rom[0] = 0x01; rom[1] = 0x21;  // MOV.W R0,@R1
    rom[0x2a] = 0x0e; rom[0x2b] = 0x47;  // LDC R7,SR

    HpLx::Machine single(HpLx::Board::spitfire, rom);
    HpLx::Machine batched(HpLx::Board::spitfire, rom);
    for (auto* machine : {&single, &batched}) {
        auto& soc = machine->soc();
        auto& cpu = soc.cpu();
        Sh3::Registers regs{};
        regs.pc = resetVector;
        regs.sr = 0x400000f0;
        regs.r[1] = 0xa4000010;
        regs.r[0] = 2;  // Separate IRQ pins, low level on IRQ0.
        cpu.setRegisters(regs);
        assert(machine->step() == Step::retired);
        regs.r[1] = 0xa4000016;
        regs.r[0] = 15;
        cpu.setRegisters(regs);
        assert(machine->step() == Step::retired);
        soc.setIrq(0, false);
        regs.pc = 0x80000010;
        regs.r[7] = 0x40000000;
        cpu.setRegisters(regs);
        Sh3::Translation fault;
        assert(cpu.mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
    }
    for (unsigned i = 0; i < 14; ++i) {
        assert(single.step() == Step::retired);
        assert(batched.step(1, true) == Step::retired);
    }
    assert(batched.batchedClockSteps() != 0);
    assert(single.step() == Step::exception);
    assert(batched.step(1, true) == Step::exception);
    assert(single.ticks() == batched.ticks());
    for (auto* machine : {&single, &batched}) {
        const auto& regs = machine->soc().cpu().registers();
        assert(regs.pc == 0x600 && regs.spc == 0x8000002c);
    }
}

void clockWindowsResetStoppedSci() {
    using Step = Sh7707::Soc::Step;
    std::vector<uint8_t> rom(64);
    for (size_t i = 0; i < rom.size(); i += 2) rom[i] = 0x09;  // NOP
    rom[0] = 0x01; rom[1] = 0x21;  // MOV.W R0,@R1
    rom[2] = 0x00; rom[3] = 0x21;  // MOV.B R0,@R1
    rom[0x20] = 0x00; rom[0x21] = 0x21;  // MOV.B R0,@R1
    rom[0x24] = 0x0e; rom[0x25] = 0x47;  // LDC R7,SR

    // Sweep the bus and peripheral input phase at the stopped SCI register write.
    for (unsigned phase = 0; phase < 4; ++phase) {
        HpLx::Machine single(HpLx::Board::luke, rom);
        HpLx::Machine batched(HpLx::Board::luke, rom);
        for (auto* machine : {&single, &batched}) {
            auto& cpu = machine->soc().cpu();
            const auto write = [&](unsigned size, uint32_t address, uint32_t value) {
                Sh3::Registers regs{};
                regs.pc = resetVector + (size == 1 ? 2 : 0);
                regs.sr = 0x400000f0;
                regs.r[0] = value;
                regs.r[1] = address;
                cpu.setRegisters(regs);
                assert(machine->step() == Step::retired);
            };
            write(2, 0xffffff86, 0xa587);
            write(2, 0xffffff80, 0x00e0);  // 44 MHz CPU, 11 MHz peripheral and bus.
            write(2, 0xfffffee4, 0x00f0);  // SCI priority 15.
            write(1, 0xffffff82, 1);       // Stop SCI.
            Sh3::Translation fault;
            assert(cpu.mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
            Sh3::Registers regs{};
            regs.pc = 0x8000002c;
            regs.sr = 0x400000f0;
            for (unsigned i = 0; i <= phase; ++i) {
                cpu.setRegisters(regs);
                assert(machine->step() == Step::retired);  // Warm the code line.
            }
            regs.pc = 0x80000020;
            regs.r[0] = 0x80;
            regs.r[1] = 0xfffffe84;
            regs.r[7] = 0x40000000;
            cpu.setRegisters(regs);
        }
        for (unsigned i = 0; i < 6; ++i) {
            const auto expected = single.step();
            assert(batched.step(1, true) == expected);
            assert(single.ticks() == batched.ticks());
            const auto& a = single.soc().cpu().registers();
            const auto& b = batched.soc().cpu().registers();
            assert(a.pc == b.pc && a.sr == b.sr && a.spc == b.spc);
            if (expected == Step::exception) break;
            assert(expected == Step::retired);
        }
    }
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
    physicalReads();
    timedReads();
    sessionsAndResets();
    wizardInputs();
    runningClockWindows();
    clockWindowsKeepCmtDma();
    clockWindowsKeepMaskedIrq();
    clockWindowsResetStoppedSci();
    originalClock(HpLx::Board::spitfire, 0x0012, 50, 25, 30'000'000, 15'000'000);
    originalClock(HpLx::Board::luke, 0x00e0, 100, 49, 11'000'000, 11'000'000);
    std::puts("HP LX sessions, resets and wizard inputs passed");
}
