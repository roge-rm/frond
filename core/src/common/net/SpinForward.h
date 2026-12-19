#pragma once

// Handspring's SPIN proxy for Blazer 2 at 10.0.2.7: DNS answers for its host names, then slirp
// guest forwards on port 443 (TLS, SpinTls) and 80 (plain HTTP), both into the machine's
// SpinSession. Blazer keeps at most one connection to each port open, so each port tracks one
// guest connection, picked up from its SYN and dropped on FIN or RST, like MmsForward.
// Core thread only. Page requests wait on the machine's WebService: each link keeps its answers in
// request order, and Poll sends each one once it and every one before it is ready. A link that
// closes cancels what it was still waiting for.

#include <arpa/inet.h>
#include <libslirp.h>

#include <algorithm>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "IpNetwork.h"
#include "NetSyncWakeup.h"
#include "web/SpinPki.h"
#include "web/SpinSession.h"
#include "web/SpinTls.h"

namespace frondNet {

class SpinForward {
   public:
    static constexpr uint32_t address = 0x0a000207;

    void Configure(Slirp* network, std::shared_ptr<frondWeb::SpinSession> spinSession) {
        if (!network || !spinSession) return;
        slirp = network;
        session = std::move(spinSession);
        server.s_addr = htonl(address);
        for (auto* link : {&secure, &plain}) {
            link->owner = this;
            if (slirp_add_guestfwd(slirp, Write, link, &server, link->port) != 0) session.reset();
        }
    }

    bool Enabled() const { return session != nullptr; }

    // DNS answers for the SPIN host names, as a whole IP packet for the guest; empty otherwise.
    std::vector<uint8_t> DnsReply(const uint8_t* packet, size_t size) const {
        using namespace netSyncDetail;
        if (!Enabled() || size < 40 || packet[9] != 17 || Get32(packet + 16) != dnsAddress) return {};
        const auto header = size_t(packet[0] & 15) * 4;
        if (header < 20 || header + 8 + 12 + 5 > size) return {};
        const auto* udp = packet + header;
        if (Get16(udp + 2) != 53) return {};
        const auto* query = udp + 8;
        const auto* question = query + 12;
        const size_t room = size - header - 8 - 12;
        std::string name;
        size_t at = 0;
        while (at < room && question[at]) {
            const size_t length = question[at];
            if (length > 63 || at + 1 + length >= room) return {};
            if (!name.empty()) name += '.';
            name.append(reinterpret_cast<const char*>(question + at + 1), length);
            at += length + 1;
        }
        if (at + 5 > room) return {};
        for (auto& c : name)
            if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
        // spin and pin for Blazer 2.1.4 (Treo 300), proxy, sproxy, jack and jill for 2.1.3 (270)
        // and 2.0.1 (180, 180g). The port, not the name, picks TLS or plain HTTP.
        static constexpr std::string_view names[] = {"spin", "pin", "proxy", "sproxy", "jack", "jill"};
        constexpr std::string_view domain = ".handspring.com";
        const std::string_view host(name);
        if (host.size() <= domain.size() || host.substr(host.size() - domain.size()) != domain ||
            std::find(std::begin(names), std::end(names), host.substr(0, host.size() - domain.size())) ==
                std::end(names))
            return {};
        if (Get16(question + at + 1) != 1 || Get16(question + at + 3) != 1) return {};  // A, IN
        const size_t questionSize = at + 1 + 4;
        std::vector<uint8_t> response(20 + 8 + 12 + questionSize + 16);
        response[0] = 0x45;
        Put16(response.data() + 2, uint16_t(response.size()));
        response[8] = 64;
        response[9] = 17;
        Put32(response.data() + 12, dnsAddress);
        Put32(response.data() + 16, Get32(packet + 12));
        Put16(response.data() + 10, Checksum(response.data(), 20));
        auto* responseUdp = response.data() + 20;
        Put16(responseUdp, 53);
        Put16(responseUdp + 2, Get16(udp));
        Put16(responseUdp + 4, uint16_t(response.size() - 20));
        auto* dns = responseUdp + 8;
        Put16(dns, Get16(query));
        Put16(dns + 2, 0x8180);
        Put16(dns + 4, 1);
        Put16(dns + 6, 1);
        std::copy_n(question, questionSize, dns + 12);
        auto* answer = dns + 12 + questionSize;
        Put16(answer, 0xc00c);
        Put16(answer + 2, 1);
        Put16(answer + 4, 1);
        Put32(answer + 6, 60);
        Put16(answer + 10, 4);
        Put32(answer + 12, address);
        return response;
    }

    // Watches the guest's TCP packets to 10.0.2.7 for connections opening and closing.
    void Input(const uint8_t* packet, size_t size) {
        using namespace netSyncDetail;
        if (!Enabled() || size < 40 || (packet[0] >> 4) != 4 || packet[9] != 6 || Get32(packet + 16) != address)
            return;
        const size_t header = size_t(packet[0] & 15) * 4;
        if (header < 20 || header + 20 > size) return;
        const auto* tcp = packet + header;
        const uint16_t source = Get16(tcp), destination = Get16(tcp + 2);
        Link* link = destination == secure.port ? &secure : destination == plain.port ? &plain : nullptr;
        if (!link) return;
        const uint8_t flags = tcp[13];
        if ((flags & 0x12) == 0x02) {
            // A SYN only starts a connection, so it replaces whatever this port had, even from
            // the same source port (a guest reset without FIN reuses it). Slirp hands replies to
            // the newest socket on the port.
            link->Clear();
            link->peer = source;
        } else if ((flags & 0x05) && source == link->peer) {
            link->Clear();
        }
    }

    void Poll() {
        for (auto* link : {&secure, &plain}) {
            Flush(*link);
            if (link->offset == link->response.size()) continue;
            const auto count =
                std::min(link->response.size() - link->offset, slirp_socket_can_recv(slirp, server, link->port));
            if (!count) continue;
            slirp_socket_recv(slirp, server, link->port,
                              reinterpret_cast<const uint8_t*>(link->response.data() + link->offset), int(count));
            link->offset += count;
            if (link->offset == link->response.size()) {
                link->response.clear();
                link->offset = 0;
            }
        }
    }

   private:
    struct Link {
        explicit Link(uint16_t port) : port(port) {}
        ~Link() { Clear(); }
        void Clear() {
            peer = 0;
            for (auto& answer : waiting) answer.Cancel();
            waiting.clear();
            tls.reset();
            reader = {};
            response.clear();
            offset = 0;
        }
        const uint16_t port;
        SpinForward* owner{};
        uint16_t peer{0};
        std::unique_ptr<frondWeb::SpinTls> tls;
        frondWeb::SpinRequestReader reader;
        std::deque<frondWeb::SpinAnswer> waiting;  // in request order
        std::string response;
        size_t offset{0};
    };

    static slirp_ssize_t Write(const void* bytes, size_t size, void* opaque) {
        auto& link = *static_cast<Link*>(opaque);
        link.owner->Receive(link, static_cast<const char*>(bytes), size);
        return slirp_ssize_t(size);
    }

    void Receive(Link& link, const char* bytes, size_t size) {
        if (!session) return;
        const bool secureLink = &link == &secure;
        std::string text;
        if (secureLink) {
            if (!link.tls) {
                const auto& pki = frondWeb::SpinPki::Get();
                link.tls = std::make_unique<frondWeb::SpinTls>(
                    frondWeb::SpinTls::Identity{pki.leafKey, {frondWeb::SpinPki::Leaf(session->SecureHost()), pki.root}},
                    frondWeb::SpinPki::SystemRandom);
            }
            link.tls->Input(reinterpret_cast<const uint8_t*>(bytes), size);
            text = link.tls->TakePlain();
        } else {
            text.assign(bytes, size);
        }
        if (!text.empty() && link.reader.Feed(text.data(), text.size())) {
            frondWeb::SpinRequest request;
            while (link.reader.Next(request)) {
                request.secure = secureLink;
                link.waiting.push_back(session->Answer(request));
            }
        }
        Flush(link);
    }

    // Moves ready answers, oldest first, into the link's outgoing bytes.
    static void Flush(Link& link) {
        while (!link.waiting.empty() && link.waiting.front().Ready()) {
            auto reply = link.waiting.front().Take();
            link.waiting.pop_front();
            if (link.tls) link.tls->Send(reply);
            else link.response += reply;
        }
        if (link.tls) link.response += link.tls->TakeOutput();
    }

    Slirp* slirp{};
    in_addr server{};
    std::shared_ptr<frondWeb::SpinSession> session;
    Link secure{443}, plain{80};
};

}  // namespace frondNet
