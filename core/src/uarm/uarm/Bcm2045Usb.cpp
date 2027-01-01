#include "Bcm2045Usb.h"

namespace {
constexpr uint8_t command = 1, aclData = 2, event = 4;
constexpr unsigned controlPacket = 64, eventPacket = 16, dataPacket = 64;
constexpr uint8_t eventIn = 0x81, dataIn = 0x82, dataOut = 0x02, voiceIn = 0x83, voiceOut = 0x03;

// btceusb.dll takes any device of this class and reads the endpoints by their types.
// ASSUMPTION "rx5915 Bluetooth IDs": Broadcom's own, for a BCM2045.
constexpr uint8_t deviceDescriptor[] = {18, 1, 0, 2, 224, 1, 1, controlPacket, 0x5c, 0x0a, 0x39, 0x20, 0, 1, 0, 0, 0, 1};

std::vector<uint8_t> configuration() {
    std::vector<uint8_t> bytes{9, 2, 0, 0, 2, 1, 0, 0xe0, 0,
                               9, 4, 0, 0, 3, 224, 1, 1, 0,
                               7, 5, eventIn, 3, eventPacket, 0, 1,
                               7, 5, dataIn, 2, dataPacket, 0, 0,
                               7, 5, dataOut, 2, dataPacket, 0, 0};
    // The voice packet sizes the HCI specification gives.
    constexpr uint8_t voice[] = {0, 9, 17, 25, 33, 49};
    for (uint8_t i = 0; i < sizeof voice; ++i)
        bytes.insert(bytes.end(), {9, 4, 1, i, 2, 224, 1, 1, 0,
                                   7, 5, voiceIn, 1, voice[i], 0, 1, 7, 5, voiceOut, 1, voice[i], 0, 1});
    bytes[2] = uint8_t(bytes.size());
    return bytes;
}
}

int Bcm2045Usb::Pipe::read(uint8_t* data, unsigned length, unsigned packet) {
    if (frames.empty()) return nak;
    const auto& frame = frames.front();
    const unsigned count = std::min<size_t>({length, packet, frame.size() - sent});
    std::copy_n(frame.begin() + sent, count, data);
    sent += count;
    // A frame that fills its last packet is followed by an empty one, as the driver takes a short packet for its end.
    if (count < packet && sent == frame.size()) {
        frames.pop_front();
        sent = 0;
    }
    return int(count);
}

void Bcm2045Usb::ClearData() {
    incoming.clear();
    acl.clear();
    events.clear();
    received.clear();
}

void Bcm2045Usb::Reset() {
    bus = {};
    ClearData();
}

void Bcm2045Usb::Poll(bool power, uint64_t now) {
    if (paused) return;
    if (power != powered) {
        powered = power;
        Reset();
    }
    radio.Poll(power, now);
}

bool Bcm2045Usb::HostWake(uint64_t now) {
    if (!powered || paused || !bus.configuration) return false;
    radio.Poll(true, now);
    Collect();
    return !events.frames.empty() || !received.frames.empty();
}

bool Bcm2045Usb::SetBackend(const std::string& endpoint, std::string& error) {
    if (!radio.SetBackend(endpoint, address, error)) return false;
    ClearData();
    return true;
}

void Bcm2045Usb::StateReplaced() {
    ClearData();
    radio.StateReplaced(powered, address);
}

void Bcm2045Usb::take(const Bcm2045Usb& other, bool power) {
    if (other.address != Address{}) address = other.address;
    bus = other.bus;
    powered = power;
}

void Bcm2045Usb::Send(uint8_t type, const std::vector<uint8_t>& bytes) {
    radio.Write(type);
    for (const uint8_t byte : bytes) radio.Write(byte);
}

// Sorts the chip's stream onto the two pipes, one whole frame at a time.
void Bcm2045Usb::Collect() {
    while (events.frames.size() + received.frames.size() < maxWaiting) {
        const auto value = radio.Read();
        if (value > UINT8_MAX) return;
        incoming.push_back(uint8_t(value));
        const size_t header = incoming[0] == event ? 3 : incoming[0] == aclData ? 5 : 4;
        if (incoming.size() < header) continue;
        const size_t size = incoming[0] == aclData ? incoming[3] | incoming[4] << 8 : incoming[header - 1];
        if (incoming.size() < header + size) continue;
        if (incoming[0] == event) events.frames.emplace_back(incoming.begin() + 1, incoming.end());
        else if (incoming[0] == aclData) received.frames.emplace_back(incoming.begin() + 1, incoming.end());
        incoming.clear();
    }
}

int Bcm2045Usb::Setup(const uint8_t* packet, unsigned length) {
    if (length != 8) return stall;
    const unsigned type = packet[0], request = packet[1], value = packet[2] | packet[3] << 8;
    const unsigned index = packet[4] | packet[5] << 8, expected = packet[6] | packet[7] << 8;
    bus.nextAddress = bus.address;
    bus.nextConfiguration = bus.configuration;
    bus.nextVoice = bus.voice;
    bus.phase = Phase::idle;
    bus.data.clear();
    bus.sent = bus.expected = 0;
    bus.zero = false;
    const auto reply = [&](std::vector<uint8_t> bytes) {
        bus.data = std::move(bytes);
        if (bus.data.size() > expected) bus.data.resize(expected);
        bus.zero = bus.data.size() < expected && bus.data.size() % controlPacket == 0;
        bus.phase = bus.data.empty() && !bus.zero ? Phase::statusOut : Phase::dataIn;
        return 8;
    };
    if (type == 0x80 && request == 6 && value == 0x100) {
        std::vector<uint8_t> descriptor(std::begin(deviceDescriptor), std::end(deviceDescriptor));
        descriptor[10] = uint8_t(product);
        descriptor[11] = uint8_t(product >> 8);
        return reply(std::move(descriptor));
    }
    if (type == 0x80 && request == 6 && value == 0x200) return reply(configuration());
    if (request == 0 && type == 0x80) return reply({1, 0});
    if (request == 0 && (type == 0x81 || type == 0x82)) return reply({0, 0});
    if (type == 0x80 && request == 8) return reply({bus.configuration});
    if (type == 0x81 && request == 10 && index < 2) return reply({index ? bus.voice : uint8_t(0)});
    // An HCI command. btceusb.dll sends all zeros after the type.
    if (type == 0x20 && bus.configuration && expected >= minCommand && expected <= maxCommand) {
        bus.expected = uint16_t(expected);
        bus.phase = Phase::dataOut;
        return 8;
    }
    if (expected) return stall;
    const bool knownEndpoint = index == eventIn || index == dataIn || index == dataOut || index == voiceIn || index == voiceOut;
    if (type == 0 && request == 5 && value < 128) bus.nextAddress = uint8_t(value);
    else if (type == 0 && request == 9 && value <= 1) bus.nextConfiguration = uint8_t(value);
    else if (type == 1 && request == 11 && bus.configuration && index < 2 && value <= (index ? 5u : 0u)) {
        if (index) bus.nextVoice = uint8_t(value);
    } else if (type == 0 && (request == 1 || request == 3) && value == 1) {}
    else if (type == 2 && request == 1 && !value && knownEndpoint) {}
    else return stall;
    bus.phase = Phase::statusIn;
    return 8;
}

int Bcm2045Usb::Control(unsigned pid, uint8_t* data, unsigned length) {
    if (pid == 0) return Setup(data, length);
    if (pid == 2 && bus.phase == Phase::dataIn) {
        const unsigned count = std::min<size_t>({length, controlPacket, bus.data.size() - bus.sent});
        std::copy_n(bus.data.begin() + bus.sent, count, data);
        bus.sent += uint16_t(count);
        if (!count) bus.zero = false;
        if (bus.sent == bus.data.size() && !bus.zero) bus.phase = Phase::statusOut;
        return int(count);
    }
    if (pid == 1 && bus.phase == Phase::dataOut) {
        if (!length || bus.data.size() + length > bus.expected) return stall;
        bus.data.insert(bus.data.end(), data, data + length);
        if (bus.data.size() == bus.expected) bus.phase = Phase::statusIn;
        return int(length);
    }
    // The host ends a reply early by going to the status stage.
    if (pid == 1 && (bus.phase == Phase::statusOut || bus.phase == Phase::dataIn) && !length) {
        bus.phase = Phase::idle;
        return 0;
    }
    if (pid != 2 || bus.phase != Phase::statusIn) return stall;
    bus.phase = Phase::idle;
    if (bus.expected) {
        if (bus.data.size() != size_t{3} + bus.data[2]) return stall;
        Send(command, bus.data);
        return 0;
    }
    bus.address = bus.nextAddress;
    if (bus.configuration != bus.nextConfiguration) {
        ClearData();
        bus.nextVoice = 0;
    }
    bus.configuration = bus.nextConfiguration;
    bus.voice = bus.nextVoice;
    return 0;
}

int Bcm2045Usb::AclOut(const uint8_t* data, unsigned length) {
    acl.insert(acl.end(), data, data + length);
    const size_t size = acl.size() < 4 ? maxAcl : size_t{4} + acl[2] + (acl[3] << 8);
    if (acl.size() == size) Send(aclData, acl);
    // A short packet ends the transfer, whether the data was whole or not.
    if (acl.size() >= size || length < dataPacket) acl.clear();
    return int(length);
}

int Bcm2045Usb::Packet(unsigned deviceAddress, unsigned endpoint, unsigned pid, uint8_t* data, unsigned length) {
    if (!powered || deviceAddress != bus.address) return noResponse;
    if (paused) return nak;
    if (!endpoint) return Control(pid, data, length);
    if (!bus.configuration) return stall;
    if (pid == 1 && endpoint == dataOut) return AclOut(data, length);
    if (pid != 2 || (endpoint != 1 && endpoint != 2)) return stall;
    Collect();
    return endpoint == 1 ? events.read(data, length, eventPacket) : received.read(data, length, dataPacket);
}
