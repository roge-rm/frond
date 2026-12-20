#include "sa1110_udc.h"

namespace {
constexpr uint8_t outReady = 1, inReady = 2, controlSentStall = 4, controlForceStall = 8;
constexpr uint8_t dataEnd = 0x10, setupEnd = 0x20;
constexpr uint8_t outSentStall = 8, outForceStall = 0x10, inSentStall = 0x10, inForceStall = 0x20;
constexpr uint8_t packetComplete = 2, inUnderrun = 8;
constexpr uint8_t irqControl = 1, irqOut = 2, irqIn = 4, irqReset = 0x20;
}

bool Sa1110Udc::interrupt() const {
    const unsigned masked = ((control >> 3) & 0x0f) |
                            ((control & 4) ? 0x10 : 0) | ((control & 0x80) ? 0x20 : 0);
    return enabled() && (status & ~masked);
}

void Sa1110Udc::busReset() {
    const uint8_t oldControl = control;
    *this = {};
    control = oldControl;
    status = irqReset;
}

UsbPacketResult Sa1110Udc::hostOutStatus(unsigned endpoint, unsigned size, bool setup) const {
    using Result = UsbPacketResult;
    if (!enabled()) return Result::Disabled;
    if (endpoint == 0) {
        if (setup) return size == 8 ? Result::Ack : Result::Unsupported;
        if (size > 8) return Result::Unsupported;
        if (ep0 & (controlForceStall | controlSentStall)) return Result::Stall;
        return ep0 & outReady ? Result::Nak : Result::Ack;
    }
    if (endpoint != 1 || setup || size > unsigned(outMax) + 1) return Result::Unsupported;
    if (ep1 & (outForceStall | outSentStall)) return Result::Stall;
    return ep1 & packetComplete ? Result::Nak : Result::Ack;
}

UsbPacketResult Sa1110Udc::hostInStatus(unsigned endpoint, unsigned& size, bool statusIn) const {
    using Result = UsbPacketResult;
    size = 0;
    if (!enabled()) return Result::Disabled;
    if (endpoint == 0) {
        if (ep0 & (controlForceStall | controlSentStall)) return Result::Stall;
        if (ep0 & outReady) return Result::Nak;
        if (ep0 & inReady) {
            size = controlIn.size();
            return Result::Ack;
        }
        // An empty EP0 IN status packet may be armed by DE alone.
        return statusIn && (ep0 & dataEnd) ? Result::Ack : Result::Nak;
    }
    if (endpoint != 2) return Result::Unsupported;
    if (ep2 & (inForceStall | inSentStall)) return Result::Stall;
    // This controller does not send a bulk zero-length packet from an empty TX FIFO.
    if ((ep2 & packetComplete) || bulkIn.empty()) return Result::Nak;
    size = bulkIn.size();
    return Result::Ack;
}

void Sa1110Udc::hostStall(unsigned endpoint) {
    if (endpoint == 0) {
        ep0 = (ep0 & ~controlForceStall) | controlSentStall;
        status |= irqControl;
    } else if (endpoint == 1) {
        ep1 |= outSentStall | packetComplete;
        status |= irqOut;
    } else if (endpoint == 2) {
        ep2 |= inSentStall | packetComplete;
        status |= irqIn;
    }
}

bool Sa1110Udc::hostOut(unsigned endpoint, const uint8_t* data, unsigned size, bool setup) {
    if ((size && !data) || hostOutStatus(endpoint, size, setup) != UsbPacketResult::Ack) return false;
    if (endpoint == 0) {
        if (!setup && !size && (ep0 & dataEnd)) {
            ep0 &= ~dataEnd;
            status |= irqControl;
            return true;
        }
        if (setup) {
            if (ep0 & (outReady | inReady)) ep0 |= setupEnd;
            ep0 &= ~(inReady | controlForceStall | dataEnd);
            controlIn.clear();
        }
        controlOut.clear();
        if (size) controlOut.assign(data, data + size);
        controlRead = 0;
        ep0 |= outReady;
        status |= irqControl;
        return true;
    }
    bulkOut.clear();
    if (size) bulkOut.assign(data, data + size);
    bulkRead = 0;
    ep1 |= packetComplete;
    status |= irqOut;
    return true;
}

bool Sa1110Udc::hostIn(unsigned endpoint, std::vector<uint8_t>& packet, bool statusIn) {
    unsigned size;
    if (hostInStatus(endpoint, size, statusIn) != UsbPacketResult::Ack) return false;
    if (endpoint == 0) {
        if (ep0 & inReady) packet.swap(controlIn);
        else packet.clear();
        controlIn.clear();
        ep0 &= ~inReady;
        if (statusIn) ep0 &= ~dataEnd;
        status |= irqControl;
        return true;
    }
    packet.swap(bulkIn);
    bulkIn.clear();
    ep2 |= packetComplete;
    status |= irqIn;
    return true;
}

bool Sa1110Udc::dmaReady(bool receive) const {
    if (!enabled()) return false;
    return receive ? bulkRead < bulkOut.size() :
                     !(ep2 & packetComplete) && bulkIn.size() <= inMax;
}

bool Sa1110Udc::access(unsigned offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            if (write) control = value & 0xfd;
            else value = control | (enabled() ? 2 : 0);
            return true;
        case 0x04:
            if (write) address = value & 0x7f;
            else value = address;
            return true;
        case 0x08:
            if (write) outMax = value;
            else value = outMax;
            return true;
        case 0x0c:
            if (write) inMax = value;
            else value = inMax;
            return true;
        case 0x10:
            if (!write) value = ep0;
            else {
                ep0 |= value & (inReady | controlForceStall | dataEnd);
                ep0 &= ~(value & controlSentStall);
                if (value & 0x40) {
                    ep0 &= ~outReady;
                    controlOut.clear();
                    controlRead = 0;
                }
                if (value & 0x80) ep0 &= ~setupEnd;
            }
            return true;
        case 0x14:
            if (write) {
                ep1 = (ep1 & ~0x10) | (value & 0x10);
                if (value & packetComplete) {
                    ep1 &= ~packetComplete;
                    bulkOut.clear();
                    bulkRead = 0;
                }
                ep1 &= ~(value & 8);
            } else {
                const auto available = bulkOut.size() - bulkRead;
                value = ep1 | (available ? 0x20 : 0) | (available >= 12 ? 1 : 0);
            }
            return true;
        case 0x18:
            if (write) {
                ep2 = (ep2 & ~0x20) | (value & 0x20);
                ep2 &= ~(value & (packetComplete | inUnderrun | 0x10));
            } else value = ep2 | (bulkIn.size() <= 8 ? 1 : 0);
            return true;
        case 0x1c:
            if (write) {
                if (controlIn.size() < 8) controlIn.push_back(value);
            } else value = controlRead < controlOut.size() ? controlOut[controlRead++] : 0;
            return true;
        case 0x20:
            if (write) return false;
            // The bidirectional FIFO reports the count for its current transfer direction.
            value = ep0 & outReady ? controlOut.size() - controlRead : controlIn.size();
            return true;
        case 0x28:
            if (write) {
                if (dmaReady(false)) bulkIn.push_back(value);
            } else value = bulkRead < bulkOut.size() ? bulkOut[bulkRead++] : 0;
            return true;
        case 0x30:
            if (write) status &= ~value;
            else value = status;
            return true;
        default:
            return false;
    }
}
