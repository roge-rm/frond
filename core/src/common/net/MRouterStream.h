#pragma once

#include <deque>
#include <utility>

#include "NetSyncWakeup.h"

namespace frondNet {

// One TCP connection between the PC and the phone on the virtual PPP link, to a port the phone
// listens on, or from the phone to a port the PC listens on. It sends as much as the phone's window
// takes, and after a second without an answer starts again from the first byte the phone hasn't
// acknowledged, one segment until that arrives.
class MRouterStream {
   public:
    enum class State { closed, connecting, listening, open, failed };
    static constexpr size_t segmentBytes = 536;
    static constexpr size_t sendLimit = 8192;  // bytes kept until the phone has them

    explicit MRouterStream(uint16_t guestPort) : guestPort(guestPort) {}

    // Waits for the phone to connect to this PC port. A closed connection goes back to waiting.
    bool Listen(uint16_t port) {
        if (state == State::connecting || state == State::open) return false;
        listener = true;
        sourcePort = port;
        guestPort = 0;
        ClearBuffers();
        state = State::listening;
        return true;
    }

    bool Start() {
        if (listener || state == State::connecting || state == State::open || !reset.empty()) return false;
        if (++sourcePort < 49152) sourcePort = 49152;
        localSequence += 65537;
        remoteSequence = 0;
        attempts = 0;
        deadline = 0;
        maxSegment = segmentBytes;
        received.clear();
        refused = false;
        state = State::connecting;
        return true;
    }

    void Close() {
        if (state == State::open) QueueReset(0x14, localSequence + uint32_t(inFlight), sourcePort);
        if (state == State::connecting && attempts) QueueReset(0x04, localSequence + 1, sourcePort);
        state = State::closed;
        ClearBuffers();
    }

    State Status() const { return state; }
    // The phone said that nothing listens on the port when it was last tried.
    bool Refused() const { return refused; }
    // Connections the phone has made to a listener.
    unsigned Connections() const { return connections; }
    // False when there is no room for all of it yet.
    bool Write(const uint8_t* bytes, size_t count) {
        if (state != State::open || count == 0 || count > sendLimit - sent.size()) return false;
        sent.insert(sent.end(), bytes, bytes + count);
        return true;
    }

    size_t Read(uint8_t* bytes, size_t capacity) {
        const size_t count = std::min(capacity, received.size());
        std::copy_n(received.begin(), count, bytes);
        received.erase(received.begin(), received.begin() + count);
        if (count && state == State::open) acknowledge = true;
        return count;
    }

    bool Input(const uint8_t* ip, size_t size) {
        using namespace netSyncDetail;
        if (size < 20 || (ip[0] >> 4) != 4) return false;
        const size_t ipHeader = (ip[0] & 15) * 4;
        if (ip[9] != 6 || ipHeader < 20 || size < ipHeader + 20 ||
            Get32(ip + 12) != mRouterAddresses.guest || Get32(ip + 16) != mRouterAddresses.host) return false;
        const auto* tcp = ip + ipHeader;
        const auto source = Get16(tcp), destination = Get16(tcp + 2);
        if (listener ? destination != sourcePort : source != guestPort || destination < 49152 || !sourcePort)
            return false;
        const size_t header = (tcp[12] >> 4) * 4;
        if (header < 20 || size < ipHeader + header || Get16(ip + 2) != size ||
            (Get16(ip + 6) & 0x3fff)) return true;
        const uint32_t pseudo = addressSum + uint32_t(size - ipHeader);
        if (Checksum(ip, ipHeader) || Checksum(tcp, size - ipHeader, pseudo)) return true;

        const uint8_t flags = tcp[13];
        const uint32_t sequence = Get32(tcp + 4);
        const uint32_t ack = Get32(tcp + 8);
        if (listener && Accept(tcp, header, flags, source, sequence, size - ipHeader - header)) return true;
        if (destination != sourcePort || state == State::closed || state == State::failed) {
            if ((flags & 0x16) == 0x12) lateReset = Packet(0x04, nullptr, 0, ack, destination);
            return true;
        }
        if (state == State::connecting) {
            if (!(flags & 0x10) || ack != localSequence + 1) return true;
            if (flags & 0x04) {
                // A listener may still be starting. Retry the SYN on its timer.
                refused = true;
                return true;
            }
            if (!(flags & 0x02)) return true;
            refused = false;
            ++localSequence;
            remoteSequence = sequence + 1;
            window = Get16(tcp + 14);
            ReadOptions(tcp, header);
            state = State::open;
            attempts = 0;
            acknowledge = true;
            return true;
        }
        if (state != State::open) return true;
        if (flags & 0x04) {
            if (sequence == remoteSequence) Fail(false);
            return true;
        }
        if (flags & 0x10) {
            const uint32_t advanced = ack - localSequence;
            if (advanced && advanced <= inFlight) {
                localSequence = ack;
                sent.erase(sent.begin(), sent.begin() + advanced);
                inFlight -= advanced;
                next -= std::min(next, size_t(advanced));
                attempts = 0;
                deadline = lastPoll + retryTime;
                resending = false;
            }
            if (ack == localSequence) window = Get16(tcp + 14);
        }
        const size_t count = size - ipHeader - header;
        if (count || (flags & 0x03)) {
            acknowledge = true;
            if (sequence == remoteSequence && count <= receiveLimit - received.size()) {
                received.insert(received.end(), tcp + header, tcp + header + count);
                remoteSequence += uint32_t(count);
                if (flags & 1) {
                    ++remoteSequence;
                    if (listener) {
                        // Answer the phone's close with our own and wait for its next connection.
                        reset = Packet(0x11, nullptr, 0, localSequence + uint32_t(inFlight), sourcePort);
                        state = State::listening;
                        ClearBuffers();
                    } else {
                        Fail(true);
                    }
                }
            }
        }
        return true;
    }

    std::vector<uint8_t> Poll(uint64_t now) {
        lastPoll = now;
        if (!reset.empty()) return std::exchange(reset, {});
        if (!synAck.empty()) return std::exchange(synAck, {});
        if (!lateReset.empty()) return std::exchange(lateReset, {});
        if (state == State::connecting && now >= deadline) {
            if (!TryAgain(now)) return {};
            return Packet(0x02);
        }
        if (state == State::open && inFlight && now >= deadline) {
            if (!TryAgain(now)) return {};
            next = 0;
            resending = true;
            return Segment(std::min({sent.size(), maxSegment, std::max(size_t(window), size_t(1))}));
        }
        if (state == State::open && next < sent.size() && next < window && !resending) {
            const size_t count = std::min({sent.size() - next, maxSegment, window - next});
            // A piece smaller than it could be waits until the phone has the rest or its window opens.
            if (count == maxSegment || count == sent.size() - next || !next) {
                if (!inFlight) TryAgain(now);
                return Segment(count);
            }
        }
        if (!acknowledge) return {};
        acknowledge = false;
        return Packet(0x10);
    }

   private:
    static constexpr size_t receiveLimit = 16384;
    static constexpr uint64_t retryTime = 1'000'000'000;
    static constexpr uint32_t addressSum = (mRouterAddresses.guest >> 16) + (mRouterAddresses.guest & 65535) +
                                           (mRouterAddresses.host >> 16) + (mRouterAddresses.host & 65535) + 6;

    void ClearBuffers() {
        received.clear();
        ClearSent();
    }
    void ClearSent() {
        sent.clear();
        inFlight = next = 0;
        resending = false;
        acknowledge = false;
        attempts = 0;
        deadline = 0;
    }

    std::vector<uint8_t> Segment(size_t count) {
        const auto at = next;
        next += count;
        inFlight = std::max(inFlight, next);
        acknowledge = false;
        return Packet(0x18, sent.data() + at, count, localSequence + uint32_t(at), sourcePort);
    }

    void ReadOptions(const uint8_t* tcp, size_t header) {
        using namespace netSyncDetail;
        for (size_t option = 20; option < header;) {
            const auto kind = tcp[option];
            if (!kind) break;
            if (kind == 1) { ++option; continue; }
            if (header - option < 2) break;
            const auto length = tcp[option + 1];
            if (length < 2 || length > header - option) break;
            if (kind == 2 && length == 4) {
                const auto mss = Get16(tcp + option + 2);
                if (mss) maxSegment = std::min(segmentBytes, size_t(mss));
            }
            option += length;
        }
    }

    // A listener's handling of a new connection and of packets that belong to no connection.
    bool Accept(const uint8_t* tcp, size_t header, uint8_t flags, uint16_t source, uint32_t sequence, size_t count) {
        using namespace netSyncDetail;
        const bool listening = state == State::listening || state == State::open;
        if ((flags & 0x17) == 0x02 && listening) {
            const bool again = state == State::open && source == guestPort && sequence + 1 == remoteSequence;
            if (!again) {
                // A phone that gave up on a connection opens another, which replaces it.
                ClearBuffers();
                guestPort = source;
                localSequence += 65537;
                remoteSequence = sequence + 1;
                attempts = 0;
                deadline = 0;
                window = Get16(tcp + 14);
                maxSegment = segmentBytes;
                ReadOptions(tcp, header);
                state = State::open;
                ++connections;
            }
            synAck = Packet(0x12, nullptr, 0, localSequence - 1, sourcePort);
            return true;
        }
        if (state == State::open && source == guestPort) return false;
        // Refuse it, so the phone doesn't wait for a port that is closed or a connection that is gone.
        if (!(flags & 0x04) && (count || (flags & 0x03))) {
            const auto port = std::exchange(guestPort, source);
            const auto acknowledged = std::exchange(remoteSequence, sequence + (flags & 0x02 ? 1 : 0));
            synAck = flags & 0x10 ? Packet(0x04, nullptr, 0, Get32(tcp + 8), sourcePort) : Packet(0x14, nullptr, 0, 0, sourcePort);
            guestPort = port;
            remoteSequence = acknowledged;
        }
        return true;
    }

    void Fail(bool notify) {
        if (notify && state == State::open)
            QueueReset(0x14, localSequence + uint32_t(inFlight), sourcePort);
        // A listener keeps waiting for the phone's next connection.
        if (listener) {
            state = State::listening;
            return ClearBuffers();
        }
        state = State::failed;
        ClearSent();
    }

    bool TryAgain(uint64_t now) {
        if (++attempts > 8) {
            Fail(true);
            return false;
        }
        deadline = now + retryTime;
        return true;
    }

    void QueueReset(uint8_t flags, uint32_t sequence, uint16_t destination) {
        reset = Packet(flags, nullptr, 0, sequence, destination);
    }

    std::vector<uint8_t> Packet(uint8_t flags) const {
        return Packet(flags, nullptr, 0, localSequence, sourcePort);
    }

    std::vector<uint8_t> Packet(uint8_t flags, const uint8_t* data, size_t count,
                                uint32_t sequence, uint16_t destination) const {
        using namespace netSyncDetail;
        std::vector<uint8_t> out(40 + count);
        out[0] = 0x45;
        Put16(out.data() + 2, uint16_t(out.size()));
        out[8] = 64;
        out[9] = 6;
        Put32(out.data() + 12, mRouterAddresses.host);
        Put32(out.data() + 16, mRouterAddresses.guest);
        Put16(out.data() + 10, Checksum(out.data(), 20));
        auto* tcp = out.data() + 20;
        Put16(tcp, destination);
        Put16(tcp + 2, guestPort);
        Put32(tcp + 4, sequence);
        if (flags & 0x10) Put32(tcp + 8, remoteSequence);
        tcp[12] = 0x50;
        tcp[13] = flags;
        Put16(tcp + 14, uint16_t(receiveLimit - received.size()));
        if (count) std::copy_n(data, count, out.begin() + 40);
        Put16(tcp + 16, Checksum(tcp, out.size() - 20, addressSum + uint32_t(out.size() - 20)));
        return out;
    }

    State state = State::closed;
    bool listener{false}, refused{false};
    uint16_t guestPort{};
    uint16_t sourcePort{}, window{};
    uint32_t localSequence{}, remoteSequence{};
    unsigned attempts{}, connections{};
    uint64_t deadline{}, lastPoll{};
    size_t inFlight{}, maxSegment{};  // inFlight counts every sent byte without an acknowledgement
    size_t next{};                    // where in sent the next segment starts
    bool acknowledge{}, resending{};
    std::vector<uint8_t> sent, reset, synAck, lateReset;  // synAck also holds a refusal
    std::deque<uint8_t> received;
};

}  // namespace frondNet
