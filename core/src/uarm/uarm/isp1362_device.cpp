#include "isp1362_device.h"

#include <cstring>
#include <utility>

namespace {
// Status bits of an endpoint.
constexpr uint8_t stalledBit = 0x80, secondFull = 0x40, firstFull = 0x20, dataPid = 0x10, overwrittenBit = 0x08,
                  setupBit = 0x04, cpuBuffer = 0x02;
constexpr uint16_t chipId = 0x3630, unlockCode = 0xaa37;
}  // namespace

Isp1362DeviceHalf::Isp1362DeviceHalf(std::function<void(bool)> line) : line(std::move(line)) { Reset(); }

void Isp1362DeviceHalf::Reset() {
    const bool was = Listening();
    endpoints = {};
    plain.fill(0);
    interrupts = enable = 0;
    mode = frame = index = 0;
    command = address = pendingAddress = 0;
    addressPending = setupLocked = setupPacket = controlActive = false;
    ListeningChanged(was);
    UpdateLine();
}

void Isp1362DeviceHalf::UpdateLine() { line(!((mode & interruptsOn) && (interrupts & enable))); }

void Isp1362DeviceHalf::ListeningChanged(bool was) {
    if (!was && Listening()) ++enableCount;
}

void Isp1362DeviceHalf::SetCable(bool attached) {
    const bool was = Listening();
    cable = attached;
    ListeningChanged(was);
    if (notify) notify(notifyContext);
}

uint8_t Isp1362DeviceHalf::Status(unsigned number) const {
    const Endpoint& e = endpoints[number];
    const unsigned buffers = Buffers(e);
    bool full[2]{};
    for (unsigned i = 0; i < e.count; ++i) full[(e.head + i) % buffers] = true;
    const unsigned cpu = number == controlIn || (number > controlIn && Sends(e)) ? (e.head + e.count) % buffers : e.head;
    return uint8_t((e.stalled ? stalledBit : 0) | (full[1] ? secondFull : 0) | (full[0] ? firstFull : 0) |
                   (e.last & dataPid) | (e.overwritten ? overwrittenBit : 0) |
                   (number == controlOut && setupPacket ? setupBit : 0) | (cpu ? cpuBuffer : 0));
}

void Isp1362DeviceHalf::Command(uint8_t value) {
    command = value;
    index = 0;
    const unsigned number = value & 0xf;
    Endpoint& e = endpoints[number];
    switch (value & 0xf0) {
        case 0x40: e.stalled = true; break;
        case 0x80:
            e.stalled = e.toggle = false;
            e.head = e.count = 0;
            break;
        case 0x60:
            // The buffer just written can go out.
            if (number == controlIn && setupLocked) break;
            if (e.count < Buffers(e)) ++e.count;
            break;
        case 0x70:
            // The packet just read is done with. A SETUP stays until it is acknowledged.
            if ((number == controlOut && setupLocked) || !e.count) break;
            e.head = uint8_t((e.head + 1) % Buffers(e));
            --e.count;
            if (number == controlOut) setupPacket = false;
            break;
        case 0xf0:
            if (value == 0xf4) setupLocked = false;
            if (value == 0xf6) Reset();
            break;
        default: break;
    }
    if (notify) notify(notifyContext);
}

uint16_t Isp1362DeviceHalf::ReadData() {
    const unsigned at = index++, number = command & 0xf;
    Endpoint& e = endpoints[number];
    switch (command & 0xf0) {
        case 0x10: {
            // The length, then the oldest packet.
            if (!e.count) return 0;
            const unsigned size = e.size[e.head], from = (at - 1) * 2;
            if (!at) return uint16_t(size);
            if (from >= size) return 0;
            const auto& data = e.data[e.head];
            return uint16_t(data[from] | (from + 1 < size ? data[from + 1] << 8 : 0));
        }
        case 0x30: return e.config;
        case 0x50: {
            const uint8_t status = Status(number);
            interrupts &= ~(0x100u << number);
            e.unread = e.overwritten = false;
            UpdateLine();
            return status;
        }
        case 0xd0: return Status(number);
        case 0xa0: return e.last & 1;
        default: break;
    }
    switch (command) {
        case 0xb5: return chipId;
        case 0xb4: return frame;
        case 0xb7: return uint16_t(address);
        case 0xb9: return mode;
        case 0xc0:
            if (at == 0) {
                const uint16_t low = uint16_t(interrupts);
                interrupts &= ~0xffu;
                UpdateLine();
                return low;
            }
            return at == 1 ? uint16_t(interrupts >> 16) : 0;
        case 0xc3: return at == 0 ? uint16_t(enable) : at == 1 ? uint16_t(enable >> 16) : 0;
        default: return plain[command / 2];
    }
}

void Isp1362DeviceHalf::WriteData(uint16_t value) {
    const unsigned at = index++, number = command & 0xf;
    Endpoint& e = endpoints[number];
    switch (command & 0xf0) {
        case 0x00: {
            // The length, then the packet, into the next free buffer.
            const unsigned slot = (e.head + e.count) % Buffers(e), to = (at - 1) * 2;
            if (e.count >= Buffers(e)) return;
            if (!at) e.size[slot] = uint16_t(std::min<unsigned>(value, Capacity(e)));
            else if (to < e.size[slot]) {
                e.data[slot][to] = uint8_t(value);
                e.data[slot][to + 1] = uint8_t(value >> 8);
            }
            return;
        }
        case 0x20:
            e.config = uint8_t(value);
            e.head = e.count = 0;
            e.toggle = e.stalled = false;
            return;
        default: break;
    }
    switch (command) {
        case 0xb6:
            // SET_ADDRESS is answered at the old address.
            if (controlActive) {
                pendingAddress = uint8_t(value);
                addressPending = true;
            } else address = uint8_t(value);
            return;
        case 0xb8: {
            const bool was = Listening();
            mode = value;
            ListeningChanged(was);
            UpdateLine();
            if (notify) notify(notifyContext);
            return;
        }
        case 0xc2:
            if (at == 0) enable = (enable & 0xffff0000) | value;
            else if (at == 1) enable = (enable & 0xffff) | uint32_t(value) << 16;
            UpdateLine();
            return;
        case 0xb0:
            if (value == unlockCode) return;
            [[fallthrough]];
        default: plain[command / 2] = value; return;
    }
}

void Isp1362DeviceHalf::Complete(unsigned number) {
    Endpoint& e = endpoints[number];
    e.last = uint8_t(1 | (e.toggle ? dataPid : 0));
    e.unread = true;
    e.toggle = !e.toggle;
    interrupts |= 0x100u << number;
    UpdateLine();
}

void Isp1362DeviceHalf::BusReset() {
    for (auto& e : endpoints) {
        e.head = e.count = e.last = 0;
        e.stalled = e.toggle = e.unread = e.overwritten = false;
    }
    setupLocked = setupPacket = controlActive = addressPending = false;
    address = 0x80;
    interrupts = busReset;
    UpdateLine();
}

UsbPacketResult Isp1362DeviceHalf::HostSetup(const uint8_t* data) {
    if (!Listening()) return R::Timeout;
    // A SETUP is always taken, and nothing else moves on the control endpoint until it is acknowledged.
    Endpoint& out = endpoints[controlOut];
    Endpoint& in = endpoints[controlIn];
    out.overwritten = out.unread;
    std::memcpy(out.data[0].data(), data, 8);
    out.size[0] = 8;
    out.head = 0;
    out.count = 1;
    out.stalled = in.stalled = false;
    in.head = in.count = 0;
    out.toggle = false;
    in.toggle = true;
    setupLocked = setupPacket = controlActive = true;
    addressPending = false;
    Complete(controlOut);
    return R::Ack;
}

UsbPacketResult Isp1362DeviceHalf::HostOut(unsigned number, const uint8_t* data, unsigned size) {
    if (!Listening()) return R::Timeout;
    Endpoint& e = endpoints[number];
    if (e.stalled) return R::Stall;
    if (size > Capacity(e)) return R::Unsupported;
    if ((number == controlOut && setupLocked) || e.count >= Buffers(e)) return R::Nak;
    const unsigned slot = (e.head + e.count) % Buffers(e);
    if (size) std::memcpy(e.data[slot].data(), data, size);
    e.size[slot] = uint16_t(size);
    ++e.count;
    if (number == controlOut) setupPacket = false;
    Complete(number);
    return R::Ack;
}

UsbPacketResult Isp1362DeviceHalf::HostIn(unsigned number, uint8_t* data, unsigned* size, bool take) {
    if (!Listening()) return R::Timeout;
    Endpoint& e = endpoints[number];
    if (e.stalled) return R::Stall;
    if ((number == controlIn && setupLocked) || !e.count) return R::Nak;
    *size = e.size[e.head];
    if (!take) return R::Ack;
    if (*size) std::memcpy(data, e.data[e.head].data(), *size);
    e.head = uint8_t((e.head + 1) % Buffers(e));
    --e.count;
    Complete(number);
    if (number == controlIn) {
        controlActive = false;
        if (addressPending) {
            addressPending = false;
            address = pendingAddress;
        }
    }
    return R::Ack;
}

unsigned Isp1362DeviceHalf::Find(uint8_t endpoint, bool in) const {
    const unsigned number = (endpoint & 0x7f) + 1u;
    if (number < 2 || number >= endpointCount) return 0;
    const Endpoint& e = endpoints[number];
    return Usable(e) && Sends(e) == in ? number : 0;
}

UsbDevicePort Isp1362DeviceHalf::Port() {
    using Self = Isp1362DeviceHalf;
    static const UsbDevicePort::Operations ops{
        [](void* p) {
            auto& self = *static_cast<Self*>(p);
            if (!self.Listening()) return false;
            self.BusReset();
            return true;
        },
        [](void* p) {
            auto& self = *static_cast<Self*>(p);
            self.frame = (self.frame + 1) & 0x7ff;
            return false;
        },
        [](void* p) { return static_cast<Self*>(p)->Listening(); },
        [](void* p) { return static_cast<Self*>(p)->Listening(); },
        [](void*) { return false; },
        [](void* p) { return static_cast<Self*>(p)->enableCount; },
        [](void* p) {
            const auto& self = *static_cast<Self*>(p);
            return uint8_t(self.address & 0x80 ? self.address & 0x7f : 0xff);
        },
        [](void* p, void (*notify)(void*), void* context) {
            static_cast<Self*>(p)->notify = notify;
            static_cast<Self*>(p)->notifyContext = context;
        },
        [](void* p, const uint8_t* data) { return static_cast<Self*>(p)->HostSetup(data); },
        [](void* p, const uint8_t* data, unsigned size) { return static_cast<Self*>(p)->HostOut(controlOut, data, size); },
        [](void* p, uint8_t* data, unsigned* size) { return static_cast<Self*>(p)->HostIn(controlIn, data, size, true); },
        [](void* p, uint8_t endpoint, const uint8_t* data, unsigned size) {
            auto& self = *static_cast<Self*>(p);
            const unsigned number = self.Find(endpoint, false);
            return number ? self.HostOut(number, data, size) : R::Timeout;
        },
        [](void* p, uint8_t endpoint, uint8_t* data, unsigned* size) {
            auto& self = *static_cast<Self*>(p);
            const unsigned number = self.Find(endpoint, true);
            return number ? self.HostIn(number, data, size, true) : R::Timeout;
        },
        [](void* p, uint8_t endpoint, unsigned* size) {
            auto& self = *static_cast<Self*>(p);
            const unsigned number = self.Find(endpoint, true);
            return number ? self.HostIn(number, nullptr, size, false) : R::Timeout;
        },
        [](void* p, uint8_t endpoint, unsigned) {
            auto& self = *static_cast<Self*>(p);
            const unsigned number = self.Find(endpoint, false);
            return !number || self.endpoints[number].count < Buffers(self.endpoints[number]);
        }};
    return {this, ops};
}
