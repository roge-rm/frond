#ifndef FROND_IP_NETWORK_H
#define FROND_IP_NETWORK_H

// The far side of a guest's IP link: whole IPv4 packets in and out, on guest time in
// nanoseconds. SlirpIp is the real one; tests use their own.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace frondNet {

// The 10.0.2.x layout of Frond's networks: the guest, the host gateway and the DNS proxy.
constexpr uint32_t guestAddress = 0x0a00020f;
constexpr uint32_t hostAddress = 0x0a000202;
constexpr uint32_t dnsAddress = 0x0a000203;

struct IpAddresses {
    uint32_t guest = guestAddress, host = hostAddress, dns = dnsAddress;
};
// The mRouter PC link is 169.254.1.x, as a phone can have it and its mobile network open at once. With both open
// it sends only the peer's own address to the link, so the PC is the name server and takes the registration too.
constexpr IpAddresses mRouterAddresses{0xa9fe0144, 0xa9fe0101, 0xa9fe0101};
constexpr char mRouterHostText[] = "169.254.1.1";

class IpNetwork {
   public:
    virtual ~IpNetwork() = default;
    virtual IpAddresses Addresses() const { return {}; }
    // One IPv4 packet from the guest.
    virtual void Input(const uint8_t* packet, size_t size, uint64_t now) = 0;
    // Runs timers and host sockets.
    virtual void Poll(uint64_t now) = 0;
    // The next IPv4 packet for the guest, if there is one.
    virtual bool Receive(std::vector<uint8_t>& packet) = 0;
    // The call is over: drops queued packets and the guest's connections, so a later call
    // starts clean.
    virtual void Reset() {}
};

}  // namespace frondNet

#endif
