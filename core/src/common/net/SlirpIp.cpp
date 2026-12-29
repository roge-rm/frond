#include "SlirpIp.h"

#include "ActiveSyncForward.h"
#include "MmsForward.h"
#include "MRouterForward.h"
#include "MRouterStream.h"
#include "NetSyncForward.h"
#include "NetSyncWakeup.h"
#include "PalmNetTcpForward.h"
#include "SlirpPoll.h"
#include "SpinForward.h"
#include "radio/MmsWap.h"

#include <arpa/inet.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <deque>
#include <set>

namespace frondNet {

namespace {

// The guest's made-up MAC and the one slirp uses for 10.0.2.2.
const uint8_t guestMac[6] = {0x02, 0x46, 0x72, 0x6f, 0x6e, 0x64};
const uint8_t hostMac[6] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};

// Packets slirp may queue for the guest before they're dropped; TCP resends what's lost.
constexpr size_t queueLimit = 64;

void Put16(uint8_t* at, uint16_t value) {
    at[0] = uint8_t(value >> 8);
    at[1] = uint8_t(value);
}
void Put32(uint8_t* at, uint32_t value) {
    Put16(at, uint16_t(value >> 16));
    Put16(at + 2, uint16_t(value));
}
uint16_t Get16(const uint8_t* at) { return uint16_t((at[0] << 8) | at[1]); }
uint32_t Get32(const uint8_t* at) { return (uint32_t(Get16(at)) << 16) | Get16(at + 2); }

constexpr uint16_t wapGatewayPort = 9201;

bool IsMmsWapPacket(const uint8_t* packet, std::size_t size) {
    if (size < 28 || (packet[0] >> 4) != 4 || packet[9] != 17 ||
        Get32(packet + 12) != guestAddress || Get32(packet + 16) != MmsForward::address ||
        (Get16(packet + 6) & 0x3fff)) return false;
    const auto header = std::size_t(packet[0] & 15) * 4;
    if (header < 20 || header + 8 > size || Get16(packet + 2) != size) return false;
    const auto* udp = packet + header;
    return Get16(udp + 2) == wapGatewayPort && Get16(udp + 4) == size - header;
}

// A piece of a guest UDP datagram for the WAP gateway that was too big for one packet.
bool IsMmsWapFragment(const uint8_t* packet, std::size_t size) {
    if (size <= 20 || (packet[0] >> 4) != 4 || packet[9] != 17 ||
        Get32(packet + 12) != guestAddress || Get32(packet + 16) != MmsForward::address ||
        !(Get16(packet + 6) & 0x3fff)) return false;
    const auto header = std::size_t(packet[0] & 15) * 4;
    return header >= 20 && header < size && Get16(packet + 2) == size;
}

std::vector<uint8_t> WapReply(uint16_t destination, const std::vector<uint8_t>& payload) {
    constexpr auto headerSize = 28;
    std::vector<uint8_t> packet(headerSize + payload.size());
    packet[0] = 0x45;
    Put16(&packet[2], packet.size());
    packet[8] = 64;
    packet[9] = 17;
    Put32(&packet[12], MmsForward::address);
    Put32(&packet[16], guestAddress);
    uint32_t sum = 0;
    for (unsigned i = 0; i < 20; i += 2) sum += Get16(&packet[i]);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    Put16(&packet[10], static_cast<uint16_t>(~sum));
    Put16(&packet[20], wapGatewayPort);
    Put16(&packet[22], destination);
    Put16(&packet[24], 8 + payload.size());
    std::copy(payload.begin(), payload.end(), packet.begin() + headerSize);
    return packet;
}

// The ACK for a DHCP INFORM (RFC 2131 section 4.3.5), empty for any other packet.
std::vector<uint8_t> DhcpInformAck(const uint8_t* packet, std::size_t size) {
    constexpr std::size_t bootpSize = 240;  // to the end of the magic cookie
    constexpr uint8_t informType = 8, ackType = 5;
    const auto header = std::size_t(packet[0] & 15) * 4;
    if (packet[9] != 17 || header < 20 || size < header + 8 + bootpSize || Get16(packet + 6) & 0x3fff) return {};
    const auto* udp = packet + header;
    const auto* asked = udp + 8;
    if (Get16(udp) != 68 || Get16(udp + 2) != 67 || asked[0] != 1 || Get32(asked + 236) != 0x63825363) return {};
    uint8_t type = 0;
    const auto* end = packet + size;
    for (const auto* option = asked + bootpSize; option < end && *option != 255;) {
        if (!*option) { ++option; continue; }
        if (end - option < 2 || end - option < 2 + option[1]) return {};
        if (option[0] == 53 && option[1] == 1) type = option[2];
        option += 2 + option[1];
    }
    if (type != informType) return {};
    std::vector<uint8_t> out(28 + 300);
    out[0] = 0x45;
    Put16(&out[2], uint16_t(out.size()));
    out[8] = 64;
    out[9] = 17;
    Put32(&out[12], hostAddress);
    Put32(&out[16], guestAddress);
    uint32_t sum = 0;
    for (unsigned i = 0; i < 20; i += 2) sum += Get16(&out[i]);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    Put16(&out[10], uint16_t(~sum));
    Put16(&out[20], 67);
    Put16(&out[22], 68);
    Put16(&out[24], uint16_t(out.size() - 20));
    auto* reply = &out[28];
    std::copy(asked, asked + 44, reply);  // op to chaddr, then the reply's own op
    reply[0] = 2;
    Put32(reply + 16, 0);
    Put32(reply + 20, 0);
    Put32(reply + 236, 0x63825363);
    auto* option = reply + bootpSize;
    *option++ = 53;
    *option++ = 1;
    *option++ = ackType;
    const auto address = [&](uint8_t code, uint32_t value) {
        *option++ = code;
        *option++ = 4;
        Put32(option, value);
        option += 4;
    };
    address(54, hostAddress);
    address(6, dnsAddress);
    address(44, dnsAddress);
    *option = 255;
    return out;
}

// An ARP packet in an Ethernet frame from the guest.
std::vector<uint8_t> Arp(uint16_t op, uint32_t senderIp, const uint8_t* targetMac, uint32_t targetIp) {
    std::vector<uint8_t> frame(42, 0);
    std::copy(targetMac, targetMac + 6, frame.begin());
    std::copy(guestMac, guestMac + 6, frame.begin() + 6);
    Put16(&frame[12], 0x0806);
    Put16(&frame[14], 1);
    Put16(&frame[16], 0x0800);
    frame[18] = 6;
    frame[19] = 4;
    Put16(&frame[20], op);
    std::copy(guestMac, guestMac + 6, frame.begin() + 22);
    Put32(&frame[28], senderIp);
    if (op == 2) std::copy(targetMac, targetMac + 6, frame.begin() + 32);
    Put32(&frame[38], targetIp);
    return frame;
}

}  // namespace

struct SlirpIp::Impl {
    struct Timer {
        SlirpTimerCb callback;
        void* context;
        int64_t deadline{-1};
    };
    uint64_t now{};
    IpAddresses addresses;
    Slirp* slirp{};
    SlirpCb callbacks{};
    NetSyncForward netSync;
    PalmNetTcpForward palmNet;
    MmsForward mms;
    SpinForward spin;
    std::unique_ptr<frondRadio::MmsWap> mmsWap;
    // The WAP datagram being put together, from its IP header on. Its pieces come in order.
    std::vector<uint8_t> wapDatagram;
    bool zodiacWakeup{false};
    ActiveSyncForward activeSync;
    std::unique_ptr<MRouterForward> mRouter;
    std::shared_ptr<MRouterStream> mRouterFiles, mRouterBackup, mRouterSync, mRouterSyncServer;
    bool announced{false};
    std::deque<std::vector<uint8_t>> incoming;
    // ARP replies for slirp, fed in from Poll rather than from inside slirp's callback.
    std::deque<std::vector<uint8_t>> arpReplies;
    std::vector<pollfd> descriptors;
    std::set<Timer*> timers;

    void WapInput(const uint8_t* packet, size_t size) {
        const auto header = std::size_t(packet[0] & 15) * 4;
        const auto source = Get16(packet + header);
        const auto data = header + 8;
        for (const auto& reply : mmsWap->Receive(source, packet + data, size - data))
            if (incoming.size() < queueLimit) incoming.push_back(WapReply(source, reply));
    }

    Impl(const std::shared_ptr<frondSync::ActiveSyncSession>& active, size_t mtu, Mode mode) {
        callbacks.send_packet = [](const void* bytes, size_t size, void* context) -> slirp_ssize_t {
            auto& self = *static_cast<Impl*>(context);
            const auto* frame = static_cast<const uint8_t*>(bytes);
            if (self.netSync.Enabled() || self.activeSync.Enabled() || self.palmNet.Enabled()) {
                std::vector<uint8_t> copy(frame, frame + size);
                if (self.activeSync.Enabled()) self.activeSync.Output(copy);
                else self.netSync.Output(copy);
                self.palmNet.Output(copy);
                self.Output(copy.data(), copy.size());
            } else {
                self.Output(frame, size);
            }
            return slirp_ssize_t(size);
        };
        callbacks.guest_error = [](const char* message, void*) {
            fprintf(stderr, "PPP network: %s\n", message);
        };
        callbacks.clock_get_ns = [](void* context) -> int64_t {
            return int64_t(static_cast<Impl*>(context)->now);
        };
        callbacks.timer_new = [](SlirpTimerCb callback, void* cbcontext, void* context) -> void* {
            auto& self = *static_cast<Impl*>(context);
            auto* timer = new Timer{callback, cbcontext};
            self.timers.insert(timer);
            return timer;
        };
        callbacks.timer_free = [](void* timer, void* context) {
            static_cast<Impl*>(context)->timers.erase(static_cast<Timer*>(timer));
            delete static_cast<Timer*>(timer);
        };
        // slirp gives timer deadlines in milliseconds.
        callbacks.timer_mod = [](void* timer, int64_t time, void*) {
            static_cast<Timer*>(timer)->deadline = time;
        };
        callbacks.notify = [](void*) {};
        SlirpConfig config{};
        ConfigureSlirpPoll(config, callbacks);
        config.in_enabled = true;
        config.in6_enabled = false;
        config.restricted = mode == Mode::mRouter;
        config.vhostname = "frond";
        addresses = mode == Mode::mRouter ? mRouterAddresses : IpAddresses{};
        config.vnetwork.s_addr = htonl(addresses.host & 0xffffff00);
        config.vnetmask.s_addr = htonl(0xffffff00);
        // libslirp keeps two addresses to itself, and the mRouter peer can't be one of them.
        const IpAddresses own = mode == Mode::mRouter ? IpAddresses{0, 0xa9fe0102, 0xa9fe0103} : addresses;
        config.vhost.s_addr = htonl(own.host);
        config.vdhcp_start.s_addr = htonl(addresses.guest);
        config.vnameserver.s_addr = htonl(own.dns);
        config.if_mtu = mtu;
        config.if_mru = mtu;
        slirp = slirp_new(&config, &callbacks, this);
        if (mode == Mode::mRouter) {
            mRouter = std::make_unique<MRouterForward>();
            mRouterFiles = std::make_shared<MRouterStream>(3000);
            mRouterBackup = std::make_shared<MRouterStream>(3003);
            mRouterSync = std::make_shared<MRouterStream>(20000);
            mRouterSyncServer = std::make_shared<MRouterStream>(0);
            if (!mRouter->Configure(slirp) && slirp) {
                slirp_cleanup(slirp);
                slirp = nullptr;
            }
        } else if (active) activeSync.Configure(slirp, hostAddress, 0x0a000200, 0xffffff00, guestAddress, dnsAddress, active);
        else netSync.Configure(slirp, hostAddress, 0x0a000200);
    }
    ~Impl() {
        palmNet.Reset();
        if (slirp) slirp_cleanup(slirp);
        for (auto* timer : timers) delete timer;
    }

    // A frame from slirp: IPv4 goes to the guest without its Ethernet header, an ARP request
    // for the guest gets a reply, anything else is dropped.
    void Output(const uint8_t* frame, size_t size) {
        if (size < 14) return;
        const uint16_t type = Get16(frame + 12);
        if (type == 0x0800 && size >= 34) {
            // Trim any Ethernet padding to the IP total length.
            const size_t length = Get16(frame + 16);
            if (length >= 20 && 14 + length <= size && incoming.size() < queueLimit)
                incoming.emplace_back(frame + 14, frame + 14 + length);
        } else if (type == 0x0806 && size >= 42 && Get16(frame + 20) == 1 &&
                   Get32(frame + 38) == addresses.guest && arpReplies.size() < 4) {
            arpReplies.push_back(Arp(2, addresses.guest, frame + 22, Get32(frame + 28)));
        }
    }

    void Feed(const std::vector<uint8_t>& frame) { slirp_input(slirp, frame.data(), int(frame.size())); }

    static int Add(SlirpPollSocket fd, int events, void* context) {
        auto& self = *static_cast<Impl*>(context);
        return AddSlirpPollSocket(self.descriptors, fd, events);
    }
    static int Events(int index, void* context) {
        auto& self = *static_cast<Impl*>(context);
        return SlirpPollEvents(self.descriptors, index);
    }
};

SlirpIp::SlirpIp(std::shared_ptr<frondSync::ActiveSyncSession> active, size_t mtu, Mode mode)
    : activeSync(std::move(active)), mtu(mtu), mode(mode), impl(std::make_unique<Impl>(activeSync, mtu, mode)) {}
SlirpIp::~SlirpIp() = default;

bool SlirpIp::Valid() const { return impl->slirp; }
IpAddresses SlirpIp::Addresses() const { return impl->addresses; }
bool SlirpIp::MRouterRegistered() const { return impl->mRouter && impl->mRouter->Registered(); }
std::weak_ptr<MRouterStream> SlirpIp::MRouterFiles() { return impl->mRouterFiles; }
std::weak_ptr<MRouterStream> SlirpIp::MRouterBackup() { return impl->mRouterBackup; }
std::weak_ptr<MRouterStream> SlirpIp::MRouterSync() { return impl->mRouterSync; }
std::weak_ptr<MRouterStream> SlirpIp::MRouterSyncServer() { return impl->mRouterSyncServer; }

int SlirpIp::AddLoopbackTcpForward(uint16_t hostPort, uint16_t guestPort) {
    if (!Valid()) return EINVAL;
    const in_addr host{htonl(INADDR_LOOPBACK)};
    const in_addr guest{htonl(impl->addresses.guest)};
    errno = 0;
    if (slirp_add_hostfwd(impl->slirp, false, host, hostPort, guest, guestPort) == 0) return 0;
    return errno ? errno : EIO;
}

void SlirpIp::SetPalmNetGateway(frondRadio::palmNet::Gateway* gateway) {
    if (palmNetGateway == gateway) return;
    palmNetGateway = gateway;
    Reset();
}

void SlirpIp::SetMmsService(std::shared_ptr<frondRadio::MmsService> service, std::string line) {
    mmsService = std::move(service);
    mmsLine = std::move(line);
    Reset();
}

void SlirpIp::SetSpinSession(std::shared_ptr<frondWeb::SpinSession> session) {
    spinSession = std::move(session);
    Reset();
}

bool SlirpIp::IsMmsPacket(const uint8_t* packet, std::size_t size) const {
    return impl->mms.Owns(packet, size) || (impl->mmsWap &&
        (IsMmsWapPacket(packet, size) || IsMmsWapFragment(packet, size)));
}

void SlirpIp::AnswerDhcpInform() { dhcpInform = true; }

void SlirpIp::EnableZodiacNetSyncWakeup() { impl->zodiacWakeup = true; }

void SlirpIp::Input(const uint8_t* packet, size_t size, uint64_t now) {
    if (!Valid() || size < 20 || size > 1500 || (packet[0] >> 4) != 4) return;
    impl->now = now;
    if (impl->mRouter) {
        if (auto answer = impl->mRouter->DnsReply(packet, size); !answer.empty()) {
            if (impl->incoming.size() < queueLimit) impl->incoming.push_back(std::move(answer));
            return;
        }
        for (const auto& stream : {impl->mRouterFiles, impl->mRouterBackup, impl->mRouterSync, impl->mRouterSyncServer})
            if (stream->Input(packet, size)) return;
        if (!impl->mRouter->Accept(packet, size)) return;
    }
    if (impl->mmsWap && IsMmsWapFragment(packet, size)) {
        auto& whole = impl->wapDatagram;
        const auto header = std::size_t(packet[0] & 15) * 4;
        const auto place = Get16(packet + 6), offset = uint16_t((place & 0x1fff) * 8);
        if (!offset) {
            whole.assign(packet, packet + size);
        } else {
            const auto first = whole.empty() ? 0 : std::size_t(whole[0] & 15) * 4;
            if (!first || Get16(&whole[4]) != Get16(packet + 4) || whole.size() != first + offset ||
                whole.size() + size - header > 0xffff) {
                whole.clear();
                return;
            }
            whole.insert(whole.end(), packet + header, packet + size);
        }
        if (place & 0x2000) return;
        Put16(&whole[2], uint16_t(whole.size()));
        Put16(&whole[6], 0);
        if (IsMmsWapPacket(whole.data(), whole.size())) impl->WapInput(whole.data(), whole.size());
        whole.clear();
        return;
    }
    if (dhcpInform) {
        if (auto answer = DhcpInformAck(packet, size); !answer.empty()) {
            if (impl->incoming.size() < queueLimit) impl->incoming.push_back(std::move(answer));
            return;
        }
    }
    if (impl->mmsWap && IsMmsWapPacket(packet, size)) {
        impl->WapInput(packet, size);
        return;
    }
    if (auto answer = impl->spin.DnsReply(packet, size); !answer.empty()) {
        if (impl->incoming.size() < queueLimit) impl->incoming.push_back(std::move(answer));
        return;
    }
    impl->spin.Input(packet, size);
    if (auto answer = impl->palmNet.DnsReply(packet, size); !answer.empty()) {
        if (impl->incoming.size() < queueLimit) impl->incoming.push_back(std::move(answer));
        return;
    }
    if (auto answer = NetSyncWakeupAnswer(packet, size, impl->zodiacWakeup); !answer.empty()) {
        if (impl->incoming.size() < queueLimit) impl->incoming.push_back(std::move(answer));
        return;
    }
    // An ARP request first puts the guest's MAC in slirp's table, so replies need no ARP round.
    if (!impl->announced) {
        impl->announced = true;
        impl->Feed(Arp(1, impl->addresses.guest, hostMac, impl->addresses.host));
    }
    std::vector<uint8_t> frame(14 + size);
    std::copy(hostMac, hostMac + 6, frame.begin());
    std::copy(guestMac, guestMac + 6, frame.begin() + 6);
    Put16(&frame[12], 0x0800);
    std::copy(packet, packet + size, frame.begin() + 14);
    if (impl->mRouter) {
        impl->Feed(frame);
        return;
    }
    if (!impl->mms.Input(packet, size)) return;
    std::vector<uint8_t> answer;
    if (activeSync ? !impl->activeSync.Input(frame, answer) : !impl->netSync.Input(frame)) {
        if (!answer.empty()) impl->Output(answer.data(), answer.size());
        return;
    }
    if (!impl->palmNet.Input(frame, now)) return;
    impl->Feed(frame);
}

void SlirpIp::Poll(uint64_t now) {
    if (!Valid()) return;
    impl->now = now;
    while (!impl->arpReplies.empty()) {
        const auto reply = std::move(impl->arpReplies.front());
        impl->arpReplies.pop_front();
        impl->Feed(reply);
    }
    std::vector<Impl::Timer*> due;
    for (auto* timer : impl->timers)
        if (timer->deadline >= 0 && uint64_t(timer->deadline) <= now / 1000000) due.push_back(timer);
    for (auto* timer : due)
        if (impl->timers.count(timer)) {
            timer->deadline = -1;
            timer->callback(timer->context);
        }
    PollSlirp(impl->slirp, impl->descriptors, Impl::Add, Impl::Events, impl.get());
    if (impl->mRouter) {
        impl->mRouter->Poll();
        for (const auto& stream : {impl->mRouterFiles, impl->mRouterBackup, impl->mRouterSync, impl->mRouterSyncServer}) {
            if (impl->incoming.size() >= queueLimit) break;
            auto packet = stream->Poll(now);
            if (!packet.empty()) impl->incoming.push_back(std::move(packet));
        }
        return;
    }
    impl->netSync.Poll();
    impl->mms.Poll();
    impl->spin.Poll();
    impl->activeSync.Poll();
    impl->palmNet.Poll(now);
}

void SlirpIp::Reset() {
    const uint64_t now = impl->now;
    const bool zodiacWakeup = impl->zodiacWakeup;
    impl.reset();
    impl = std::make_unique<Impl>(activeSync, mtu, mode);
    impl->palmNet.Configure(impl->slirp, palmNetGateway);
    if (mmsService) {
        impl->mms.Configure(impl->slirp, mmsService, mmsLine);
        impl->mmsWap = std::make_unique<frondRadio::MmsWap>(mmsService, mmsLine);
    }
    impl->spin.Configure(impl->slirp, spinSession);
    impl->now = now;
    impl->zodiacWakeup = zodiacWakeup;
}

size_t SlirpIp::Queued() const { return impl->incoming.size(); }

bool SlirpIp::Receive(std::vector<uint8_t>& packet) {
    if (impl->incoming.empty()) return false;
    packet = std::move(impl->incoming.front());
    impl->incoming.pop_front();
    return true;
}

}  // namespace frondNet
