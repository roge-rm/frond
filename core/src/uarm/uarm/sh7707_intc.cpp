#include "sh7707_intc.h"

#include <algorithm>
#include <cstddef>

namespace Sh7707 {
namespace {

constexpr uint32_t areaOne = 0x04000000;
constexpr uint16_t nmiEvent = 0x1c0;
constexpr uint16_t nmiRising = 0x0100;
constexpr uint16_t maskAll = 0x8000;
constexpr uint16_t irlMode = 0x4000;
constexpr uint16_t blockMask = 0x2000;
constexpr uint8_t irqPinMask = 0x3f;
constexpr unsigned irqSampleCycles = 3;
constexpr unsigned irlSampleCycles = 2;
constexpr unsigned nmiInhibitCycles = 20;

struct PriorityRegister {
    uint32_t address;
    uint16_t mask;
};

constexpr PriorityRegister priorityRegisters[] = {
    {0xfffffee2, 0xffff}, {0xfffffee4, 0xfff0}, {areaOne + 0x16, 0xffff},
    {areaOne + 0x18, 0xffff}, {areaOne + 0x1a, 0xffff}, {areaOne + 0x1c, 0x0fff},
};

struct ModuleSource {
    uint16_t event;
    unsigned ipr;
    unsigned shift;
};

// Table 6.4 default order for equally programmed priorities.
constexpr ModuleSource moduleSources[] = {
    {0x800, 4, 12}, {0x820, 4, 12}, {0x840, 4, 12}, {0x860, 4, 12},
    {0x880, 4, 8},  {0x8a0, 4, 8},  {0x8c0, 4, 8},  {0x8e0, 4, 8},
    {0x900, 4, 4},  {0x920, 4, 4},  {0x940, 4, 4},  {0x960, 4, 4},
    {0x980, 4, 0},  {0x9a0, 5, 8},  {0x9c0, 5, 4},  {0x9e0, 5, 0},
    {0x400, 0, 12}, {0x420, 0, 8},  {0x440, 0, 4},  {0x460, 0, 4},
    {0x480, 0, 0},  {0x4a0, 0, 0},  {0x4c0, 0, 0},
    {0x4e0, 1, 4},  {0x500, 1, 4},  {0x520, 1, 4},  {0x540, 1, 4},
    {0x560, 1, 12}, {0x580, 1, 8},  {0x5a0, 1, 8},
};

uint32_t registerAddress(uint32_t address) {
    return (address >> 29) == 5 ? address & 0x1fffffff : address;
}

uint16_t levelEvent(unsigned priority) {
    return uint16_t(0x200 + (15 - priority) * 0x20);
}

}  // namespace

bool Intc::read(uint32_t address, unsigned size, uint32_t& value) {
    address = registerAddress(address);
    if (size == 2) {
        switch (address) {
            case 0xfffffee0:
                value = control0 | (nmiLevel ? 0x8000 : 0);
                return true;
            case areaOne + 0x10: value = control1; return true;
            case areaOne + 0x12: value = control2; return true;
            case areaOne + 0x14: value = pintEnable; return true;
        }
        for (unsigned index = 0; index < priorities.size(); ++index) {
            if (address == priorityRegisters[index].address) {
                value = priorities[index];
                return true;
            }
        }
    }
    if (size != 1) return false;

    switch (address) {
        case areaOne + 0x04: {
            const auto pint = pintRequests();
            value = irqRequests() | (pint & 0xff ? 0x80 : 0) | (pint & 0xff00 ? 0x40 : 0);
            irqRead |= value & irqEdges & irqPinMask;
            return true;
        }
        case areaOne + 0x06: value = moduleRequests & 0xff; return true;
        case areaOne + 0x08: value = (moduleRequests >> 8) & 0x3f; return true;
        case areaOne + 0x0a: value = pccRequests[0]; return true;
        case areaOne + 0x0c: value = pccRequests[1]; return true;
        default: return false;
    }
}

bool Intc::write(uint32_t address, unsigned size, uint32_t value) {
    address = registerAddress(address);
    if (size == 1 && address == areaOne + 0x04) {
        runningRequestValid = false;
        irqEdges &= value | ~irqRead;
        irqRead = 0;
        return true;
    }
    if (size != 2) return false;
    switch (address) {
        case 0xfffffee0:
            if ((control0 ^ value) & nmiRising) nmiInhibit = nmiInhibitCycles;
            runningRequestValid = false;
            control0 = value & nmiRising;
            return true;
        case areaOne + 0x10:
            for (unsigned pin = 0; pin < irqStableCycles.size(); ++pin) {
                const unsigned senseMask = 3u << (pin * 2);
                if ((control1 ^ value) & (senseMask | (pin < 4 ? irlMode : 0))) {
                    const unsigned mask = 1u << pin;
                    sampledIrqLevels = (sampledIrqLevels & ~mask) | (irqLevels & mask);
                    irqStableCycles[pin] = 0;
                }
            }
            runningRequestValid = false;
            control1 = value & 0xefff;
            return true;
        case areaOne + 0x12: runningRequestValid = false; control2 = value; return true;
        case areaOne + 0x14: runningRequestValid = false; pintEnable = value; return true;
    }
    for (unsigned index = 0; index < priorities.size(); ++index) {
        if (address == priorityRegisters[index].address) {
            runningRequestValid = false;
            priorities[index] = value & priorityRegisters[index].mask;
            return true;
        }
    }
    return false;
}

void Intc::setSource(uint16_t event2, bool asserted) {
    if (event2 == 0x9c0 || event2 == 0x9e0) {
        const uint8_t softwareRequest = event2 == 0x9c0 ? 0x40 : 0x10;
        setPccInterrupts((event2 - 0x9c0) / 0x20, asserted ? softwareRequest : 0);
        return;
    }
    const auto mask = sourceBit(event2);
    setModuleRequests((moduleRequests & ~mask) | (asserted ? mask : 0));
}

void Intc::setPccInterrupts(unsigned slot, uint8_t flags) {
    if (slot >= pccRequests.size()) return;
    pccRequests[slot] = flags & (slot == 0 ? 0x7f : 0x1f);
    const uint32_t mask = 1u << (14 + slot);
    setModuleRequests((moduleRequests & ~mask) | (pccRequests[slot] ? mask : 0));
}

bool Intc::setNmi(bool high) {
    const bool detected = high != nmiLevel && !nmiInhibit && high == bool(control0 & nmiRising);
    if (detected) nmiEdge = true;
    if (high != nmiLevel) runningRequestValid = false;
    nmiLevel = high;
    return detected;
}

void Intc::setIrl(unsigned pins) {
    const unsigned changed = (irqLevels ^ pins) & 0xf;
    if (!changed) return;
    irqLevels ^= changed;
    irlStableCycles = 0;
    for (unsigned pin = 0; pin < 4; ++pin)
        if (changed & (1u << pin)) irqStableCycles[pin] = 0;
}

void Intc::setIrq(unsigned pin, bool high) {
    if (pin >= irqStableCycles.size()) return;
    const unsigned mask = 1u << pin;
    if (bool(irqLevels & mask) == high) return;
    irqLevels ^= mask;
    irqStableCycles[pin] = 0;
    if (pin < 4) irlStableCycles = 0;
}

void Intc::setPint(unsigned pin, bool high) {
    if (pin >= 16) return;
    const unsigned mask = 1u << pin;
    setPintPins((pintLevels & ~mask) | (high ? mask : 0), pintInputs | mask);
}

unsigned Intc::irqSense(unsigned pin) const {
    return (control1 >> (2 * pin)) & 3;
}

uint8_t Intc::irqRequests() const {
    const auto active = (irqEdges | ~sampledIrqLevels) & irqPinMask;
    if (!active) return 0;
    uint8_t requests = 0;
    const unsigned first = control1 & irlMode ? 4 : 0;
    for (unsigned pin = first; pin < irqStableCycles.size(); ++pin) {
        const unsigned bit = 1u << pin;
        if (!(active & bit)) continue;
        const auto sense = irqSense(pin);
        if ((sense < 2 && (irqEdges & bit)) || (sense == 2 && !(sampledIrqLevels & bit))) requests |= bit;
    }
    return requests & irqPinMask;
}

uint16_t Intc::pintRequests() const {
    return ~(pintLevels ^ control2) & pintEnable & pintInputs;
}

uint64_t Intc::idlePeripheralLimit() const {
    uint64_t limit = UINT64_MAX;
    if ((control1 & irlMode) && sampledIrl != (irqLevels & 0xf))
        limit = irlSampleCycles - irlStableCycles - 1;

    if (irqLevels == sampledIrqLevels) return limit;
    const unsigned first = control1 & irlMode ? 4 : 0;
    for (unsigned pin = first; pin < irqStableCycles.size(); ++pin) {
        if (!((irqLevels ^ sampledIrqLevels) & (1u << pin))) continue;
        const unsigned cycles = irqSense(pin) == 2 ? 1 : irqSampleCycles;
        limit = std::min<uint64_t>(limit, cycles - irqStableCycles[pin] - 1);
    }
    return limit;
}

void Intc::advance(uint64_t inputClockCycles) {
    if (nmiInhibit) nmiInhibit -= std::min<uint64_t>(nmiInhibit, inputClockCycles);
    if (sampledIrl != (irqLevels & 0xf)) {
        irlStableCycles += std::min<uint64_t>(irlSampleCycles - irlStableCycles, inputClockCycles);
        if (irlStableCycles == irlSampleCycles) {
            sampledIrl = irqLevels & 0xf;
            runningRequestValid = false;
        }
    }

    if (irqLevels == sampledIrqLevels) return;
    const unsigned first = control1 & irlMode ? 4 : 0;
    for (unsigned pin = first; pin < irqStableCycles.size(); ++pin) {
        const uint8_t mask = 1u << pin;
        if (!((irqLevels ^ sampledIrqLevels) & mask)) continue;
        auto& stable = irqStableCycles[pin];
        const unsigned sense = irqSense(pin);
        const unsigned cycles = sense == 2 ? 1 : irqSampleCycles;
        stable += std::min<uint64_t>(cycles - stable, inputClockCycles);
        if (stable != cycles) continue;
        runningRequestValid = false;
        sampledIrqLevels ^= mask;
        if (sense < 2 && bool(sampledIrqLevels & mask) == bool(sense)) irqEdges |= mask;
    }
}

Intc::Request Intc::arbitrate(bool standby, bool standbyClock) const {
    // ICR1.MAI masks the other requests while the NMI pin is low.
    if ((control1 & maskAll) && !nmiLevel) return {};
    if (nmiEdge && !(standby && (control1 & maskAll)))
        return {nmiEvent, nmiEvent, 16, bool(control1 & blockMask) || standby};
    if (standby && !standbyClock) return {};

    Request request{};
    const auto consider = [&request](unsigned priority, uint16_t event2, uint16_t event = 0) {
        if (priority > request.priority)
            request = {event ? event : levelEvent(priority), event2, priority, false};
    };
    if ((control1 & irlMode) && sampledIrl < 15) {
        const uint16_t event = levelEvent(15 - sampledIrl);
        consider(15 - sampledIrl, event, event);
    }

    const auto irqs = irqRequests();
    if (irqs) {
        for (unsigned pin = 0; pin < (standby ? 4u : 6u); ++pin) {
            if (!(irqs & (1u << pin))) continue;
            const unsigned priority = (priorities[2 + pin / 4] >> ((pin % 4) * 4)) & 0xf;
            consider(priority, 0x600 + pin * 0x20);
        }
    }
    if (!standby) {
        const auto pint = pintRequests();
        if (pint & 0xff) consider(priorities[3] >> 12, 0x700);
        if (pint & 0xff00) consider((priorities[3] >> 8) & 0xf, 0x720);
    }

    for (uint32_t requests = moduleRequests; requests; requests &= requests - 1) {
#if defined(__GNUC__) || defined(__clang__)
        const unsigned index = __builtin_ctz(requests);
#else
        unsigned index = 0;
        while (!(requests & (1u << index))) ++index;
#endif
        const auto& source = moduleSources[index];
        if (standby && (source.event < 0x400 || source.event > 0x4c0)) continue;
        const unsigned priority = (priorities[source.ipr] >> source.shift) & 0xf;
        consider(priority, source.event, source.event < 0x600 ? source.event : 0);
    }
    return request;
}

void Intc::acknowledge(uint16_t event2) {
    if (event2 == nmiEvent) {
        nmiEdge = false;
        runningRequestValid = false;
    }
}

}  // namespace Sh7707
