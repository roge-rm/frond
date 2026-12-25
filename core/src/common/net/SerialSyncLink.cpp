#include "SerialSyncLink.h"

#include <algorithm>
#include <array>
#include <deque>
#include <optional>
#include <string_view>
#include <vector>

#include "../Wipe.h"
#include "../modem/PppServer.h"
#include "../sync/ActiveSync.h"
#include "CableLink.h"
#include "TcpRefusal.h"

namespace frondNet {

namespace {

using namespace cableLink;

// The two connections of a session, and Pocket Outlook's.
constexpr uint16_t syncPort = 990, webPort = 26675;
constexpr size_t webLimit = 6;
// The longest the link waits for the handheld to hang up, and between tries to end a connection before that.
constexpr uint64_t hangUpTime = 5 * second, stepTime = second;

// A connection from the handheld, straight into a pipe with no socket on this computer. It stays where it is
// for as long as its stack.
struct Connection {
    uint16_t port{}, peer{};  // peer is its port on the handheld
    std::shared_ptr<frondSync::SyncPipe> pipe;
    std::unique_ptr<Stack> stack;
    std::deque<Bytes> waiting;             // packets with data, until the pipe has room
    Bytes extra;                           // what libslirp handed over at once past that
    uint32_t peerFirst{};                  // the handheld's first sequence number
    uint32_t first{}, next{}, received{};  // our first and next sequence numbers, and the handheld's next
    uint32_t acknowledged{}, sent{};       // sent is bytes given to libslirp
    Secret secret;
    Newest ours, theirs;
    std::optional<uint32_t> peerEnd;  // where the handheld's side ends
    bool answered{false}, reset{false};
    // The link ends the connection itself, without libslirp. It's over once each side has the other's end.
    bool closing{false}, ended{false}, peerEnded{false};
    uint64_t closeAt{};
    std::optional<uint64_t> endBy;

    bool Over() const { return !stack && (!closing || (ended && peerEnded)); }
};

}  // namespace

struct SerialSyncLink::Impl final : IpNetwork {
    Impl(std::shared_ptr<frondSync::ActiveSyncSession> session, bool usb)
        : session(std::move(session)), ppp(*this, Options()), nudge(usb) {}

    static frondModem::PppServer::Options Options() {
        frondModem::PppServer::Options options;
        options.loginPrompt = false;
        options.wipe = true;
        options.netbiosServers = true;
        return options;
    }

    bool SessionOver() const { return session->Pipe(0).Closed(); }

    // The IpNetwork behind PPP. Service runs the stacks, so Poll has nothing to do.
    void Poll(uint64_t) override {}
    bool Receive(Bytes& packet) override {
        if (outgoing.empty()) return false;
        packet = std::move(outgoing.front().bytes);
        framedSecret |= outgoing.front().secret;
        outgoing.pop_front();
        return true;
    }
    void Send(Bytes packet, bool secret = false) {
        if (outgoing.size() < queueLimit) outgoing.push_back({std::move(packet), secret});
        else if (secret) Wipe(packet.data(), packet.size());
    }

    // Every packet from the handheld. Only TCP from its own address goes any further.
    void Input(const uint8_t* ip, size_t size, uint64_t now) override {
        const auto tcp = ParseTcp(ip, size);
        if (!tcp || tcp->from != guestAddress) return;
        // libslirp 4.8.0 trusts the urgent pointer, and ActiveSync never sends one.
        if (tcp->flags & urg) return;
        if (tcp->to == hostAddress) {
            if (Again(*tcp)) {
                again = true;
                return;
            }
            const auto found = std::find_if(connections.begin(), connections.end(), [&](const auto& each) {
                return each->port == tcp->destination && each->peer == tcp->source;
            });
            if (found != connections.end()) {
                auto& connection = **found;
                // The handheld uses the port of one that has ended again.
                if (!tcp->Opens() || (connection.stack && !connection.peerEnded)) {
                    Take(connection, *tcp, ip, size, now);
                    return;
                }
                // The session's side of it could still be writing.
                (*found)->pipe->Close();
                connections.erase(found);
            }
            if (tcp->Opens() && Open(*tcp, ip, size, now)) return;
            // Pocket Outlook tries again by itself, once there's room or the session is ready for it.
            if (tcp->Opens() && tcp->destination == webPort && !SessionOver()) return;
        }
        if (outgoing.size() >= queueLimit / 2) return;
        if (tcp->Opens()) {
            if (auto reset = TcpRefusal(ip, size); !reset.empty()) Send(std::move(reset));
        } else if (tcp->to == hostAddress && !(tcp->flags & rst)) {
            // Left over from a connection the link is done with, or from the last sync. Windows Mobile opens a
            // new one after a reset. Without it, it sends the same request again for up to a minute.
            Send(tcp->flags & ack ? Segment(tcp->destination, tcp->source, tcp->acknowledged, 0, rst)
                                  : Segment(tcp->destination, tcp->source, 0, tcp->End(), rst | ack));
        }
    }

    // A connection to port 990 past the session's two, before the session asked for the second, or in the place of
    // one that ended. The handheld has started over, and what's in the pipes, a password too, was for the one before.
    bool Again(const Tcp& tcp) const {
        if (!tcp.Opens() || tcp.destination != syncPort || SessionOver()) return false;
        for (const auto& each : connections)
            if (each->port == syncPort && each->peer == tcp.source) return each->peerFirst != tcp.sequence;
        return syncConnections >= 2 || (syncConnections && (!session->rapiExpected || session->Pipe(0).Ended()));
    }

    // The link and its session are for one connection of the handheld, so they end when it starts over. This can't
    // happen inside of PPP's own calls.
    void CheckAgain() {
        const bool open = ppp.IpcpOpen();
        // Only a repeated IPCP request is fine, and only before the session has started.
        again |= opened && !open && (syncConnections || ppp.GetPhase() == frondModem::PppServer::Phase::Establish);
        opened |= open;
        if (again && !SessionOver()) Lost();
    }

    // The pipe for a new connection, or nothing.
    std::shared_ptr<frondSync::SyncPipe> PipeFor(uint16_t port) {
        if (SessionOver()) return {};
        if (port == syncPort && syncConnections < 2)
            return {session, &session->Pipe(syncConnections)};
        if (port == webPort && std::count_if(connections.begin(), connections.end(),
                                             [](const auto& each) { return each->port == webPort; }) < long(webLimit))
            return session->AcceptAirSync();
        return {};
    }

    bool Open(const Tcp& tcp, const uint8_t* ip, size_t size, uint64_t now) {
        auto made = std::make_unique<Connection>();
        made->port = tcp.destination;
        made->peer = tcp.source;
        made->peerFirst = tcp.sequence;
        // The port is forwarded on 10.0.2.2, so libslirp's own address is one the handheld never uses.
        made->stack = std::make_unique<Stack>(hostAddress - 1, now, [this, to = made.get()](const uint8_t* ip, size_t size) {
            FromStack(*to, ip, size);
        });
        in_addr address{htonl(hostAddress)};
        const auto write = [](const void* data, size_t size, void* context) -> slirp_ssize_t {
            auto& self = *static_cast<Connection*>(context);
            const auto* bytes = static_cast<const uint8_t*>(data);
            const size_t taken = self.extra.empty() ? self.pipe->DeviceToHost(bytes, size) : 0;
            self.extra.insert(self.extra.end(), bytes + taken, bytes + size);
            return slirp_ssize_t(size);
        };
        if (!made->stack->Get() || slirp_add_guestfwd(made->stack->Get(), write, made.get(), &address, made->port))
            return false;
        made->pipe = PipeFor(made->port);
        if (!made->pipe) return false;
        if (made->port == syncPort) ++syncConnections, ++session->connections;
        connections.push_back(std::move(made));
        Take(*connections.back(), tcp, ip, size, now);
        return true;
    }

    void FromStack(Connection& connection, const uint8_t* ip, size_t size) {
        const auto tcp = ParseTcp(ip, size);
        if (!tcp || tcp->from != hostAddress || tcp->source != connection.port || tcp->destination != connection.peer) return;
        if ((tcp->flags & (syn | ack)) == (syn | ack)) {
            connection.first = tcp->sequence;
            if (!connection.answered) connection.next = connection.acknowledged = connection.first;
            connection.answered = true;
        }
        if (tcp->flags & rst) connection.reset = true;
        else if (Reached(tcp->End(), connection.next)) connection.next = tcp->End();
        if (tcp->flags & ack) connection.received = tcp->acknowledged;
        if (connection.ours.Take(*tcp)) nudge.Asked(&connection);
        Send(Bytes(ip, ip + size), connection.secret.In(*tcp));
    }

    // A packet for the connection. One with data waits for its turn, the rest can go ahead of it.
    void Take(Connection& connection, const Tcp& tcp, const uint8_t* ip, size_t size, uint64_t now) {
        if (connection.theirs.Take(tcp)) nudge.Said(&connection);
        if (connection.stack && (tcp.data || (tcp.flags & fin))) {
            if (connection.waiting.size() < queueLimit) connection.waiting.emplace_back(ip, ip + size);
        } else FromHandheld(connection, tcp, ip, size, now);
    }

    void FromHandheld(Connection& connection, const Tcp& tcp, const uint8_t* ip, size_t size, uint64_t now) {
        if ((tcp.flags & ack) && Reached(tcp.acknowledged, connection.acknowledged))
            connection.acknowledged = connection.secret.acknowledged = tcp.acknowledged;
        if (connection.closing) {
            // Take what still comes until both sides have ended.
            if (tcp.flags & rst) connection.ended = connection.peerEnded = true;
            if (!(tcp.flags & syn) && Reached(connection.received, tcp.sequence) && Reached(tcp.End(), connection.received)) {
                connection.received = tcp.End();
                if (tcp.flags & fin) connection.peerEnded = true;
            }
            if (tcp.data || (tcp.flags & fin))
                Send(Segment(connection.port, connection.peer, connection.next, connection.received, ack));
            if ((tcp.flags & ack) && tcp.acknowledged == connection.next) connection.ended = true;
            return;
        }
        if (!connection.stack) return;
        if (tcp.flags & fin) connection.peerEnd = tcp.End();
        if (tcp.flags & rst) connection.reset = true;
        connection.stack->Input(ip, size, now);
    }

    void Pump(Connection& connection, uint64_t now) {
        auto& pipe = *connection.pipe;
        // A closed pipe takes and drops everything, so what's left doesn't hold up the end.
        if (!connection.extra.empty()) {
            const auto taken = pipe.DeviceToHost(connection.extra.data(), connection.extra.size());
            connection.extra.erase(connection.extra.begin(), connection.extra.begin() + long(taken));
        }
        while (connection.extra.empty() && !connection.waiting.empty() &&
               (pipe.Closed() || !connection.stack || pipe.RoomFromDevice() >= connection.waiting.front().size())) {
            const Bytes packet = std::move(connection.waiting.front());
            connection.waiting.pop_front();
            if (const auto tcp = ParseTcp(packet.data(), packet.size()))
                FromHandheld(connection, *tcp, packet.data(), packet.size(), now);
        }
        if (connection.closing) End(connection, now);
        else if (connection.stack) Move(connection, now);
        if (!pipe.Closed()) return;
        if (!connection.endBy) connection.endBy = now + hangUpTime;
        if (now < *connection.endBy || connection.Over()) return;
        if (connection.answered)
            Send(Segment(connection.port, connection.peer, connection.next, connection.received, rst | ack));
        connection.stack.reset();
        connection.closing = connection.ended = connection.peerEnded = true;
    }

    // From the pipe to the handheld.
    void Move(Connection& connection, uint64_t now) {
        auto& pipe = *connection.pipe;
        const in_addr address{htonl(hostAddress)};
        // The handheld closed it. Nothing more can go to it.
        const auto cutOff = [&] {
            connection.stack.reset();
            if (connection.port == syncPort && !SessionOver()) session->GiveUp("Windows Mobile disconnected.", true);
            pipe.Close();
        };
        if (connection.reset) return cutOff();
        if (const auto room = slirp_socket_can_recv(connection.stack->Get(), address, connection.port)) {
            std::array<uint8_t, 4096> bytes;
            bool secret = false;
            if (const auto count = pipe.HostToDevice(bytes.data(), std::min(room, bytes.size()), &secret)) {
                connection.sent += uint32_t(count);
                if (secret) connection.secret.end = connection.first + 1 + connection.sent;
                slirp_socket_recv(connection.stack->Get(), address, connection.port, bytes.data(), int(count));
                if (secret) Wipe(bytes.data(), count);
            }
        }
        connection.stack->Poll(now);
        if (connection.reset) return cutOff();
        if (connection.extra.empty() && connection.peerEnd && Reached(connection.received, *connection.peerEnd)) {
            connection.peerEnd.reset();
            connection.peerEnded = true;
            pipe.FinishInput();
        }
        // libslirp can't end a connection from this side, so the link does once the handheld has everything.
        if (pipe.Closed() && connection.answered && !pipe.PendingToDevice() &&
            connection.next == connection.first + 1 + connection.sent && connection.acknowledged == connection.next) {
            connection.stack.reset();
            connection.closing = true;
            ++connection.next;
            connection.closeAt = now;
            End(connection, now);
        }
    }

    // Sends our end until the handheld has it.
    void End(Connection& connection, uint64_t now) {
        if (connection.ended || now < connection.closeAt) return;
        Send(Segment(connection.port, connection.peer, connection.next - 1, connection.received, fin | ack));
        connection.closeAt = now + stepTime;
    }

    // The handheld can send CLIENT again until it's answered, so before PPP is up another one starts PPP again. After
    // that it was taken away and put back, and needs a new link.
    void StartOver(uint64_t now) {
        if (state != State::waiting && (state != State::negotiating || ppp.IpcpOpen())) {
            Lost();
            return;
        }
        greeting.Answered();
        ppp.Answer(now);
        text = greetingAnswer;
        state = State::negotiating;
    }

    void Service(uint64_t now) {
        if (state == State::closed) return;
        if (state == State::waiting) {
            if (SessionOver()) Close();
            return;
        }
        if (greeting.Settled(now)) StartOver(now);
        if (state == State::closed) return;
        for (auto& connection : connections) Pump(*connection, now);
        connections.erase(std::remove_if(connections.begin(), connections.end(), [](const auto& each) { return each->Over(); }),
                          connections.end());
        ppp.Service(now);
        CheckAgain();
        if (state == State::closed) return;
        // Everything up to the last frame, and a little more if others followed it.
        if (framedSecret) secretInPpp = ppp.Available(), framedSecret = false;
        const bool carrier = ppp.Carrier(now);
        if (state == State::negotiating && ppp.IpcpOpen()) state = State::up, nudge.Asked(nullptr);
        if (nudge.Due(now, ppp.Available(), ppp.MidFrame())) ppp.Echo();
        if (!SessionOver() && (!carrier || ppp.GetPhase() == frondModem::PppServer::Phase::Terminating))
            session->GiveUp(state == State::negotiating ? "The handheld didn't finish connecting. Connect it again."
                                                        : "Windows Mobile disconnected.", true);
        if (!SessionOver()) return;
        if (state == State::up) {
            state = State::closing;
            closeBy = now + hangUpTime;
        }
        if (state == State::negotiating || !carrier || now >= closeBy) Close();
    }

    void Lost() {
        if (state == State::closed) return;
        session->GiveUp("Windows Mobile disconnected.");
        Close();
    }

    void Close() {
        state = State::closed;
        // Also ends Pocket Outlook's.
        for (auto& connection : connections) connection->pipe->Close();
        connections.clear();
        // Nothing stays in the pipes for later.
        for (const int number : {0, 1}) {
            std::array<uint8_t, 1024> bytes;
            while (const auto count = session->Pipe(number).HostToDevice(bytes.data(), bytes.size()))
                Wipe(bytes.data(), count);
        }
        for (auto& packet : outgoing) Wipe(packet.bytes.data(), packet.bytes.size());
        outgoing.clear();
        ppp.HangUp();
        text = {};
    }

    size_t ToDevice(uint8_t* data, size_t max, uint64_t now) {
        gaveSecret = false;
        if (state == State::closed) return 0;
        const size_t greeted = std::min(max, text.size());
        std::copy_n(text.data(), greeted, data);
        text.remove_prefix(greeted);
        gaveSecret = secretInPpp != 0;
        const size_t count = ppp.ToModem(data + greeted, max - greeted, now);
        secretInPpp -= std::min(secretInPpp, count);
        return greeted + count;
    }

    bool PasswordOnWire() const {
        return gaveSecret || (secretInPpp && state != State::closed) || session->passwordSent ||
               session->Pipe(0).SecretPending() || session->Pipe(1).SecretPending() ||
               std::any_of(connections.begin(), connections.end(),
                           [](const auto& each) { return each->stack && each->secret.Waiting(); }) ||
               std::any_of(outgoing.begin(), outgoing.end(), [](const Packet& packet) { return packet.secret; });
    }

    const std::shared_ptr<frondSync::ActiveSyncSession> session;
    frondModem::PppServer ppp;
    Nudge nudge;
    State state{State::waiting};
    Greeting greeting;
    std::string_view text;  // what's left of the answer to CLIENT
    std::deque<Packet> outgoing;
    // A password went into PPP since the last look, how much of PPP's queue may hold it, and whether what
    // ToDevice gave last may.
    bool framedSecret{false}, gaveSecret{false};
    size_t secretInPpp{0};
    std::vector<std::unique_ptr<Connection>> connections;
    size_t syncConnections{0};
    bool opened{false}, again{false};  // PPP was up, and the handheld started over
    uint64_t closeBy{0};
};

SerialSyncLink::SerialSyncLink(std::shared_ptr<frondSync::ActiveSyncSession> session, bool usb)
    : impl(std::make_unique<Impl>(std::move(session), usb)) {
    // One that another link had already.
    if (impl->session->connections) impl->Lost();
}

SerialSyncLink::~SerialSyncLink() { Lost(); }

SerialSyncLink::State SerialSyncLink::GetState() const { return impl->state; }

void SerialSyncLink::FromDevice(const uint8_t* data, size_t size, uint64_t nowNs) {
    if (size) impl->nudge.Heard(nowNs);
    for (size_t i = 0; i < size && impl->state != State::closed; ++i) {
        if (impl->state != State::waiting) {
            impl->ppp.FromModem(data + i, 1, nowNs);
            impl->CheckAgain();
            if (impl->state == State::closed) return;
        }
        if (impl->greeting.Take(data[i], nowNs, impl->state != State::waiting)) impl->StartOver(nowNs);
    }
}

size_t SerialSyncLink::ToDevice(uint8_t* data, size_t max, uint64_t nowNs) { return impl->ToDevice(data, max, nowNs); }

bool SerialSyncLink::PasswordOnWire() const { return impl->PasswordOnWire(); }

void SerialSyncLink::Service(uint64_t nowNs) { impl->Service(nowNs); }

void SerialSyncLink::Lost() { impl->Lost(); }

}  // namespace frondNet
