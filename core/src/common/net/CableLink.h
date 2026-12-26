#ifndef FROND_CABLE_LINK_H
#define FROND_CABLE_LINK_H

// What LegacySyncLink and SerialSyncLink share: finding CLIENT on the line, looking at the handheld's TCP packets,
// and a libslirp that reaches nothing by itself. Only for those two.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "IpNetwork.h"
#include "NetSyncWakeup.h"
#include "SlirpPoll.h"

namespace frondNet {
namespace cableLink {

using netSyncDetail::Get16;
using netSyncDetail::Get32;
using netSyncDetail::Put16;
using netSyncDetail::Put32;
using Bytes = std::vector<uint8_t>;

constexpr uint64_t second = 1000000000ull;
constexpr uint8_t fin = 0x01, syn = 0x02, rst = 0x04, ack = 0x10, urg = 0x20;
constexpr std::string_view greetingText = "CLIENT", greetingAnswer = "CLIENTSERVER";
// After this long with nothing received a frame may have been cut off, and CLIENT come in its place. It's
// taken once nothing has followed it for the second time, as the rest of a late frame would.
constexpr uint64_t quietTime = second, settleTime = second / 4;
// Packets waiting for the handheld before more are dropped. TCP sends them again.
constexpr size_t queueLimit = 64;

// Finds CLIENT, whole or in pieces. Once PPP frames have come it only counts where no frame can be: right
// after a flag, which is always escaped inside one, or after a silence.
class Greeting {
   public:
    // True once a whole one has come. ppp is false before the first one.
    bool Take(uint8_t byte, uint64_t now, bool ppp) {
        const bool quiet = now >= heardAt + quietTime;
        heardAt = now;
        doubtful = false;
        if (matched && byte == uint8_t(greetingText[matched])) ++matched;
        else {
            certain = !framed || afterFlag;
            matched = byte == uint8_t(greetingText[0]) && (certain || quiet);
        }
        afterFlag = byte == 0x7e;
        if (afterFlag && ppp) framed = true;
        if (matched < greetingText.size()) return false;
        matched = 0;
        doubtful = !certain;
        return certain;
    }
    // True once for one that came after a silence, when nothing has followed it.
    bool Settled(uint64_t now) {
        if (!doubtful || now < heardAt + settleTime) return false;
        doubtful = false;
        return true;
    }
    // PPP starts again.
    void Answered() { framed = false; }

   private:
    size_t matched{0};
    bool framed{false}, afterFlag{false};
    bool certain{false}, doubtful{false};  // CLIENT can only be a greeting, or came whole after a silence
    uint64_t heardAt{0};
};

// One end of the TCP sequence space is at or past the other.
inline bool Reached(uint32_t at, uint32_t target) { return int32_t(at - target) >= 0; }

struct Tcp {
    uint32_t from{}, to{};
    uint16_t source{}, destination{};
    uint32_t sequence{}, acknowledged{};
    uint8_t flags{};
    uint32_t data{};
    // The sequence number after this packet.
    uint32_t End() const { return sequence + data + ((flags & syn) != 0) + ((flags & fin) != 0); }
    bool Opens() const { return (flags & (syn | ack | rst | fin)) == syn; }
};

// Nothing for anything but a whole IPv4 TCP packet.
inline std::optional<Tcp> ParseTcp(const uint8_t* ip, size_t size) {
    if (size < 40 || ip[0] >> 4 != 4 || ip[9] != 6 || (Get16(ip + 6) & 0x3fff)) return {};
    const size_t header = size_t(ip[0] & 15) * 4, length = Get16(ip + 2);
    if (header < 20 || length > size || length < header + 20) return {};
    const uint8_t* tcp = ip + header;
    const size_t tcpHeader = size_t(tcp[12] >> 4) * 4;
    if (tcpHeader < 20 || tcpHeader > length - header) return {};
    return Tcp{Get32(ip + 12), Get32(ip + 16), Get16(tcp), Get16(tcp + 2), Get32(tcp + 4), Get32(tcp + 8),
               uint8_t(tcp[13] & 0x3f), uint32_t(length - header - tcpHeader)};
}

// The part of a connection that holds a password: up to end, by sequence number.
struct Secret {
    std::optional<uint32_t> end;
    uint32_t acknowledged{};
    bool In(const Tcp& tcp) const { return tcp.data && end && !Reached(tcp.sequence, *end); }
    // libslirp may still send some of it.
    bool Waiting() const { return end && !Reached(acknowledged, *end); }
};

// Tells new data, a new connection or its end from what TCP sends again, for one direction of a connection.
class Newest {
   public:
    bool Take(const Tcp& tcp) {
        if (tcp.flags & rst || tcp.End() == tcp.sequence || (end && Reached(*end, tcp.End()))) return false;
        end = tcp.End();
        return true;
    }

   private:
    std::optional<uint32_t> end;
};

// When to send an LCP Echo-Request on a USB serial cable. The handheld sends 64 byte USB packets with nothing after
// one that ends in a full packet, and Linux's ipaq driver holds those back until it has 256 bytes or a shorter packet
// comes. The answer to an echo is one. It's due when the handheld has been quiet for firstWait, then after twice as
// long each time: for about 20 s while it owes an answer, and a few times after it said something, as the last frame
// of an answer can still be held back.
class Nudge {
   public:
    explicit Nudge(bool on) : on(on) {}
    // New data to the handheld or from it, on the connection who. Nothing for one the handheld is about to open.
    void Asked(const void* who) {
        owed = who;
        limit = longTries;
        fresh = true;
    }
    void Said(const void* who) {
        if (owed == who) owed = nullptr;
        if (!owed) limit = shortTries;
        fresh = true;
    }
    void Heard(uint64_t now) { heardAt = now; }
    // For each Service. queued means bytes still wait for the port, midFrame that a frame has only come in part.
    bool Due(uint64_t now, bool queued, bool midFrame) {
        if (!on) return false;
        if (fresh) {
            fresh = midFrameTried = false;
            tries = 0;
            lastAt = now;
        }
        const bool quiet = now >= heardAt + firstWait;
        // Once until there's new data, so a slow answer to the echo itself can't keep this going.
        if (midFrame && quiet && tries && !midFrameTried) {
            midFrameTried = true;
            tries = 0;
            limit = std::max(limit, shortTries);
            lastAt = heardAt;
        }
        if (queued && !tries) lastAt = now;
        if (queued || !quiet || tries >= limit || now < lastAt + (firstWait << tries)) return false;
        ++tries;
        lastAt = now;
        return true;
    }

   private:
    static constexpr uint64_t firstWait = second / 50;
    static constexpr unsigned longTries = 10, shortTries = 4;
    const bool on;
    const void* owed{};  // the connection that was asked last, until it answers
    bool fresh{false}, midFrameTried{false};
    unsigned tries{1}, limit{0};
    uint64_t heardAt{0}, lastAt{0};
};

struct Packet {
    Bytes bytes;
    bool secret{false};
};

// A TCP packet from the computer to the handheld with no data.
inline Bytes Segment(uint16_t source, uint16_t destination, uint32_t sequence, uint32_t acknowledged, uint8_t flags) {
    Bytes out(40, 0);
    out[0] = 0x45;
    Put16(&out[2], uint16_t(out.size()));
    out[8] = 64;
    out[9] = 6;
    Put32(&out[12], hostAddress);
    Put32(&out[16], guestAddress);
    Put16(&out[10], netSyncDetail::Checksum(out.data(), 20));
    uint8_t* tcp = &out[20];
    Put16(tcp, source);
    Put16(tcp + 2, destination);
    Put32(tcp + 4, sequence);
    Put32(tcp + 8, acknowledged);
    tcp[12] = 0x50;
    tcp[13] = flags;
    if (!(flags & rst)) Put16(tcp + 14, 8192);
    uint32_t pseudo = 6 + 20;  // protocol and length, then both addresses
    for (size_t i = 12; i < 20; i += 2) pseudo += Get16(&out[i]);
    Put16(tcp + 16, netSyncDetail::Checksum(tcp, 20, pseudo));
    return out;
}

// A libslirp in restricted mode behind whole IPv4 packets. It passes nothing on by itself: no DNS, DHCP or
// UDP, and TCP only for the one forward its owner adds.
class Stack {
   public:
    // packet gets what libslirp sends, opened each socket it takes from a listener. Both run inside Input and Poll.
    Stack(uint32_t host, uint64_t start, std::function<void(const uint8_t*, size_t)> packet,
          std::function<void(SlirpPollSocket)> opened = {})
        : packet(std::move(packet)), opened(std::move(opened)), now(start) {
        callbacks.send_packet = [](const void* bytes, size_t size, void* context) -> slirp_ssize_t {
            const auto* frame = static_cast<const uint8_t*>(bytes);
            if (size >= 14 + 20 && Get16(frame + 12) == 0x0800)
                static_cast<Stack*>(context)->packet(frame + 14, std::min<size_t>(size - 14, Get16(frame + 16)));
            return slirp_ssize_t(size);
        };
        callbacks.guest_error = [](const char*, void*) {};
        callbacks.clock_get_ns = [](void* context) { return int64_t(static_cast<Stack*>(context)->now); };
        // Only IPv6 has a timer.
        callbacks.timer_new = [](SlirpTimerCb, void*, void*) -> void* { return nullptr; };
        callbacks.timer_free = [](void*, void*) {};
        callbacks.timer_mod = [](void*, int64_t, void*) {};
        callbacks.notify = [](void*) {};
        SlirpConfig config{};
        ConfigureSlirpPoll(config, callbacks);
        const auto taken = [](SlirpPollSocket fd, void* context) {
            auto& self = *static_cast<Stack*>(context);
            if (self.opened) self.opened(fd);
        };
#if defined(_WIN32) && SLIRP_CHECK_VERSION(4, 9, 0)
        callbacks.register_poll_socket = taken;
#else
        callbacks.register_poll_fd = taken;
#endif
        config.restricted = true;
        config.disable_host_loopback = true;
        config.disable_dns = true;
        config.disable_dhcp = true;
        config.in_enabled = true;
        config.vnetwork.s_addr = htonl(hostAddress & 0xffffff00);
        config.vnetmask.s_addr = htonl(0xffffff00);
        config.vhost.s_addr = htonl(host);
        config.vdhcp_start.s_addr = htonl(guestAddress);
        config.vnameserver.s_addr = htonl(dnsAddress);
        config.if_mtu = config.if_mru = 1500;
        slirp = slirp_new(&config, &callbacks, this);
        if (!slirp) return;
        // The handheld announces its made-up Ethernet address, so libslirp never has to ask for it.
        Bytes arp(42, 0);
        std::fill_n(arp.begin(), 6, 0xff);
        std::copy_n(mac, 6, arp.begin() + 6);
        Put16(&arp[12], 0x0806);
        Put16(&arp[14], 1);
        Put16(&arp[16], 0x0800);
        arp[18] = 6;
        arp[19] = 4;
        Put16(&arp[20], 1);
        std::copy_n(mac, 6, arp.begin() + 22);
        Put32(&arp[28], guestAddress);
        Put32(&arp[38], guestAddress);
        slirp_input(slirp, arp.data(), int(arp.size()));
    }
    ~Stack() {
        opened = {};
        if (slirp) slirp_cleanup(slirp);
    }
    Stack(const Stack&) = delete;
    Stack& operator=(const Stack&) = delete;

    Slirp* Get() const { return slirp; }
    void Input(const uint8_t* ip, size_t size, uint64_t at) {
        if (!slirp || size > 1500) return;
        now = at;
        Bytes frame(14 + size);
        const uint8_t gateway[6] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};
        std::copy_n(gateway, 6, frame.begin());
        std::copy_n(mac, 6, frame.begin() + 6);
        Put16(&frame[12], 0x0800);
        std::copy_n(ip, size, frame.begin() + 14);
        slirp_input(slirp, frame.data(), int(frame.size()));
    }
    void Poll(uint64_t at) {
        if (!slirp) return;
        now = at;
        PollSlirp(slirp, descriptors, Add, Events, this);
    }
    // The port of its listener on this computer, or 0.
    uint16_t ListeningPort() {
        descriptors.clear();
        FillSlirpPoll(slirp, Add, this);
        for (const auto& descriptor : descriptors) {
            sockaddr_in address{};
            socklen_t size = sizeof(address);
            if (!getsockname(descriptor.fd, reinterpret_cast<sockaddr*>(&address), &size) && address.sin_family == AF_INET)
                return ntohs(address.sin_port);
        }
        return 0;
    }

   private:
    static constexpr uint8_t mac[6] = {0x02, 0x46, 0x72, 0x6f, 0x6e, 0x64};
    static int Add(SlirpPollSocket fd, int events, void* context) {
        return AddSlirpPollSocket(static_cast<Stack*>(context)->descriptors, fd, events);
    }
    static int Events(int index, void* context) {
        return SlirpPollEvents(static_cast<Stack*>(context)->descriptors, index);
    }

    std::function<void(const uint8_t*, size_t)> packet;
    std::function<void(SlirpPollSocket)> opened;
    uint64_t now;
    SlirpCb callbacks{};
    std::vector<pollfd> descriptors;
    Slirp* slirp{};
};

}  // namespace cableLink
}  // namespace frondNet

#endif
