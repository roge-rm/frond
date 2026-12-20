#include "mc68349_sim.h"

#include <algorithm>

namespace Mc68349 {
namespace {

constexpr uint32_t moduleAddressRegister = 0x0003ff00;
constexpr uint32_t crystalHz = 32768;
constexpr uint64_t crystalPeriod = (uint64_t{1} << 32) / crystalHz;
constexpr unsigned portWidths[]{4, 2, 1, 0};

unsigned simWidth(unsigned offset) {
    if (offset < 2 || (offset >= 4 && offset < 6) || (offset >= 0x22 && offset < 0x26))
        return 2;
    if (offset >= 0x40 && offset < 0x60) return 4;
    return 1;
}

bool simRestricted(unsigned offset, bool supervisorOnly) {
    switch (offset) {
        case 0x02: case 0x03: case 0x11: case 0x13:
        case 0x19: case 0x1b: case 0x1d: return supervisorOnly;
        default: return true;
    }
}

}  // namespace

Sim::Sim(Chip variant) : chip(variant) {
    reset();
}

void Sim::reset(uint8_t cause) {
    mbar = 0;
    module = 0x608f;
    synthesizer = chip == Chip::mc68349 ? 0x3f88 : 0x3f08;
    autovectors = protection = 0;
    resetStatus = cause;
    softwareVector = 15;
    protectionLocked = false;
    lowPowerStop = false;
    picr = 15;
    pitr = 0;
    timeRemainder = pitElapsed = watchdogElapsed = 0;
    pitPending = watchdogPending = watchdogKey = watchdogResetPending = false;
    watchdogTimeout = watchdogPeriod();
    for (auto& base : chipBase) base &= ~3u;
    globalChipSelect = true;
    for (auto& port : ports) port.direction = 0;
    assignA1 = assignA2 = assignB = 0;
    timers = {};
    dmaUnit = {};
    serialUnit.write(0, 0);
    serialUnit.write(1, 0x80);
    serialUnit.resetChannels();
    sramUnit.reset();
}

void Sim::resetInstruction() {
    resetStatus = 0x02;
    dmaUnit.resetChannels();
    serialUnit.resetChannels();
    sramUnit.resetMappings();
    for (auto& timer : timers) timer.resetRegisters();
}

uint32_t Sim::clockHz() const {
    const unsigned w = synthesizer >> 15;
    const unsigned x = (synthesizer >> 14) & 1;
    const unsigned y = (synthesizer >> 8) & 63;
    const unsigned z = chip == Chip::mc68349 ? ((synthesizer >> 7) & 1) : 1;
    const unsigned exponent = 2 * w + x + 3 * z;
    return ((crystalHz / 2) << exponent) * (y + 1);
}

uint64_t Sim::pitPeriod() const {
    return crystalPeriod * (pitr & 0xff) * ((pitr & 0x100) ? 2048 : 4);
}

uint64_t Sim::watchdogPeriod() const {
    const unsigned setting = (protection >> 4) & 3;
    return crystalPeriod << (9 + 2 * setting + ((pitr & 0x200) ? 9 : 0));
}

unsigned Sim::idleClocks(unsigned grant) const {
    if (!lowPowerStop) return 4;
    const auto period = pitPeriod();
    if (!period || pitElapsed >= period) return grant;
    const auto remaining = period - pitElapsed;
    if (remaining > (uint64_t{grant} << 32) / clockHz() + 1) return grant;
    const auto scaled = remaining * clockHz();
    if (scaled <= timeRemainder) return 4;
    const auto clocks = (scaled - timeRemainder + 0xffffffff) >> 32;
    return unsigned(std::min<uint64_t>(grant, (clocks + 3) & ~uint64_t{3}));
}

uint64_t Sim::elapsedNanoseconds() const {
    constexpr uint64_t nanosecondsPerSecond = 1000000000;
    return (elapsedTime >> 32) * nanosecondsPerSecond +
           ((elapsedTime & 0xffffffff) * nanosecondsPerSecond >> 32);
}

void Sim::advance(unsigned systemClocks, unsigned cpuInterruptMask, const DmaBus& bus) {
    const auto hz = clockHz();
    const uint64_t scaled = (uint64_t{systemClocks % hz} << 32) + timeRemainder;
    const auto elapsed = (uint64_t{systemClocks / hz} << 32) + scaled / hz;
    timeRemainder = scaled % hz;
    elapsedTime += elapsed;
    if (const auto period = pitPeriod()) {
        pitElapsed += elapsed;
        if (pitElapsed >= period) {
            pitPending = true;
            pitElapsed %= period;
        }
    }
    if (lowPowerStop) return;
    if ((protection & 0x80) && !watchdogResetPending) {
        watchdogElapsed += elapsed;
        if (watchdogElapsed >= watchdogTimeout) {
            watchdogElapsed %= watchdogTimeout;
            if (protection & 0x40) {
                resetStatus |= 0x20;
                watchdogResetPending = true;
            } else {
                watchdogPending = true;
            }
        }
    }
    if (chip == Chip::mc68340)
        for (auto& timer : timers) timer.advance(systemClocks);
    serialUnit.advance(elapsed);
    dmaUnit.advance(systemClocks, cpuInterruptMask, bus);
}

std::optional<ChipSelect> Sim::chipSelect(const M68k32::Access& access) const {
    if (globalChipSelect) return ChipSelect{0, uint64_t{1} << 32, 2, 6, false};
    const unsigned fc = static_cast<unsigned>(access.space);
    for (unsigned number = 0; number < chipBase.size(); ++number) {
        const auto base = chipBase[number];
        const auto mask = chipMask[number];
        if (!(base & 1) || ((base & 2) && fc == 7) ||
            ((access.address ^ base) & ~mask & 0xffffff00u) ||
            (((fc << 4) ^ base) & ~mask & 0xf0u))
            continue;
        uint64_t blockBytes = 256;
        for (uint32_t bits = mask >> 8; bits; bits &= bits - 1) blockBytes *= 2;
        const auto width = portWidths[mask & 3];
        const auto delay = ((base & 4) ? 4 : 0) | ((mask >> 2) & 3);
        return ChipSelect{number, blockBytes, width, width && delay != 7 ? delay : 0, bool(base & 8)};
    }
    return std::nullopt;
}

uint8_t Sim::portOutputEnable(Port port) const {
    const auto direction = ports[static_cast<unsigned>(port)].direction;
    if (port == Port::a) return direction & assignA1;
    const unsigned dedicatedChipSelects = (module & 0x1000) ? 0 : 0x16;
    return direction & ~(assignB | dedicatedChipSelects);
}

uint8_t Sim::portOutput(Port port) const {
    return ports[static_cast<unsigned>(port)].data & portOutputEnable(port);
}

void Sim::setPortInput(Port port, uint8_t pins) {
    ports[static_cast<unsigned>(port)].input = pins;
}

uint8_t Sim::readPort(Port port) const {
    const auto& pins = ports[static_cast<unsigned>(port)];
    const uint8_t inputs = port == Port::a ? assignA1 : uint8_t(~assignB);
    return (pins.input & inputs & ~portOutputEnable(port)) | (pins.data & ~inputs) |
           portOutput(port);
}

void Sim::setExternalInterrupt(unsigned level, bool asserted, M68k32::BusResult response) {
    if (!level) return;
    externalInterrupts.at(level) = asserted;
    externalVectors.at(level) = response;
}

Interrupt Sim::simInterrupt(unsigned level) const {
    const uint8_t arbitration = module & 15;
    if (level == 7 && watchdogPending) return {7, arbitration, softwareVector};
    if (level == (picr >> 8) && pitPending) return {uint8_t(level), arbitration, uint8_t(picr)};
    if (externalInterrupts[level])
        return {uint8_t(level), arbitration, uint8_t(externalVectors[level].value),
                bool(autovectors & (1u << level))};
    return {};
}

unsigned Sim::interruptLevel() const {
    unsigned level = 0;
    for (unsigned i = 1; i < externalInterrupts.size(); ++i) {
        if (simInterrupt(i)) level = i;
    }
    for (const auto request : {dmaUnit.interrupt(0), dmaUnit.interrupt(1), serialUnit.interrupt(),
                               timers[0].interrupt(), timers[1].interrupt()}) {
        if (request) level = std::max(level, unsigned(request.level));
    }
    return level;
}

M68k32::BusResult Sim::acknowledge(unsigned level) {
    lowPowerStop = false;
    auto winner = simInterrupt(level);
    bool fromSim = bool(winner);
    for (const auto request : {dmaUnit.interrupt(0), dmaUnit.interrupt(1), serialUnit.interrupt(),
                               timers[0].interrupt(), timers[1].interrupt()}) {
        if (request.level != level || !request || request.arbitration <= winner.arbitration) continue;
        winner = request;
        fromSim = false;
    }
    if (!winner) return {0, 0, M68k32::BusStatus::spurious};
    if (!fromSim) return {winner.vector};
    if (level == 7 && watchdogPending) {
        watchdogPending = false;
    } else if (level == (picr >> 8) && pitPending) {
        pitPending = false;
    } else if (winner.automatic) {
        return {0, 0, M68k32::BusStatus::autovector};
    } else {
        return externalVectors[level];
    }
    return {winner.vector};
}

uint32_t Sim::readSim(unsigned offset) const {
    switch (offset) {
        case 0x00: return module;
        case 0x02: return chip == Chip::mc68349 ? 0x31 : 0;
        case 0x04: return synthesizer;
        case 0x06: return autovectors;
        case 0x07: return resetStatus;
        case 0x11: return readPort(Port::a);
        case 0x13: return ports[0].direction;
        case 0x15: return assignA1;
        case 0x17: return assignA2;
        case 0x19: case 0x1b: return readPort(Port::b);
        case 0x1d: return ports[1].direction;
        case 0x1f: return assignB;
        case 0x20: return softwareVector;
        case 0x21: return protection;
        case 0x22: return picr;
        case 0x24: return pitr;
    }
    if (offset >= 0x40 && offset < 0x60) {
        const auto index = (offset - 0x40) / 8;
        return (offset & 4) ? chipBase[index] : chipMask[index];
    }
    return 0;
}

void Sim::writeSim(unsigned offset, uint32_t value, uint32_t mask) {
    switch (offset) {
        case 0x00: module = mergeRegister(module, value, mask & 0x738f); return;
        case 0x04: {
            const auto oldHz = clockHz();
            const unsigned allowed = chip == Chip::mc68349 ? 0xff87 : 0xff07;
            synthesizer = mergeRegister(synthesizer, value, mask & allowed);
            timeRemainder = timeRemainder * clockHz() / oldHz;
            return;
        }
        case 0x06: autovectors = value & 0xfe; return;
        case 0x11: ports[0].data = value; return;
        case 0x13: ports[0].direction = value; return;
        case 0x15: assignA1 = value; return;
        case 0x17: assignA2 = value & 0xfe; return;
        case 0x19: case 0x1b: ports[1].data = value; return;
        case 0x1d: ports[1].direction = value; return;
        case 0x1f: assignB = value; return;
        case 0x20: softwareVector = value; return;
        case 0x21:
            if (!protectionLocked) {
                protection = value;
                protectionLocked = true;
            }
            return;
        case 0x22: picr = mergeRegister(picr, value, mask & 0x07ff); return;
        case 0x24: {
            const auto oldPeriod = pitPeriod();
            pitr = mergeRegister(pitr, value, mask & 0x03ff);
            if (oldPeriod != pitPeriod()) pitElapsed = 0;
            return;
        }
        case 0x27:
            if (value == 0xaa && watchdogKey) {
                watchdogElapsed = 0;
                watchdogTimeout = watchdogPeriod();
            }
            watchdogKey = value == 0x55;
            return;
    }
    if (offset >= 0x40 && offset < 0x60) {
        const auto index = (offset - 0x40) / 8;
        auto& reg = (offset & 4) ? chipBase[index] : chipMask[index];
        reg = mergeRegister(reg, value, mask);
        if (chipBase[0] & 1) globalChipSelect = false;
    }
}

M68k32::BusResult Sim::registers(const M68k32::Access& access) {
    constexpr auto error = M68k32::BusResult{0, 0, M68k32::BusStatus::error};
    const unsigned count = static_cast<unsigned>(access.size);
    const bool supervisor = (static_cast<unsigned>(access.space) & 7) == 5;
    const unsigned start = access.address & 0xfff;
    if (start + count > 0x1000) return error;
    unsigned cursor = start;
    M68k32::BusResult result{};
    while (cursor < start + count) {
        unsigned offset = cursor;
        unsigned width = 1;
        bool restricted = true;
        uint32_t current = 0;
        enum Unit { system, serial, dma, timer, sram } unit;
        if (cursor < 0x60) {
            unit = system;
            width = simWidth(cursor);
            restricted = simRestricted(cursor, module & 0x80);
        } else if (cursor >= 0x700 && cursor < 0x722) {
            unit = serial;
            offset -= 0x700;
            restricted = serialUnit.restricted(offset);
            if (offset >= 2 && serialUnit.stopped()) return error;
        } else if (cursor >= 0x780 && cursor < 0x7c0) {
            unit = dma;
            offset -= 0x780;
            width = (offset % 0x20 >= 12 && offset % 0x20 < 24) ? 4 : 2;
            restricted = dmaUnit.restricted(offset);
            if ((offset & 0x1f) >= 2 && dmaUnit.stopped()) return error;
        } else if (chip == Chip::mc68340 && ((cursor >= 0x600 && cursor < 0x612) ||
                                           (cursor >= 0x640 && cursor < 0x652))) {
            unit = timer;
            offset %= 0x40;
            width = 2;
            const auto config = timers[(cursor - 0x600) / 0x40].configuration();
            restricted = offset < 6 || (config & 0x80);
            if (offset >= 2 && (config & 0x8000)) return error;
        } else if (chip == Chip::mc68349 && ((cursor >= 0xc00 && cursor < 0xc20) ||
                                           (cursor >= 0xfc0 && cursor < 0xfd4))) {
            unit = sram;
            width = cursor < 0xc10 ? 2 : 4;
        } else {
            return error;
        }

        if (restricted && !supervisor) return error;
        const unsigned lane = offset % width;
        offset -= lane;
        const unsigned part = std::min(width - lane, start + count - cursor);
        const unsigned shift = 8 * (width - lane - part);
        const uint32_t mask = (0xffffffffu >> (8 * (4 - part))) << shift;
        if (access.write) {
            const uint32_t value = ((access.value >> (8 * (start + count - cursor - part))) << shift) & mask;
            switch (unit) {
                case system: writeSim(offset, value, mask); break;
                case serial: serialUnit.write(offset, value); break;
                case dma: dmaUnit.write(offset, value, mask); break;
                case timer: timers[(cursor - 0x600) / 0x40].write(offset, value, mask); break;
                case sram: sramUnit.write(offset, value, mask); break;
            }
        } else {
            switch (unit) {
                case system: current = readSim(offset); break;
                case serial: current = serialUnit.read(offset); break;
                case dma: current = dmaUnit.read(offset); break;
                case timer: current = timers[(cursor - 0x600) / 0x40].read(offset); break;
                case sram: current = sramUnit.read(offset); break;
            }
            if (part == 4) result.value = current;
            else result.value = (result.value << (part * 8)) | ((current & mask) >> shift);
        }
        cursor += part;
    }
    return result;
}

std::optional<M68k32::BusResult> Sim::access(const M68k32::Access& access) {
    if (access.cycle == M68k32::Cycle::acknowledge) return acknowledge((access.address >> 1) & 7);
    if (access.cycle == M68k32::Cycle::stopBroadcast) {
        lowPowerStop = true;
        return M68k32::BusResult{};
    }
    const unsigned fc = static_cast<unsigned>(access.space);
    if (fc == 7 && access.address == moduleAddressRegister &&
        access.size == M68k32::Size::longWord) {
        if (access.write) mbar = access.value & 0xfffff3ffu;
        return M68k32::BusResult{mbar};
    }
    const unsigned spaceBit = 1u << (fc < 8 ? fc : 8);
    if ((mbar & 1) && !(mbar & (spaceBit << 1)) &&
        (access.address & 0xfffff000u) == (mbar & 0xfffff000u))
        return registers(access);
    if (chip == Chip::mc68349) return sramUnit.access(access);
    return std::nullopt;
}

}  // namespace Mc68349
