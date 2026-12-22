#pragma once

#include <deque>

#include "NetSyncWakeup.h"

namespace frondNet {

// The phone listens on the virtual PPP link. Keep one request in flight so
// retransmission needs only one segment and a bounded receive buffer.
class MRouterFileStream {
   public:
    enum class State { closed, connecting, open, failed };
    static constexpr size_t segmentBytes = 512;

    bool Start() {
        if (state == State::connecting || state == State::open || reset) return false;
        if (++sourcePort < 49152) sourcePort = 49152;
        localSequence += 65537;
        remoteSequence = 0;
        attempts = 0;
        deadline = 0;
        received.clear();
        state = State::connecting;
        return true;
    }

    void Close() {
        reset = reset || state == State::open;
        if (reset && inFlight) localSequence += uint32_t(sent.size());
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
        if (count) acknowledge = true;
        return count;
    }

    bool Input(const uint8_t* ip, size_t size) {
        using namespace netSyncDetail;
        const size_t ipHeader = (ip[0] & 15) * 4;
        if (ip[9] != 6 || ipHeader < 20 || size < ipHeader + 20 ||
            Get32(ip + 12) != guestAddress || Get32(ip + 16) != hostAddress) return false;
        const auto* tcp = ip + ipHeader;
        if (Get16(tcp) != port || Get16(tcp + 2) != sourcePort) return false;
        const size_t header = (tcp[12] >> 4) * 4;
        if (header < 20 || size < ipHeader + header || Get16(ip + 2) != size ||
            (Get16(ip + 6) & 0x3fff)) return true;
        const uint32_t pseudo = addressSum + uint32_t(size - ipHeader);
        if (Checksum(ip, ipHeader) || Checksum(tcp, size - ipHeader, pseudo)) return true;

        const uint8_t flags = tcp[13];
        const uint32_t sequence = Get32(tcp + 4);
        const uint32_t ack = Get32(tcp + 8);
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
            state = State::open;
            acknowledge = true;
            return true;
        }
        if (state != State::open) return true;
        if (flags & 0x04) {
            if (sequence == remoteSequence) Fail();
            return true;
        }
        if (flags & 0x10) {
            if (inFlight && ack == localSequence + sent.size()) {
                localSequence = ack;
                sent.clear();
                inFlight = false;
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
                    state = State::failed;
                }
            }
        }
        return true;
    }

    std::vector<uint8_t> Poll(uint64_t now) {
        if (reset) {
            reset = false;
            return Packet(0x14);
        }
        if (state == State::connecting && now >= deadline) {
            if (!TryAgain(now)) return {};
            return Packet(0x02);
        }
        if (state == State::open && !sent.empty() && now >= deadline &&
            (inFlight || window >= sent.size())) {
            if (!TryAgain(now)) return {};
            inFlight = true;
            acknowledge = false;
            return Packet(0x18, sent);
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

    void Fail() {
        if (state == State::open) {
            reset = true;
            if (inFlight) localSequence += uint32_t(sent.size());
        }
        state = State::failed;
        inFlight = false;
        sent.clear();
        acknowledge = false;
    }

    bool TryAgain(uint64_t now) {
        if (++attempts > 8) {
            Fail();
            return false;
        }
        deadline = now + 1'000'000'000;
        return true;
    }

    std::vector<uint8_t> Packet(uint8_t flags, const std::vector<uint8_t>& data = {}) const {
        using namespace netSyncDetail;
        std::vector<uint8_t> out(40 + data.size());
        out[0] = 0x45;
        Put16(out.data() + 2, uint16_t(out.size()));
        out[8] = 64;
        out[9] = 6;
        Put32(out.data() + 12, hostAddress);
        Put32(out.data() + 16, guestAddress);
        Put16(out.data() + 10, Checksum(out.data(), 20));
        auto* tcp = out.data() + 20;
        Put16(tcp, sourcePort);
        Put16(tcp + 2, port);
        Put32(tcp + 4, localSequence);
        Put32(tcp + 8, remoteSequence);
        tcp[12] = 0x50;
        tcp[13] = flags;
        Put16(tcp + 14, uint16_t(receiveLimit - received.size()));
        std::copy(data.begin(), data.end(), out.begin() + 40);
        Put16(tcp + 16, Checksum(tcp, out.size() - 20, addressSum + uint32_t(out.size() - 20)));
        return out;
    }

    State state = State::closed;
    uint16_t sourcePort{}, window{};
    uint32_t localSequence{}, remoteSequence{};
    unsigned attempts{};
    uint64_t deadline{};
    bool inFlight{}, acknowledge{}, reset{};
    std::vector<uint8_t> sent;
    std::deque<uint8_t> received;
};

}  // namespace frondNet
