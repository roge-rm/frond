#include "sh7707_dmac.h"

#include "sh7707_intc.h"

#include <algorithm>

namespace Sh7707 {
namespace {

constexpr uint32_t base = 0x04000020;
constexpr uint32_t dmaor = 0x04000060;
constexpr uint32_t countMask = 0xffffff;
constexpr uint32_t controlMasks[] = {0x0003ff7f, 0x0003ff7f, 0x0008ff3f, 0x0010ff3f};
constexpr uint32_t transferEnd = 2;
constexpr uint32_t interruptEnable = 4;
constexpr uint32_t burst = 0x20;
constexpr uint32_t edge = 0x40;
constexpr uint32_t sourceReload = 0x80000;
constexpr uint32_t indirect = 0x100000;
constexpr unsigned dreqDelay = 3;
constexpr std::array<unsigned, 4> fixedPriority[] = {{0, 1, 2, 3}, {0, 2, 3, 1}, {2, 0, 1, 3}};

uint32_t accessMask(unsigned size) {
    if (size == 1) return 0xff;
    if (size == 2) return 0xffff;
    return 0xffffffff;
}

bool validAccess(uint32_t address, unsigned size) {
    return (size == 1 || size == 2 || size == 4) && (address & (size - 1)) == 0 &&
           address >= base && address <= dmaor + 3 && (size != 1 || (address & 0xc) == 0xc || address >= dmaor);
}

Dmac::Request requestOf(uint32_t control) {
    return static_cast<Dmac::Request>((control >> 8) & 15);
}

bool burstMode(uint32_t control) {
    const auto request = requestOf(control);
    // Serial peripherals can request only one transfer per bus grant.
    return (control & burst) && !(request >= Dmac::Request::irdaTx && request <= Dmac::Request::scifRx);
}

uint32_t adjust(uint32_t address, unsigned mode, unsigned size) {
    if (mode == 1) return address + size;
    if (mode == 2) return address - size;
    return address;
}

}  // namespace

bool Dmac::read(uint32_t address, unsigned size, uint32_t& value) {
    if (address >= 0x80000000 && address < 0xc0000000) address &= 0x1fffffff;
    if (!validAccess(address, size)) return false;
    const unsigned shift = (address & 3) * 8;
    uint32_t data;
    if (address >= dmaor) {
        if (size == 4 || shift >= 16) return false;
        data = operation;
        if (shift == 0) nmiRead = data & 2;
    } else {
        auto& ch = channels[(address - base) >> 4];
        switch ((address >> 2) & 3) {
            case 0: data = ch.source; break;
            case 1: data = ch.destination; break;
            case 2: data = ch.count; break;
            default:
                data = ch.control;
                if (shift == 0) ch.endRead = data & transferEnd;
                break;
        }
    }
    value = (data >> shift) & accessMask(size);
    return true;
}

bool Dmac::write(uint32_t address, unsigned size, uint32_t value) {
    if (address >= 0x80000000 && address < 0xc0000000) address &= 0x1fffffff;
    if (!validAccess(address, size)) return false;
    const unsigned shift = (address & 3) * 8;
    const uint32_t mask = accessMask(size) << shift;
    const uint32_t data = (value << shift) & mask;
    if (address >= dmaor) {
        if (size == 4 || shift >= 16) return false;
        const uint32_t merged = (operation & ~mask) | data;
        const bool clearNmi = nmiRead && !(merged & 2);
        operation = (merged & 0x301) | (clearNmi ? 0 : operation & 2);
        if (clearNmi) nmiRead = false;
        if (!(operation & 1)) {
            for (unsigned index = 0; index < channels.size(); ++index) cancel(index);
        }
        return true;
    }
    const unsigned index = (address - base) >> 4;
    auto& ch = channels[index];
    switch ((address >> 2) & 3) {
        case 0:
            ch.source = (ch.source & ~mask) | data;
            ch.reloadSource = ch.source;
            ch.reloadCount = 0;
            break;
        case 1: ch.destination = (ch.destination & ~mask) | data; break;
        case 2: ch.count = ((ch.count & ~mask) | data) & countMask; break;
        default: {
            const uint32_t old = ch.control;
            const uint32_t merged = (old & ~mask) | data;
            const bool clearEnd = ch.endRead && !(merged & transferEnd);
            ch.control = (merged & controlMasks[index] & ~transferEnd) | (clearEnd ? 0 : old & transferEnd);
            if (clearEnd) ch.endRead = false;
            if (!(ch.control & 1) || requestOf(old) != requestOf(ch.control)) cancel(index);
            break;
        }
    }
    return true;
}

bool Dmac::interrupt(unsigned channel) const {
    const auto flags = channels[channel].control;
    return (flags & (transferEnd | interruptEnable)) == (transferEnd | interruptEnable);
}

uint32_t Dmac::moduleInterrupts() const {
    uint32_t sources = 0;
    for (unsigned i = 0; i < channels.size(); ++i) {
        if (interrupt(i)) sources |= Intc::sourceBit(0x800 + i * 0x20);
    }
    return sources;
}

bool Dmac::idle(bool allowWaitingCmt) const {
    if (transferUnitActive()) return false;
    if ((operation & 3) != 1) return true;
    for (const auto& channel : channels) {
        if ((channel.control & 3) == 1 &&
            (!allowWaitingCmt || requestOf(channel.control) != Request::cmt ||
             channel.requests || channel.burstActive))
            return false;
    }
    return true;
}

bool Dmac::enabled(unsigned channel) const {
    return (operation & 3) == 1 && (channels[channel].control & 3) == 1;
}

void Dmac::cancel(unsigned index) {
    auto& ch = channels[index];
    ch.requests = 0;
    ch.burstActive = false;
    ch.reloadCount = 0;
}

void Dmac::nmi() {
    operation |= 2;
    nmiRead = false;
    for (unsigned index = 0; index < channels.size(); ++index) cancel(index);
}

void Dmac::setExternalRequest(unsigned channel, bool high) {
    if (channel >= externalHigh.size()) return;
    auto& ch = channels[channel];
    if (externalHigh[channel] && !high) {
        externalDelay[channel] = dreqDelay;
        if (enabled(channel) && requestOf(ch.control) == Request::external) ch.requests = 1;
    }
    if (high && requestOf(ch.control) == Request::external && !(ch.control & edge)) ch.burstActive = false;
    externalHigh[channel] = high;
}

bool Dmac::queue(Request request, uint64_t pulses) {
    if (!pulses) return false;
    bool becamePending = false;
    for (unsigned index = 0; index < channels.size(); ++index) {
        auto& ch = channels[index];
        if (enabled(index) && requestOf(ch.control) == request) {
            becamePending |= ch.requests == 0;
            ch.requests += std::min(pulses, uint64_t(countMask + 1) - ch.requests);
        }
    }
    return becamePending;
}

void Dmac::setRequest(Request request, bool high) {
    const uint16_t bit = uint16_t(1) << static_cast<unsigned>(request);
    if (high && !(sourceLevels & bit)) queue(request, 1);
    sourceLevels = high ? sourceLevels | bit : sourceLevels & ~bit;
}

void Dmac::setPeripheralRequests(uint16_t levels) {
    constexpr auto firstSource = unsigned(Request::irdaTx);
    constexpr auto lastSource = unsigned(Request::adc);
    constexpr uint16_t mask = (2u << lastSource) - (1u << firstSource);
    const uint16_t rising = levels & mask & ~sourceLevels;
    sourceLevels = (sourceLevels & ~mask) | (levels & mask);
    if (!rising) return;
    for (unsigned bit = firstSource; bit <= lastSource; ++bit) {
        if (rising & (1u << bit)) queue(Request(bit), 1);
    }
}

bool Dmac::requestCmt(uint64_t matches) { return queue(Request::cmt, matches); }

bool Dmac::ready(unsigned channel) const {
    if (!enabled(channel)) return false;
    const auto& ch = channels[channel];
    switch (requestOf(ch.control)) {
        case Request::automatic: return true;
        case Request::external:
            return channel < externalHigh.size() &&
                   ((ch.control & edge) ? (ch.requests || ch.burstActive) : !externalHigh[channel]);
        default: return ch.requests || ch.burstActive;
    }
}

bool Dmac::transfer(unsigned index, const Sh3::Bus& bus) {
    auto& ch = channels[index];
    const unsigned sizeCode = (ch.control >> 3) & 3;
    const unsigned sm = (ch.control >> 12) & 3;
    const unsigned dm = (ch.control >> 14) & 3;
    if (sizeCode == 3 || sm == 3 || dm == 3) return false;

    const unsigned size = 1u << sizeCode;
    uint32_t source = ch.source;
    uint32_t value;
    if ((ch.control & indirect) && !bus.read(bus.context, source, 4, source)) return false;
    if (!bus.read(bus.context, source, size, value) ||
        !bus.write(bus.context, ch.destination, size, value))
        return false;

    finishTransfer(index, size, ch.control);
    return true;
}

void Dmac::finishTransfer(unsigned index, unsigned size, uint32_t control, bool signalEnd) {
    auto& ch = channels[index];
    const unsigned sm = (control >> 12) & 3;
    const unsigned dm = (control >> 14) & 3;
    ch.source = adjust(ch.source, sm, control & indirect ? 4 : size);
    ch.destination = adjust(ch.destination, dm, size);
    ch.count = (ch.count - 1) & countMask;
    if ((control & sourceReload) && ++ch.reloadCount == 4) {
        ch.source = ch.reloadSource;
        ch.reloadCount = 0;
    }
    if (!ch.count && signalEnd) {
        if ((ch.control & (transferEnd | interruptEnable)) == interruptEnable) irqChanged = true;
        ch.control |= transferEnd;
        ch.endRead = false;
        cancel(index);
    }
}

void Dmac::advance(uint64_t busCycles, const Sh3::Bus& bus, Acknowledge ack, void* context) {
    const unsigned priority = (operation >> 8) & 3;
    auto& order = priority == 3 ? roundRobin : fixedPriority[priority];
    while (busCycles--) {
        const auto chosen = std::find_if(order.begin(), order.end(), [&](unsigned i) { return ready(i); });
        if (chosen == order.end()) return;
        const unsigned index = *chosen;
        auto& ch = channels[index];
        const Request request = requestOf(ch.control);
        const bool consume = ch.requests && !ch.burstActive;
        const bool holdBus = (ch.control & burst) && (request != Request::external || (ch.control & edge));
        if (!transfer(index, bus)) return;
        if (!(ch.control & transferEnd)) {
            if (consume) --ch.requests;
            ch.burstActive = holdBus;
        }
        if (ack && (!holdBus || (ch.control & transferEnd))) ack(context, request);
        if (priority == 3) {
            const auto position = roundRobin.begin() + (chosen - order.begin());
            std::rotate(position, position + 1, roundRobin.end());
        }
    }
}

bool Dmac::timedReady(unsigned index) const {
    if (!ready(index)) return false;
    const auto control = channels[index].control;
    if (((control >> 3) & 3) == 3 || ((control >> 12) & 3) == 3 || ((control >> 14) & 3) == 3)
        return false;
    return requestOf(control) != Request::external || !externalDelay[index];
}

unsigned Dmac::timedChannel(bool cpuWaiting) const {
    if ((operation & 3) != 1) return channels.size();
    if (yieldToCpu && cpuWaiting) {
        bool ownsBurst = false;
        for (unsigned i = 0; i < channels.size(); ++i)
            ownsBurst |= channels[i].burstActive && timedReady(i);
        if (!ownsBurst) return channels.size();
    }
    const unsigned priority = (operation >> 8) & 3;
    const auto& order = priority == 3 ? roundRobin : fixedPriority[priority];
    const auto chosen = std::find_if(order.begin(), order.end(), [&](unsigned i) { return timedReady(i); });
    return chosen == order.end() ? channels.size() : *chosen;
}

bool Dmac::busRequested(bool cpuWaiting) const {
    return timed.phase != TransferPhase::idle || timedChannel(cpuWaiting) != channels.size();
}

bool Dmac::longBurstPending() const {
    if ((operation & 3) != 1) return false;
    // Leave larger bursts to the scheduler so one CPU step cannot monopolise the host.
    constexpr unsigned maxUnitsPerStep = 256;
    const auto longBurst = [](const Channel& channel, uint32_t control) {
        return burstMode(control) && (!channel.count || channel.count > maxUnitsPerStep);
    };
    for (unsigned i = 0; i < channels.size(); ++i) {
        const auto& channel = channels[i];
        if (channel.burstActive && longBurst(channel, channel.control) && timedReady(i))
            return true;
    }
    if (transferUnitActive()) return longBurst(channels[timed.channel], timed.control);
    const unsigned next = timedChannel(true);
    return next < channels.size() && longBurst(channels[next], channels[next].control);
}

uint64_t Dmac::requestClockLimit() const {
    if (!(externalDelay[0] | externalDelay[1])) return UINT64_MAX;
    uint64_t limit = UINT64_MAX;
    for (auto delay : externalDelay)
        if (delay) limit = std::min<uint64_t>(limit, delay);
    return limit;
}

void Dmac::advanceRequestClocks(uint64_t busCycles) {
    if (!(externalDelay[0] | externalDelay[1])) return;
    for (auto& delay : externalDelay) delay -= std::min<uint64_t>(delay, busCycles);
}

void Dmac::finishTimedTransfer(Acknowledge ack, void* context) {
    const auto index = timed.channel;
    auto& ch = channels[index];
    const bool consume = ch.requests && !ch.burstActive;
    const auto request = requestOf(timed.control);
    const bool holdBus = burstMode(timed.control);
    const bool continuing = enabled(index) && requestOf(ch.control) == request;
    finishTransfer(index, timed.size, timed.control, continuing);
    if (continuing && enabled(index)) {
        if (consume) --ch.requests;
        ch.burstActive = holdBus &&
                         (request != Request::external || (timed.control & edge) || !externalHigh[index]);
    }
    yieldToCpu = true;
    timed = {};
    if (ack && (!ch.burstActive || !ready(index))) ack(context, request);
    if ((operation & 0x300) == 0x300) {
        const auto chosen = std::find(roundRobin.begin(), roundRobin.end(), index);
        std::rotate(chosen, chosen + 1, roundRobin.end());
    }
}

void Dmac::advanceBusCycle(const Sh3::Bus& bus, Acknowledge ack, void* context, AccessCycles cost) {
    if (timed.phase == TransferPhase::idle) {
        const auto index = timedChannel(false);
        if (index == channels.size()) return;
        const auto& ch = channels[index];
        const auto control = ch.control;
        const unsigned sizeCode = (control >> 3) & 3;
        const auto phase = control & indirect ? TransferPhase::indirectAddress : TransferPhase::read;
        timed = {phase, index, 0, 1u << sizeCode, ch.source, ch.destination, control, 0};
    }
    if (timed.phase == TransferPhase::indirectWait) {
        timed.phase = TransferPhase::read;
        return;
    }

    const bool write = timed.phase == TransferPhase::write;
    const bool indirectAddress = timed.phase == TransferPhase::indirectAddress;
    const auto address = write ? timed.destination : timed.source;
    const unsigned size = indirectAddress ? 4 : timed.size;
    if (!timed.cyclesRemaining)
        timed.cyclesRemaining = std::max(1u, cost(context, address, size, write));
    if (--timed.cyclesRemaining) return;

    if (write) {
        if (bus.write(bus.context, address, size, timed.value)) finishTimedTransfer(ack, context);
        else timed = {};
        return;
    }
    auto& result = indirectAddress ? timed.source : timed.value;
    if (!bus.read(bus.context, address, size, result)) {
        timed = {};
        return;
    }
    timed.phase = indirectAddress ? TransferPhase::indirectWait : TransferPhase::write;
}

}  // namespace Sh7707
