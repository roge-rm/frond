#include "sibo_machine.h"

#include <algorithm>
#include <utility>

namespace sibo {

Machine::Board::Board(std::vector<uint8_t>& ram, const std::vector<uint8_t>& rom, bool cold,
                      uint32_t cpuHz, Asic9::Pins* pins, bool fast, bool mx, bool asic1)
    : asic(ram, rom, ram.size() < (1u << 20) ? 256u << 10 : 1u << 20, pins, cold, cpuHz, mx, asic1),
      cpu(asic, fast) {}

Machine::Machine(std::vector<uint8_t> firmware, size_t ramSize, uint32_t cpuHz,
                 Asic9::Pins* pins, bool fast, bool mx, bool asic1)
    : rom(std::move(firmware)), ram(ramSize), cpuHz(cpuHz), pins(pins), fast(fast), mx(mx), asic1(asic1),
      board(std::make_unique<Board>(ram, rom, true, cpuHz, pins, fast, mx, asic1)) {}

void Machine::reset(bool cold) {
    board = std::make_unique<Board>(ram, rom, cold, cpuHz, pins, fast, mx, asic1);
    standby = false;
    if (cold)
        std::fill(ram.begin(), ram.end(), 0);
}

v30::Result Machine::step(uint64_t idleLimit, bool skipHalt) {
    auto& asic = board->asic;
    auto& cpu = board->cpu;

    if (asic.takeNmi())
        cpu.nmi();
    cpu.irq(asic.irqVector());
    const auto before = asic.cpuClockCount();
    const unsigned divider = asic.clockDivider();
    if (fast && !asic.busy()) {
        const uint64_t until = std::min({idleLimit, asic.clocksToEvent(), uint64_t(1024)});
        const unsigned budget = unsigned((until + divider - 1) / divider);
        if (cpu.runRomBlocks(budget, asic.waitStates(false), asic.waitStates(true), asic.blockWritesAllowed())) {
            elapsed += asic.cpuClockCount() - before;
            return v30::Result::ok;
        }
    }
    asic.beginCpuStep();
    const auto result = cpu.step();
    if (cpu.clocks() > cpu.clocksAdvanced()) {
        asic.advanceCpu(uint64_t(cpu.clocks() - cpu.clocksAdvanced()) * (cpu.clocksAdvanced() ? asic.clockDivider() : divider));
    } else if (result == v30::Result::halted) {
        asic.advanceCpu(skipHalt ? std::min(idleLimit, asic.clocksToEvent()) : 1);
    }
    if (!asic.standbyArmed()) {
        if (standby) ++wakeCount;
        standby = false;
    } else if (cpu.sleeping()) {
        standby = true;
    }
    elapsed += asic.cpuClockCount() - before;
    return result;
}

}
