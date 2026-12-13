#ifndef FROND_MOBITEX_STATION_H
#define FROND_MOBITEX_STATION_H

#include <cstdint>
#include <deque>
#include <memory>
#include <utility>
#include <vector>

#include "../net/IpNetwork.h"
#include "MobitexCudp.h"
#include "MobitexFrame.h"
#include "PalmNetGateway.h"

namespace frondRadio {

class MobitexStation {
   public:
    static constexpr uint32_t stationMan = 1;
    static constexpr uint16_t headWord = (1 << 10) | (1 << 4) | 1;

    explicit MobitexStation(std::unique_ptr<frondNet::IpNetwork> network = {})
        : network(std::move(network)) {}

    void Enable(bool on) {
        if (enabled == on) return;
        enabled = on;
        if (enabled) nextBeacon = 0;
    }

    void Reset() {
        enabled = false;
        registeredMan = 0;
        pageSubscriber = false;
        nextPoll = 0;
        pending.clear();
        lastData.clear();
        nextBeacon = 0;
        sequence = 1;
        gateway.Reset();
        if (network) network->Reset();
    }

    void SetNetwork(std::unique_ptr<frondNet::IpNetwork> upstream) { network = std::move(upstream); }

    palmNet::Gateway& PalmNetGateway() { return gateway; }

    void Poll(uint64_t now) {
        if (!enabled) return;
        if (now >= nextBeacon) {
            BroadcastCoverage();
            nextBeacon = now + beaconInterval;
        }
        if (!registeredMan) return;

        gateway.Poll(now);
        if (network) network->Poll(now);
        if (!lastData.empty() && now >= nextPoll) {
            if (pageSubscriber) Page();
            Queue(MakeMobitexFrame(registeredMan, MobitexFrameType::poll, 15, {}, false));
            Queue(lastData);
            nextPoll = now + pollInterval;
            return;
        }
        if (!lastData.empty()) return;

        std::vector<uint8_t> ip;
        if (!gateway.Receive(ip) && (!network || !network->Receive(ip))) return;
        MapSubscriberAddress(ip, false);
        const auto mpak = mobitexCudp::Encode(ip.data(), ip.size(), stationMan, registeredMan);
        if (mpak.empty()) return;
        auto frame = MakeMobitexFrame(registeredMan, MobitexFrameType::data, sequence, mpak, true);
        if (frame.empty()) return;
        lastData = frame;
        nextPoll = now + pollInterval;
        if (pageSubscriber) Page();
        Queue(std::move(frame));
        sequence = sequence == 14 ? 1 : sequence + 1;
    }

    bool TakeMonitorSample(uint64_t now) {
        if (!enabled || now < nextBeacon) return false;
        nextBeacon = now + beaconInterval / 2;
        return true;
    }

    // Old saves used deadlines derived from absolute cycles and did not store the clock rate.
    void RearmAfterLegacyLoad() {
        nextBeacon = 0;
        nextPoll = 0;
    }

    bool Receive(std::vector<uint8_t>& frame) {
        if (!enabled || pending.empty()) return false;
        frame = std::move(pending.front());
        pending.pop_front();
        return true;
    }

    void Transmit(const uint8_t* bytes, size_t size, uint64_t now) {
        if (!enabled) return;
        const auto frame = DecodeMobitexFrame(bytes, size);
        if (!frame) return;

        switch (frame->type) {
            case MobitexFrameType::data:
                HandleData(*frame, now);
                break;
            case MobitexFrameType::reservation:
                if (registeredMan) {
                    Queue(MakeMobitexFrame(registeredMan, MobitexFrameType::goAhead,
                                           frame->sequence, {}, false));
                }
                break;
            case MobitexFrameType::resend:
                if (!lastData.empty() && frame->sequence == (lastData[4] & 0x0f))
                    Queue(lastData);
                break;
            case MobitexFrameType::selectiveNak:
                ResendSelected(*frame);
                break;
            case MobitexFrameType::acknowledgement:
                AcknowledgeDownlink(frame->sequence);
                break;
            default:
                break;
        }
    }

    void AcknowledgeDownlink(uint8_t seq) {
        if (lastData.empty() || (seq & 0x0f) != (lastData[4] & 0x0f)) return;
        lastData.clear();
        gateway.AcknowledgeRadioReply();
    }

    template <typename Chunk>
    void Save(Chunk& chunk) const {
        chunk.PutBool(enabled);
        chunk.Put32(registeredMan);
        chunk.Put64(nextBeacon);
        chunk.Put64(nextPoll);
        chunk.PutBool(pageSubscriber);
        chunk.Put8(sequence);
        SaveFrame(chunk, lastData);
        chunk.Put8(pending.size());
        for (const auto& frame : pending) SaveFrame(chunk, frame);
    }

    template <typename Chunk>
    bool Load(Chunk& chunk) {
        enabled = chunk.GetBool();
        registeredMan = chunk.Get32();
        nextBeacon = chunk.Get64();
        nextPoll = chunk.Get64();
        pageSubscriber = chunk.GetBool();
        sequence = chunk.Get8();
        if (registeredMan > 0xffffff || sequence == 0 || sequence > 14 ||
            !LoadFrame(chunk, lastData)) return false;

        const auto count = chunk.Get8();
        if (count > queueLimit) return false;
        pending.clear();
        for (unsigned index = 0; index < count; ++index) {
            pending.emplace_back();
            if (!LoadFrame(chunk, pending.back()) || pending.back().empty()) return false;
        }
        gateway.Reset();
        if (network) network->Reset();
        return true;
    }

   private:
    static constexpr size_t queueLimit = 16;
    static constexpr uint64_t beaconInterval = 500'000'000;
    static constexpr uint64_t pollInterval = 2'000'000'000;

    template <typename Chunk>
    static void SaveFrame(Chunk& chunk, const std::vector<uint8_t>& frame) {
        chunk.Put16(frame.size());
        for (auto byte : frame) chunk.Put8(byte);
    }

    template <typename Chunk>
    static bool LoadFrame(Chunk& chunk, std::vector<uint8_t>& frame) {
        const auto size = chunk.Get16();
        if (size > mobitexBlockSize * mobitexMaximumBlocks || size % mobitexBlockSize) return false;
        frame.resize(size);
        for (auto& byte : frame) byte = chunk.Get8();
        return frame.empty() || bool(DecodeMobitexFrame(frame.data(), frame.size()));
    }

    void Queue(std::vector<uint8_t> frame) {
        if (!frame.empty() && pending.size() < queueLimit) pending.push_back(std::move(frame));
    }

    void BroadcastCoverage() {
        // Subtype-one broadcast sweep with no neighbouring channels.
        std::vector<uint8_t> sweep(16);
        sweep[0] = 1;
        sweep[4] = 5;
        sweep[5] = 5;
        sweep[9] = 5;
        Queue(MakeMobitexFrame(0, MobitexFrameType::sweep, 24, sweep, false));

        std::vector<uint8_t> slots(12);
        slots[0] = 16;
        slots[2] = 8;
        slots[3] = 4;
        // Broadcast a FREE frame with access enabled for all 24-bit MANs.
        auto free = MakeMobitexFrame(0, MobitexFrameType::free, 24, slots, false);
        free[3] |= 0x20;
        Queue(std::move(free));
    }

    void Page() {
        // Subtype five, single MAN. Address matching uses the mask before the MAN.
        std::vector<uint8_t> page(15);
        page[0] = 5;
        page[1] = 1;
        std::fill_n(page.begin() + 8, 4, 0xff);
        PutMobitexAddress(page.data() + 12, registeredMan);
        Queue(MakeMobitexFrame(0, MobitexFrameType::sweep, 24, page, false));
    }

    void HandleData(const MobitexFrameView& frame, uint64_t now) {
        if (frame.payloadSize < 8) return;
        const uint32_t sender = MobitexAddress(frame.payload);
        const uint32_t recipient = MobitexAddress(frame.payload + 3);
        if (sender <= 47) return;
        const uint8_t type = frame.payload[7];
        if (recipient == stationMan && (type == 0xc6 || type == 0xc7)) {
            if (registeredMan != sender) {
                lastData.clear();
                pageSubscriber = false;
                gateway.ResetRadio();
            }
            registeredMan = sender;
            Acknowledge(frame, sender);
            ReplyToLogin(0xcf, 9);
            ReplyToLogin(0xca, 18);
            return;
        }

        if (sender != registeredMan) return;
        Acknowledge(frame, sender);
        if (recipient == stationMan && type == 0xd8) {
            pageSubscriber = (frame.payload[6] >> 5) != 7;
            return;
        }
        if (recipient == stationMan && type == 0xc8) {
            registeredMan = 0;
            pageSubscriber = false;
            lastData.clear();
            gateway.ResetRadio();
            if (network) network->Reset();
            return;
        }
        if (type != mobitexCudp::hpdataType) return;
        // Compact stock requests use the service port and carry only the sender port.
        constexpr uint16_t compactServicePort = 5002;
        auto ip = mobitexCudp::Decode(frame.payload, frame.payloadSize, compactServicePort);
        if (ip.empty()) return;
        MapSubscriberAddress(ip, true);
        if (!gateway.Input(ip, now) && network) network->Input(ip.data(), ip.size(), now);
    }

    void MapSubscriberAddress(std::vector<uint8_t>& packet, bool uplink) const {
        using namespace mobitexCudp;
        constexpr uint32_t networkMan = frondNet::guestAddress & 0xffffff;
        constexpr uint8_t tcp = 6;
        if (registeredMan == networkMan || !ValidIp(packet.data(), packet.size()) ||
            (Read16(packet.data() + 6) & 0x3fff))
            return;
        const size_t header = (packet[0] & 0x0f) * 4;
        const auto protocol = packet[9];
        if ((protocol != udp && protocol != tcp) ||
            packet.size() - header < (protocol == tcp ? 20 : udpHeaderSize))
            return;

        // The radio IP carries the MAN. Slirp uses its fixed guest address.
        auto* address = packet.data() + (uplink ? 12 : 16);
        const uint32_t from = uplink ? registeredMan : networkMan;
        if (address[0] != 10 || MobitexAddress(address + 1) != from) return;
        uint8_t translated[4]{10};
        PutMobitexAddress(translated + 1, uplink ? networkMan : registeredMan);
        const auto adjustChecksum = [&](uint8_t* checksum) {
            uint32_t sum = uint16_t(~Read16(checksum));
            for (size_t offset : {0u, 2u})
                sum += uint16_t(~Read16(address + offset)) + Read16(translated + offset);
            while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
            Write16(checksum, uint16_t(~sum));
        };
        adjustChecksum(packet.data() + 10);
        if (protocol == tcp)
            adjustChecksum(packet.data() + header + 16);
        else
            Write16(packet.data() + header + 6, 0);
        std::copy_n(translated, sizeof(translated), address);
    }

    void Acknowledge(const MobitexFrameView& frame, uint32_t sender) {
        if (frame.asksForAck) {
            Queue(MakeMobitexFrame(sender, MobitexFrameType::acknowledgement,
                                   frame.sequence, {}, false));
        }
    }

    void ReplyToLogin(uint8_t type, size_t length) {
        std::vector<uint8_t> mpak(length);
        PutMobitexAddress(mpak.data(), stationMan);
        PutMobitexAddress(mpak.data() + 3, registeredMan);
        mpak[7] = type;
        Queue(MakeMobitexFrame(registeredMan, MobitexFrameType::data, 15, mpak, false));
    }

    void ResendSelected(const MobitexFrameView& frame) {
        if (lastData.empty() || frame.payloadSize < 4 || frame.sequence != (lastData[4] & 0x0f))
            return;
        std::vector<uint8_t> response(lastData.begin(), lastData.begin() + mobitexBlockSize);
        response[3] = (response[3] & 0xe0) | static_cast<uint8_t>(MobitexFrameType::resent);
        for (size_t block = 1; block < lastData.size() / mobitexBlockSize; ++block) {
            if ((frame.payload[block / 8] & (0x80 >> (block % 8))) == 0) continue;
            const auto begin = lastData.begin() + block * mobitexBlockSize;
            response.insert(response.end(), begin, begin + mobitexBlockSize);
        }
        response[5] = response.size() / mobitexBlockSize;
        Queue(std::move(response));
    }

    std::unique_ptr<frondNet::IpNetwork> network;
    palmNet::Gateway gateway;
    std::deque<std::vector<uint8_t>> pending;
    std::vector<uint8_t> lastData;
    uint32_t registeredMan{0};
    uint64_t nextBeacon{0};
    uint64_t nextPoll{0};
    uint8_t sequence{1};
    bool pageSubscriber{false};
    bool enabled{false};
};

}  // namespace frondRadio

#endif
