#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string_view>
#include <utility>
#include <vector>

#include <poll.h>
#include <unistd.h>

#include "modem/PppServer.h"
#include "net/SlirpIp.h"
#include "net/TcpRefusal.h"

namespace {
constexpr uint16_t dccmPort = 5679, rapiPort = 990;

class SyncNetwork final : public frondNet::IpNetwork {
   public:
    explicit SyncNetwork(uint16_t localPort) : localPort(localPort) {}

    int Open() { return slirp.AddLoopbackTcpForward(localPort, rapiPort); }

    void Input(const uint8_t* ip, size_t size, uint64_t now) override {
        if (size < 40 || ip[9] != 6 || (ip[6] & 0x3f) || ip[7]) return;
        constexpr uint8_t peerAddress[]{10, 0, 2, 2};
        if (std::memcmp(ip + 16, peerAddress, sizeof(peerAddress))) return;
        const size_t ipHeader = (ip[0] & 15) * 4;
        if (ipHeader < 20 || size < ipHeader + 20) return;
        const auto* tcp = ip + ipHeader;
        // libslirp 4.8.0 trusts the urgent pointer, and ActiveSync never sends one.
        if (tcp[13] & 0x20) return;
        const uint16_t source = uint16_t(tcp[0]) << 8 | tcp[1];
        const uint16_t destination = uint16_t(tcp[2]) << 8 | tcp[3];
        // dccm accepts a guest connection and opens the RAPI connection back to the guest.
        const bool guestSyn = (tcp[13] & 0x12) == 0x02;
        if (destination == dccmPort || (source == rapiPort && !guestSyn)) slirp.Input(ip, size, now);
        else if (guestSyn && refusals.size() < maxRefusals) {
            // The handheld only hangs up by itself after a sync once its other ports are refused.
            auto reset = frondNet::TcpRefusal(ip, size);
            if (!reset.empty()) refusals.push_back(std::move(reset));
        }
    }

    void Poll(uint64_t now) override { slirp.Poll(now); }
    bool Receive(std::vector<uint8_t>& packet) override {
        if (refusals.empty()) return slirp.Receive(packet);
        packet = std::move(refusals.front());
        refusals.pop_front();
        return true;
    }
    // One chat per invocation. The helper exits when the cable closes.

   private:
    static constexpr size_t maxRefusals = 32;
    frondNet::SlirpIp slirp;
    std::deque<std::vector<uint8_t>> refusals;
    const uint16_t localPort;
};

bool Send(const uint8_t* data, size_t size) {
    while (size) {
        const ssize_t sent = write(STDOUT_FILENO, data, size);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return false;
        data += sent;
        size -= sent;
    }
    return true;
}
}

int main(int argc, char** argv) {
    unsigned port = 0;
    const bool usb = argc == 3 && std::string_view(argv[2]) == "--usb";
    const std::string_view argument = argc == 2 || usb ? argv[1] : "";
    const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size() || !port || port > 65535) {
        std::fprintf(stderr, "Usage: frond-legacy-ppp RAPI_PORT [--usb]\n");
        return 2;
    }
    SyncNetwork network{uint16_t(port)};
    if (const int error = network.Open()) {
        std::fprintf(stderr, "Could not listen on 127.0.0.1:%u for RAPI: %s\n", port, std::strerror(error));
        return 1;
    }
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    const auto time = [&] { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count(); };
    frondModem::PppServer::Options options;
    options.loginPrompt = false;
    options.legacyActiveSync = true;
    options.legacyActiveSyncUsb = usb;
    frondModem::PppServer ppp(network, options);
    ppp.Answer(time());
    std::array<uint8_t, 4096> bytes;
    for (;;) {
        pollfd input{STDIN_FILENO, POLLIN, 0};
        if (poll(&input, 1, 5) < 0) {
            if (errno == EINTR) continue;
            return 1;
        }
        if (input.revents & POLLNVAL) return 1;
        if (input.revents & (POLLIN | POLLHUP | POLLERR)) {
            const ssize_t size = read(STDIN_FILENO, bytes.data(), bytes.size());
            if (size < 0 && errno == EINTR) continue;
            if (size <= 0) return size < 0 && errno != EIO ? 1 : 0;
            ppp.FromModem(bytes.data(), size, time());
        }
        ppp.Service(time());
        const auto size = ppp.ToModem(bytes.data(), bytes.size(), time());
        if (!Send(bytes.data(), size)) return 1;
        if (!ppp.Carrier(time())) return 0;
    }
}
