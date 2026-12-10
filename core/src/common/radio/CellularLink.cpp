#include "CellularLink.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <netinet/in.h>

#include "PosixCompat.h"
#include "SmsPdu.h"

namespace frondRadio {
namespace {

constexpr std::string_view firstLine = "+12025550101";
constexpr std::string_view secondLine = "+12025550102";
constexpr size_t maxPayload = 512;
#ifdef _WIN32
using HostSocket = SOCKET;
constexpr HostSocket invalidSocket = INVALID_SOCKET;
void Close(HostSocket socket) { closesocket(socket); }

HostSocket Open() {
    struct Winsock {
        WSADATA data{};
        const int error = WSAStartup(MAKEWORD(2, 2), &data);
        ~Winsock() { if (!error) WSACleanup(); }
    };
    static const Winsock winsock;
    if (winsock.error) return invalidSocket;
    const auto fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd == invalidSocket) return fd;
    u_long on = 1;
    if (!ioctlsocket(fd, FIONBIO, &on)) return fd;
    Close(fd);
    return invalidSocket;
}
#else
using HostSocket = int;
constexpr HostSocket invalidSocket = -1;
void Close(HostSocket socket) { close(socket); }

HostSocket Open() {
    return frondPosix::Socket(AF_INET, SOCK_DGRAM | frondPosix::kCloexec | frondPosix::kNonblock, 0);
}
#endif


unsigned ParsePort(std::string_view text) {
    if (text.empty()) return 0;
    unsigned value = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end && value <= 65535 ? value : 0;
}

sockaddr_in Loopback(unsigned port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}

class TestCellularLink final : public CellularLink {
public:
    bool Send(CellularSignal signal, const std::vector<uint8_t>&) override {
        if (signal == CellularSignal::Call || signal == CellularSignal::HangUp) {
            answering = signal == CellularSignal::Call;
            return true;
        }
        if (signal == CellularSignal::Sms && smsReplies < 32) {
            ++smsReplies;
            return true;
        }
        return false;
    }

    bool Receive(CellularPacket& packet) override {
        if (answering) {
            answering = false;
            packet = {CellularSignal::Answer, {}};
        } else if (smsReplies) {
            --smsReplies;
            packet = {CellularSignal::Sms, MakeSmsText(PeerLine(), "Frond test line received your message.")};
        } else {
            return false;
        }
        return true;
    }

    std::string_view Line() const override { return firstLine; }
    std::string_view PeerLine() const override { return secondLine; }

private:
    bool answering = false;
    unsigned smsReplies = 0;
};

class LocalCellularLink final : public CellularLink {
public:
    LocalCellularLink(HostSocket socket, bool first) : socket(socket), first(first) {}
    ~LocalCellularLink() override { Close(socket); }

    bool Send(CellularSignal signal, const std::vector<uint8_t>& data) override {
        if (data.size() > maxPayload) return false;
        std::array<uint8_t, maxPayload + 1> wire;
        wire.front() = static_cast<uint8_t>(signal);
        std::copy(data.begin(), data.end(), wire.begin() + 1);
        return send(socket, reinterpret_cast<const char*>(wire.data()), data.size() + 1, MSG_NOSIGNAL) ==
               static_cast<ptrdiff_t>(data.size() + 1);
    }

    bool Receive(CellularPacket& packet) override {
        std::array<uint8_t, maxPayload + 2> wire;
        const auto size = recv(socket, reinterpret_cast<char*>(wire.data()), wire.size(), 0);
        if (size <= 0 || size > static_cast<ptrdiff_t>(maxPayload + 1) ||
            wire.front() < static_cast<uint8_t>(CellularSignal::Sms) ||
            wire.front() > static_cast<uint8_t>(CellularSignal::Voice))
            return false;
        packet = {static_cast<CellularSignal>(wire.front()), {wire.begin() + 1, wire.begin() + size}};
        return true;
    }

    std::string_view Line() const override { return first ? firstLine : secondLine; }
    std::string_view PeerLine() const override { return first ? secondLine : firstLine; }

private:
    HostSocket socket;
    bool first;
};

}

std::unique_ptr<CellularLink> CellularLink::TestLine() {
    return std::make_unique<TestCellularLink>();
}

std::unique_ptr<CellularLink> CellularLink::Local(std::string_view ports) {
    const auto separator = ports.find(':');
    if (separator == ports.npos) return {};
    const auto local = ParsePort(ports.substr(0, separator));
    const auto remote = ParsePort(ports.substr(separator + 1));
    if (!local || !remote || local == remote) return {};
    const auto socket = Open();
    if (socket == invalidSocket) return {};
    const auto source = Loopback(local), destination = Loopback(remote);
    if (bind(socket, reinterpret_cast<const sockaddr*>(&source), sizeof(source)) ||
        connect(socket, reinterpret_cast<const sockaddr*>(&destination), sizeof(destination))) {
        Close(socket);
        return {};
    }
    return std::make_unique<LocalCellularLink>(socket, local < remote);
}

}
