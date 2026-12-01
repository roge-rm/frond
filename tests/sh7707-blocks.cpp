#include "sh7707_soc.h"

#include <array>
#include <cassert>
#include <cstdint>

#include "sh7707-intc-bsc.inc"
#include "sh7707-io.inc"
#include "sh7707-dmac.inc"
#include "sh7707-timers.inc"

namespace {

using Sh7707::Cpg;
using Sh7707::Soc;

void testCpg() {
    Cpg cpg({15'000'000, 4, true});
    uint32_t value;
    assert(cpg.read(0xffffff80, 2, value) && value == 0x0102);
    assert(cpg.clocks().cpu == 15'000'000 && cpg.clocks().peripheral == 3'750'000);
    assert(cpg.write(0xffffff84, 2, 0x11fe));
    assert(cpg.read(0xffffff84, 1, value) && value == 0);
    assert(cpg.write(0xffffff84, 2, 0x5afe));
    assert(cpg.write(0xffffff80, 2, 0x0320));  // Program STC with the PLL off.
    assert(!cpg.settling());
    assert(cpg.write(0xffffff80, 2, 0x03e0));  // Start the PLL without changing STC.
    assert(cpg.settling() && cpg.clocks().cpu == 0);
    assert(cpg.advance(1) == Cpg::WatchdogReset::none && cpg.settling());
    assert(cpg.advance(1) == Cpg::WatchdogReset::none && !cpg.settling());
    assert(cpg.clocks().cpu == 60'000'000 && cpg.clocks().peripheral == 15'000'000);
    assert(cpg.clocks().bus == 15'000'000);
    cpg.enterSleep();
    assert(cpg.clocks().bus == 3'750'000 && cpg.clocks().rtc == 32768);
    cpg.finishSleep();

    assert(cpg.write(0xffffff84, 2, 0x5aff));
    assert(cpg.write(0xffffff86, 2, 0xa581));
    assert(cpg.advance(3) == Cpg::WatchdogReset::none && !cpg.watchdogInterrupt());
    assert(cpg.advance(1) == Cpg::WatchdogReset::none && cpg.watchdogInterrupt());
    assert(cpg.read(0xffffff86, 1, value) && value == 0x89);
    assert(cpg.write(0xffffff86, 2, 0xa5e0));
    assert(!cpg.watchdogInterrupt());
    assert(cpg.write(0xffffff84, 2, 0x5aff));
    assert(cpg.advance(1) == Cpg::WatchdogReset::manual);
    assert(cpg.read(0xffffff86, 1, value) && value == 0xf0);
    cpg.reset(false, true);
    assert(cpg.read(0xffffff86, 1, value) && value == 0xf0);
}

struct Sh7707Machine {
    static constexpr uint32_t resetPc = 0xa0000000;
    static constexpr uint32_t vbr = 0x80000100;
    std::array<uint8_t, 0x1000> memory{};
    unsigned externalReads{};
    Soc soc;

    explicit Sh7707Machine(bool timing = false) : soc({
        this,
        [](void* context, uint32_t address, unsigned size, uint32_t& value) {
            auto& machine = *static_cast<Sh7707Machine*>(context);
            ++machine.externalReads;
            if (uint64_t(address) + size > machine.memory.size()) return false;
            value = 0;
            for (unsigned i = 0; i < size; ++i) value |= uint32_t(machine.memory[address + i]) << (i * 8);
            return true;
        },
        [](void* context, uint32_t address, unsigned size, uint32_t value) {
            auto& machine = *static_cast<Sh7707Machine*>(context);
            if (uint64_t(address) + size > machine.memory.size()) return false;
            for (unsigned i = 0; i < size; ++i) machine.memory[address + i] = value >> (i * 8);
            return true;
        }
    }, {}, {}, timing) {}

    void instruction(uint32_t pc, uint16_t opcode) {
        const uint32_t address = pc & 0x1fffffff;
        memory[address] = opcode & 0xff;
        memory[address + 1] = opcode >> 8;
    }

    void prepare(uint16_t opcode, uint32_t address = 0, uint32_t value = 0, uint32_t status = 0x40000000) {
        Sh3::Registers registers{};
        registers.pc = resetPc;
        registers.vbr = vbr;
        registers.sr = status;
        registers.r[0] = value;
        registers.r[1] = address;
        soc.cpu().setRegisters(registers);
        instruction(registers.pc, opcode);
    }

    void store(uint32_t address, unsigned shift, uint32_t value) {
        prepare(0x2100 + shift, address, value);
        assert(soc.step() == Soc::Step::retired);
        if (soc.busCycles()) soc.advance(0, soc.busCycles(), 0);
    }

    uint32_t load(uint32_t address, unsigned shift, uint32_t status = 0x40000000) {
        prepare(0x6010 + shift, address, 0, status);
        assert(soc.step() == Soc::Step::retired);
        return soc.cpu().registers().r[0];
    }
};

void testSocPintEnable() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.store(0x04000100, 1, 0x0002);  // PA0 input with pull-up.
    machine.store(0x04000018, 1, 0x5000);  // PINT0-7 priority.
    soc.io().setGpioInput(Sh7707::Io::Port::a, 1, 0);
    assert(!(machine.load(0x04000004, 0) & 0x80));
    machine.store(0x04000014, 1, 1);       // Enable active-low PINT0.
    assert(machine.load(0x04000004, 0, 0x400000f0) & 0x80);
    machine.prepare(0x0009);
    assert(soc.step() == Soc::Step::exception);
    assert(soc.cpu().lastEvent() == 0x340);
    soc.io().setGpioInput(Sh7707::Io::Port::a, 1, 1);
    assert(!(machine.load(0x04000004, 0) & 0x80));
}

void testSocInterruptSources() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    auto& io = soc.io();
    machine.store(0x0400001a, 1, 0x0087);  // SCIF2 priority 8, ADC priority 7.
    machine.store(0x0400001c, 1, 0x0060);  // PCC0 priority 6.
    assert(io.write(0x040000e6, 1, 0x08));
    assert(io.write(0x04000154, 1, 0x50));  // Enable SCIF2 receive and its interrupt.
    assert(io.write(0x0400015c, 1, 0));
    assert(io.write(0x04000090, 1, 0x68));  // Start fast ADC conversion with interrupts enabled.

    const auto expect = [&](uint16_t source = 0) {
        machine.prepare(0x0009);
        assert(soc.step() == (source ? Soc::Step::exception : Soc::Step::retired));
        if (source) assert(machine.load(0xa4000000, 1, 0x50000000) == source);
    };
    expect();
    soc.advance(133, 0, 0);
    expect();
    soc.advance(1, 0, 0);
    expect(0x980);
    expect(0x980);  // The level remains active after CPU acknowledgement.

    io.setCardPins(0, 0xf3);
    io.receiveSerial(2, 0x41);
    expect(0x920);
    assert(io.dmaRequested(0x920));
    io.dmaAcknowledged(0x920);
    expect(0x980);
    uint32_t value;
    assert(io.read(0x04000090, 1, value) && (value & 0x80));
    assert(io.write(0x04000090, 1, 0x40));
    expect(0x9c0);
    assert(io.write(0x040000e4, 1, 0));
    expect();
}

void testSocBusCompareInterrupt() {
    Sh7707Machine machine(true);
    auto& soc = machine.soc;
    machine.store(0xfffffee4, 1, 0x0700);
    machine.store(0xffffff72, 1, 0xa501);
    machine.store(0xffffff6e, 1, 0xa548);
    machine.prepare(0x0009);
    assert(soc.step() == Soc::Step::retired);
    assert(soc.busCycles() >= 4);
    assert(soc.step() == Soc::Step::exception && soc.cpu().lastEvent() == 0x580);
}

void testSocInterrupts() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.store(0x04000016, 1, 0x0006);  // IRQ0 priority
    machine.store(0xa4000010, 1, 0x0002);  // IRQ0 active-low level
    machine.prepare(0x001b, 0, 0, 0x50000000);  // SLEEP with SR.BL set
    assert(soc.step() == Soc::Step::retired);
    assert(soc.power() == Cpg::Power::sleep);
    assert(soc.step() == Soc::Step::halted);
    assert(soc.idleLimits());
    soc.setIrq(0, false);
    const auto limits = soc.idleLimits();
    assert(limits && limits->peripheral == 0);
    soc.advance(1, 1, 0);
    assert(!soc.idleLimits());
    assert(soc.step() == Soc::Step::exception);
    assert(soc.power() == Cpg::Power::running);
    assert(soc.cpu().registers().pc == Sh7707Machine::vbr + 0x600);
    assert(soc.cpu().registers().spc == Sh7707Machine::resetPc + 2);
    soc.setIrq(0, true);
    soc.advance(1, 1, 0);
    assert(machine.load(0xa4000000, 1) == 0x600);
    assert(machine.load(0xffffffd8, 2) == 0x320);
}

void testSocSleepDeadlines() {
    Sh7707Machine batched;
    Sh7707Machine singleTicks;
    for (auto* machine : {&batched, &singleTicks}) {
        auto& soc = machine->soc;
        assert(!soc.idleLimits());
        machine->store(0xfffffee2, 1, 0xc000);  // TMU0 interrupt priority.
        machine->store(0xfffffe94, 2, 1);       // Reload and underflow every eight P cycles.
        machine->store(0xfffffe98, 2, 1);
        machine->store(0xfffffe9c, 1, 0x20);
        machine->store(0xfffffe92, 0, 1);
        machine->store(0xffffff72, 1, 0xa502);  // Refresh compare on the eighth bus cycle.
        machine->store(0xffffff6e, 1, 0xa508);
        machine->store(0xffffff84, 1, 0x5afe);  // Watchdog overflow on the eighth P cycle.
        machine->store(0xffffff86, 1, 0xa581);
        machine->prepare(0x001b);
        assert(soc.step() == Soc::Step::retired);
    }

    const auto limits = batched.soc.idleLimits();
    assert(limits && limits->peripheral == 7 && limits->bus == 7 && limits->rtc == 32767);
    batched.soc.advance(limits->peripheral, limits->bus, 0);
    for (unsigned i = 0; i < 7; ++i) {
        assert(singleTicks.soc.step() == Soc::Step::halted);
        singleTicks.soc.advance(1, 1, 0);
    }
    for (auto* machine : {&batched, &singleTicks}) {
        auto& soc = machine->soc;
        assert(!soc.idleLimits());
        assert(soc.step() == Soc::Step::halted);
        soc.advance(1, 1, 0);
        assert(!soc.idleLimits());
        assert(soc.step() == Soc::Step::exception && soc.cpu().lastEvent() == 0x400);
        assert(soc.cpu().registers().spc == Sh7707Machine::resetPc + 2);
        constexpr uint32_t blocked = 0x50000000;
        assert(machine->load(0xfffffe98, 2, blocked) == 1);
        assert(machine->load(0xffffff6e, 1, blocked) == 0x88);
        assert(machine->load(0xffffff86, 0, blocked) == 0xffffff89);
    }
}

void testSocStandby() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.store(0xffffff82, 0, 0x85);
    machine.store(0xffffff84, 1, 0x5afe);
    machine.store(0xffffff86, 1, 0xa501);
    machine.prepare(0x001b, 0xffffff82, 0, 0x50000000);
    machine.instruction(Sh7707Machine::vbr + 0x600, 0x2100);  // Clear STBY on wake.
    assert(soc.step() == Soc::Step::retired);
    assert(soc.power() == Cpg::Power::standby && soc.clocks().cpu == 0);
    assert(!soc.idleLimits());
    soc.advance(100, 100, 32);
    assert(soc.step() == Soc::Step::halted && soc.power() == Cpg::Power::standby);
    soc.setNmi(false);
    assert(soc.step() == Soc::Step::halted && soc.power() == Cpg::Power::waking);
    soc.advance(7, 0, 0);
    assert(soc.step() == Soc::Step::halted);
    soc.advance(1024, 0, 0);  // A batch may cross both watchdog thresholds.
    assert(soc.step() == Soc::Step::exception && soc.cpu().lastEvent() == 0x1c0);
    assert(soc.step() == Soc::Step::retired && soc.power() == Cpg::Power::running);
    assert((machine.load(0xa4000060, 1) & 2) != 0);  // DMAOR.NMIF
    machine.store(0xa4000060, 1, 0);
    assert((machine.load(0xa4000060, 1) & 2) == 0);
}

void testSocDmaNmi() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    constexpr uint32_t dmaor = 0xa4000060;
    constexpr uint32_t srBlocked = 0x50000000;
    soc.setNmi(false);
    machine.prepare(0x6010, dmaor, 0, srBlocked);
    assert(soc.step() == Soc::Step::retired && soc.cpu().registers().r[0] == 2);
    machine.prepare(0x2100, dmaor, 0, srBlocked);
    assert(soc.step() == Soc::Step::retired);
    machine.prepare(0x6010, dmaor, 0, srBlocked);
    assert(soc.step() == Soc::Step::retired && soc.cpu().registers().r[0] == 0);
    soc.setNmi(true);
    soc.setNmi(false);
    machine.prepare(0x6010, dmaor, 0, srBlocked);
    assert(soc.step() == Soc::Step::retired && soc.cpu().registers().r[0] == 2);
}

void testSocRtcAlarmWake() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.store(0xfffffee2, 1, 0x000f);  // RTC priority
    machine.store(0xfffffed0, 0, 0x81);    // Alarm at one second.
    machine.store(0xfffffedc, 0, 0x08);    // Enable alarm interrupt.
    machine.store(0xfffffede, 0, 0x09);
    machine.store(0xa4000010, 1, 0xa000);  // NMI masked in standby.
    machine.store(0xffffff82, 0, 0x80);
    machine.store(0xffffff84, 1, 0x5aff);
    machine.prepare(0x001b, 0, 0, 0x500000e0);
    assert(soc.step() == Soc::Step::retired);
    const auto limits = soc.standbyLimits();
    assert(limits && limits->rtc < 32768);
    soc.advance(0, 0, limits->rtc);
    assert(soc.power() == Cpg::Power::standby);
    soc.advance(0, 0, 1);
    assert(soc.power() == Cpg::Power::waking);
    soc.advance(1, 0, 0);
    assert(soc.step() == Soc::Step::exception && soc.cpu().lastEvent() == 0x480);
}

void testSocRtcWake() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.store(0xfffffee2, 1, 0x000f);  // RTC priority
    machine.store(0xfffffede, 0, 0x19);    // 1/256 s periodic interval
    machine.store(0xffffff82, 0, 0x80);
    machine.store(0xffffff84, 1, 0x5aff);
    machine.prepare(0x001b, 0, 0, 0x50000000);
    assert(soc.step() == Soc::Step::retired);
    soc.advance(0, 0, 128);
    assert(soc.power() == Cpg::Power::waking);
    soc.advance(1, 0, 0);
    assert(soc.step() == Soc::Step::exception && soc.cpu().lastEvent() == 0x4a0);
}

void testSocDma() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.memory[0x400] = 0x12;
    machine.memory[0x401] = 0x34;
    machine.store(0xa4000020, 2, 0xa0000400);  // P2 alias
    machine.store(0xa4000024, 2, 0x403);
    machine.store(0xa4000028, 2, 2);
    machine.store(0xa400002c, 2, 0x9f05);  // Increment source, decrement destination, CMT-paced.
    machine.store(0xa4000060, 1, 1);
    machine.store(0xa4000076, 1, 0);       // Compare every four P cycles.
    machine.store(0xa4000070, 1, 1);
    machine.store(0xffffff88, 0, 0x80);    // Halt DMA without stopping CMT.
    soc.advance(4, 4, 0);
    assert(machine.memory[0x403] == 0);
    machine.store(0xffffff88, 0, 0);
    soc.advance(3, 3, 0);
    assert(machine.memory[0x403] == 0);
    soc.advance(1, 1, 0);
    assert(machine.memory[0x403] == 0x12 && machine.memory[0x402] == 0);
    soc.advance(4, 4, 0);
    assert(machine.memory[0x402] == 0x34);
    machine.store(0xa400002c, 0, 5);       // TE cannot clear before it is read.
    assert((machine.load(0xa400002c, 0) & 7) == 7);
    machine.store(0xa400002c, 0, 4);
    assert((machine.load(0xa400002c, 2) & 7) == 4);
}

void testSocTimedBus() {
    Sh7707Machine dma(true);
    dma.memory[0x400] = 0x42;
    dma.store(0xffffff66, 1, 0);           // Two CKIO clocks per flash beat.
    dma.store(0xa4000020, 2, 0x400);
    dma.store(0xa4000024, 2, 0x500);
    dma.store(0xa4000028, 2, 1);
    dma.store(0xa400002c, 2, 0x401);       // Automatic cycle-steal.
    dma.store(0xa4000060, 1, 1);
    assert(dma.memory[0x500] == 0);
    dma.prepare(0x6010, 0xa0000500);
    assert(dma.soc.step() == Soc::Step::retired);
    assert(dma.soc.cpu().registers().r[0] == 0x42);
    assert(dma.soc.busCycles() == 13);     // DMA 2 + 3 turnaround + 2, CPU 4 + 2.
    dma.soc.advance(0, dma.soc.busCycles(), 0);

    Sh7707Machine refresh(true);
    refresh.store(0xffffff66, 1, 0);
    refresh.store(0xffffff60, 1, 0x10);    // Area 3 DRAM.
    refresh.store(0xffffff68, 1, 4);       // CAS-before-RAS, five CKIO clocks.
    refresh.store(0xffffff72, 1, 0xa502);  // Compare every eight CKIO clocks.
    refresh.store(0xffffff6e, 1, 0xa508);
    refresh.soc.advance(0, 8, 0);
    assert(refresh.soc.busController().pendingRefreshTicks() == 5);
    refresh.prepare(0x6010, 0xa0000500);
    assert(refresh.soc.step() == Soc::Step::retired);
    assert(refresh.soc.busCycles() == 16); // Refresh, fetch, refresh, data.
    refresh.soc.advance(0, refresh.soc.busCycles(), 0);
    uint32_t count;
    assert(refresh.soc.busController().read(0xffffff74, 2, count) && count == 3);
}

void testSocDmaClockGates() {
    Sh7707Machine machine(true);
    auto& soc = machine.soc;
    machine.memory[0x400] = 0x6a;
    machine.store(0xffffff66, 1, 0);
    machine.store(0xa4000020, 2, 0x400);
    machine.store(0xa4000024, 2, 0x500);
    machine.store(0xa4000028, 2, 1);
    machine.store(0xa400002c, 2, 1);      // External level request.
    machine.store(0xa4000060, 1, 1);
    machine.store(0xffffff8a, 0, 0x80);  // Stop the CPU's BSC in SLEEP.
    machine.prepare(0x001b, 0, 0, 0x50000000);
    assert(soc.step() == Soc::Step::retired);
    soc.advance(0, soc.busCycles(), 0);
    soc.setDreq(0, false);
    assert(soc.power() == Cpg::Power::sleep && !soc.idleLimits());
    soc.advance(0, 9, 0);
    assert(machine.memory[0x500] == 0);
    soc.advance(0, 1, 0);
    assert(machine.memory[0x500] == 0x6a);
}

void testSocLongDmaBurst() {
    Sh7707Machine machine(true);
    auto& soc = machine.soc;
    machine.memory[0x400] = 0x6a;
    machine.store(0xffffff66, 1, 0);
    machine.store(0xa4000020, 2, 0x400);
    machine.store(0xa4000024, 2, 0x500);
    machine.store(0xa4000028, 2, 0);     // Maximum transfer count.
    machine.store(0xa400002c, 2, 0x421);
    machine.store(0xa4000060, 1, 1);
    const auto pc = soc.cpu().registers().pc;
    for (unsigned i = 0; i < 7; ++i) {
        assert(soc.step() == Soc::Step::halted);
        assert(!soc.busCycles() && soc.cpu().registers().pc == pc);
        soc.advance(0, 1, 0);
    }
    assert(machine.memory[0x500] == 0x6a);
}

void testSocAudioDma() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    for (unsigned i = 0; i < 4; ++i) machine.memory[0x400 + i] = 0x70 + i;
    machine.store(0xa4000040, 2, 0xa0000400);
    machine.store(0xa4000044, 2, 0xa40000a2);
    machine.store(0xa4000048, 2, 8);
    machine.store(0xa400004c, 2, 0x81f05);  // CMT, reload the source after four samples.
    machine.store(0xa4000060, 1, 1);
    machine.store(0xa4000076, 1, 0);
    machine.store(0xa4000070, 1, 1);
    for (unsigned i = 0; i < 8; ++i) {
        soc.advance(4, 4, 0);
        assert(machine.load(0xa40000a2, 0) == 0x70 + i % 4);
    }
    assert(machine.load(0xa4000048, 2) == 0);
    assert((machine.load(0xa400004c, 2) & 7) == 7);
}

void testSocSerialDma() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.memory[0x400] = 0x50;
    machine.memory[0x401] = 0x51;
    machine.memory[0x402] = 0x52;
    machine.store(0xa4000152, 0, 0);        // 320 P cycles per character.
    machine.store(0xa4000020, 2, 0x400);
    machine.store(0xa4000024, 2, 0xa4000156);
    machine.store(0xa4000028, 2, 3);
    machine.store(0xa400002c, 2, 0x1c01);   // Increment source, SCIF TX request.
    machine.store(0xa4000060, 1, 1);
    machine.store(0xa4000154, 0, 0xa0);     // TE | TIE
    soc.advance(1, 1, 0);
    assert(machine.load(0xa4000028, 2) == 2);
    soc.advance(320, 320, 0);
    assert(machine.load(0xa4000028, 2) == 1);
    soc.advance(320, 320, 0);
    assert(machine.load(0xa4000028, 2) == 0);
    assert(machine.load(0xa400002c, 2) & 2);
    assert(!(machine.load(0xa4000158, 1) & 0x40));  // Last byte is queued.
    soc.advance(320, 320, 0);
    assert(machine.load(0xa4000158, 1) & 0x40);
}

void testSocWatchdogReset() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.store(0xffffff80, 1, 0x0101);
    machine.store(0xffffff84, 1, 0x5aff);
    machine.store(0xffffff86, 1, 0xa5e0);
    machine.store(0xfffffede, 0, 0x08);  // Hold the RTC calendar.
    soc.advance(1, 1, 0);
    assert(soc.cpu().registers().pc == Sh7707Machine::resetPc);
    assert(soc.cpu().registers().sr == 0x700000f0);
    assert(machine.load(0xffffffd4, 2) == 0x20);
    assert(machine.load(0xffffff86, 0) == 0xfffffff0);
    assert(machine.load(0xffffff80, 1) == 0x0101);
    assert(machine.load(0xfffffede, 0) == 0x08);
}

void testSocBusFault() {
    Sh7707Machine machine;
    auto& soc = machine.soc;
    machine.prepare(0x6010, 0xa400013a);
    assert(soc.step() == Soc::Step::busFault);
    assert(soc.busFault()->address == 0x0400013a && soc.busFault()->size == 1);
    assert(!soc.busFault()->write && !soc.busFault()->dma);
    assert(machine.externalReads == 1);  // Only the instruction fetch reaches the board.
    assert(soc.step() == Soc::Step::busFault && machine.externalReads == 1);
    soc.reset();
    assert(!soc.busFault());
    machine.prepare(0x6012, 0xe400002c);  // A P4 address cannot alias the DMA registers.
    assert(soc.step() == Soc::Step::busFault && soc.busFault()->address == 0xe400002c);
    soc.reset();

    machine.store(0xa4000020, 2, 0x400);
    machine.store(0xa4000024, 2, 0xa400013a);
    machine.store(0xa4000028, 2, 1);
    machine.store(0xa400002c, 2, 0x401);
    machine.store(0xa4000060, 1, 1);
    soc.advance(1, 1, 0);
    assert(soc.busFault()->address == 0xa400013a && soc.busFault()->write && soc.busFault()->dma);
}

}  // namespace

int main() {
    testCpg();
    testIntcBsc();
    testIo();
    testTimers();
    testSocInterrupts();
    testSocPintEnable();
    testSocInterruptSources();
    testSocBusCompareInterrupt();
    testSocSleepDeadlines();
    testSocStandby();
    testSocDmaNmi();
    testSocRtcWake();
    testSocRtcAlarmWake();
    testSocDma();
    testTimedDma();
    testSocTimedBus();
    testSocDmaClockGates();
    testSocLongDmaBurst();
    testSocAudioDma();
    testSocSerialDma();
    testSocWatchdogReset();
    testSocBusFault();
}
