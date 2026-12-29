#pragma once

#include <arpa/inet.h>
#include <libslirp.h>

#include <array>

#include "NetSyncWakeup.h"

namespace frondNet {

class MRouterForward {
   public:
    bool Configure(Slirp* network) {
        server.s_addr = htonl(address);
        if (!network || slirp_add_guestfwd(network, Write, this, &server, port) != 0) return false;
        slirp = network;
        return true;
    }

    bool Registered() const { return registered; }

    std::vector<uint8_t> DnsReply(const uint8_t* packet, size_t size) const {
        using namespace netSyncDetail;
        constexpr std::array<uint8_t, 19> name{
            9, 'w', 's', 'o', 'c', 'k', 'h', 'o', 's', 't', 7, 'm', 'r', 'o', 'u', 't', 'e', 'r', 0};
        constexpr size_t questionSize = name.size() + 4;
        if (size < 20 || packet[9] != 17 || Get32(packet + 12) != mRouterAddresses.guest ||
            Get32(packet + 16) != mRouterAddresses.dns || (Get16(packet + 6) & 0x3fff))
            return {};
        const size_t header = (packet[0] & 15) * 4;
        if (header < 20 || size < header + 20 + questionSize || Get16(packet + 2) != size) return {};
        const auto* udp = packet + header;
        const auto* query = udp + 8;
        const auto* question = query + 12;
        if (Get16(udp + 2) != 53 || Get16(udp + 4) != size - header ||
            (Get16(query + 2) & 0xf800) || Get16(query + 4) != 1 ||
            Get16(question + name.size() + 2) != 1 ||
            !std::equal(name.begin(), name.end(), question, [](uint8_t expected, uint8_t value) {
                return expected == (value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value);
            }))
            return {};

        const bool ipv4 = Get16(question + name.size()) == 1;
        std::vector<uint8_t> response(40 + questionSize + (ipv4 ? 16 : 0));
        response[0] = 0x45;
        Put16(response.data() + 2, response.size());
        response[8] = 64;
        response[9] = 17;
        Put32(response.data() + 12, mRouterAddresses.dns);
        Put32(response.data() + 16, mRouterAddresses.guest);
        Put16(response.data() + 10, Checksum(response.data(), 20));
        auto* replyUdp = response.data() + 20;
        Put16(replyUdp, 53);
        Put16(replyUdp + 2, Get16(udp));
        Put16(replyUdp + 4, response.size() - 20);
        auto* reply = replyUdp + 8;
        Put16(reply, Get16(query));
        Put16(reply + 2, 0x8080 | (Get16(query + 2) & 0x0100));
        Put16(reply + 4, 1);
        Put16(reply + 6, ipv4 ? 1 : 0);
        std::copy_n(question, questionSize, reply + 12);
        if (ipv4) {
            auto* answer = reply + 12 + questionSize;
            Put16(answer, 0xc00c);
            Put16(answer + 2, 1);
            Put16(answer + 4, 1);
            Put32(answer + 6, 60);
            Put16(answer + 10, 4);
            Put32(answer + 12, address);
        }
        return response;
    }

    bool Accept(const uint8_t* packet, size_t size) {
        using namespace netSyncDetail;
        if (size < 40 || packet[9] != 6 || Get32(packet + 12) != mRouterAddresses.guest ||
            Get32(packet + 16) != address || (Get16(packet + 6) & 0x3fff))
            return false;
        const size_t header = (packet[0] & 15) * 4;
        if (header < 20 || size < header + 20 || Get16(packet + 2) != size) return false;
        const auto* tcp = packet + header;
        if (Get16(tcp + 2) != port) return false;
        const auto source = Get16(tcp);
        const auto flags = tcp[13];
        packetSource = source;
        // Track one control stream per PC link.
        if ((flags & 0x12) == 2) {
            const auto sequence = Get32(tcp + 4);
            if (source != peer || sequence != peerSequence) {
                ResetStream();
                peer = source;
                peerSequence = sequence;
            }
        }
        // Slirp still needs the flow's remaining ACKs after FIN.
        if ((flags & 0x05) && source == peer) ResetStream();
        return true;
    }

    void Poll() {
        if (!peer || phase == Phase::hello || phase == Phase::invalid || replySent == reply.size()) return;
        const auto count = std::min(reply.size() - replySent, slirp_socket_can_recv(slirp, server, port));
        if (!count) return;
        slirp_socket_recv(slirp, server, port, reply.data() + replySent, count);
        replySent += count;
    }

   private:
    static constexpr uint32_t address = mRouterAddresses.host;
    static constexpr uint16_t port = 3004;
    static constexpr std::array<uint8_t, 4> p800Hello{0x14, 0, 2, 0};
    static constexpr std::array<uint8_t, 4> p900Hello{0x16, 0, 2, 0};
    enum class Phase { hello, type, length, payload, registered, invalid };

    static slirp_ssize_t Write(const void* bytes, size_t size, void* context) {
        auto& self = *static_cast<MRouterForward*>(context);
        const auto* input = static_cast<const uint8_t*>(bytes);
        if (self.peer && self.packetSource == self.peer)
            for (size_t i = 0; i < size; ++i) self.Receive(input[i]);
        return size;
    }

    void ResetStream() {
        peer = 0;
        phase = Phase::hello;
        used = remaining = replySent = 0;
        registered = false;
    }

    // The phone writes the version word, reads a four-byte reply, then sends
    // pairs of little-endian type and byte count followed by UTF-16LE data.
    void Receive(uint8_t byte) {
        if (phase == Phase::registered || phase == Phase::invalid) return;
        if (phase == Phase::payload) {
            if (!--remaining) phase = Phase::type;
            return;
        }
        word[used++] = byte;
        if (used != word.size()) return;
        used = 0;
        if (phase == Phase::hello) {
            reply = word;
            phase = word == p800Hello || word == p900Hello ? Phase::type : Phase::invalid;
            return;
        }
        const uint32_t value = uint32_t(word[0]) | (uint32_t(word[1]) << 8) |
                               (uint32_t(word[2]) << 16) | (uint32_t(word[3]) << 24);
        if (phase == Phase::type) {
            type = value;
            phase = Phase::length;
        } else if (value > 512 || (value & 1) || (!type && value)) {
            phase = Phase::invalid;
        } else if (!type) {
            registered = true;
            phase = Phase::registered;
        } else {
            remaining = value;
            phase = remaining ? Phase::payload : Phase::type;
        }
    }

    Slirp* slirp{};
    in_addr server{};
    uint16_t peer{}, packetSource{};
    uint32_t peerSequence{};
    Phase phase{Phase::hello};
    std::array<uint8_t, 4> word{};
    std::array<uint8_t, 4> reply{};
    size_t used{}, remaining{}, replySent{};
    uint32_t type{};
    bool registered{};
};

}  // namespace frondNet
