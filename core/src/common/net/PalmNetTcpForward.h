#ifndef FROND_PALM_NET_TCP_FORWARD_H
#define FROND_PALM_NET_TCP_FORWARD_H

#include <arpa/inet.h>
#include <libslirp.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "IpNetwork.h"
#include "NetSyncWakeup.h"
#include "radio/PalmNetGateway.h"

namespace frondNet {

// The stock wireline proxy is a TCP service at the old Palm.Net address. Slirp handles the
// stream, but the destination is mapped to a private guest forward without a host socket.
class PalmNetTcpForward {
   public:
    using Gateway = frondRadio::palmNet::Gateway;

    void Configure(Slirp* network, Gateway* service) {
        slirp = network;
        gateway = service;
        if (!slirp || !gateway) return;
        server.s_addr = htonl(alias);
        registered = slirp_add_guestfwd(slirp, Write, this, &server, port) == 0;
    }

    bool Enabled() const { return gateway; }

    // PPP supplies the virtual DNS address, so stock i705 can resolve its historic proxy
    // locally. Other DNS queries continue through slirp.
    std::vector<uint8_t> DnsReply(const uint8_t* packet, size_t size) const {
        using namespace netSyncDetail;
        if (!Enabled() || size < 40 || Get32(packet + 16) != dnsAddress ||
            Get32(packet + 12) != guestAddress || packet[9] != 17)
            return {};
        const auto header = size_t(packet[0] & 15) * 4;
        if (header < 20 || header + 20 > size || Get16(packet + 2) != size ||
            (Get16(packet + 6) & 0x3fff))
            return {};
        const auto* udp = packet + header;
        if (Get16(udp + 2) != 53 || Get16(udp + 4) != size - header) return {};
        const auto* query = udp + 8;
        if ((Get16(query + 2) & 0xf800) || Get16(query + 4) != 1) return {};

        constexpr std::array<uint8_t, 16> name{5, 'p', 'r', 'o', 'x', 'y', 4, 'p',
                                               'a', 'l', 'm', 3, 'n', 'e', 't', 0};
        const auto* question = query + 12;
        if (size - header < 8 + 12 + name.size() + 4 ||
            !std::equal(name.begin(), name.end(), question, [](uint8_t expected, uint8_t got) {
                if (got >= 'A' && got <= 'Z') got += 'a' - 'A';
                return got == expected;
            }) || Get16(question + name.size() + 2) != 1)
            return {};

        const bool ipv4 = Get16(question + name.size()) == 1;
        constexpr size_t questionSize = name.size() + 4;
        std::vector<uint8_t> response(20 + 8 + 12 + questionSize + (ipv4 ? 16 : 0));
        response[0] = 0x45;
        Put16(response.data() + 2, response.size());
        response[8] = 64;
        response[9] = 17;
        Put32(response.data() + 12, dnsAddress);
        Put32(response.data() + 16, guestAddress);
        Put16(response.data() + 10, Checksum(response.data(), 20));
        auto* responseUdp = response.data() + 20;
        Put16(responseUdp, 53);
        Put16(responseUdp + 2, Get16(udp));
        Put16(responseUdp + 4, response.size() - 20);
        auto* dns = responseUdp + 8;
        Put16(dns, Get16(query));
        Put16(dns + 2, 0x8080 | (Get16(query + 2) & 0x0100));
        Put16(dns + 4, 1);
        Put16(dns + 6, ipv4 ? 1 : 0);
        std::copy_n(question, questionSize, dns + 12);
        if (ipv4) {
            auto* answer = dns + 12 + questionSize;
            Put16(answer, 0xc00c);
            Put16(answer + 2, 1);
            Put16(answer + 4, 1);
            Put32(answer + 6, 60);
            Put16(answer + 10, 4);
            Put32(answer + 12, proxyAddress);
        }
        return response;
    }

    bool Input(std::vector<uint8_t>& frame, uint64_t now) {
        using namespace netSyncDetail;
        auto* ip = Ipv4(frame);
        if (!Enabled() || !ip || ip[9] != 6 || Get32(ip + 16) != proxyAddress) return true;
        if (Get16(ip + 6) & 0x3fff) return false;

        auto tcp = Tcp(ip, frame.size() - ethernet);
        if (!tcp) return false;
        if (Get16(tcp->data + 2) != port) return true;
        if (!registered || Get32(ip + 12) != guestAddress || !ValidChecksums(*tcp)) return false;

        const auto source = Get16(tcp->data);
        const auto flags = tcp->data[13];
        if ((flags & (syn | ack)) == syn && source != peer) {
            if (peer && ReplyDelivered()) Close();
            if (!peer) {
                peer = source;
                expires = now + timeout;
            }
        }
        if (!peer || source != peer) return false;
        if (flags & rst) reset = true;
        else {
            if (flags & ack) {
                const auto acknowledged = Get32(tcp->data + 8);
                if (!guestAck || AtOrAfter(acknowledged, *guestAck)) guestAck = acknowledged;
            }
            if ((flags & fin) && !submitted) finEnd = Get32(tcp->data + 4) + tcp->payload + 1;
        }
        Rewrite(*tcp, ip + 16, alias);
        return true;
    }

    void Output(std::vector<uint8_t>& frame) {
        using namespace netSyncDetail;
        auto* ip = Ipv4(frame);
        if (!registered || !ip || Get32(ip + 12) != alias || ip[9] != 6) return;
        const auto tcp = Tcp(ip, frame.size() - ethernet);
        if (!tcp || Get16(tcp->data) != port) return;
        Rewrite(*tcp, ip + 12, proxyAddress);
        if (Get16(tcp->data + 2) != peer) return;

        const auto flags = tcp->data[13];
        if (flags & rst) reset = true;
        if (flags & ack) {
            const auto acknowledged = Get32(tcp->data + 8);
            if (finEnd && AtOrAfter(acknowledged, *finEnd)) inputEnded = true;
            RememberReset(frame.data(), *tcp);
        }
        if (tcp->payload) {
            const auto end = Get32(tcp->data + 4) + tcp->payload;
            if (!replyEnd || AtOrAfter(end, *replyEnd)) replyEnd = end;
        }
    }

    void Poll(uint64_t now) {
        if (!peer) return;
        if (reset) {
            Reset();
            return;
        }
        if (now >= expires) {
            Close();
            return;
        }
        if (inputEnded && !submitted) {
            if (overflow || !gateway->SubmitWireline(std::move(input), now)) {
                const auto content = frondRadio::palmNet::EncodeTextDocument(
                    "Palm.Net", overflow ? "The request is too large." : "The proxy is busy.");
                reply = frondRadio::palmNet::EncodeWebReply(content, "application/cml");
            } else {
                pendingGateway = true;
            }
            submitted = true;
            expires = now + timeout;
        }
        if (!submitted) return;
        if (pendingGateway) {
            gateway->PollWireline(now);
            reply = gateway->TakeWirelineReply();
            if (reply.empty()) return;
            pendingGateway = false;
        }
        const auto count = std::min(reply.size() - offset, slirp_socket_can_recv(slirp, server, port));
        if (!count) return;
        slirp_socket_recv(slirp, server, port, reply.data() + offset, static_cast<int>(count));
        offset += count;
    }

    void Reset() {
        if (pendingGateway) gateway->CancelWireline();
        peer = 0;
        finEnd.reset();
        replyEnd.reset();
        guestAck.reset();
        inputEnded = overflow = submitted = pendingGateway = reset = haveResetPacket = false;
        input.clear();
        reply.clear();
        offset = 0;
    }

   private:
    static constexpr uint32_t proxyAddress = 0xcff05088;  // 207.240.80.136
    static constexpr uint32_t alias = 0x0a000206;
    static constexpr uint16_t port = 5002;
    static constexpr size_t ethernet = 14;
    static constexpr size_t maxRequest = 64 * 1024;
    static constexpr uint64_t timeout = 30'000'000'000;
    static constexpr uint8_t fin = 1, syn = 2, rst = 4, ack = 16;

    struct Segment {
        uint8_t* ip;
        uint8_t* data;
        size_t ipSize;
        size_t tcpSize;
        uint32_t payload;
    };

    static uint8_t* Ipv4(std::vector<uint8_t>& frame) {
        if (frame.size() < ethernet + 20 || netSyncDetail::Get16(frame.data() + 12) != 0x0800 ||
            (frame[ethernet] >> 4) != 4)
            return nullptr;
        return frame.data() + ethernet;
    }

    static std::optional<Segment> Tcp(uint8_t* ip, size_t available) {
        const auto ipSize = size_t(ip[0] & 15) * 4;
        const auto total = netSyncDetail::Get16(ip + 2);
        if (ipSize < 20 || total < ipSize + 20 || total > available) return {};
        auto* data = ip + ipSize;
        const auto dataStart = size_t(data[12] >> 4) * 4;
        if (dataStart < 20 || dataStart > total - ipSize) return {};
        return Segment{ip, data, ipSize, total - ipSize, uint32_t(total - ipSize - dataStart)};
    }

    static uint32_t PseudoHeader(const Segment& tcp) {
        uint32_t sum = 6 + tcp.tcpSize;
        for (size_t i = 12; i < 20; i += 2) sum += netSyncDetail::Get16(tcp.ip + i);
        return sum;
    }

    static bool ValidChecksums(const Segment& tcp) {
        using netSyncDetail::Checksum;
        return !Checksum(tcp.ip, tcp.ipSize) && !Checksum(tcp.data, tcp.tcpSize, PseudoHeader(tcp));
    }

    static void Rewrite(const Segment& tcp, uint8_t* address, uint32_t value) {
        using namespace netSyncDetail;
        Put32(address, value);
        Put16(tcp.ip + 10, 0);
        Put16(tcp.ip + 10, Checksum(tcp.ip, tcp.ipSize));
        Put16(tcp.data + 16, 0);
        Put16(tcp.data + 16, Checksum(tcp.data, tcp.tcpSize, PseudoHeader(tcp)));
    }

    static bool AtOrAfter(uint32_t sequence, uint32_t reference) {
        return sequence - reference < 0x80000000;
    }

    bool ReplyDelivered() const {
        return !reply.empty() && offset == reply.size() && replyEnd && guestAck &&
               AtOrAfter(*guestAck, *replyEnd);
    }

    static slirp_ssize_t Write(const void* bytes, size_t size, void* opaque) {
        auto& self = *static_cast<PalmNetTcpForward*>(opaque);
        if (!self.peer || self.reset || self.submitted || self.overflow) return size;
        if (size > maxRequest - self.input.size()) {
            self.input.clear();
            self.overflow = true;
            return size;
        }
        const auto* data = static_cast<const uint8_t*>(bytes);
        self.input.insert(self.input.end(), data, data + size);
        return size;
    }

    void RememberReset(const uint8_t* mac, const Segment& response) {
        using namespace netSyncDetail;
        std::copy_n(mac + 6, 6, resetPacket.begin());
        std::copy_n(mac, 6, resetPacket.begin() + 6);
        auto* ip = resetPacket.data() + ethernet;
        auto* tcp = ip + 20;
        Put16(resetPacket.data() + 12, 0x0800);
        ip[0] = 0x45;
        ip[8] = 64;
        ip[9] = 6;
        Put16(ip + 2, 40);
        Put32(ip + 12, Get32(response.ip + 16));
        Put16(tcp, peer);
        Put16(tcp + 2, port);
        Put32(tcp + 4, Get32(response.data + 8));
        tcp[12] = 5 << 4;
        tcp[13] = rst;
        Rewrite(Segment{ip, tcp, 20, 20, 0}, ip + 16, alias);
        haveResetPacket = true;
    }

    void Close() {
        const bool sendReset = haveResetPacket;
        Reset();
        // The callback API identifies the stream by target address and port. Retire the old
        // stream in slirp before a second clip starts another connection to the same portal.
        if (sendReset) slirp_input(slirp, resetPacket.data(), int(resetPacket.size()));
    }

    Slirp* slirp = nullptr;
    Gateway* gateway = nullptr;
    in_addr server{};
    uint16_t peer = 0;
    uint64_t expires = 0;
    bool registered = false;
    bool submitted = false, pendingGateway = false;
    bool inputEnded = false, overflow = false, reset = false, haveResetPacket = false;
    size_t offset = 0;
    std::optional<uint32_t> finEnd, replyEnd, guestAck;
    std::array<uint8_t, ethernet + 40> resetPacket{};
    std::vector<uint8_t> input;
    std::vector<uint8_t> reply;
};

}  // namespace frondNet

#endif
