#ifndef FROND_SLIRP_IP_H
#define FROND_SLIRP_IP_H

// libslirp behind an IP-only link such as PPP. libslirp wants Ethernet frames, so this wraps
// the guest's packets in Ethernet, answers slirp's ARP for the guest and strips Ethernet from
// what comes back. Same 10.0.2.x layout as the Wi-Fi router: the guest is 10.0.2.15, the host
// 10.0.2.2 and the DNS proxy 10.0.2.3, or mRouterAddresses for an mRouter PC link.
// Single-threaded; time is guest nanoseconds.
// Built into libcommon-net.a so only the cores link libslirp.

#include <memory>
#include <string>

#include "IpNetwork.h"

namespace frondSync { class ActiveSyncSession; }

namespace frondWeb { class SpinSession; }

namespace frondRadio {
class MmsService;
namespace palmNet { class Gateway; }
}

namespace frondNet {

class MRouterStream;

class SlirpIp : public IpNetwork {
   public:
    enum class Mode { internet, mRouter };
    explicit SlirpIp(std::shared_ptr<frondSync::ActiveSyncSession> activeSync = {}, size_t mtu = 1500,
                     Mode mode = Mode::internet);
    ~SlirpIp() override;
    IpAddresses Addresses() const override;
    bool Valid() const;
    bool MRouterRegistered() const;
    // The PC link's connections: to the phone's file, backup and sync services, and from the
    // phone's SyncML client to the PC.
    std::weak_ptr<MRouterStream> MRouterFiles();
    std::weak_ptr<MRouterStream> MRouterBackup();
    std::weak_ptr<MRouterStream> MRouterSync();
    std::weak_ptr<MRouterStream> MRouterSyncServer();
    int AddLoopbackTcpForward(uint16_t hostPort, uint16_t guestPort);
    void EnableZodiacNetSyncWakeup();
    // Answers DHCP INFORM, which slirp drops, with the DNS and NetBIOS name servers.
    void AnswerDhcpInform();
    void SetPalmNetGateway(frondRadio::palmNet::Gateway* gateway);
    void SetMmsService(std::shared_ptr<frondRadio::MmsService> service, std::string line);
    // Serves Blazer 2's SPIN proxy at 10.0.2.7 from this session, kept across Reset.
    void SetSpinSession(std::shared_ptr<frondWeb::SpinSession> session);
    bool IsMmsPacket(const uint8_t* packet, std::size_t size) const;
    void Input(const uint8_t* packet, size_t size, uint64_t now) override;
    void Poll(uint64_t now) override;
    bool Receive(std::vector<uint8_t>& packet) override;
    // A fresh slirp: the old one's sockets close and its queue goes.
    void Reset() override;
    // Packets waiting for the guest.
    size_t Queued() const;

   private:
    struct Impl;
    std::shared_ptr<frondSync::ActiveSyncSession> activeSync;
    const size_t mtu;
    const Mode mode;
    bool dhcpInform{false};
    std::unique_ptr<Impl> impl;
    std::shared_ptr<frondRadio::MmsService> mmsService;
    std::string mmsLine;
    std::shared_ptr<frondWeb::SpinSession> spinSession;
    frondRadio::palmNet::Gateway* palmNetGateway{};
};

}  // namespace frondNet

#endif
