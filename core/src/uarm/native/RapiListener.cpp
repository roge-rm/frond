#include "RapiListener.h"

#include <stdexcept>

#ifndef _WIN32
#include <arpa/inet.h>

#include <array>
#include <atomic>
#include <charconv>
#include <thread>

#include "UnixListener.h"

namespace frondSync {
namespace {

constexpr size_t clientLimit = 8;

struct Client {
    int fd = -1;
    std::string line, pending, reply;
    size_t sent = 0;
    bool closeAfterReply = false;

    ~Client() { Close(); }

    void Close() {
        if (fd >= 0) close(fd);
        fd = -1;
        line = {};
        pending = {};
        reply = {};
        sent = 0;
        closeAfterReply = false;
    }

    void Consume(std::string_view input, RapiAccess& access) {
        const auto newline = input.find('\n');
        const auto size = std::min(input.size(), newline);
        if (line.empty() && (size == 0 || input.front() != '{')) {
            reply = rapiMalformedReply;
            closeAfterReply = true;
        } else if (line.size() + size > rapiLineLimit) {
            reply = rapiOversizedReply;
            closeAfterReply = true;
        } else {
            line.append(input.substr(0, size));
            if (newline == input.npos) return;
            auto response = RapiReply(line, access);
            reply = std::move(response.line);
            closeAfterReply = response.close;
            if (!closeAfterReply) pending.assign(input.substr(newline + 1));
        }
        if (line.capacity() > 8192) std::string{}.swap(line);
        else line.clear();
    }

    void Read(RapiAccess& access) {
        char buffer[8192];
        const auto count = recv(fd, buffer, sizeof(buffer), 0);
        if (count > 0) Consume({buffer, size_t(count)}, access);
        else if (count == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) Close();
    }

    void Write(RapiAccess& access) {
        const auto count = send(fd, reply.data() + sent, reply.size() - sent, MSG_NOSIGNAL);
        if (count < 0) {
            if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) Close();
            return;
        }
        sent += count;
        if (sent != reply.size()) return;
        if (closeAfterReply) {
            Close();
            return;
        }
        sent = 0;
        reply.clear();
        if (!pending.empty()) {
            auto input = std::move(pending);
            pending.clear();
            Consume(input, access);
        }
    }
};

}  // namespace

struct RapiListener::Impl {
    int fd = -1;
    std::string path;
    ino_t inode = 0;
    std::array<Client, clientLimit> clients;
    std::shared_ptr<RapiAccess> access = std::make_shared<RapiAccess>();
    std::atomic<bool> stopping{false};
    std::thread worker;

    ~Impl() {
        stopping = true;
        if (worker.joinable()) worker.join();
        if (fd >= 0) close(fd);
        frondUnix::Remove(path, inode);
    }

    void Open(const std::string& address) {
        if (address.compare(0, 5, "unix:") == 0) {
            if (address.size() == 5) throw std::runtime_error("Expected a Unix socket path.");
            path = std::filesystem::absolute(address.substr(5)).string();
            std::string error;
            fd = frondUnix::Listen(path, error, inode, 0600, clientLimit);
            if (fd < 0) throw std::runtime_error(error);
        } else if (address.compare(0, 4, "tcp:") == 0) {
            unsigned port = 0;
            const auto end = address.data() + address.size();
            const auto parsed = std::from_chars(address.data() + 4, end, port);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !port || port > 65535)
                throw std::runtime_error("Expected a TCP port from 1 to 65535.");
            fd = frondPosix::Socket(AF_INET, SOCK_STREAM | frondPosix::kCloexec | frondPosix::kNonblock, 0);
            sockaddr_in loopback{};
            loopback.sin_family = AF_INET;
            loopback.sin_port = htons(port);
            loopback.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            const int reuse = 1;
            if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0 ||
                bind(fd, reinterpret_cast<sockaddr*>(&loopback), sizeof(loopback)) < 0 ||
                listen(fd, clientLimit) < 0)
                throw std::runtime_error(std::string("Could not listen on loopback: ") + strerror(errno));
        } else {
            throw std::runtime_error("Expected unix:PATH or tcp:PORT.");
        }
        worker = std::thread([this] { Run(); });
    }

    void Accept() {
        const int peer = accept(fd, nullptr, nullptr);
        if (peer < 0) return;
        for (auto& client : clients) {
            if (client.fd >= 0) continue;
            if (fcntl(peer, F_SETFL, O_NONBLOCK) == 0 && fcntl(peer, F_SETFD, FD_CLOEXEC) == 0) {
                client.fd = peer;
                return;
            }
            break;
        }
        close(peer);
    }

    void Run() {
        while (!stopping) {
            std::array<pollfd, clientLimit + 1> events{};
            events[0] = {fd, POLLIN, 0};
            for (size_t i = 0; i < clients.size(); ++i)
                events[i + 1] = {clients[i].fd, short(clients[i].reply.empty() ? POLLIN : POLLOUT), 0};
            const int ready = poll(events.data(), events.size(), 100);
            if (ready < 0 && errno != EINTR) break;
            if (ready <= 0 || stopping) continue;
            for (size_t i = 0; i < clients.size(); ++i) {
                auto& client = clients[i];
                const auto event = events[i + 1].revents;
                if (event & POLLIN) client.Read(*access);
                else if (event & POLLOUT) client.Write(*access);
                else if (event & (POLLERR | POLLHUP | POLLNVAL)) client.Close();
            }
            if (events[0].revents & POLLIN) Accept();
        }
    }
};

RapiListener::RapiListener(const std::string& address) : impl(std::make_unique<Impl>()) { impl->Open(address); }
RapiListener::~RapiListener() = default;
std::shared_ptr<RapiAccess> RapiListener::Access() const { return impl->access; }

}  // namespace frondSync

#else

namespace frondSync {
struct RapiListener::Impl {};
RapiListener::RapiListener(const std::string&) { throw std::runtime_error("RAPI listening is unavailable on Windows."); }
RapiListener::~RapiListener() = default;
std::shared_ptr<RapiAccess> RapiListener::Access() const { return {}; }
}  // namespace frondSync

#endif
