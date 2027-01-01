#include "WifiRouter.h"
#include "WifiLab.h"
#include <arpa/inet.h>
#ifndef _WIN32
#include <sys/un.h>
#include <unistd.h>
#endif
#include <cstring>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <deque>
#include <set>
#include <vector>

#include "ActiveSyncForward.h"
#include "NetSyncForward.h"
#include "NetSyncWakeup.h"
#include "SlirpPoll.h"

namespace frondNet {

namespace {

// Frames slirp may queue for the guest before they're dropped; TCP resends what's lost.
constexpr size_t queueLimit = 64;

// The MAC slirp uses for 10.0.2.2.
const uint8_t hostMac[6] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};

// The wakeup answer for an IPv4 frame, sent back to the guest's MAC, or an empty frame.
std::vector<uint8_t> WakeupFrame(const uint8_t* frame, size_t size) {
    if (size < 14 + 20 || frame[12] != 0x08 || frame[13] != 0x00 || (frame[14] >> 4) != 4) return {};
    // Leave out Ethernet padding past the IP total length.
    const size_t total = (size_t(frame[16]) << 8) | frame[17];
    const auto answer = NetSyncWakeupAnswer(frame + 14, std::min(total, size - 14));
    if (answer.empty()) return {};
    std::vector<uint8_t> out(14 + answer.size());
    std::copy(frame + 6, frame + 12, out.begin());
    // From the MAC the guest sent to, unless that was a group address.
    const uint8_t* source = (frame[0] & 1) ? hostMac : frame;
    std::copy(source, source + 6, out.begin() + 6);
    out[12] = 0x08;
    out[13] = 0x00;
    std::copy(answer.begin(), answer.end(), out.begin() + 14);
    return out;
}

}  // namespace

struct WifiRouter::Impl {
    struct Timer {
        SlirpTimerCb callback;
        void* context;
        int64_t deadline{-1};
    };
    uint64_t now{};
    bool wireless{};
    struct Delayed {
        uint64_t due;
        std::vector<uint8_t> data;
    };
    std::deque<Delayed> tx, rx;
    uint64_t txFree{}, rxFree{}, generation{};
    void SyncLink() {
        const auto& lab = WifiLab::Current();
        if (generation == lab.generation && !lab.sleep && lab.online) return;
        generation = lab.generation;
        tx.clear();
        rx.clear();
        incoming.clear();
        txFree = rxFree = 0;
    }
    uint64_t Due(size_t size, uint64_t& available, const std::deque<Delayed>& queue) {
        const auto& lab = WifiLab::Current();
        available = std::max(now, available);
        if (lab.kbps) available += (size * 8000000ULL + lab.kbps - 1) / lab.kbps;
        uint64_t due = available + uint64_t(lab.latencyMs) * 1000000;
        return queue.empty() ? due : std::max(queue.back().due, due);
    }
    Slirp* slirp{};
    std::string unixListener;
    SlirpCb callbacks{};
    NetSyncForward netSync;
    ActiveSyncForward activeSync;
    std::deque<std::vector<uint8_t>> incoming;
    std::vector<pollfd> descriptors;
    std::set<Timer*> timers;
    explicit Impl(const RouterLayout& layout, std::shared_ptr<frondSync::ActiveSyncSession> active = {}) {
        callbacks.send_packet = [](const void* bytes, size_t size, void* context) -> slirp_ssize_t {
            auto& self = *static_cast<Impl*>(context);
            if (size >= 14 && size <= 1518 && self.incoming.size() < queueLimit) {
                self.incoming.emplace_back(static_cast<const uint8_t*>(bytes),
                                           static_cast<const uint8_t*>(bytes) + size);
                self.netSync.Output(self.incoming.back());
                self.activeSync.Output(self.incoming.back());
            }
            return size;
        };
        callbacks.guest_error = [](const char* message, void*) {
            fprintf(stderr, "Wi-Fi router: %s\n", message);
        };
        callbacks.clock_get_ns = [](void* context) -> int64_t {
            return static_cast<Impl*>(context)->now;
        };
        callbacks.timer_new = [](SlirpTimerCb callback, void* cbcontext, void* context) -> void* {
            auto& self = *static_cast<Impl*>(context);
            auto* timer = new Timer{callback, cbcontext};
            self.timers.insert(timer);
            return timer;
        };
        callbacks.timer_free = [](void* timer, void* context) {
            auto& self = *static_cast<Impl*>(context);
            self.timers.erase(static_cast<Timer*>(timer));
            delete static_cast<Timer*>(timer);
        };
        callbacks.timer_mod = [](void* timer, int64_t time, void*) {
            static_cast<Timer*>(timer)->deadline = time;
        };
        callbacks.notify = [](void*) {};
        SlirpConfig config{};
        ConfigureSlirpPoll(config, callbacks);
        config.in_enabled = true;
        config.vhostname = "frond";
        config.vnetwork.s_addr = htonl(layout.network);
        config.vnetmask.s_addr = htonl(layout.netmask);
        config.vhost.s_addr = htonl(layout.host);
        config.vdhcp_start.s_addr = htonl(layout.dhcpStart);
        config.vnameserver.s_addr = htonl(layout.dns);
        config.disable_dhcp = !layout.dhcp;
        config.if_mtu = 1500;
        config.if_mru = 1500;
        slirp = slirp_new(&config, &callbacks, this);
        if (active) activeSync.Configure(slirp, layout.host, layout.network, layout.netmask, layout.dhcpStart, layout.dns, std::move(active));
        else if (layout.host == RouterLayout{}.host) netSync.Configure(slirp, layout.host, layout.network);
    }
    ~Impl() {
        if (slirp) slirp_cleanup(slirp);
#ifndef _WIN32
        if (!unixListener.empty()) unlink(unixListener.c_str());
#endif
        for (auto* timer : timers) delete timer;
    }
    static int Add(SlirpPollSocket fd, int events, void* context) {
        auto& self = *static_cast<Impl*>(context);
        return AddSlirpPollSocket(self.descriptors, fd, events);
    }
    static int Events(int index, void* context) {
        auto& self = *static_cast<Impl*>(context);
        return SlirpPollEvents(self.descriptors, index);
    }
};
WifiRouter::WifiRouter() : impl(std::make_unique<Impl>(RouterLayout{})) {}
WifiRouter::WifiRouter(const RouterLayout& layout) : impl(std::make_unique<Impl>(layout)) {}
WifiRouter::WifiRouter(const RouterLayout& layout, std::shared_ptr<frondSync::ActiveSyncSession> activeSync)
    : impl(std::make_unique<Impl>(layout, std::move(activeSync))) {}
WifiRouter::~WifiRouter() = default;
bool WifiRouter::ActiveSyncControlConnected() const { return impl->activeSync.ControlConnected(); }
bool WifiRouter::Valid() const { return impl->slirp; }
void WifiRouter::Wireless() { impl->wireless = true; }
void WifiRouter::Input(const uint8_t* data, size_t size, uint64_t now) {
    if (size < 14 || size > 1518) return;
    if (impl->wireless) {
        impl->SyncLink();
        const auto& lab = WifiLab::Current();
        if (lab.sleep || !lab.online) return;
        if (lab.latencyMs || lab.kbps || !impl->tx.empty()) {
            impl->now = now;
            auto& queue = impl->tx;
            if (queue.size() < queueLimit)
                queue.push_back({impl->Due(size, impl->txFree, queue), {data, data + size}});
            return;
        }
    }
    Deliver(data, size, now);
}
void WifiRouter::Deliver(const uint8_t* data, size_t size, uint64_t now) {
    if (!Valid() || size < 14 || size > 1518) return;
    impl->now = now;
    if (auto answer = WakeupFrame(data, size); !answer.empty()) {
        if (impl->incoming.size() < queueLimit) impl->incoming.push_back(std::move(answer));
        return;
    }
    if (!impl->netSync.Enabled() && !impl->activeSync.Enabled()) {
        slirp_input(impl->slirp, data, size);
        return;
    }
    std::vector<uint8_t> frame(data, data + size);
    std::vector<uint8_t> answer;
    if (!impl->netSync.Input(frame) || (impl->activeSync.Enabled() && !impl->activeSync.Input(frame, answer))) {
        if (!answer.empty() && impl->incoming.size() < queueLimit) impl->incoming.push_back(std::move(answer));
        return;
    }
    slirp_input(impl->slirp, frame.data(), frame.size());
}
void WifiRouter::Poll(uint64_t now) {
    if (!Valid()) return;
    impl->now = now;
    if (impl->wireless) {
        impl->SyncLink();
        while (!impl->tx.empty() && impl->tx.front().due <= now) {
            const auto& frame = impl->tx.front().data;
            Deliver(frame.data(), frame.size(), now);
            impl->tx.pop_front();
        }
    }
    std::vector<Impl::Timer*> due;
    for (auto* timer : impl->timers)
        if (timer->deadline >= 0 && uint64_t(timer->deadline) <= now / 1000000)
            due.push_back(timer);
    for (auto* timer : due)
        if (impl->timers.count(timer)) {
            timer->deadline = -1;
            timer->callback(timer->context);
        }
    PollSlirp(impl->slirp, impl->descriptors, Impl::Add, Impl::Events, impl.get());
    impl->netSync.Poll();
    impl->activeSync.Poll();
}
int WifiRouter::AddUdpForward(uint16_t hostPort, uint32_t guest, uint16_t guestPort) {
    return AddForward(true, hostPort, guest, guestPort);
}
int WifiRouter::AddTcpForward(uint16_t hostPort, uint32_t guest, uint16_t guestPort) {
    return AddForward(false, hostPort, guest, guestPort);
}
int WifiRouter::AddForward(bool udp, uint16_t hostPort, uint32_t guest, uint16_t guestPort) {
    if (!Valid()) return EINVAL;
    in_addr host{}, to{};
    host.s_addr = htonl(INADDR_LOOPBACK);
    to.s_addr = htonl(guest);
    // slirp keeps bind's errno when the listen fails.
    errno = 0;
    if (slirp_add_hostfwd(impl->slirp, udp, host, hostPort, to, guestPort) == 0) return 0;
    return errno ? errno : EIO;
}
int WifiRouter::AddUnixTcpForward(const std::string& path, uint32_t guest, uint16_t guestPort) {
#ifdef _WIN32
    (void)path;
    (void)guest;
    (void)guestPort;
    return ENOSYS;
#else
    sockaddr_un host{};
    host.sun_family = AF_UNIX;
    if (!Valid() || !guestPort || path.empty() || path.size() >= sizeof(host.sun_path)) return EINVAL;
    if (!impl->unixListener.empty()) return EADDRINUSE;
    std::memcpy(host.sun_path, path.c_str(), path.size() + 1);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(guest);
    to.sin_port = htons(guestPort);
    // Hold the pathname before binding so a successful listener always has an owner.
    impl->unixListener = path;
    errno = 0;
    if (slirp_add_hostxfwd(impl->slirp, reinterpret_cast<const sockaddr*>(&host), sizeof(host),
                           reinterpret_cast<const sockaddr*>(&to), sizeof(to), 0) == 0)
        return 0;
    const int error = errno ? errno : EIO;
    impl->unixListener.clear();
    return error;
#endif
}
bool WifiRouter::Receive(std::vector<uint8_t>& bytes) {
    if (impl->wireless) {
        impl->SyncLink();
        const auto& lab = WifiLab::Current();
        auto& queue = impl->rx;
        if (lab.latencyMs || lab.kbps || !queue.empty()) {
            while (!impl->incoming.empty() && queue.size() < queueLimit) {
                auto& frame = impl->incoming.front();
                queue.push_back({impl->Due(frame.size(), impl->rxFree, queue), std::move(frame)});
                impl->incoming.pop_front();
            }
            if (queue.empty() || queue.front().due > impl->now) return false;
            bytes = std::move(queue.front().data);
            queue.pop_front();
            return true;
        }
    }
    if (impl->incoming.empty()) return false;
    bytes = std::move(impl->incoming.front());
    impl->incoming.pop_front();
    return true;
}

}  // namespace frondNet
