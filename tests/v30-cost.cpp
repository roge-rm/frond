#include "sibo_machine.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <vector>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

struct TestBus : v30::Bus {
    std::vector<uint8_t> ram = std::vector<uint8_t>(1u << 20);
    unsigned memoryWait = 0, ioWait = 0;
    bool busyLine = false;
    bool romEnabled = false;
    unsigned romBank = 0;
    const uint8_t* romPage(uint32_t address) const override {
        return romEnabled && address >= 0x80000 ? ram.data() + ((address & 0xf0000) ^ romBank) : nullptr;
    }
    uint8_t read8(uint32_t address) override { return ram[romEnabled && address >= 0x80000 ? address ^ romBank : address]; }
    void write8(uint32_t address, uint8_t value) override { ram[address] = value; }
    uint8_t in8(uint16_t) override { return 0; }
    void out8(uint16_t, uint8_t) override {}
    unsigned waitStates(bool io) const override { return io ? ioWait : memoryWait; }
    bool busy() override { return busyLine; }
};

void seed(v30::Cpu& cpu, std::initializer_list<uint8_t> instruction) {
    const auto address = ((uint32_t(cpu.s[v30::CS]) << 4) + cpu.ip) & 0xfffff;
    // Keep the queue full so the NEC table's prefetch assumption holds for short forms.
    uint8_t queue[6]{};
    std::copy(instruction.begin(), instruction.end(), queue);
    for (size_t i = 0; i < sizeof(queue); ++i)
        cpu.bus.write8((address + i) & 0xfffff, queue[i]);
    cpu.seedQueue(queue, sizeof(queue));
}

void cpuCosts() {
    TestBus bus;
    v30::Cpu cpu(bus);
    auto cost = [&](std::initializer_list<uint8_t> bytes, unsigned clocks, const char* what) {
        cpu.ip = 0;
        seed(cpu, bytes);
        check(cpu.step() == v30::Result::ok && cpu.clocks() == clocks, what);
    };

    cost({0x01, 0xd8}, 2, "ADD register");
    cost({0x01, 0x07}, 16, "ADD memory with EA included");
    cpu.r[v30::BX] = 1;
    cost({0x01, 0x07}, 24, "Odd read and odd write");
    bus.memoryWait = 1;
    cost({0x01, 0x07}, 28, "Memory waits on both lanes of each split word");
    cost({0x8b, 0x07}, 17, "Odd word load with waits");
    cpu.r[v30::BX] = 0;
    cost({0x26, 0x8b, 0x07}, 14, "Segment override and aligned load");
    bus.memoryWait = 0;
    cpu.r[v30::SP] = 0x100;
    cost({0x50}, 8, "Aligned stack push");
    cpu.r[v30::SP] = 0x101;
    cost({0x50}, 12, "Odd stack push");

    bus.ioWait = 1;
    cpu.r[v30::DX] = 0x20;
    cost({0xed}, 9, "Aligned port input");
    cpu.r[v30::DX] = 0x21;
    cost({0xed}, 14, "Odd port input");
    cpu.flags &= ~v30::ZF;
    cost({0x74, 0}, 4, "Branch not taken");
    cpu.flags |= v30::ZF;
    cost({0x74, 0}, 14, "Taken branch with zero displacement");
    cpu.r[v30::CX] = 3;
    cost({0xf3, 0xa5}, 35, "REP MOVSW setup and three iterations");
    cost({0xf3, 0xa5}, 11, "REP with zero count");

    cost({0x9b}, 3, "POLL ready at the first sample");
    cpu.ip = 0;
    seed(cpu, {0x9b});
    bus.busyLine = true;
    check(cpu.step() == v30::Result::poll && cpu.clocks() == 8, "Initial POLL sample");
    check(cpu.step() == v30::Result::poll && cpu.clocks() == 5, "POLL busy sample");
    bus.busyLine = false;
    check(cpu.step() == v30::Result::ok && cpu.clocks() == 0 && cpu.ip == 1, "POLL release");
}

void prefetchClocks() {
    TestBus bus;
    v30::Cpu cpu(bus);
    cpu.s[v30::CS] = 0;
    std::fill_n(bus.ram.begin(), 120, 0x40); // INC AX, two clocks with prefetched code.
    const uint8_t prefetched[] = {0x40, 0x40, 0x40, 0x40, 0x40, 0x40};
    for (unsigned waits : {0u, 1u}) {
        cpu.ip = 0;
        cpu.seedQueue(prefetched, sizeof(prefetched));
        bus.memoryWait = waits;
        unsigned clocks = 0;
        for (unsigned i = 0; i < 100; ++i) {
            check(cpu.step() == v30::Result::ok, "Prefetch throughput instruction");
            clocks += cpu.clocks();
        }
        check(clocks == 200 + 47 * waits, "Aligned prefetch overlaps consecutive instructions");
    }
}

void retainedPrefetch() {
    TestBus bus;
    bus.romEnabled = true;
    v30::Cpu cpu(bus, true);
    cpu.s[v30::CS] = 0x8000;
    seed(cpu, {0xb8, 0x11, 0x22});
    check(cpu.runRomBlocks(1, 0, 0, true) && cpu.r[v30::AX] == 0x2211 && cpu.clocks() == 4,
          "Decoded MOV immediate executes in the ROM runner");

    cpu.ip = 0;
    seed(cpu, {0xb8, 0x33, 0x44});
    bus.romBank = 0x10000;
    bus.write8(0x90000, 0xb8);
    bus.write8(0x90001, 0xff);
    bus.write8(0x90002, 0x44);
    check(!cpu.runRomBlocks(1, 0, 0, true), "Changed ROM mapping must retain queued bytes");
    check(cpu.step() == v30::Result::ok && cpu.r[v30::AX] == 0x4433, "Single-step executes the retained operand");
    cpu.ip = 0;
    cpu.flush();
    check(cpu.runRomBlocks(1, 0, 0, true) && cpu.r[v30::AX] == 0x44ff, "Redirect fetches the current image");

    bus.romBank = 0;
    cpu.ip = 0x20;
    cpu.flags |= v30::ZF;
    seed(cpu, {0x2e, 0x74, 0x01});
    check(cpu.runRomBlocks(1, 0, 0, true) && cpu.ip == 0x24 && cpu.clocks() == 16,
          "Taken branch retains the prefix cost");
}

void decodedShiftsAndAdjustments() {
    TestBus exactBus, fastBus;
    exactBus.romEnabled = fastBus.romEnabled = true;
    exactBus.memoryWait = fastBus.memoryWait = 1;
    v30::Cpu exact(exactBus), fast(fastBus, true);
    uint16_t offset = 0;
    const auto compare = [&](std::initializer_list<uint8_t> code, bool memory) {
        for (auto* cpu : {&exact, &fast}) {
            cpu->s[v30::CS] = 0x8000;
            cpu->s[v30::DS] = 0x1000;
            cpu->r[v30::AX] = 0x8180;
            cpu->r[v30::BX] = 1;
            cpu->flags = 0xf002 | v30::AF | v30::CF | v30::OF | v30::ZF;
            cpu->ip = offset;
            seed(*cpu, code);
            cpu->bus.write8(0x10001, 0xff);
            cpu->bus.write8(0x10002, 0x7f);
        }
        if (memory)
            check(!fast.runRomBlocks(1, 1, 0, false), "Protected operand stays in the interpreter");
        check(exact.step() == v30::Result::ok && fast.runRomBlocks(1, 1, 0, true),
              "Shift or adjustment must retire through the Fast block");
        check(exact.r == fast.r && exact.flags == fast.flags && exact.ip == fast.ip &&
                  exact.clocks() == fast.clocks() && exactBus.ram == fastBus.ram,
              "Decoded shifts and adjustments match Exact registers, flags, memory and clocks");
        offset += 16;
    };

    for (unsigned group = 0; group < 8; ++group) {
        compare({0xd0, uint8_t(0xc4 | (group << 3))}, false);
        compare({0xd1, uint8_t(0xc0 | (group << 3))}, false);
    }
    for (uint8_t opcode : {0xfe, 0xff}) {
        compare({opcode, 0xc0}, false);       // INC register
        compare({opcode, 0xc8}, false);       // DEC register
        compare({opcode, 0x07}, true);        // INC [BX]
        compare({0x26, opcode, 0x0f}, true);  // DEC ES:[BX]
    }
}

std::vector<uint8_t> firmware(std::initializer_list<uint8_t> program) {
    std::vector<uint8_t> rom(2u << 20);
    std::copy(program.begin(), program.end(), rom.end() - 16);
    return rom;
}

void romBlockDifferential() {
    // Give FRC1 a deadline inside a loop that alternates aligned/odd loads and stores.
    // The ROM also feeds the watchdog and samples the board clock while looping.
    constexpr uint8_t code[] = {
        0xbc, 0x00, 0x20,       // MOV SP,2000
        0xbe, 0x00, 0x10,       // MOV SI,1000
        0xb9, 0x20, 0x00,       // MOV CX,32
        0xfb,                   // STI
        0xe7, 0x10,             // OUT 10,AX
        0xe5, 0x80,             // IN AX,80
        0x36, 0x8b, 0x04,       // MOV AX,SS:[SI]
        0x83, 0xc0, 0xfe,       // ADD AX,-2
        0x89, 0x04,             // MOV [SI],AX
        0x46,                   // INC SI
        0x2e, 0xe2, 0xf0,       // LOOP back to OUT with a segment prefix
        0xf4                    // HLT
    };
    auto rom = firmware({0xea, 0x00, 0x00, 0x00, 0xa0});
    std::copy(std::begin(code), std::end(code), rom.begin() + 0x1a0000);
    sibo::Machine reference(rom);
    sibo::Machine runner(std::move(rom), 2u << 20, sibo::Asic9::oscillatorHz, nullptr, true);
    const uint8_t handler[] = {0xfe,0x06,0x34,0x12, 0xe6,0x0e, 0xe6,0x0a, 0xcf};
    for (auto* machine : {&reference, &runner}) {
        machine->hardware().out16(2, 0x2007);
        machine->hardware().out8(8, 0x40);
        machine->hardware().out16(0x12, 37);
        machine->memory()[0x7e * 4 + 1] = 0x18;
        std::copy(std::begin(handler), std::end(handler), machine->memory() + 0x1800);
    }

    bool batched = false;
    for (uint64_t stop : {57, 251, 601, 1093, 1800, 2900}) {
        for (auto* machine : {&reference, &runner}) {
            while (machine->clocks() < stop) {
                const auto prior = machine->processor().instructions();
                const auto result = machine->step(stop - machine->clocks());
                check(result == v30::Result::ok || result == v30::Result::halted, "Block test ROM execution");
                if (machine == &runner && machine->processor().instructions() - prior > 1)
                    batched = true;
            }
        }
        const auto& exact = reference.processor();
        const auto& fast = runner.processor();
        check(reference.clocks() == runner.clocks() && exact.ip == fast.ip && exact.flags == fast.flags &&
              exact.instructions() == fast.instructions() && exact.r == fast.r && exact.s == fast.s &&
              std::equal(reference.memory(), reference.memory() + (2u << 20), runner.memory()),
              "ROM blocks must match single-step through deadlines, memory transfers and IRQ");
    }
    check(batched && runner.memory()[0x1234] == 1, "ROM block ran more than one instruction and FRC1 fired");
}

void watchdogDeadline() {
    sibo::Machine machine(firmware({0xf4}));
    auto& asic = machine.hardware();
    constexpr auto quarter = sibo::Asic9::oscillatorHz / 4;
    asic.advanceCpu(2 * quarter);
    asic.advanceCpu(17);
    asic.out8(0x10, 0);
    asic.advanceCpu(3 * quarter - 18);
    check(!asic.takeNmi(), "Deferred watchdog feed keeps the original 4 Hz phase");
    asic.advanceCpu(1);
    check(asic.takeNmi(), "Watchdog expires on its third 4 Hz edge after a feed");
    asic.out8(9, 0);
    asic.advanceCpu(4 * quarter - 1);
    check(!asic.takeNmi(), "Watchdog wraps after expiry");
    asic.advanceCpu(1);
    check(asic.takeNmi(), "Watchdog expires again after four ticks");
}

void boardCosts() {
    // STI; HLT; JMP back. The tick handler increments RAM and acknowledges the interrupt.
    sibo::Machine slow(firmware({0xfb, 0xf4, 0xeb, 0xfd}));
    sibo::Machine skip(firmware({0xfb, 0xf4, 0xeb, 0xfd}));
    const uint8_t handler[] = {0xff,0x06,0x34,0x12, 0xe6,0x0c, 0xe6,0x0a, 0xcf};
    for (auto* machine : {&slow, &skip}) {
        machine->hardware().out8(2, 7);
        check(machine->hardware().clockDivider() == 1 && !machine->hardware().waitStates(false) &&
              !machine->hardware().waitStates(true), "ASIC9 disables divider and both waits");
        machine->hardware().out8(8, 2);
        machine->memory()[0x79 * 4 + 1] = 0x10;
        std::copy(std::begin(handler), std::end(handler), machine->memory() + 0x1000);
    }

    const auto target = sibo::Asic9::oscillatorHz / 8 + 200;
    while (slow.clocks() < target)
        slow.step(target - slow.clocks(), false);
    while (skip.clocks() < target)
        skip.step(target - skip.clocks());
    check(slow.clocks() == skip.clocks() && slow.processor().ip == skip.processor().ip &&
          slow.processor().flags == skip.processor().flags &&
          slow.processor().instructions() == skip.processor().instructions() &&
          std::equal(slow.memory(), slow.memory() + (2u << 20), skip.memory()) &&
          skip.memory()[0x1234] == 4, "HALT skip parity across the tick IRQ");

    // MOV CX,64; STI; REP MOVSW; HLT. FRC1 fires mid-copy.
    sibo::Machine repeat(firmware({0xb9, 64, 0, 0xfb, 0xf3, 0xa5, 0xf4}));
    repeat.hardware().out16(2, 0x2007);
    repeat.hardware().out16(0x12, 10);
    repeat.hardware().out8(8, 0x40);
    repeat.memory()[0x7e * 4 + 1] = 0x10;
    repeat.step();
    repeat.step();
    repeat.step();
    check(repeat.processor().r[v30::CX] > 0 && repeat.processor().r[v30::CX] < 64 &&
          repeat.processor().ip == 4, "FRC1 interrupts between REP iterations");
    repeat.step();
    check(repeat.processor().ip == 0x1000, "Interrupted REP vectors to the FRC1 handler");

    // MOV CX,1; MOV DX,2; REP OUTSB. The OUT changes the divider for later work.
    sibo::Machine outs(firmware({0xb9, 1, 0, 0xba, 2, 0, 0xf3, 0x6e}));
    outs.memory()[0] = 7;
    outs.step();
    outs.step();
    const auto beforeOut = outs.clocks();
    outs.step();
    check(outs.hardware().clockDivider() == 1 &&
          outs.clocks() - beforeOut == 2 * outs.processor().clocks(),
          "REP OUTS charges the divider that was active before a control write");

    sibo::Machine polling(firmware({0x9b, 0x90, 0xf4}));
    check(polling.hardware().clockDivider() == 2 && polling.hardware().waitStates(false) &&
          polling.hardware().waitStates(true), "ASIC9 reset divider and waits");
    polling.hardware().out16(0x8e, 0x02);
    polling.hardware().out8(0x84, 0);
    check(polling.hardware().busy() && polling.step() == v30::Result::poll && polling.clocks() == 30,
          "POLL waits for the serial frame, with divided instruction and fetch clocks");
    check(!polling.hardware().busy() && polling.step() == v30::Result::ok, "POLL completes after serial busy drops");

    sibo::Machine fastClock(firmware({0xf4}), 2u << 20, 27648000);
    fastClock.hardware().out8(8, 2);
    while (fastClock.clocks() < 864000)
        fastClock.step(864000 - fastClock.clocks());
    check(fastClock.clocks() == 864000 && fastClock.hardware().irqVector() == 0x79,
          "ASIC9 tick stays at 32 Hz with a 27.648 MHz CPU clock");
}

}

int main(int argc, char**) {
    if (argc > 1) {
        retainedPrefetch();
        decodedShiftsAndAdjustments();
        romBlockDifferential();
        std::puts("V30 ROM block differential checks passed");
        return 0;
    }
    cpuCosts();
    prefetchClocks();
    boardCosts();
    watchdogDeadline();
    std::puts("V30 timing checks passed");
}
