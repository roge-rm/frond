#include "mc68349_dma.h"

#include <algorithm>

namespace Mc68349 {
namespace {

constexpr unsigned widths[]{4, 1, 2, 0};
constexpr uint16_t sharedModeMask = 0xe000;
constexpr uint16_t start = 1;
constexpr uint16_t singleAddressMode = 2;

M68k32::Access busAccess(uint32_t address, uint32_t value, unsigned width, unsigned fc,
                         bool write) {
    return {address, value, static_cast<M68k32::Size>(width), static_cast<M68k32::Space>(fc),
            M68k32::Cycle::data, write};
}

}  // namespace

uint32_t Dma::read(unsigned offset) const {
    const auto& channel = channels[offset / 0x20];
    switch (offset & 0x1f) {
        case 0: return sharedMode | channel.mode;
        case 4: return channel.vector;
        case 8: return channel.control;
        case 10:
            return ((channel.status ? 0x80u | channel.status : 0) << 8) | channel.functionCode;
        case 12: return channel.source;
        case 16: return channel.destination;
        case 20: return channel.count;
        default: return 0;
    }
}

void Dma::write(unsigned offset, uint32_t value, uint32_t mask) {
    auto& channel = channels[offset / 0x20];
    switch (offset & 0x1f) {
        case 0:
            sharedMode = mergeRegister(sharedMode, value, mask & sharedModeMask);
            channel.mode = mergeRegister(channel.mode, value, mask & 0x17ff);
            break;
        case 4: channel.vector = mergeRegister(channel.vector, value, mask & 0x07ff); break;
        case 8:
            channel.control = mergeRegister(channel.control, value, mask);
            if (channel.status) channel.control &= ~start;
            if (!(channel.control & start)) channel.clocksUntilTransfer = 0;
            break;
        case 10:
            channel.status &= ~((value & mask) >> 8);
            channel.functionCode = mergeRegister(channel.functionCode, value, mask & 0xff);
            break;
        case 12: channel.source = mergeRegister(channel.source, value, mask); break;
        case 16: channel.destination = mergeRegister(channel.destination, value, mask); break;
        case 20: channel.count = mergeRegister(channel.count, value, mask); break;
    }
}

bool Dma::restricted(unsigned offset) const {
    return (offset & 0x1f) < 6 || (channels[offset / 0x20].mode & 0x80);
}

void Dma::setRequest(unsigned index, bool asserted) {
    auto& channel = channels.at(index);
    if (asserted && !channel.request) channel.requestEdge = true;
    channel.request = asserted;
}

bool Dma::ready(const Channel& channel, unsigned cpuInterruptMask) const {
    if (!(channel.control & start) || cpuInterruptMask > ((channel.mode >> 8) & 7))
        return false;
    switch ((channel.control >> 4) & 3) {
        case 0: return true;
        case 2: return channel.request;
        case 3: return channel.requestEdge;
        default: return false;
    }
}

unsigned Dma::transfer(unsigned index, const DmaBus& bus) {
    auto& channel = channels[index];
    const auto control = channel.control;
    const unsigned sourceWidth = widths[(control >> 8) & 3];
    const unsigned destinationWidth = widths[(control >> 6) & 3];
    const unsigned width = std::max(sourceWidth, destinationWidth);
    const unsigned sourceFc = channel.functionCode >> 4;
    const unsigned destinationFc = channel.functionCode & 15;
    const bool single = control & singleAddressMode;
    const bool fromPeripheral = !(control & 0x1000);
    unsigned clocks = 0;
    const auto fail = [&](uint8_t status) {
        channel.status |= status;
        channel.control &= ~start;
        return std::max(1u, clocks);
    };

    if (!sourceWidth || !destinationWidth || !channel.count || (channel.count % width) ||
        (single && (sourceWidth != destinationWidth || !bus.singleAddress ||
                    !(control & 0x20))) ||
        (!single && !bus.transfer) ||
        ((!single || !fromPeripheral) && (channel.source % sourceWidth)) ||
        ((!single || fromPeripheral) && (channel.destination % destinationWidth)))
        return fail(0x08);

    if (single) {
        const auto access = fromPeripheral
                                ? busAccess(channel.destination, 0, width, destinationFc, true)
                                : busAccess(channel.source, 0, width, sourceFc, false);
        const auto result = bus.singleAddress(bus.context, index, access);
        clocks += 2 + result.waitCycles;
        if (result.status != M68k32::BusStatus::ok) return fail(fromPeripheral ? 0x10 : 0x20);
    } else {
        uint32_t value = 0;
        for (unsigned i = 0; i < width; i += sourceWidth) {
            const uint32_t address = channel.source + ((control & 0x0800) ? i : 0);
            const auto result = bus.transfer(bus.context, busAccess(address, 0, sourceWidth, sourceFc, false));
            clocks += 2 + result.waitCycles;
            if (result.status != M68k32::BusStatus::ok) return fail(0x20);
            value |= result.value << ((width - i - sourceWidth) * 8);
        }
        for (unsigned i = 0; i < width; i += destinationWidth) {
            const uint32_t address = channel.destination + ((control & 0x0400) ? i : 0);
            const uint32_t part = value >> ((width - i - destinationWidth) * 8);
            const uint32_t mask = 0xffffffffu >> ((4 - destinationWidth) * 8);
            const auto result = bus.transfer(bus.context, busAccess(address, part & mask, destinationWidth,
                                                                    destinationFc, true));
            clocks += 2 + result.waitCycles;
            if (result.status != M68k32::BusStatus::ok) return fail(0x10);
        }
    }

    if ((control & 0x0800) && (!single || !fromPeripheral)) channel.source += width;
    if ((control & 0x0400) && (!single || fromPeripheral)) channel.destination += width;
    if (!(channel.count -= width)) return fail(0x40);
    return clocks;
}

void Dma::advance(unsigned clocks, unsigned cpuInterruptMask, const DmaBus& bus) {
    if (stopped()) return;
    while (clocks) {
        unsigned next = channels.size();
        uint64_t elapsed = clocks;
        if (busyClocks) {
            elapsed = std::min(elapsed, busyClocks);
        } else {
            for (unsigned index = 0; index < channels.size(); ++index) {
                const auto& channel = channels[index];
                if (!ready(channel, cpuInterruptMask)) continue;
                if (channel.clocksUntilTransfer) {
                    elapsed = std::min(elapsed, channel.clocksUntilTransfer);
                    continue;
                }
                if (next == channels.size() || (channel.mode & 0x70) > (channels[next].mode & 0x70))
                    next = index;
            }
        }
        if (next != channels.size()) {
            auto& channel = channels[next];
            channel.requestEdge = false;
            busyClocks = transfer(next, bus);
            if (!(channel.control & 0x30)) {
                // The four internal bandwidth selections are 25%, 50%, 75%, and 100%.
                const unsigned quarters = ((channel.control >> 2) & 3) + 1;
                channel.clocksUntilTransfer = (busyClocks * 4 + quarters - 1) / quarters;
            }
            continue;
        }
        busyClocks -= std::min(busyClocks, elapsed);
        for (auto& channel : channels)
            channel.clocksUntilTransfer -= std::min(channel.clocksUntilTransfer, elapsed);
        clocks -= elapsed;
    }
}

void Dma::resetChannels() {
    busyClocks = 0;
    for (auto& channel : channels) {
        channel.vector = 15;
        channel.control = 0;
        channel.status = 0;
        channel.clocksUntilTransfer = 0;
        channel.requestEdge = false;
    }
}

Interrupt Dma::interrupt(unsigned index) const {
    const auto& channel = channels[index];
    if (stopped() || !(((channel.status & 0x40) && (channel.control & 0x4000)) ||
        ((channel.status & 0x38) && (channel.control & 0x2000)) ||
        ((channel.status & 0x04) && (channel.control & 0x8000))))
        return {};
    return {uint8_t(channel.vector >> 8), uint8_t(channel.mode & 15), uint8_t(channel.vector)};
}

}  // namespace Mc68349
