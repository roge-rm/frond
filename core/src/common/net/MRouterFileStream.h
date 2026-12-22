#pragma once

#include <deque>
#include <utility>

#include "NetSyncWakeup.h"

namespace frondNet {

// The phone listens on the virtual PPP link. Keep one request in flight so
// retransmission needs only one segment and a bounded receive buffer.
class MRouterFileStream {
   public:
    enum class State { closed, connecting, open, failed };
    static constexpr size_t segmentBytes = 536;

    bool Start() {
        if (state == State::connecting || state == State::open || !reset.empty()) return false;
        if (++sourcePort < 49152) sourcePort = 49152;
        localSequence += 65537;
        remoteSequence = 0;
        attempts = 0;
        deadline = 0;
        maxSegment = segmentBytes;
        received.clear();
        state = State::connecting;
        return true;
    }

    void Close() {
        if (state == State::open) QueueReset(0x14, localSequence + uint32_t(inFlight), sourcePort);
        if (state == State::connecting && attempts) QueueReset(0x04, localSequence + 1, sourcePort);
        state = State::closed;
        received.clear();
        sent.clear();
        inFlight = false;
        acknowledge = false;
    }

    State Status() const { return state; }
    bool Write(const uint8_t* bytes, size_t count) {
        if (state != State::open || !sent.empty() || count == 0 || count > segmentBytes) return false;
        sent.assign(bytes, bytes + count);
        attempts = 0;
        deadline = 0;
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
            Get32(ip + 12) != guestAddress || Get32(ip + 16) != hostAddress) return false;
        const auto* tcp = ip + ipHeader;
        const auto destination = Get16(tcp + 2);
        if (Get16(tcp) != port || destination < 49152 || !sourcePort) return false;
        const size_t header = (tcp[12] >> 4) * 4;
        if (header < 20 || size < ipHeader + header || Get16(ip + 2) != size ||
            (Get16(ip + 6) & 0x3fff)) return true;
        const uint32_t pseudo = addressSum + uint32_t(size - ipHeader);
        if (Checksum(ip, ipHeader) || Checksum(tcp, size - ipHeader, pseudo)) return true;

        const uint8_t flags = tcp[13];
        const uint32_t sequence = Get32(tcp + 4);
        const uint32_t ack = Get32(tcp + 8);
        if (destination != sourcePort || state == State::closed || state == State::failed) {
            if ((flags & 0x16) == 0x12) lateReset = Packet(0x04, nullptr, 0, ack, destination);
            return true;
        }
        if (state == State::connecting) {
            if (!(flags & 0x10) || ack != localSequence + 1) return true;
            if (flags & 0x04) {
                // A listener may still be starting. Retry the SYN on its timer.
                return true;
            }
            if (!(flags & 0x02)) return true;
            ++localSequence;
            remoteSequence = sequence + 1;
            window = Get16(tcp + 14);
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
            state = State::open;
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
                if (!inFlight) {
                    deadline = 0;
                    attempts = 0;
                }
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
                    Fail(true);
                }
            }
        }
        return true;
    }

    std::vector<uint8_t> Poll(uint64_t now) {
        if (!reset.empty()) return std::exchange(reset, {});
        if (!lateReset.empty()) return std::exchange(lateReset, {});
        if (state == State::connecting && now >= deadline) {
            if (!TryAgain(now)) return {};
            return Packet(0x02);
        }
        if (state == State::open && !sent.empty() && now >= deadline && (inFlight || window)) {
            if (!TryAgain(now)) return {};
            if (!inFlight) inFlight = std::min({sent.size(), maxSegment, size_t(window)});
            acknowledge = false;
            return Packet(0x18, sent.data(), inFlight, localSequence, sourcePort);
        }
        if (!acknowledge) return {};
        acknowledge = false;
        return Packet(0x10);
    }

   private:
    static constexpr uint16_t port = 3000;
    static constexpr size_t receiveLimit = 16384;
    static constexpr uint32_t addressSum = (guestAddress >> 16) + (guestAddress & 65535) +
                                           (hostAddress >> 16) + (hostAddress & 65535) + 6;

    void Fail(bool notify) {
        if (notify && state == State::open)
            QueueReset(0x14, localSequence + uint32_t(inFlight), sourcePort);
        state = State::failed;
        inFlight = false;
        sent.clear();
        acknowledge = false;
    }

    bool TryAgain(uint64_t now) {
        if (++attempts > 8) {
            Fail(true);
            return false;
        }
        deadline = now + 1'000'000'000;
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
        Put32(out.data() + 12, hostAddress);
        Put32(out.data() + 16, guestAddress);
        Put16(out.data() + 10, Checksum(out.data(), 20));
        auto* tcp = out.data() + 20;
        Put16(tcp, destination);
        Put16(tcp + 2, port);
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
    uint16_t sourcePort{}, window{};
    uint32_t localSequence{}, remoteSequence{};
    unsigned attempts{};
    uint64_t deadline{};
    size_t inFlight{}, maxSegment{};
    bool acknowledge{};
    std::vector<uint8_t> sent, reset, lateReset;
    std::deque<uint8_t> received;
};

}  // namespace frondNet
