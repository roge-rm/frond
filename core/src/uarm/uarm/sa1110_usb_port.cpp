#include "sa1110_usb_port.h"

#include <algorithm>
#include <utility>

#include "sa1110_udc.h"

Sa1110UsbPort::Sa1110UsbPort(Sa1110Udc& udc, std::function<void()> peripheralChanged)
    : udc(udc), peripheralChanged(std::move(peripheralChanged)) {}

bool Sa1110UsbPort::enabled() const { return udc.hostEnabled(); }

bool Sa1110UsbPort::listening() const { return cable && enabled(); }

uint8_t Sa1110UsbPort::address() const {
    return addressStatusPending ? addressBeforeStatus : udc.hostAddress();
}

void Sa1110UsbPort::notifyHost() {
    if (notify) notify(notifyContext);
}

void Sa1110UsbPort::updateListening() {
    const bool present = listening();
    if (present && !wasListening) ++enableCount;
    if (!present) {
        controlStatusIn = false;
        addressStatusPending = false;
    }
    wasListening = present;
}

void Sa1110UsbPort::setCable(bool attached) {
    if (cable == attached) return;
    cable = attached;
    updateListening();
    notifyHost();
}

void Sa1110UsbPort::guestChanged() {
    updateListening();
    notifyHost();
}

void Sa1110UsbPort::replaced() {
    controlStatusIn = false;
    addressStatusPending = false;
    wasListening = false;
    updateListening();
    notifyHost();
}

bool Sa1110UsbPort::reset() {
    if (!listening()) return false;
    controlStatusIn = false;
    addressStatusPending = false;
    udc.busReset();
    if (peripheralChanged) peripheralChanged();
    return true;
}

UsbPacketResult Sa1110UsbPort::out(unsigned endpoint, const uint8_t* bytes, unsigned size, bool setup) {
    using Result = UsbPacketResult;
    if (!listening()) return Result::Disabled;
    if (!bytes && size) return Result::Unsupported;

    const auto response = udc.hostOutStatus(endpoint, size, setup);
    if (response == Result::Ack) {
        if (!udc.hostOut(endpoint, bytes, size, setup)) return Result::Nak;
        if (setup) {
            const bool noData = !bytes[6] && !bytes[7];
            controlStatusIn = !(bytes[0] & 0x80) || noData;
            addressBeforeStatus = address();
            // SET_ADDRESS answers the status token at the old address.
            addressStatusPending = bytes[0] == 0 && bytes[1] == 5 && bytes[2] < 128 &&
                                   !bytes[3] && !bytes[4] && !bytes[5] && noData;
        }
    } else if (response == Result::Stall) {
        udc.hostStall(endpoint);
    }
    if ((response == Result::Ack || response == Result::Stall) && peripheralChanged) peripheralChanged();
    return response;
}

UsbPacketResult Sa1110UsbPort::peekIn(unsigned endpoint, unsigned* size) const {
    if (!size) return UsbPacketResult::Unsupported;
    *size = 0;
    return listening() ? udc.hostInStatus(endpoint & 0x7f, *size, controlStatusIn) : UsbPacketResult::Disabled;
}

UsbPacketResult Sa1110UsbPort::in(unsigned endpoint, uint8_t* bytes, unsigned* size) {
    using Result = UsbPacketResult;
    if (!size) return Result::Unsupported;
    const unsigned capacity = *size;
    *size = 0;
    endpoint &= 0x7f;
    unsigned packetSize;
    const auto response = peekIn(endpoint, &packetSize);
    if (response == Result::Ack) {
        if (packetSize > capacity || (packetSize && !bytes)) return Result::Unsupported;
        std::vector<uint8_t> packet;
        if (!udc.hostIn(endpoint, packet, controlStatusIn)) return Result::Nak;
        if (!packet.empty()) std::copy(packet.begin(), packet.end(), bytes);
        *size = packet.size();
        if (!endpoint && controlStatusIn) {
            controlStatusIn = false;
            addressStatusPending = false;
        }
    } else if (response == Result::Stall) {
        udc.hostStall(endpoint);
    }
    if ((response == Result::Ack || response == Result::Stall) && peripheralChanged) peripheralChanged();
    return response;
}

UsbDevicePort Sa1110UsbPort::port() {
    static const UsbDevicePort::Operations operations{
        [](void* context) { return static_cast<Sa1110UsbPort*>(context)->reset(); },
        [](void*) { return false; }, // No frame number or SOF interrupt in the SA-1110 UDC.
        [](void* context) { return static_cast<Sa1110UsbPort*>(context)->enabled(); },
        [](void* context) { return static_cast<Sa1110UsbPort*>(context)->listening(); },
        [](void*) { return false; },
        [](void* context) { return static_cast<Sa1110UsbPort*>(context)->enableCount; },
        [](void* context) { return static_cast<Sa1110UsbPort*>(context)->address(); },
        [](void* context, void (*notify)(void*), void* data) {
            auto& self = *static_cast<Sa1110UsbPort*>(context);
            self.notify = notify;
            self.notifyContext = data;
        },
        [](void* context, const uint8_t* data) { return static_cast<Sa1110UsbPort*>(context)->out(0, data, 8, true); },
        [](void* context, const uint8_t* data, unsigned size) {
            return static_cast<Sa1110UsbPort*>(context)->out(0, data, size, false);
        },
        [](void* context, uint8_t* data, unsigned* size) {
            return static_cast<Sa1110UsbPort*>(context)->in(0, data, size);
        },
        [](void* context, uint8_t ep, const uint8_t* data, unsigned size) {
            return static_cast<Sa1110UsbPort*>(context)->out(ep, data, size, false);
        },
        [](void* context, uint8_t ep, uint8_t* data, unsigned* size) {
            return static_cast<Sa1110UsbPort*>(context)->in(ep, data, size);
        },
        [](void* context, uint8_t ep, unsigned* size) {
            return static_cast<Sa1110UsbPort*>(context)->peekIn(ep, size);
        },
    };
    return {this, operations};
}
