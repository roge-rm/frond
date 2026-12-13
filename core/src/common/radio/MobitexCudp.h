#ifndef FROND_MOBITEX_CUDP_H
#define FROND_MOBITEX_CUDP_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "MobitexFrame.h"

namespace frondRadio {
namespace mobitexCudp {

constexpr size_t mPakHeaderSize = 8;
constexpr size_t cudpFlagsOffset = 11;
constexpr size_t maximumRawIpSize = mobitexMaximumBlocks * mobitexBlockSize -
                                    mobitexFrameHeaderSize - cudpFlagsOffset - 1;
constexpr size_t ipHeaderSize = 20;
constexpr size_t udpHeaderSize = 8;
constexpr uint8_t hpdataType = 4;
constexpr uint8_t ipSourceField = 0x08;
constexpr uint8_t ipDestinationField = 0x04;
constexpr uint8_t ipProtocolField = 0x10;
constexpr uint8_t ipFragmentFields = 0x20;
constexpr uint8_t ipServiceFields = 0x40;
constexpr uint8_t compactUdp = 0x80;
constexpr uint8_t rawIp = 1;
constexpr uint8_t udp = 17;

inline uint16_t Read16(const uint8_t* data) { return uint16_t(data[0] << 8 | data[1]); }

inline void Write16(uint8_t* data, uint16_t value) {
    data[0] = uint8_t(value >> 8);
    data[1] = uint8_t(value);
}

inline uint16_t HeaderChecksum(const uint8_t* data) {
    uint32_t sum = 0;
    for (size_t pos = 0; pos < ipHeaderSize; pos += 2) sum += Read16(data + pos);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return uint16_t(~sum);
}

inline bool ValidIp(const uint8_t* packet, size_t size) {
    if (!packet || size < ipHeaderSize || (packet[0] >> 4) != 4 || Read16(packet + 2) != size)
        return false;
    const size_t header = (packet[0] & 0x0f) * 4;
    return header >= ipHeaderSize && header <= size;
}

inline std::vector<uint8_t> Encode(const uint8_t* packet, size_t size, uint32_t sender,
                                   uint32_t recipient) {
    if (!ValidIp(packet, size) || sender > 0xffffff || recipient > 0xffffff) return {};
    std::vector<uint8_t> mpak(cudpFlagsOffset + 1);
    PutMobitexAddress(mpak.data(), sender);
    PutMobitexAddress(mpak.data() + 3, recipient);
    mpak[mPakHeaderSize - 1] = hpdataType;
    if (packet[0] != 0x45 || packet[9] != udp || size < ipHeaderSize + udpHeaderSize ||
        (Read16(packet + 6) & 0x3fff) != 0) {
        mpak[cudpFlagsOffset] = rawIp;
        mpak.insert(mpak.end(), packet, packet + size);
        return mpak;
    }

    if (Read16(packet + ipHeaderSize + 4) != size - ipHeaderSize) return {};
    // Keep both ports so the guest can receive datagrams from arbitrary host endpoints.
    uint8_t flags = ipProtocolField;
    if (packet[1] != 0 || packet[8] != 250) {
        flags |= ipServiceFields;
        mpak.insert(mpak.end(), {packet[0], packet[1], packet[8]});
    }
    if (Read16(packet + 4) || Read16(packet + 6)) {
        flags |= ipFragmentFields;
        mpak.insert(mpak.end(), packet + 4, packet + 8);
    }
    mpak.push_back(udp);
    if (packet[12] != 10 || MobitexAddress(packet + 13) != sender) {
        flags |= ipSourceField;
        mpak.insert(mpak.end(), packet + 12, packet + 16);
    }
    if (packet[16] != 10 || MobitexAddress(packet + 17) != recipient) {
        flags |= ipDestinationField;
        mpak.insert(mpak.end(), packet + 16, packet + 20);
    }
    mpak[cudpFlagsOffset] = flags;
    mpak.insert(mpak.end(), packet + ipHeaderSize, packet + ipHeaderSize + 4);
    mpak.insert(mpak.end(), packet + ipHeaderSize + udpHeaderSize, packet + size);
    return mpak;
}

inline std::vector<uint8_t> Decode(const uint8_t* mpak, size_t size, uint16_t compactDestination) {
    if (!mpak || size <= cudpFlagsOffset || mpak[mPakHeaderSize - 1] != hpdataType) return {};
    const uint8_t flags = mpak[cudpFlagsOffset];
    const uint8_t* pos = mpak + cudpFlagsOffset + 1;
    const uint8_t* end = mpak + size;
    if (flags & rawIp) return ValidIp(pos, end - pos) ? std::vector<uint8_t>(pos, end)
                                                     : std::vector<uint8_t>{};
    if (flags & 0x02) return {};

    std::vector<uint8_t> packet(ipHeaderSize + udpHeaderSize);
    packet[0] = 0x45;
    packet[8] = 250;
    packet[9] = udp;
    packet[12] = packet[16] = 10;
    std::copy_n(mpak, 3, packet.data() + 13);
    std::copy_n(mpak + 3, 3, packet.data() + 17);
    auto read = [&](size_t amount) {
        if (size_t(end - pos) < amount) return static_cast<const uint8_t*>(nullptr);
        const uint8_t* field = pos;
        pos += amount;
        return field;
    };

    if (flags & compactUdp) {
        // The guest stores its source port here. The service selects the destination.
        if (flags != compactUdp || !compactDestination) return {};
        const auto* sourcePort = read(2);
        if (!sourcePort) return {};
        std::copy_n(sourcePort, 2, packet.data() + ipHeaderSize);
        Write16(packet.data() + ipHeaderSize + 2, compactDestination);
    } else {
        if (flags & ipServiceFields) {
            const auto* service = read(3);
            if (!service || service[0] != 0x45) return {};
            packet[1] = service[1];
            packet[8] = service[2];
        }
        if (flags & ipFragmentFields) {
            const auto* fragment = read(4);
            if (!fragment || (Read16(fragment + 2) & 0x3fff) != 0) return {};
            std::copy_n(fragment, 4, packet.data() + 4);
        }
        if (flags & ipProtocolField) {
            const auto* protocol = read(1);
            if (!protocol) return {};
            packet[9] = *protocol;
        }
        if (flags & ipSourceField) {
            const auto* source = read(4);
            if (!source) return {};
            std::copy_n(source, 4, packet.data() + 12);
        }
        if (flags & ipDestinationField) {
            const auto* destination = read(4);
            if (!destination) return {};
            std::copy_n(destination, 4, packet.data() + 16);
        }
        if (packet[9] == udp) {
            const auto* ports = read(4);
            if (!ports) return {};
            std::copy_n(ports, 4, packet.data() + ipHeaderSize);
        } else {
            packet.resize(ipHeaderSize);
        }
    }

    if (size_t(end - pos) > 65535 - packet.size()) return {};
    packet.insert(packet.end(), pos, end);
    Write16(packet.data() + 2, packet.size());
    Write16(packet.data() + 10, HeaderChecksum(packet.data()));
    if (packet[9] == udp) Write16(packet.data() + ipHeaderSize + 4, packet.size() - ipHeaderSize);
    return packet;
}

}  // namespace mobitexCudp
}  // namespace frondRadio

#endif
