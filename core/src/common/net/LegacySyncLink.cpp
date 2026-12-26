#include "LegacySyncLink.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <deque>
#include <functional>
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
using RapiPort = frondSync::ActiveSyncSession::RapiPort;

constexpr uint16_t controlPort = 5679, rapiPort = 990, replicationPort = 5678;
// The longest the link waits for the handheld to hang up, and for each step before that.
constexpr uint64_t hangUpTime = 5 * second, stepTime = second;
// Port 990: how long one try may stay unanswered, and the pause after a refusal.
constexpr uint64_t silentTime = 5 * second, refusedPause = second;
#ifdef MSG_NOSIGNAL
constexpr int sendFlags = MSG_NOSIGNAL;
#else
constexpr int sendFlags = 0;  // SO_NOSIGPIPE instead
#endif

// A connection from the handheld to one of our ports, straight into a pipe with no socket on this computer.
struct Served {
    uint16_t port{};
    frondSync::SyncPipe* pipe{};
    uint16_t peer{};  // its port on the handheld, 0 before it connects
    std::unique_ptr<Stack> stack;
    uint32_t first{}, next{}, received{};  // our first and next sequence numbers, and the handheld's next
    uint32_t acknowledged{};
    uint32_t sent{};                       // bytes given to libslirp
    Secret secret;
    Newest ours, theirs;
    std::optional<uint32_t> peerEnd;       // where the handheld's side ends
    // closed: the handheld has our end. peerClosed: we have its end.
    bool answered{false}, reset{false}, closing{false}, closed{false}, peerClosed{false};
    uint64_t closeAt{};
    Bytes extra;  // what libslirp handed over at once past the pipe's room
};

// One of the handheld's two to port 5678. Packets wait here while the session catches up, so libslirp only
// gets what the pipe has room for.
struct Replication : Served {
    std::shared_ptr<frondSync::SyncPipe> held;
    std::deque<Bytes> waiting;
    std::optional<uint64_t> endBy;  // when to stop waiting for it to take the last of it
};

// One try at port 990. libslirp only opens a connection to the handheld for one that comes in on this
// computer, so the link listens on 127.0.0.1 and connects to itself.
struct Dial {
    std::unique_ptr<Stack> stack;
    int own{-1};           // the link's end
    sockaddr_in address{};  // and where it connects from
    uint16_t port{};       // that libslirp listens on, 0 once it has stopped
    bool taken{false};     // libslirp has the link's own connection
    bool clash{false};     // and one from another program that it can't tell from it
    bool asked{false}, connected{false}, refused{false}, ended{false};
    uint32_t first{};
    std::optional<uint32_t> end;  // the sequence number after our last
    bool endAcknowledged{false};
    std::vector<Bytes> resets;
    Bytes pending;
    size_t pendingAt{};
    uint32_t given{};  // bytes taken from the pipe
    Secret secret;
    Newest ours, theirs;
    bool shut{false}, readEnded{false};
    uint64_t started{}, shutAt{};

    uint16_t Source() const { return ntohs(address.sin_port); }
    ~Dial() {
        Wipe(pending.data(), pending.size());
        stack.reset();
        if (own >= 0) close(own);
    }
};

}  // namespace

struct LegacySyncLink::Impl final : IpNetwork {
    Impl(std::shared_ptr<frondSync::ActiveSyncSession> session, bool usb)
        : session(std::move(session)), ppp(*this, Options(usb)), nudge(usb) {}

    static frondModem::PppServer::Options Options(bool usb) {
        frondModem::PppServer::Options options;
        options.loginPrompt = false;
        options.legacyActiveSync = true;
        options.legacyActiveSyncUsb = usb;
        options.wipe = true;
        return options;
    }

    frondSync::SyncPipe& ControlPipe() { return session->Pipe(0); }
    frondSync::SyncPipe& RapiPipe() { return session->Pipe(1); }
    bool SessionOver() { return ControlPipe().Closed(); }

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

    // Every packet from the handheld. Only TCP from its own address to this one goes any further.
    void Input(const uint8_t* ip, size_t size, uint64_t now) override {
        const auto tcp = ParseTcp(ip, size);
        if (!tcp || tcp->from != guestAddress || tcp->to != hostAddress) return;
        // libslirp 4.8.0 trusts the urgent pointer, and ActiveSync never sends one.
        if (tcp->flags & urg) return;
        if (tcp->source == rapiPort && !tcp->Opens()) {
            FromRapi(*tcp, ip, size, now);
            return;
        }
        if (tcp->destination == controlPort) {
            if (!control.peer && tcp->Opens() && !SessionOver()) OpenControl(tcp->source, now);
            if (control.peer && tcp->source == control.peer) {
                FromServed(control, *tcp, ip, size, now);
                return;
            }
        }
        if (tcp->destination == replicationPort) {
            for (auto& each : replications)
                if (each->peer == tcp->source && !(each->closed && tcp->Opens())) {
                    if (each->waiting.size() < queueLimit) each->waiting.emplace_back(ip, ip + size);
                    return;
                }
            if (!tcp->Opens()) {
                // Left over from a connection the link is done with.
                if (!(tcp->flags & rst) && outgoing.size() < queueLimit / 2)
                    Send(tcp->flags & ack ? Segment(replicationPort, tcp->source, tcp->acknowledged, 0, rst)
                                          : Segment(replicationPort, tcp->source, 0, tcp->End(), rst | ack));
                return;
            }
            // The handheld uses the port of an old one again.
            replications.erase(std::remove_if(replications.begin(), replications.end(),
                                              [&](const auto& each) { return each->peer == tcp->source; }),
                               replications.end());
            if (!SessionOver())
                if (auto pipe = session->AcceptReplication()) {
                    auto made = std::make_unique<Replication>();
                    made->port = replicationPort;
                    made->pipe = pipe.get();
                    made->held = std::move(pipe);
                    if (Open(*made, tcp->source, now)) {
                        FromServed(*made, *tcp, ip, size, now);
                        replications.push_back(std::move(made));
                        return;
                    }
                    made->held->FinishInput();
                }
        }
        if (tcp->Opens() && outgoing.size() < queueLimit / 2) {
            // The handheld only hangs up by itself after a sync once its other ports are refused.
            if (tcp->destination == controlPort) ++session->refused;
            if (auto reset = TcpRefusal(ip, size); !reset.empty()) Send(std::move(reset));
        }
    }

    void OpenControl(uint16_t peer, uint64_t now) {
        control.port = controlPort;
        control.pipe = &ControlPipe();
        if (Open(control, peer, now)) ++session->connections;
    }

    // The connection stays where it is for as long as its stack.
    bool Open(Served& served, uint16_t peer, uint64_t now) {
        // The port is forwarded on 10.0.2.2, so libslirp's own address is one the handheld never uses.
        auto stack = std::make_unique<Stack>(hostAddress - 1, now, [this, to = &served](const uint8_t* ip, size_t size) {
            auto& served = *to;
            const auto tcp = ParseTcp(ip, size);
            if (!tcp || tcp->from != hostAddress || tcp->source != served.port || tcp->destination != served.peer) return;
            if ((tcp->flags & (syn | ack)) == (syn | ack)) {
                served.first = tcp->sequence;
                if (!served.answered) served.next = served.first;
                served.answered = true;
            }
            if (tcp->flags & rst) served.reset = true;
            else if (Reached(tcp->End(), served.next)) served.next = tcp->End();
            if (tcp->flags & ack) served.received = tcp->acknowledged;
            if (served.ours.Take(*tcp) && !OnlyPings(served)) nudge.Asked(&served);
            Send(Bytes(ip, ip + size), served.secret.In(*tcp));
        });
        in_addr address{htonl(hostAddress)};
        const auto write = [](const void* data, size_t size, void* context) -> slirp_ssize_t {
            auto& self = *static_cast<Served*>(context);
            const auto* bytes = static_cast<const uint8_t*>(data);
            const size_t taken = self.extra.empty() ? self.pipe->DeviceToHost(bytes, size) : 0;
            self.extra.insert(self.extra.end(), bytes + taken, bytes + size);
            return slirp_ssize_t(size);
        };
        if (!stack->Get() || slirp_add_guestfwd(stack->Get(), write, &served, &address, served.port)) return false;
        served.stack = std::move(stack);
        served.peer = peer;
        return true;
    }

    // Once RAPI is up, port 5679 only has a 4 byte question every 5 s and its answer, whose frames are too short to be
    // held back. Echoes for those would never stop.
    bool OnlyPings(const Served& served) const { return &served == &control && dial && dial->connected; }

    void FromServed(Served& served, const Tcp& tcp, const uint8_t* ip, size_t size, uint64_t now) {
        if (served.theirs.Take(tcp) && !OnlyPings(served)) nudge.Said(&served);
        if (tcp.flags & ack) served.acknowledged = served.secret.acknowledged = tcp.acknowledged;
        if (served.closing) {
            // libslirp is done with it. Take what still comes until both sides have ended.
            if (tcp.flags & rst) served.closed = served.peerClosed = true;
            if (!(tcp.flags & syn) && Reached(served.received, tcp.sequence) && Reached(tcp.End(), served.received)) {
                served.received = tcp.End();
                if (tcp.flags & fin) served.peerClosed = true;
            }
            if (tcp.data || (tcp.flags & fin)) Send(Segment(served.port, served.peer, served.next, served.received, ack));
            if ((tcp.flags & ack) && tcp.acknowledged == served.next) served.closed = true;
            return;
        }
        if (!served.stack) return;
        if (tcp.flags & fin) served.peerEnd = tcp.End();
        if (tcp.flags & rst) served.reset = true;
        served.stack->Input(ip, size, now);
    }

    void PumpControl(uint64_t now) {
        Pump(control, now, [&] { return SessionOver() && RapiOver(now); });
        if (!control.extra.empty() && !SessionOver()) session->GiveUp("Unexpected ActiveSync control message.");
    }

    void PumpReplication(uint64_t now) {
        for (auto& each : replications) {
            // A closed pipe takes and drops everything, so what's left doesn't hold up the end.
            if (!each->extra.empty())
                each->extra.erase(each->extra.begin(),
                                  each->extra.begin() + long(each->pipe->DeviceToHost(each->extra.data(), each->extra.size())));
            while (each->extra.empty() && !each->waiting.empty() && (each->pipe->Closed() || each->pipe->RoomFromDevice() >= each->waiting.front().size())) {
                const Bytes packet = std::move(each->waiting.front());
                each->waiting.pop_front();
                if (const auto tcp = ParseTcp(packet.data(), packet.size()))
                    FromServed(*each, *tcp, packet.data(), packet.size(), now);
            }
            Pump(*each, now, [&] { return each->pipe->Closed(); });
            if (!each->pipe->Closed() || (each->closed && each->peerClosed)) continue;
            if (!each->endBy) each->endBy = now + hangUpTime;
            if (now >= *each->endBy) {
                if (each->answered) Send(Segment(each->port, each->peer, each->next, each->received, rst | ack));
                each->stack.reset();
                each->closing = each->closed = each->peerClosed = true;
            }
        }
        const auto over = [](const auto& each) { return (each->closed && each->peerClosed) || (!each->stack && !each->closing); };
        replications.erase(std::remove_if(replications.begin(), replications.end(), over), replications.end());
    }

    // over says when this side is done with it.
    template <typename Over>
    void Pump(Served& served, uint64_t now, const Over& over) {
        if (served.closing) {
            if (!served.closed && now >= served.closeAt) {
                Send(Segment(served.port, served.peer, served.next - 1, served.received, fin | ack));
                served.closeAt = now + stepTime;
            }
            return;
        }
        if (!served.stack) return;
        auto& pipe = *served.pipe;
        const in_addr address{htonl(hostAddress)};
        if (const auto room = slirp_socket_can_recv(served.stack->Get(), address, served.port)) {
            std::array<uint8_t, 4096> bytes;
            bool secret = false;
            if (const auto count = pipe.HostToDevice(bytes.data(), std::min(room, bytes.size()), &secret)) {
                served.sent += uint32_t(count);
                if (secret) served.secret.end = served.first + 1 + served.sent;
                slirp_socket_recv(served.stack->Get(), address, served.port, bytes.data(), int(count));
                if (secret) Wipe(bytes.data(), count);
            }
        }
        served.stack->Poll(now);
        if (served.reset) {
            pipe.FinishInput();
            served.stack.reset();
            return;
        }
        if (served.extra.empty() && served.peerEnd && Reached(served.received, *served.peerEnd)) {
            served.peerEnd.reset();
            served.peerClosed = true;
            pipe.FinishInput();
        }
        // libslirp can't end a connection from this side, so the link does once the handheld has everything.
        if (over() && served.answered && !pipe.PendingToDevice() &&
            served.next == served.first + 1 + served.sent && served.acknowledged == served.next) {
            served.stack.reset();
            served.closing = true;
            ++served.next;
            served.closeAt = now;
            Pump(served, now, over);
        }
    }

    // The handheld has our end of the RAPI connection, or won't.
    bool RapiOver(uint64_t now) const {
        return !dial || dial->ended || dial->endAcknowledged || (dial->shut && now >= dial->shutAt + stepTime);
    }

    void StartDial(uint64_t now) {
        auto made = std::make_unique<Dial>();
        auto* self = made.get();
        self->started = now;
        self->stack = std::make_unique<Stack>(
            hostAddress, now, [this, self](const uint8_t* ip, size_t size) { FromDial(*self, ip, size); },
            [self](SlirpPollSocket fd) { Opened(*self, fd); });
        dialAt = now + refusedPause;
        auto* slirp = self->stack->Get();
        const in_addr host{htonl(INADDR_LOOPBACK)}, guest{htonl(guestAddress)};
        if (!slirp || slirp_add_hostfwd(slirp, false, host, 0, guest, rapiPort)) return;
        self->port = self->stack->ListeningPort();
        self->own = socket(AF_INET, SOCK_STREAM, 0);
        if (!self->port || self->own < 0) return;
        fcntl(self->own, F_SETFD, FD_CLOEXEC);
        fcntl(self->own, F_SETFL, O_NONBLOCK);
        const int on = 1;
        setsockopt(self->own, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
#ifndef MSG_NOSIGNAL
        setsockopt(self->own, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr = host;
        to.sin_port = htons(self->port);
        if (connect(self->own, reinterpret_cast<sockaddr*>(&to), sizeof(to)) && errno != EINPROGRESS) return;
        socklen_t length = sizeof(self->address);
        if (getsockname(self->own, reinterpret_cast<sockaddr*>(&self->address), &length)) return;
        dial = std::move(made);
    }

    // libslirp took a connection from its listener. The kernel says where it's from: the link's own socket
    // is the only one with both its address and its port.
    static void Opened(Dial& dial, SlirpPollSocket fd) {
        int listens = 0;
        socklen_t length = sizeof(listens);
        if (!getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listens, &length) && listens) return;
        sockaddr_in from{};
        length = sizeof(from);
        const bool known = !getpeername(fd, reinterpret_cast<sockaddr*>(&from), &length) && from.sin_family == AF_INET;
        if (known && from.sin_port != dial.address.sin_port) return;
        // libslirp makes every 127.x.x.x the same address, so another one with this port would get mixed up with it.
        if (known && from.sin_addr.s_addr == dial.address.sin_addr.s_addr) dial.taken = true;
        else dial.clash = true;
    }

    // What libslirp sends to port 990. Only the link's own connection gets through to the handheld.
    void FromDial(Dial& dial, const uint8_t* ip, size_t size) {
        const auto tcp = ParseTcp(ip, size);
        if (!tcp || dial.clash) return;
        if (!dial.taken || tcp->from != hostAddress || tcp->source != dial.Source() || tcp->destination != rapiPort) {
            if (auto reset = TcpRefusal(ip, size); !reset.empty()) dial.resets.push_back(std::move(reset));
            return;
        }
        if (tcp->Opens()) dial.first = tcp->sequence, dial.asked = true;
        if (tcp->flags & fin) dial.end = tcp->End();
        if (tcp->flags & rst) dial.ended = true;
        if (dial.ours.Take(*tcp)) nudge.Asked(&dial);
        Send(Bytes(ip, ip + size), dial.secret.In(*tcp));
    }

    void FromRapi(const Tcp& tcp, const uint8_t* ip, size_t size, uint64_t now) {
        if (!dial || !dial->asked || tcp.destination != dial->Source()) {
            // Left over from an earlier try.
            if ((tcp.flags & (ack | rst)) == ack) Send(Segment(tcp.destination, rapiPort, tcp.acknowledged, 0, rst));
            return;
        }
        if (dial->theirs.Take(tcp)) nudge.Said(dial.get());
        if (!dial->connected && (tcp.flags & ack) && tcp.acknowledged == dial->first + 1) {
            if (tcp.flags & rst) dial->refused = true;
            else if (tcp.flags & syn) dial->connected = true;
        }
        if (dial->connected && (tcp.flags & ack)) dial->secret.acknowledged = tcp.acknowledged;
        if (dial->connected && (tcp.flags & rst)) dial->ended = true;
        if (dial->end && (tcp.flags & ack) && Reached(tcp.acknowledged, *dial->end)) dial->endAcknowledged = true;
        dial->stack->Input(ip, size, now);
    }

    void PumpRapi(uint64_t now) {
        auto& pipe = RapiPipe();
        if (!dial) {
            const auto state = session->rapiPort.load();
            if (state != RapiPort::idle && state != RapiPort::connected && !pipe.Closed() && !SessionOver() && now >= dialAt)
                StartDial(now);
            if (!dial) return;
        }
        dial->stack->Poll(now);
        for (const auto& reset : dial->resets) dial->stack->Input(reset.data(), reset.size(), now);
        dial->resets.clear();
        if (dial->clash) {
            dial.reset();
            dialAt = now;
            return;
        }
        if (dial->taken && dial->port) {
            slirp_remove_hostfwd(dial->stack->Get(), false, in_addr{htonl(INADDR_LOOPBACK)}, dial->port);
            dial->port = 0;
        }
        if (!dial->connected) {
            const bool silent = now >= dial->started + silentTime;
            if (pipe.Closed()) dial.reset();
            else if (dial->refused || silent) {
                if (dial->refused) ++session->rapiRefusals;
                session->rapiPort = dial->refused ? RapiPort::refused : RapiPort::silent;
                dialAt = dial->refused ? now + refusedPause : now;
                dial.reset();
            }
            return;
        }
        if (session->rapiPort != RapiPort::connected) session->rapiPort = RapiPort::connected;
        MoveRapi(pipe, now);
    }

    void MoveRapi(frondSync::SyncPipe& pipe, uint64_t now) {
        std::array<uint8_t, 16384> bytes;
        while (!dial->shut) {
            if (dial->pendingAt == dial->pending.size()) {
                Wipe(dial->pending.data(), dial->pending.size());
                bool secret = false;
                const auto count = pipe.HostToDevice(bytes.data(), bytes.size(), &secret);
                dial->pending.assign(bytes.data(), bytes.data() + count);
                dial->pendingAt = 0;
                dial->given += uint32_t(count);
                if (secret && count) dial->secret.end = dial->first + 1 + dial->given, Wipe(bytes.data(), count);
                if (dial->pending.empty()) break;
            }
            const auto count =
                send(dial->own, dial->pending.data() + dial->pendingAt, dial->pending.size() - dial->pendingAt, sendFlags);
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
            if (count < 0) {
                Wipe(dial->pending.data(), dial->pending.size());
                dial->pending.clear();
                dial->pendingAt = 0;
                dial->ended = true;
            } else dial->pendingAt += size_t(count);
            if (dial->ended) break;
        }
        const bool sent = dial->pendingAt == dial->pending.size() && !pipe.PendingToDevice();
        if (pipe.Closed() && !dial->shut && (sent || dial->ended)) {
            shutdown(dial->own, SHUT_WR);
            dial->shut = true;
            dial->shutAt = now;
        }
        // A closed pipe takes and drops everything, so the handheld's last bytes don't hold up the end.
        while (!dial->readEnded) {
            const size_t room = pipe.Closed() ? bytes.size() : std::min(bytes.size(), pipe.RoomFromDevice());
            if (!room) break;
            const auto count = recv(dial->own, bytes.data(), room, 0);
            if (count > 0) {
                pipe.DeviceToHost(bytes.data(), size_t(count));
                continue;
            }
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
            dial->readEnded = true;
            pipe.FinishInput();
        }
    }

    // The handheld sends CLIENT until it's answered, so before PPP is up another one starts PPP again. After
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
        PumpRapi(now);
        PumpReplication(now);
        PumpControl(now);
        ppp.Service(now);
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
        dial.reset();
        control.stack.reset();
        replications.clear();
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

    bool PasswordOnWire() {
        return gaveSecret || (secretInPpp && state != State::closed) || session->passwordSent ||
               ControlPipe().SecretPending() || RapiPipe().SecretPending() || (control.stack && control.secret.Waiting()) ||
               (dial && !dial->ended && dial->secret.Waiting()) ||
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
    Served control;
    std::vector<std::unique_ptr<Replication>> replications;
    std::unique_ptr<Dial> dial;
    uint64_t dialAt{0}, closeBy{0};
};

LegacySyncLink::LegacySyncLink(std::shared_ptr<frondSync::ActiveSyncSession> session, bool usb)
    : impl(std::make_unique<Impl>(std::move(session), usb)) {}

LegacySyncLink::~LegacySyncLink() { Lost(); }

LegacySyncLink::State LegacySyncLink::GetState() const { return impl->state; }

void LegacySyncLink::FromDevice(const uint8_t* data, size_t size, uint64_t nowNs) {
    if (size) impl->nudge.Heard(nowNs);
    for (size_t i = 0; i < size && impl->state != State::closed; ++i) {
        if (impl->state != State::waiting) impl->ppp.FromModem(data + i, 1, nowNs);
        if (impl->greeting.Take(data[i], nowNs, impl->state != State::waiting)) impl->StartOver(nowNs);
    }
}

size_t LegacySyncLink::ToDevice(uint8_t* data, size_t max, uint64_t nowNs) {
    return impl->ToDevice(data, max, nowNs);
}

bool LegacySyncLink::PasswordOnWire() const { return impl->PasswordOnWire(); }

void LegacySyncLink::Service(uint64_t nowNs) { impl->Service(nowNs); }

void LegacySyncLink::Lost() { impl->Lost(); }

}  // namespace frondNet
