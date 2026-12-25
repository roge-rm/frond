#ifndef FROND_TCP_REFUSAL_H
#define FROND_TCP_REFUSAL_H

// The answer to a guest's TCP connection request on a port nobody serves: a reset, as a
// computer sends one (RFC 9293 section 3.10.7.1). It is built here because libslirp would
// try the port on this computer.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "NetSyncWakeup.h"

namespace frondNet {

// packet is one IPv4 packet from the guest. Returns the reset to send back, or nothing for
// anything but a sound SYN, so a reset or a reply never gets one.
inline std::vector<uint8_t> TcpRefusal(const uint8_t* packet, size_t size) {
    using namespace netSyncDetail;
    constexpr uint8_t fin = 0x01, syn = 0x02, rst = 0x04, ack = 0x10;
    if (size < 40 || packet[0] >> 4 != 4 || packet[9] != 6 || (Get16(packet + 6) & 0x3fff)) return {};
    const size_t ipHeader = size_t(packet[0] & 15) * 4, length = Get16(packet + 2);
    if (ipHeader < 20 || length > size || length < ipHeader + 20) return {};
    const uint8_t* tcp = packet + ipHeader;
    const size_t segment = length - ipHeader, tcpHeader = size_t(tcp[12] >> 4) * 4;
    if (tcpHeader < 20 || tcpHeader > segment || (tcp[13] & (fin | syn | rst | ack)) != syn) return {};
    // Multicast and broadcast have no one computer to answer for.
    if (packet[12] >= 224 || packet[16] >= 224) return {};
    // The TCP checksum covers a pseudo-header: both addresses, the protocol and the length.
    const auto tcpSum = [](const uint8_t* ip, const uint8_t* data, size_t bytes) {
        uint32_t pseudo = 6 + uint32_t(bytes);
        for (size_t i = 12; i < 20; i += 2) pseudo += Get16(ip + i);
        return Checksum(data, bytes, pseudo);
    };
    if (Checksum(packet, ipHeader) || tcpSum(packet, tcp, segment)) return {};

    std::vector<uint8_t> out(40, 0);
    out[0] = 0x45;
    Put16(&out[2], uint16_t(out.size()));
    out[8] = 64;
    out[9] = 6;
    std::copy(packet + 16, packet + 20, out.begin() + 12);
    std::copy(packet + 12, packet + 16, out.begin() + 16);
    Put16(&out[10], Checksum(out.data(), 20));
    uint8_t* reset = &out[20];
    std::copy(tcp + 2, tcp + 4, reset);
    std::copy(tcp, tcp + 2, reset + 2);
    // Acknowledges the SYN, which counts as one byte, and any data sent with it.
    Put32(reset + 8, Get32(tcp + 4) + 1 + uint32_t(segment - tcpHeader));
    reset[12] = 0x50;
    reset[13] = rst | ack;
    Put16(reset + 16, tcpSum(out.data(), reset, 20));
    return out;
}

}  // namespace frondNet

#endif
