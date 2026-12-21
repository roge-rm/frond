#include "MnpLink.h"

#include <algorithm>

namespace frondNewton {
namespace {
constexpr uint8_t syn = 0x16, dle = 0x10, stx = 0x02, etx = 0x03;
constexpr uint8_t request = 1, disconnect = 2, transfer = 4, acknowledge = 5;
constexpr size_t maxFrame = 512;
constexpr size_t maxPending = 64 * 1024;

uint16_t crcByte(uint16_t crc, uint8_t byte) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xa001 : 0);
    return crc;
}
}  // namespace

bool MnpLink::Fail(std::string message) {
    if (error.empty()) error = std::move(message);
    return false;
}

int MnpLink::GetByte(Clock::time_point deadline) {
    if (nextInput == endInput) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) return -2;
        const auto count = wire.Read(input.data(), input.size(), static_cast<int>(left));
        if (count <= 0) return count == 0 ? -2 : -1;
        nextInput = 0;
        endInput = count;
    }
    return input[nextInput++];
}

bool MnpLink::Send(const Packet& packet) {
    Packet bytes{syn, dle, stx};
    bytes.reserve(2 * packet.size() + 7);
    uint16_t crc = 0;
    for (const auto byte : packet) {
        bytes.push_back(byte);
        if (byte == dle) bytes.push_back(byte);
        crc = crcByte(crc, byte);
    }
    crc = crcByte(crc, etx);
    bytes.insert(bytes.end(), {dle, etx, uint8_t(crc), uint8_t(crc >> 8)});
    return wire.Write(bytes.data(), bytes.size()) || Fail("The serial link closed.");
}

int MnpLink::Receive(Packet& packet, Clock::time_point deadline) {
    for (;;) {
        const int byte = GetByte(deadline);
        if (byte < 0) return byte == -2 ? 0 : -1;
        switch (state) {
            case State::sync:
                if (byte == syn) state = State::escape;
                break;
            case State::escape:
                state = byte == dle ? State::start : byte == syn ? State::escape : State::sync;
                break;
            case State::start:
                state = byte == stx ? State::body : byte == syn ? State::escape : State::sync;
                break;
            case State::body:
                if (byte == dle) {
                    state = State::bodyEscape;
                    break;
                }
                if (frame.size() >= maxFrame) {
                    state = State::sync;
                    frame.clear();
                    crc = 0;
                    break;
                }
                frame.push_back(byte);
                crc = crcByte(crc, byte);
                break;
            case State::bodyEscape:
                if (byte == dle && frame.size() < maxFrame) {
                    frame.push_back(dle);
                    crc = crcByte(crc, dle);
                    state = State::body;
                } else if (byte == etx) {
                    crc = crcByte(crc, etx);
                    state = State::crcLow;
                } else {
                    state = byte == syn ? State::escape : State::sync;
                    frame.clear();
                    crc = 0;
                }
                break;
            case State::crcLow:
                validLow = byte == uint8_t(crc);
                state = State::crcHigh;
                break;
            case State::crcHigh:
                state = State::sync;
                if (validLow && byte == uint8_t(crc >> 8) && frame.size() >= 2 &&
                    frame[0] >= 1 && frame[0] < frame.size()) {
                    packet.swap(frame);
                    frame.clear();
                    crc = 0;
                    return 1;
                }
                frame.clear();
                crc = 0;
                break;
        }
    }
}

bool MnpLink::Handle(const Packet& packet) {
    if (packet[1] == disconnect) {
        ended = true;
        return true;
    }
    if (packet[1] != transfer || packet[0] != 2) return true;

    if (packet[2] == uint8_t(received + 1)) {
        if (pending.size() + packet.size() - 3 > maxPending) return Fail("Too much pending Newton data.");
        pending.insert(pending.end(), packet.begin() + 3, packet.end());
        received = packet[2];
    }
    // A repeated or out-of-order packet gets the last accepted sequence.
    return Send({3, acknowledge, received, 1});
}

bool MnpLink::WaitForAck(const Packet& outgoing, uint8_t sequence) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!Send(outgoing)) return false;
        const auto deadline = Clock::now() + std::chrono::seconds(2);
        while (Clock::now() < deadline) {
            Packet incoming;
            const auto status = Receive(incoming, deadline);
            if (status < 0) return Fail("The serial link closed.");
            if (!status) break;
            if (incoming[0] == 3 && incoming[1] == acknowledge && incoming[2] == sequence && incoming[3])
                return true;
            if (!Handle(incoming)) return false;
            if (ended) return Fail("The Newton disconnected.");
        }
    }
    return Fail("The Newton stopped acknowledging serial packets.");
}

bool MnpLink::Accept(int timeoutMs) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    Packet packet;
    int status = 0;
    do {
        status = Receive(packet, deadline);
    } while (status > 0 && packet[1] != request && Clock::now() < deadline);
    if (status <= 0 || packet[1] != request) return Fail(status < 0 ? "The serial link closed." : "Tap Connect in Connection on the Newton.");
    if (packet[0] < 3 || packet[2] != 2) return Fail("Unsupported Newton serial link.");
    bool fixedHeaders = false;
    uint8_t facilities = 0;
    bool speedOption = false;
    // The 2.0 link request's header length omits two bytes of its speed option.
    // A link request contains options only, and the frame CRC covers them all.
    for (size_t i = 3; i < packet.size();) {
        if (packet.size() - i < 2) return Fail("Invalid Newton serial link request.");
        const uint8_t type = packet[i++], length = packet[i++];
        if (length > packet.size() - i) return Fail("Invalid Newton serial link request.");
        if (type == 8 && length == 1) {
            fixedHeaders = packet[i] & 2;
            facilities = uint8_t(packet[i] & 3);
        }
        if (type == 0xc5 && length == 6) speedOption = true;
        i += length;
    }
    if (!fixedHeaders) return Fail("The Newton did not offer fixed MNP headers.");
    // Keep the initial rate and 64-byte transfers when declining 2.0's rate change.
    if (speedOption) facilities &= ~1u;
    maxPayload = facilities & 1 ? 256 : 64;
    // Class 2, octet framing, a one-packet window and no compression.
    connected = WaitForAck({23, request, 2, 1, 6, 1, 0, 0, 0, 0, 255,
                             2, 1, 2, 3, 1, 1, 4, 2, 64, 0, 8, 1, facilities}, 0);
    return connected;
}

long MnpLink::Read(uint8_t* out, size_t max, int timeoutMs) {
    if (!connected) return -1;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (pending.empty() && !ended) {
        Packet incoming;
        const auto status = Receive(incoming, deadline);
        if (status <= 0) return status;
        if (!Handle(incoming)) return -1;
    }
    const auto count = std::min(max, pending.size());
    for (size_t i = 0; i < count; ++i) {
        out[i] = pending.front();
        pending.pop_front();
    }
    return count ? long(count) : ended ? -1 : 0;
}

bool MnpLink::Write(const uint8_t* data, size_t size) {
    if (!connected || ended) return Fail("The Newton disconnected.");
    while (size) {
        const auto count = std::min(size, maxPayload);
        Packet packet{2, transfer, ++sent};
        packet.insert(packet.end(), data, data + count);
        if (!WaitForAck(packet, sent)) return false;
        size -= count;
        data += count;
    }
    return true;
}

bool MnpLink::Disconnect() {
    if (!connected || ended) return true;
    connected = false;
    return Send({4, disconnect, 1, 1, 255});
}

}  // namespace frondNewton
