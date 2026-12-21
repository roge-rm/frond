#ifndef FROND_NEWTON_LOCALTALK_UDP_H
#define FROND_NEWTON_LOCALTALK_UDP_H

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <random>
#include <string>

#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "newton_scc85c30.h"

// Mini vMac LToUDP carries a four-byte sender tag followed by an LLAP frame.
class NewtonLocalTalkUdp {
  public:
    ~NewtonLocalTalkUdp() { stop(); }

    void stop() {
#ifndef _WIN32
        if (scc) scc->setLocalTalk(nullptr, nullptr);
        scc = nullptr;
        if (fd >= 0) close(fd);
        fd = -1;
        ctsExpires = 0;
#endif
    }

    bool active() const {
#ifdef _WIN32
        return false;
#else
        return scc != nullptr;
#endif
    }

    NewtonLocalTalkUdp() = default;
    NewtonLocalTalkUdp(const NewtonLocalTalkUdp&) = delete;
    NewtonLocalTalkUdp& operator=(const NewtonLocalTalkUdp&) = delete;

    bool start(NewtonScc85c30& controller, uint64_t clocks, const std::string& interfaceAddress, std::string& error) {
#ifdef _WIN32
        error = "LocalTalk over UDP is only available in the POSIX runner";
        return false;
#else
        ip_mreq membership{};
        inet_pton(AF_INET, "239.192.76.84", &membership.imr_multiaddr);
        if (!interfaceAddress.empty() && inet_pton(AF_INET, interfaceAddress.c_str(), &membership.imr_interface) != 1) {
            error = "the LocalTalk interface must be an IPv4 address";
            return false;
        }
        sockaddr_in nextDestination{};
        nextDestination.sin_family = AF_INET;
        nextDestination.sin_port = htons(1954);
        nextDestination.sin_addr = membership.imr_multiaddr;

        const int nextFd = socket(AF_INET, SOCK_DGRAM, 0);
        const int on = 1;
        const unsigned char ttl = 1;
        sockaddr_in listener{};
        listener.sin_family = AF_INET;
        listener.sin_port = nextDestination.sin_port;
        listener.sin_addr = membership.imr_multiaddr;
        const int flags = nextFd < 0 ? -1 : fcntl(nextFd, F_GETFL);
        if (flags < 0 || fcntl(nextFd, F_SETFL, flags | O_NONBLOCK) < 0 ||
            fcntl(nextFd, F_SETFD, FD_CLOEXEC) < 0 ||
            setsockopt(nextFd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) < 0 ||
            bind(nextFd, reinterpret_cast<sockaddr*>(&listener), sizeof(listener)) < 0 ||
            setsockopt(nextFd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership)) < 0 ||
            setsockopt(nextFd, IPPROTO_IP, IP_MULTICAST_IF, &membership.imr_interface,
                       sizeof(membership.imr_interface)) < 0 ||
            setsockopt(nextFd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) < 0) {
            error = std::strerror(errno);
            if (nextFd >= 0) close(nextFd);
            return false;
        }
        stop();
        fd = nextFd;
        destination = nextDestination;
        lastService = clocks;
        auto id = std::random_device{}();
        for (auto& byte : tag) {
            byte = uint8_t(id);
            id >>= 8;
        }
        scc = &controller;
        scc->setLocalTalk(send, this);
        return true;
#endif
    }

    void service(uint64_t clock) {
#ifndef _WIN32
        if (!scc) return;
        scc->setLocalTalk(send, this);
        lastService = clock;
        if (ctsExpires && (clock >= ctsExpires || scc->receiveLocalTalk(cts.data(), cts.size())))
            ctsExpires = 0;
        // Bound per-slice work even when another station sends continuously.
        std::array<uint8_t, tagLength + NewtonScc85c30::maxLocalTalkFrame + 1> packet;
        for (unsigned i = 0; i < 16; ++i) {
            const auto got = recv(fd, packet.data(), packet.size(), 0);
            if (got < 0) break;
            if (got < int(tagLength + 3) || got == int(packet.size()) ||
                std::equal(tag.begin(), tag.end(), packet.begin())) continue;
            const auto* frame = packet.data() + tagLength;
            if (frame[2] == requestToSend || frame[2] == clearToSend) continue;
            scc->receiveLocalTalk(frame, got - tagLength);
        }
#endif
    }

  private:
#ifndef _WIN32
    static constexpr std::size_t tagLength = 4;
    static constexpr uint8_t requestToSend = 0x84, clearToSend = 0x85, broadcast = 0xff;
    static void send(const uint8_t* bytes, std::size_t size, void* context) {
        auto& self = *static_cast<NewtonLocalTalkUdp*>(context);
        // A LocalTalk CTS must arrive within 200 microseconds. The wire handshake
        // stays local since a UDP peer cannot promise that turnaround.
        if (bytes[2] == requestToSend) {
            if (bytes[0] != broadcast) {
                self.cts = {bytes[1], bytes[0], clearToSend};
                self.ctsExpires = self.lastService + 4'000;  // 200 microseconds at 20 MHz.
            }
            return;
        }
        if (bytes[2] == clearToSend) return;
        self.ctsExpires = 0;
        std::array<uint8_t, tagLength + NewtonScc85c30::maxLocalTalkFrame> packet;
        std::copy(self.tag.begin(), self.tag.end(), packet.begin());
        std::copy_n(bytes, size, packet.begin() + tagLength);
        sendto(self.fd, packet.data(), tagLength + size, 0,
               reinterpret_cast<const sockaddr*>(&self.destination), sizeof(self.destination));
    }

    NewtonScc85c30* scc = nullptr;
    int fd = -1;
    sockaddr_in destination{};
    std::array<uint8_t, tagLength> tag{};
    std::array<uint8_t, 3> cts{};
    uint64_t lastService = 0, ctsExpires = 0;
#endif
};

#endif
