#pragma once

#include <array>
#include <memory>
#include <string>

#include "IpNetwork.h"
#include "MRouterStream.h"
#include "storage/FatNames.h"

namespace frondNet {

// The PC's side of a Sony Ericsson's mRouter link, above PPP. It answers the phone's lookup of wsockhost.mrouter, takes
// its registration on port 3004 and has the connections to the phone's file, backup and sync services and from its
// SyncML client. Nothing else gets through, and no host sockets are used. Single-threaded, and now is in nanoseconds on
// any clock that only goes up.
class MRouterNetwork : public IpNetwork {
   public:
    // What the phone said when it registered. The numbers are its own.
    struct Field {
        uint32_t type{0};
        std::string text;
    };
    static constexpr uint32_t makerField = 3, serviceField = 0x22;
    static constexpr uint16_t filesPort = 3000, backupPort = 3003, syncPort = 20000;

    MRouterNetwork() { MakeStreams(); }

    IpAddresses Addresses() const override { return mRouterAddresses; }

    bool Registered() const { return phase == Phase::registered && Current(); }
    // The phone registered in a way Frond doesn't know, so it's waiting for an answer.
    bool Unknown() const { return phase == Phase::invalid && Current(); }
    const std::vector<Field>& Fields() const { return fields; }

    std::weak_ptr<MRouterStream> Files() { return files; }
    std::weak_ptr<MRouterStream> Backup() { return backup; }
    std::weak_ptr<MRouterStream> Sync() { return sync; }
    std::weak_ptr<MRouterStream> SyncServer() { return syncServer; }

    void Input(const uint8_t* packet, size_t size, uint64_t) override {
        if (size < 20 || size > 1500 || (packet[0] >> 4) != 4) return;
        if (auto answer = DnsReply(packet, size); !answer.empty()) {
            if (incoming.size() < queueLimit) incoming.push_back(std::move(answer));
            return;
        }
        for (const auto& stream : {files, backup, sync, syncServer})
            if (stream->Input(packet, size)) return;
        if (control->Input(packet, size)) ReadControl();
    }

    void Poll(uint64_t now) override {
        for (const auto& stream : {control, files, backup, sync, syncServer}) {
            if (incoming.size() >= queueLimit) break;
            auto packet = stream->Poll(now);
            if (!packet.empty()) incoming.push_back(std::move(packet));
        }
    }

    bool Receive(std::vector<uint8_t>& packet) override {
        if (incoming.empty()) return false;
        packet = std::move(incoming.front());
        incoming.pop_front();
        return true;
    }

    // The old connections are gone for whoever still has one.
    void Reset() override {
        incoming.clear();
        MakeStreams();
        StartOver();
    }

   private:
    static constexpr uint16_t controlPort = 3004;
    static constexpr size_t queueLimit = 64;  // packets, as TCP sends again what's lost
    static constexpr size_t maxFields = 64, maxFieldBytes = 512;
    static constexpr std::array<uint8_t, 4> p800Hello{0x14, 0, 2, 0};
    static constexpr std::array<uint8_t, 4> p900Hello{0x16, 0, 2, 0};
    enum class Phase { hello, type, length, payload, registered, invalid };

    void MakeStreams() {
        control = std::make_shared<MRouterStream>(0);
        control->Listen(controlPort);
        files = std::make_shared<MRouterStream>(filesPort);
        backup = std::make_shared<MRouterStream>(backupPort);
        sync = std::make_shared<MRouterStream>(syncPort);
        syncServer = std::make_shared<MRouterStream>(0);
    }

    bool Current() const { return control->Status() == MRouterStream::State::open && control->Connections() == connection; }
    void StartOver() {
        connection = control->Connections();
        phase = Phase::hello;
        used = remaining = 0;
        text.clear();
        fields.clear();
    }
    void ReadControl() {
        if (!Current()) StartOver();
        uint8_t bytes[256];
        while (const auto count = control->Read(bytes, sizeof(bytes)))
            for (size_t i = 0; i < count; ++i) Take(bytes[i]);
    }

    // The phone writes the version word, reads a four-byte reply, then sends
    // pairs of little-endian type and byte count followed by UTF-16LE data.
    void Take(uint8_t byte) {
        if (phase == Phase::registered || phase == Phase::invalid) return;
        if (phase == Phase::payload) {
            if (remaining & 1) text.back() |= uint16_t(byte) << 8;
            else text.push_back(byte);
            if (!--remaining) EndField();
            return;
        }
        word[used++] = byte;
        if (used != word.size()) return;
        used = 0;
        if (phase == Phase::hello) {
            const bool known = word == p800Hello || word == p900Hello;
            if (known) control->Write(word.data(), word.size());
            phase = known ? Phase::type : Phase::invalid;
            return;
        }
        const uint32_t value = uint32_t(word[0]) | (uint32_t(word[1]) << 8) |
                               (uint32_t(word[2]) << 16) | (uint32_t(word[3]) << 24);
        if (phase == Phase::type) {
            type = value;
            phase = Phase::length;
        } else if (value > maxFieldBytes || (value & 1) || (!type && value)) {
            phase = Phase::invalid;
        } else if (!type) {
            phase = Phase::registered;
        } else {
            remaining = value;
            phase = Phase::payload;
            if (!remaining) EndField();
        }
    }
    void EndField() {
        if (fields.size() < maxFields) fields.push_back({type, frondStorage::fat::utf8(text)});
        text.clear();
        phase = Phase::type;
    }

    static std::vector<uint8_t> DnsReply(const uint8_t* packet, size_t size) {
        using namespace netSyncDetail;
        constexpr std::array<uint8_t, 19> name{
            9, 'w', 's', 'o', 'c', 'k', 'h', 'o', 's', 't', 7, 'm', 'r', 'o', 'u', 't', 'e', 'r', 0};
        constexpr size_t questionSize = name.size() + 4;
        if (size < 20 || packet[9] != 17 || Get32(packet + 12) != mRouterAddresses.guest ||
            Get32(packet + 16) != mRouterAddresses.dns || (Get16(packet + 6) & 0x3fff))
            return {};
        const size_t header = (packet[0] & 15) * 4;
        if (header < 20 || size < header + 20 + questionSize || Get16(packet + 2) != size) return {};
        const auto* udp = packet + header;
        const auto* query = udp + 8;
        const auto* question = query + 12;
        if (Get16(udp + 2) != 53 || Get16(udp + 4) != size - header ||
            (Get16(query + 2) & 0xf800) || Get16(query + 4) != 1 ||
            Get16(question + name.size() + 2) != 1 ||
            !std::equal(name.begin(), name.end(), question, [](uint8_t expected, uint8_t value) {
                return expected == (value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value);
            }))
            return {};

        const bool ipv4 = Get16(question + name.size()) == 1;
        std::vector<uint8_t> response(40 + questionSize + (ipv4 ? 16 : 0));
        response[0] = 0x45;
        Put16(response.data() + 2, response.size());
        response[8] = 64;
        response[9] = 17;
        Put32(response.data() + 12, mRouterAddresses.dns);
        Put32(response.data() + 16, mRouterAddresses.guest);
        Put16(response.data() + 10, Checksum(response.data(), 20));
        auto* replyUdp = response.data() + 20;
        Put16(replyUdp, 53);
        Put16(replyUdp + 2, Get16(udp));
        Put16(replyUdp + 4, response.size() - 20);
        auto* reply = replyUdp + 8;
        Put16(reply, Get16(query));
        Put16(reply + 2, 0x8080 | (Get16(query + 2) & 0x0100));
        Put16(reply + 4, 1);
        Put16(reply + 6, ipv4 ? 1 : 0);
        std::copy_n(question, questionSize, reply + 12);
        if (ipv4) {
            auto* answer = reply + 12 + questionSize;
            Put16(answer, 0xc00c);
            Put16(answer + 2, 1);
            Put16(answer + 4, 1);
            Put32(answer + 6, 60);
            Put16(answer + 10, 4);
            Put32(answer + 12, mRouterAddresses.host);
        }
        return response;
    }

    std::shared_ptr<MRouterStream> control, files, backup, sync, syncServer;
    std::deque<std::vector<uint8_t>> incoming;
    unsigned connection{0};  // the one the registration came on
    Phase phase{Phase::hello};
    std::array<uint8_t, 4> word{};
    size_t used{0}, remaining{0};
    uint32_t type{0};
    std::u16string text;
    std::vector<Field> fields;
};

}  // namespace frondNet
