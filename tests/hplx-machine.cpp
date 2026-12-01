#include "hplx_machine.h"
#include "hplx_pc_uart.h"

#include <algorithm>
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

void writeGuest(HpLx::Machine& machine, uint32_t address, uint32_t value, unsigned size = 4) {
    auto regs = machine.soc().cpu().registers();
    regs.pc = resetVector + (size == 4 ? 0 : size == 2 ? 2 : 4);
    regs.r[0] = value;
    regs.r[1] = address;
    machine.soc().cpu().setRegisters(regs);
    assert(machine.step() == Sh7707::Soc::Step::retired);
}

void writeRam(HpLx::Machine& machine, uint32_t value) {
    writeGuest(machine, dramAddress | 0xa0000000, value);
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
    machine.setKey(40, true);
    assert(io.read(pbData, 1, value) && !(value & 4));
    assert(io.write(pbData, 1, 1u << 5));
    assert(io.read(pbData, 1, value) && (value & 4));
    assert(io.write(pbData, 1, 0));
    machine.setKey(40, false);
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
    machine.setPen(true, HpLx::Machine::screenWidth - 1, HpLx::Machine::screenHeight - 1);
    assert(sample(1) == 956);
    assert(io.write(pkData, 1, 1u << 2));
    assert(sample(0) == 958);
    machine.setPen(false);
    assert(sample(0) == 0 && sample(2) == 0x3a0);
}

void keyMatrix() {
    HpLx::Machine machine(HpLx::Board::spitfire, testRom());
    auto& io = machine.soc().io();
    constexpr uint32_t pfc = 0x04000100, data = 0x04000120;
    assert(io.write(pfc, 2, 0xaaaa));       // PA0–7 are column inputs.
    assert(io.write(pfc + 2, 2, 0x556a));   // PB3–7 are row outputs, PB0–2 are inputs.
    assert(io.write(pfc + 6, 2, 0x4000));   // PD7.
    assert(io.write(pfc + 16, 2, 0x0100));  // PJ4.
    assert(io.write(pfc + 22, 2, 0x0040));  // SCPT3.
    assert(io.write(data + 2, 1, 0xf8));
    assert(io.write(data + 6, 1, 0x80));
    assert(io.write(data + 16, 1, 0x10));
    assert(io.write(data + 22, 1, 0x08));
    const auto columns = [&] { return io.gpioPintPins().levels & 0x7ffu; };
    assert(columns() == 0x7ff);

    machine.setKey(41, true);  // Left Shift on PB3/PA0.
    machine.setKey(15, true);  // Q on PB4/PA2.
    machine.setKey(40, true);  // Enter on PB5/PB2.
    machine.setKey(23, true);  // O on PB6/PB0.
    machine.setKey(34, true);  // H on PB7/PA6.
    machine.setKey(37, true);  // L on PJ4/PB0.
    machine.setKey(51, true);  // Slash on SCPT3/PB0.
    machine.setKey(57, true);  // Backlight on PD7/PA4.
    assert(columns() == 0x7ff);
    for (unsigned row = 0; row < 5; ++row) {
        constexpr unsigned expected[] = {0, 2, 10, 8, 6};
        assert(io.write(data + 2, 1, 0xf8 & ~(8u << row)));
        assert(columns() == (0x7ff & ~(1u << expected[row])));
    }
    assert(io.write(data + 2, 1, 0xf8));
    assert(io.write(data + 16, 1, 0));
    assert(columns() == 0x6ff);
    assert(io.write(data + 16, 1, 0x10));
    assert(io.write(data + 22, 1, 0));
    assert(columns() == 0x6ff);
    assert(io.write(data + 22, 1, 0x08));
    assert(io.write(data + 6, 1, 0));
    assert(columns() == 0x7ef);
    assert(io.write(data + 2, 1, 0xe0));
    assert(columns() == 0x7ea);
    machine.setKey(15, false);
    assert(columns() == 0x7ee);
    machine.softReset();
    assert(columns() == 0x7ff);
}

void batteryAndOnKey() {
    constexpr uint32_t pfc = 0x04000100, data = 0x04000120;
    constexpr uint32_t adc = 0x04000080, adcStatus = 0x04000090;
    // Byte and word writes followed by SLEEP.
    HpLx::Machine machine(HpLx::Board::spitfire, {0x02, 0x21, 0x01, 0x21, 0x00, 0x21, 0x1b, 0, 0x09, 0x00});
    auto& soc = machine.soc();
    auto& io = soc.io();
    const auto sample = [&](unsigned channel) {
        uint32_t hi{}, lo{};
        assert(io.write(adcStatus, 1, 0x20 | channel));
        io.advance(266);
        assert(io.read(adc + channel * 4, 1, hi));
        assert(io.read(adc + channel * 4 + 2, 1, lo));
        return hi * 4 + (lo >> 6);
    };
    const auto read = [&](uint32_t address) {
        uint32_t value{};
        assert(io.read(address, 1, value));
        return value;
    };
    assert(io.write(pfc + 6, 2, 2u << 8));  // PD4 input.
    assert(read(data + 6) & 0x10);
    assert(sample(2) == 0x3a0 && sample(3) == 0x3a0);
    BatteryPower battery;
    assert(BatteryPower::Parse("level 0 battery", battery));
    machine.setBattery(battery);
    assert(!(read(data + 6) & 0x10));
    assert(sample(2) == 0x290 && sample(3) == 0x280);
    assert(BatteryPower::Parse("host 50 charging", battery));
    machine.setBattery(battery);
    assert(read(data + 6) & 0x10);
    assert(sample(2) == 0x318 && sample(3) == 0x310);
    machine.hardReset();
    assert(sample(2) == 0x318 && sample(3) == 0x310);

    assert(io.write(pfc, 2, 0xffff));  // Port A column inputs.
    assert(io.write(pfc + 6, 2, 1u << 14));  // PD7 row output, initially low.
    writeGuest(machine, 0xa4000010, 0x2000, 2);  // Separate IRQ pins.
    auto regs = soc.cpu().registers();
    regs.sr = 0x40000000;
    regs.pc = resetVector + 8;
    soc.cpu().setRegisters(regs);
    machine.setPowerKey(true);
    assert(!(read(data) & 0x42));  // Fn and Space on PA6 and PA1.
    assert(io.write(data + 6, 1, 0x80));
    assert((read(data) & 0x42) == 0x42);
    assert(io.write(data + 6, 1, 0));
    assert(!(read(data) & 0x42));
    assert(machine.step() == Sh7707::Soc::Step::retired);
    machine.setPowerKey(false);
    assert((read(data) & 0x42) == 0x42);

    writeGuest(machine, 0xa4000010, 0xa000, 2);  // MAI, IRQ0 falling edge.
    writeGuest(machine, 0xa4000016, 0x000f, 2);
    writeGuest(machine, 0xfffffede, 0x09, 1);
    writeGuest(machine, 0xffffff84, 0x5aff, 2);
    writeGuest(machine, 0xffffff82, 0x85, 1);
    regs = soc.cpu().registers();
    regs.sr = 0x500000e0;
    regs.pc = resetVector + 6;
    soc.cpu().setRegisters(regs);
    assert(machine.step() == Sh7707::Soc::Step::retired && machine.powerSleeping());
    const auto before = machine.ticks();
    assert(machine.step(machine.clockHz() / 100) == Sh7707::Soc::Step::halted);
    assert(machine.powerSleeping() && machine.ticks() == before + machine.clockHz() / 100);

    machine.setKey(58, true);   // The space bar closes ON in standby.
    assert(!(read(data) & 2));
    const auto limits = soc.standbyLimits();
    assert(limits && limits->rtc == 2);
    soc.advance(0, 0, 3);
    assert(soc.power() == Sh7707::Cpg::Power::waking);
    soc.advance(1024, 0, 0);
    assert(!machine.powerSleeping());
    assert(soc.step() == Sh7707::Soc::Step::exception && soc.cpu().lastEvent() == 0x200);
    machine.setKey(58, false);
    assert(read(data) & 2);
}

void serialCableAndScif() {
    constexpr unsigned irq = 2;
    constexpr uint32_t icr1 = 0xa4000010, irr0 = 0xa4000004;
    constexpr uint32_t pcControl = 0x04000104, pcData = 0x04000124, phData = 0x0400012e;
    constexpr uint32_t scif = 0x04000150;
    constexpr unsigned channel = HpLx::Machine::serialChannel;
    HpLx::Machine machine(HpLx::Board::spitfire, {2, 0x21, 1, 0x21, 0, 0x21, 0x10, 0x60});
    auto& io = machine.soc().io();
    uint32_t value{};
    assert(!machine.serialDtr() && io.read(phData, 1, value) && (value & 4));
    assert(io.write(pcControl, 2, 1u << 4) && machine.serialDtr());
    assert(io.write(pcData, 1, 4) && !machine.serialDtr());

    writeGuest(machine, icr1, 0x8000, 2);  // Falling edge on IRQ2.
    machine.setSerialInputs(true, false);
    assert(io.read(phData, 1, value) && !(value & 4));
    machine.soc().advance(32, 0, 0);
    auto& cpu = machine.soc().cpu();
    auto regs = cpu.registers();
    regs.pc = resetVector + 6;
    regs.r[1] = irr0;
    cpu.setRegisters(regs);
    assert(machine.step() == Sh7707::Soc::Step::retired && (cpu.registers().r[0] & (1u << irq)));

    uint8_t output{};
    machine.setSerialOutput(&output, [](void* context, uint8_t byte) {
        *static_cast<uint8_t*>(context) = byte;
    });
    assert(io.write(scif + 12, 1, 8)); // CTS gates transmission.
    assert(io.write(scif + 4, 1, 0x30));
    const auto mode = io.serialMode(channel);
    assert(mode.receiveRoom && mode.transmit && mode.frameBits == 10 && mode.bitCycles == 8192);
    assert(io.write(scif + 6, 1, 0xa5));
    io.advance(800000);
    assert(!output);
    machine.setSerialInputs(true, true);
    io.advance(81919);
    assert(!output);
    io.advance(1);
    assert(output == 0xa5);
    auto disables = io.serialReceiveDisables(channel);
    assert(io.write(scif + 4, 1, 0x20));
    assert(!io.serialMode(channel).receive && io.serialReceiveDisables(channel) == disables + 1);
    assert(io.write(scif + 4, 1, 0x30) && io.serialMode(channel).receive);
    io.receiveSerial(channel, 0x5a);
    assert(io.read(scif + 10, 1, value) && value == 0x5a);
    machine.setSerialInputs(false, false);
    assert(io.read(phData, 1, value) && (value & 4));
}

void lcdPanel() {
    constexpr uint32_t lcd = 0x040000c0, dac = 0x040000a0;
    constexpr uint32_t screen = 0xac005000;
    HpLx::Machine machine(HpLx::Board::spitfire, testRom());
    auto& io = machine.soc().io();
    const auto registerValue = [&](unsigned slot, unsigned reg, uint16_t value) {
        assert(io.write(lcd, 2, slot));
        assert(io.write(lcd + reg, 2, value));
    };
    std::vector<uint8_t> grey;
    assert(!machine.displayActive() && !machine.screen(grey));
    registerValue(1, 2, 0x30);
    registerValue(2, 2, 0x9fa1);
    registerValue(5, 2, 239);
    registerValue(0, 14, uint16_t(screen));
    registerValue(1, 14, screen >> 16);
    registerValue(4, 14, 0x8000 | (640 * 240 / 4 / 16 - 1));
    for (unsigned i = 0; i < 4; ++i) registerValue(i, 6, 15 - 5 * i);
    writeGuest(machine, screen, 0x1200001b);
    assert(machine.displayActive() && machine.screen(grey));
    assert(grey[0] == 0 && grey[1] == 85 && grey[2] == 170 && grey[3] == 255);

    assert(io.write(dac, 1, 0x70) && io.write(dac + 4, 1, 0x40));
    assert(machine.screen(grey) && grey[1] == 85 && grey[3] == 255);
    assert(io.write(dac, 1, 0));
    assert(machine.screen(grey) && grey[0] > 0 && grey[3] < 255);
    assert(io.write(dac + 4, 2, 0));
    assert(machine.screen(grey) && grey[0] == 0 && grey[3] == 255);

    registerValue(1, 2, 0x38);
    registerValue(4, 14, 640 * 240 / 2 / 16 - 1);
    for (unsigned i = 0; i < 16; ++i) registerValue(i, 6, i);
    assert(machine.screen(grey) && grey[0] == 238 && grey[1] == 221);
    assert(!machine.backlightOn());
    assert(io.write(0x04000104, 2, 1u << 6));
    assert(machine.backlightOn());
    assert(machine.panelPixel(255, true) == 0xfff5fad8 && machine.panelPixel(255, false) == 0xffffffff);
    assert(io.write(0x04000124, 1, 1u << 3));
    assert(!machine.backlightOn());
    registerValue(1, 2, 0x18);
    assert(!machine.displayActive() && !machine.screen(grey));
}

void speakerDma() {
    // Three store widths followed by a loop that leaves the DMA bus and CMT running.
    HpLx::Machine machine(HpLx::Board::spitfire, {0x02, 0x21, 0x01, 0x21, 0x00, 0x21, 0xfe, 0xaf, 9, 0});
    constexpr uint32_t soundBuffer = 0xac004000, dac = 0xa40000a2, dacControl = 0xa40000a4;
    const auto store = [&](uint32_t address, uint32_t value, unsigned size = 4) {
        writeGuest(machine, address, value, size);
    };
    store(soundBuffer, 0x20e08040);
    store(dac, 0x80, 1);
    store(dacControl, 0x80, 1);
    store(0xa4000040, soundBuffer);
    store(0xa4000044, dac);
    store(0xa4000048, 4);
    store(0xa400004c, 0x1f01);
    store(0xa4000060, 1, 2);
    store(0xa4000076, 468, 2);
    store(0xa4000070, 1, 2);
    auto& cpu = machine.soc().cpu();
    auto regs = cpu.registers();
    regs.pc = resetVector + 6;
    cpu.setRegisters(regs);

    std::vector<uint32_t> frames;
    machine.setAudioOutput(&frames, [](void* context, uint32_t pcm) {
        static_cast<std::vector<uint32_t>*>(context)->push_back(pcm);
    });
    const auto start = machine.ticks();
    const auto run = [&] {
        const auto end = machine.ticks() + machine.clockHz() / 500;
        while (machine.ticks() < end) assert(machine.step() != Sh7707::Soc::Step::busFault);
    };
    run();
    assert(frames.size() == (machine.ticks() - start) * 44100 / machine.clockHz());
    constexpr uint32_t expected[] = {0, 0xc000c000, 0, 0x60006000, 0xa000a000};
    std::vector<uint32_t> levels = frames;
    levels.erase(std::unique(levels.begin(), levels.end()), levels.end());
    assert(std::equal(levels.begin(), levels.end(), std::begin(expected), std::end(expected)));

    store(dacControl, 0, 1);
    cpu.setRegisters(regs);
    const auto count = frames.size();
    run();
    assert(frames.size() == count);
}

void pcCardsAndAta() {
    constexpr uint32_t cf = 0xb4000000, cfCommon = 0xb5000000, pc = 0xb8000000, pcIo = 0xba000000;
    constexpr uint32_t pcc0 = 0x040000e0, pcc1 = 0x040000f0;
    HpLx::Machine machine(HpLx::Board::spitfire,
                         {2,0x21, 1,0x21, 0,0x21, 0x10,0x60, 0x11,0x60, 0x12,0x60});
    auto& cpu = machine.soc().cpu();
    auto& io = machine.soc().io();
    const auto read = [&](uint32_t address, unsigned size = 1) {
        auto regs = cpu.registers();
        regs.pc = resetVector + (size == 1 ? 6 : size == 2 ? 8 : 10);
        regs.r[1] = address;
        cpu.setRegisters(regs);
        assert(machine.step() == Sh7707::Soc::Step::retired);
        return cpu.registers().r[0] & (0xffffffffu >> (8 * (4 - size)));
    };

    assert(read(cf, 2) == 0xffff && io.write(pcc1 + 6, 1, 8));
    std::array<uint8_t, 512> sector{};
    for (unsigned i = 0; i < sector.size(); ++i) sector[i] = uint8_t(i ^ 0x5a);
    const CfAta::Bus storage{1, true, true, &sector,
        [](void* context, uint32_t lba, uint8_t* data) {
            if (lba) return false;
            auto& disk = *static_cast<std::array<uint8_t, 512>*>(context);
            std::copy(disk.begin(), disk.end(), data);
            return true;
        }, [](void* context, uint32_t lba, const uint8_t* data) {
            if (lba) return false;
            auto& disk = *static_cast<std::array<uint8_t, 512>*>(context);
            std::copy_n(data, disk.size(), disk.begin());
            return true;
        }, [](void*) { return true; }, nullptr};
    assert(machine.insertStorage(1, storage) && !machine.insertStorage(1, storage));
    assert(io.pccInterrupts(1) & 8);
    assert(io.write(pcc1 + 2, 1, 8));
    assert(read(cf, 2) == 0xff01 && read(cf + 0x200) == 0);
    assert(read(cfCommon + 7) == 0x50 && read(cf + 0x2000000) == 0xff);
    const auto transfer = [&](uint8_t command) {
        writeGuest(machine, cfCommon + 2, 1, 1);
        writeGuest(machine, cfCommon + 3, 0, 1);
        writeGuest(machine, cfCommon + 4, 0, 1);
        writeGuest(machine, cfCommon + 5, 0, 1);
        writeGuest(machine, cfCommon + 6, 0xe0, 1);
        writeGuest(machine, cfCommon + 7, command, 1);
    };
    assert(io.write(pcc1 + 4, 1, 0) && io.write(pcc1 + 6, 1, 4));
    transfer(0x20);
    assert(io.pccInterrupts(1) & 4);
    for (unsigned i = 0; i < 512; i += 2)
        assert(read(cfCommon + 0x400, 2) == unsigned(sector[i] | (sector[i + 1] << 8)));
    transfer(0x30);
    for (unsigned i = 0; i < 512; i += 2) writeGuest(machine, cfCommon, 0xa55a, 2);
    assert(sector[0] == 0x5a && sector[511] == 0xa5);
    machine.setStorageWritable(1, false);
    uint32_t pins{};
    assert(io.read(pcc1, 1, pins) && (pins & 0x40));
    transfer(0x30);
    assert(read(cfCommon + 7) & 1);

    struct TestCard {
        bool irq{};
        unsigned resets{};
    } card;
    assert(machine.insertIoCard({&card,
        [](void* context, bool attribute, uint32_t offset, bool write, uint8_t* data, unsigned size) {
            auto& card = *static_cast<TestCard*>(context);
            if (attribute && !write && !offset) data[0] = 0x21;
            if (!attribute && offset == 7) {
                if (write) card.irq = true;
                else for (unsigned i = 0; i < size; ++i) data[i] = 0x1b;
            }
        }, [](void* context) { ++static_cast<TestCard*>(context)->resets; },
        [](void* context) { return static_cast<TestCard*>(context)->irq; }}));
    assert(io.write(pcc0 + 2, 1, 0x28) && io.write(pcc0 + 6, 1, 0x20));
    assert(read(pc) == 0x21 && read(pcIo + 7) == 0xff);
    writeGuest(machine, pc + 0x200, 1, 1);
    assert(read(pcIo + 7) == 0x1b);
    writeGuest(machine, pcIo + 7, 0x10, 1);
    assert(io.pccInterrupts(0) & 0x20);
    assert(io.write(pcc0 + 2, 1, 0x68) && read(pcIo + 7) == 0xff && card.resets == 2);
    machine.ejectCard(0);
    assert(io.write(pcc0 + 2, 1, 0x28));
    assert(machine.insertStorage(0, storage));
    writeGuest(machine, pc + 0x200, 2, 1);
    assert(read(pcIo + 0x1f7) == 0x50 && read(pcIo + 0x3f6) == 0x50);
    assert(read(pcIo + 7) == 0xff);
    writeGuest(machine, pcIo + 0x1f7, 0xec, 1);
    assert(io.pccInterrupts(0) & 0x20);
    assert(read(pcIo + 0x1f0, 2) != 0xffff);
    assert(read(pcIo + 0x1f7) & 8);
    assert(!(io.pccInterrupts(0) & 0x20));
    machine.ejectCard(0);
    machine.ejectCard(1);
    assert(read(pc) == 0xff && read(cf) == 0xff);
}

void pcCardUart() {
    uint64_t now = 0;
    HpLx::PcUart uart(&now, [](void* context) { return *static_cast<uint64_t*>(context); });
    uart.WriteRegister(3, 0x83);
    uart.WriteRegister(0, 3);
    assert(uart.Mode().baud == 38400 && uart.ReadRegister(0) == 3);
    uart.WriteRegister(3, 3);
    uart.WriteRegister(2, 1);
    uart.WriteRegister(1, 3);
    assert(uart.Irq() && uart.ReadRegister(2) == 0xc2 && !uart.Irq());
    uart.WriteRegister(4, 0x10);
    uart.WriteRegister(0, 0xab);
    assert(uart.ReadRegister(2) == 0xc4 && uart.ReadRegister(5) == 0x61);
    assert(uart.ReadRegister(0) == 0xab);
    uart.Reset();
    assert(!uart.Irq() && uart.ReadRegister(5) == 0x60);
    struct Peer {
        uint8_t sent{};
        bool waiting{true};
    } peer;
    assert(uart.Attach([](void* context) -> uint_fast16_t {
        auto& peer = *static_cast<Peer*>(context);
        peer.waiting = false;
        return 0xbd;
    }, [](uint_fast16_t value, void* context) {
        static_cast<Peer*>(context)->sent = uint8_t(value);
    }, [](void* context) { return static_cast<Peer*>(context)->waiting; }, nullptr, &peer));
    uart.WriteRegister(3, 3);
    uart.WriteRegister(4, 1);
    uart.WriteRegister(1, 1);
    uart.WriteRegister(0, 0x61);
    uart.Poll();
    assert(peer.sent == 0x61 && uart.Irq() && uart.ReadRegister(0) == 0xbd && !uart.Irq());
}

}  // namespace

int main() {
    pcCardsAndAta();
    pcCardUart();
    physicalReads();
    timedReads();
    sessionsAndResets();
    wizardInputs();
    keyMatrix();
    batteryAndOnKey();
    serialCableAndScif();
    lcdPanel();
    speakerDma();
    runningClockWindows();
    clockWindowsKeepCmtDma();
    clockWindowsKeepMaskedIrq();
    clockWindowsResetStoppedSci();
    originalClock(HpLx::Board::spitfire, 0x0012, 50, 25, 30'000'000, 15'000'000);
    originalClock(HpLx::Board::luke, 0x00e0, 100, 49, 11'000'000, 11'000'000);
    std::puts("HP LX sessions, clocks, input, audio, power and cards passed");
}
