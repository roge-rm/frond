#pragma once

#include <arpa/inet.h>
#include <libslirp.h>

#include <algorithm>
#include <charconv>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "radio/MmsService.h"

namespace frondNet {

class MmsForward {
public:
    static constexpr uint32_t address = 0x0a000205;
    static constexpr uint16_t port = 8080;

    void Configure(Slirp* slirp, std::shared_ptr<frondRadio::MmsService> service, std::string line) {
        if (!slirp || !service) return;
        this->slirp = slirp;
        server.s_addr = htonl(address);
        if (slirp_add_guestfwd(slirp, Write, this, &server, port) != 0) return;
        this->service = std::move(service);
        this->line = std::move(line);
    }

    bool Owns(const uint8_t* packet, std::size_t size) const {
        if (!service || size < 40 || (packet[0] >> 4) != 4 || packet[9] != 6 ||
            packet[16] != 10 || packet[17] != 0 || packet[18] != 2 || packet[19] != 5)
            return false;
        const std::size_t ihl = (packet[0] & 15) * 4;
        return ihl >= 20 && ihl + 20 <= size && Word(packet + ihl + 2) == port;
    }

    bool Input(const uint8_t* packet, std::size_t size) {
        if (!Owns(packet, size)) return true;
        const auto* tcp = packet + (packet[0] & 15) * 4;
        const auto source = Word(tcp);
        const bool syn = (tcp[13] & 0x12) == 2;
        if (syn && source != peer) {
            if (peer) return false;
            peer = source;
        }
        if (source != peer) return false;
        if (tcp[13] & 0x05) Clear();
        return true;
    }

    void Poll() {
        if (!peer || offset == response.size()) return;
        const auto size = std::min(response.size() - offset, slirp_socket_can_recv(slirp, server, port));
        if (!size) return;
        slirp_socket_recv(slirp, server, port,
                         reinterpret_cast<const uint8_t*>(response.data() + offset), static_cast<int>(size));
        offset += size;
    }

private:
    static constexpr std::size_t headerLimit = 16 * 1024;

    static uint16_t Word(const uint8_t* bytes) { return uint16_t(bytes[0] << 8 | bytes[1]); }

    void Clear() {
        peer = 0;
        offset = 0;
        request.clear();
        response.clear();
    }

    static slirp_ssize_t Write(const void* bytes, std::size_t size, void* opaque) {
        auto& forward = *static_cast<MmsForward*>(opaque);
        if (!forward.peer || !forward.response.empty()) return size;
        if (size > headerLimit + frondRadio::MmsService::maxMessageBytes - forward.request.size()) {
            forward.Reply({413, {}});
        } else {
            forward.request.append(static_cast<const char*>(bytes), size);
            forward.Parse();
        }
        return size;
    }

    void Parse() {
        const auto headerEnd = request.find("\r\n\r\n");
        if (headerEnd == request.npos) {
            if (request.size() > headerLimit) Reply({431, {}});
            return;
        }
        if (headerEnd > headerLimit) { Reply({431, {}}); return; }
        const std::string_view head(request.data(), headerEnd);
        const auto firstLine = head.find("\r\n");
        const auto start = head.substr(0, firstLine);
        const auto space = start.find(' ');
        if (space == start.npos) { Reply({400, {}}); return; }
        auto path = start.substr(space + 1);
        const auto end = path.find(' ');
        if (end == path.npos) { Reply({400, {}}); return; }
        path = path.substr(0, end);
        const auto method = start.substr(0, space);
        constexpr std::string_view prefix = "/mms/";
        if (method == "GET" && path.substr(0, prefix.size()) == prefix) {
            Reply(service->Get(line, path.substr(prefix.size())));
            return;
        }
        if (method != "POST" || (path != "/mms" && path != "/mms/")) { Reply({404, {}}); return; }

        std::size_t length = 0;
        bool contentLength = false;
        auto headers = firstLine == head.npos ? std::string_view{} : head.substr(firstLine + 2);
        while (!headers.empty()) {
            const auto newline = headers.find("\r\n");
            const auto field = headers.substr(0, newline);
            headers = newline == headers.npos ? std::string_view{} : headers.substr(newline + 2);
            const auto colon = field.find(':');
            if (colon == field.npos) continue;
            std::string name(field.substr(0, colon));
            for (auto& c : name) if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
            if (name != "content-length") continue;
            auto value = field.substr(colon + 1);
            const auto at = value.find_first_not_of(" \t");
            if (at == value.npos || contentLength) { Reply({400, {}}); return; }
            value.remove_prefix(at);
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), length);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
                Reply({400, {}});
                return;
            }
            contentLength = true;
        }
        if (!contentLength) { Reply({400, {}}); return; }
        if (length > frondRadio::MmsService::maxMessageBytes) { Reply({413, {}}); return; }
        const auto body = headerEnd + 4;
        if (request.size() - body < length) return;
        Reply(service->Post(line, {request.begin() + body, request.begin() + body + length}));
    }

    void Reply(frondRadio::MmsService::Response result) {
        response = "HTTP/1.0 " + std::to_string(result.status) + (result.status == 200 ? " OK" : " Error") +
                   "\r\nContent-Type: application/vnd.wap.mms-message\r\nContent-Length: " +
                   std::to_string(result.body.size()) + "\r\nConnection: close\r\n\r\n";
        response.append(result.body.begin(), result.body.end());
        request.clear();
    }

    Slirp* slirp{};
    in_addr server{};
    std::shared_ptr<frondRadio::MmsService> service;
    std::string line, request, response;
    uint16_t peer = 0;
    std::size_t offset = 0;
};

}
