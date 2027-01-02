#pragma once

#include "nokia_geos_sim.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace frond::nokiaGeos {

class RbusPeer {
public:
    static constexpr unsigned vserCapacity = 8192;
    struct Request { unsigned id, resyncs; uint8_t sequence; };
    enum class Wire { Fbus, E3g };
    explicit RbusPeer(Wire wire = Wire::Fbus) : wire(wire) {}
    void start() {
        inputSize = fragmentSize = outgoingSequence = 0;
        pendingFragments = lastSequence = 0;
        haveSequence = false;
        fragmentType = 0;
        vserPaused = false;
        vserInput.clear();
        outgoing.clear();
        e3gSequences.fill(0);
        e3gSequenceSeen = 0;
        if (wire == Wire::Fbus) linkStart();
    }

    bool readable() const { return !outgoing.empty(); }
    uint8_t read() {
        const auto byte = outgoing.front();
        outgoing.pop_front();
        return byte;
    }

    std::vector<uint8_t> takeVserInput() {
        std::vector<uint8_t> result;
        result.swap(vserInput);
        return result;
    }

    size_t vserPendingInput() const { return vserInput.size(); }

    size_t readVser(uint8_t* buffer, size_t length) {
        const auto size = std::min(length, vserInput.size());
        std::copy_n(vserInput.begin(), size, buffer);
        vserInput.erase(vserInput.begin(), vserInput.begin() + size);
        return size;
    }

    bool sendVser(const uint8_t* data, size_t length) {
        if (vserPaused || !data || !length || length > 250) return false;
        if (wire == Wire::E3g) {
            std::array<uint8_t, 252> record{1, uint8_t(length)};
            std::copy_n(data, length, record.begin() + 2);
            return sendE3gData(7, record.data(), length + 2);
        }
        std::array<uint8_t, 254> body{};
        body[0] = 1;
        body[1] = uint8_t(length);
        for (size_t i = 0; i < length; ++i) body[i + 2] = data[i];
        const auto sequence = uint8_t((outgoingSequence + 1) & 7);
        body[length + 2] = 1;
        body[length + 3] = 0xc0 | sequence;
        if (!send(0x84, body.data(), length + 4)) return false;
        outgoingSequence = sequence;
        return true;
    }

    bool sendBatteryLevel(uint8_t bars) {
        // The guest treats the voltage 0x00ff as unavailable.
        const std::array<uint8_t, 3> fields{bars, 0, 0xff};
        return sendEci(11011, fields.data(), fields.size());
    }

    bool sendBatteryCharging(bool active) {
        return sendEci(active ? 11005 : 11006, nullptr, 0);
    }

    bool sendDataPhonePowered() {
        const uint8_t enabled = 1;
        return sendEci(3012, &enabled, 1);
    }

    bool sendDataNetworkRegistered() {
        const uint8_t enabled = 1;
        return sendEci(3001, &enabled, 1);
    }

    bool sendOutgoingCallStarted(uint8_t slot, uint8_t kind, std::string_view number) {
        if (!validCallSlot(slot) || (kind != 1 && kind != 5) || number.empty() || number.size() > 31 ||
            number.find_first_not_of("0123456789+*#") != std::string_view::npos) return false;
        // ECI 2004 inserts a new call in the slot, with the dialled number and no alternate names.
        std::array<uint8_t, 38> fields{1, slot, kind, uint8_t(number.size())};
        for (size_t i = 0; i < number.size(); ++i) fields[4 + i] = number[i];
        if (wire == Wire::E3g) return sendEci(2004, fields.data(), 4 + number.size());
        fields[4 + number.size()] = 1;
        return sendEci(2004, fields.data(), 7 + number.size());
    }

    bool sendIncomingCall(uint8_t slot, std::string_view number) {
        if (!validCallSlot(slot) || number.empty() || number.size() > 31 ||
            number.find_first_not_of("0123456789+") != std::string_view::npos) return false;
        std::array<uint8_t, 38> fields{slot, uint8_t(number.size())};
        std::copy(number.begin(), number.end(), fields.begin() + 2);
        if (wire == Wire::E3g) {
            fields[2 + number.size()] = fields[3 + number.size()] = 1;
            return sendEci(2011, fields.data(), 4 + number.size());
        }
        // ECI 2011 carries a second counted string and a voice class byte.
        constexpr std::array<uint8_t, 5> voiceFields{1, 0, 1, 1, 0};
        std::copy(voiceFields.begin(), voiceFields.end(), fields.begin() + 2 + number.size());
        return sendEci(2011, fields.data(), 7 + number.size());
    }

    bool sendIncomingFax(uint8_t slot, std::string_view number) {
        if (!validCallSlot(slot) || number.empty() || number.size() > 31 ||
            number.find_first_not_of("0123456789+") != std::string_view::npos) return false;
        std::array<uint8_t, 39> fields{slot, uint8_t(number.size())};
        std::copy(number.begin(), number.end(), fields.begin() + 2);
        auto* tail = fields.data() + 2 + number.size();
        if (wire == Wire::E3g) {
            tail[0] = tail[1] = 1;
            return sendEci(2107, fields.data(), 4 + number.size());
        }
        constexpr std::array<uint8_t, 6> faxFields{1, 0, 1, 1, 1, 0};
        std::copy(faxFields.begin(), faxFields.end(), tail);
        return sendEci(2107, fields.data(), 8 + number.size());
    }

    bool sendVoiceCallConnected(uint8_t slot) {
        return validCallSlot(slot) && sendEci(2013, &slot, 1);
    }

    bool sendVoiceCallEnded(uint8_t slot) {
        const std::array<uint8_t, 4> fields{slot, 0, 1, 0};
        return validCallSlot(slot) && sendEci(2016, fields.data(), wire == Wire::E3g ? 3 : fields.size());
    }

    uint64_t vserRecordsReceived() const { return vserRecords; }
    uint64_t vserControlRecordsReceived() const { return vserControls; }

    void receive(uint8_t byte) {
        if (wire == Wire::E3g) {
            receiveE3g(byte);
            return;
        }
        if (!inputSize && byte != 0x1e) return;
        input[inputSize++] = byte;
        if (inputSize == 6 && (input[1] != 0 || input[2] != 0x28 || input[4] || input[5] > 0xfe)) {
            inputSize = 0;
            return;
        }
        if (inputSize < 6) return;
        const auto length = input[5];
        if (inputSize != 8u + length + (length & 1)) return;
        const auto bytes = inputSize;
        inputSize = 0;
        if ((length & 1) && input[6 + length] != 0) return;
        for (unsigned parity = 0; parity < 2; ++parity) {
            uint8_t sum = 0;
            for (unsigned i = parity; i < bytes; i += 2) sum ^= input[i];
            if (sum) return;
        }
        handle(input[3], input.data() + 6, length);
    }

    template <class Archive> void stateFields(Archive& a) {
        uint32_t inBytes = inputSize, fragmentBytes = fragmentSize;
        a.Do32(inBytes).Do32(fragmentBytes)
            .Require(inBytes < input.size() && fragmentBytes <= fragments.size(), "RBUS buffers");
        if (!a.ok()) return;
        a.DoBuffer(input.data(), inBytes).DoBuffer(fragments.data(), fragmentBytes)
            .Do8(pendingFragments).Do8(lastSequence).Do8(outgoingSequence).DoBool(haveSequence)
            .Do8(fragmentType).DoBool(vserPaused)
            .Require(fragmentType == 0 || fragmentType == 0x83 || fragmentType == 0x84, "RBUS fragment type")
            .Require(lastSequence <= 7, "RBUS sequence");
        if (wire == Wire::E3g) {
            a.DoBuffer(e3gSequences.data(), e3gSequences.size()).Do8(e3gSequenceSeen)
                .Require(e3gSequenceSeen <= 0x0f, "RBUS channel state");
            if (inBytes) a.Require(input[0] <= 0xfc && inBytes < unsigned(input[0]) + 4,
                                   "RBUS partial frame");
        } else {
            a.Require(outgoingSequence <= 7, "RBUS sequence");
            if (inBytes) a.Require(input[0] == 0x1e, "RBUS preamble");
        }
        if (wire == Wire::Fbus && inBytes >= 6) {
            const unsigned length = input[5];
            a.Require(input[1] == 0 && input[2] == 0x28 && !input[4] && length <= 254 &&
                      inBytes < 8 + length + (length & 1), "RBUS partial frame");
        }
        std::vector<uint8_t> queue;
        if constexpr (!Archive::loading) queue.assign(outgoing.begin(), outgoing.end());
        a.DoVector(queue, 1024).DoVector(vserInput, vserCapacity);
        if constexpr (Archive::loading) {
            if (!a.ok()) return;
            inputSize = inBytes;
            fragmentSize = fragmentBytes;
            outgoing.assign(queue.begin(), queue.end());
            frames = acks = eci = dials = eciId = resyncs = vserRecords = vserControls = 0;
            requests = {};
            dialNumber.clear();
            dialKind = 0;
            hangups = 0;
            hangupSlot = 0;
        }
    }

    unsigned resyncCount() const { return resyncs; }
    uint64_t framesReceived() const { return frames; }
    uint64_t acknowledgementsSent() const { return acks; }
    bool sendAudioRouting(uint8_t route) {
        const std::array<uint8_t, 2> fields{1, route};
        return sendEci(wire == Wire::E3g ? 7021 : 7001, fields.data(), fields.size());
    }
    uint64_t eciReceived() const { return eci; }
    uint64_t dialRequests() const { return dials; }
    const std::string& lastDialNumber() const { return dialNumber; }
    uint8_t lastDialKind() const { return dialKind; }
    uint64_t hangupRequests() const { return hangups; }
    uint8_t lastHangupSlot() const { return hangupSlot; }

    const uint8_t* lastEciFields() const { return fragments.data() + 3; }
    size_t lastEciFieldCount() const { return fragmentSize >= 3 ? fragmentSize - 3 : 0; }

    bool sendSmsSubmitResult(bool accepted) {
        const std::array<uint8_t, 4> fields{uint8_t(accepted), uint8_t(accepted), 0, 0};
        return sendEci(8102, fields.data(), fields.size());
    }

    bool sendSmsDelivery(const std::array<uint8_t, 222>& fields) {
        return sendEci(8001, fields.data(), fields.size());
    }

    // CSERV asks for the phone identity before it opens a cable session, even without a SIM.
    void answerPhoneIdentity() {
        if (wire != Wire::Fbus || eciId != 1010 || lastEciFieldCount()) return;
        // A synthetic IMEI for the stock cable greeting. It is not a machine identifier.
        std::array<uint8_t, 17> fields{};
        fields[0] = 1;
        fields[1] = 15;
        std::fill(fields.begin() + 2, fields.end(), '0');
        sendEci(1011, fields.data(), fields.size());
    }

    void answerVirtualSimQuery(Sim& sim, const std::vector<std::string>& book = {}) {
        sim.answer(wire == Wire::Fbus, eciId, lastEciFields(), lastEciFieldCount(),
                   [&](unsigned id, const std::vector<uint8_t>& fields) {
                       return sendEci(id, fields.data(), fields.size());
                   }, book);
    }

    bool lastEciStartsClockAlert() const {
        const size_t stringLengthIndex = wire == Wire::E3g ? 2 : 4;
        const size_t maxStringSize = wire == Wire::E3g ? 31 : 73;
        const auto fields = lastEciFieldCount();
        return eciId == 3020 && fields > stringLengthIndex &&
               fields <= stringLengthIndex + 1 + maxStringSize && lastEciFields()[0] == 2 &&
               lastEciFields()[stringLengthIndex] == fields - stringLengthIndex - 1;
    }

    unsigned lastEci() const { return eciId; }
    const auto& firstEciRequests() const { return requests; }

private:
    Wire wire;
    std::array<uint8_t, 4> e3gSequences{};
    uint8_t e3gSequenceSeen = 0;
    std::array<uint8_t, 262> input{};
    std::array<uint8_t, 252> fragments{};
    unsigned inputSize = 0, fragmentSize = 0;
    uint8_t pendingFragments = 0, lastSequence = 0, outgoingSequence = 0;
    bool haveSequence = false;
    uint8_t fragmentType = 0;
    bool vserPaused = false;
    std::vector<uint8_t> vserInput;
    uint64_t vserRecords = 0, vserControls = 0;
    std::deque<uint8_t> outgoing;
    uint64_t frames = 0, acks = 0, eci = 0, dials = 0;
    unsigned eciId = 0;
    std::string dialNumber;
    uint8_t dialKind = 0;
    uint64_t hangups = 0;
    uint8_t hangupSlot = 0;
    std::array<Request, 12> requests{};
    unsigned resyncs = 0;

    template <size_t Size> bool send(uint8_t type, const std::array<uint8_t, Size>& body) {
        return send(type, body.data(), Size);
    }

    bool send(uint8_t type, const uint8_t* body, size_t length) {
        const unsigned size = 8 + length + (length & 1);
        if (outgoing.size() + size > 1024) return false;
        std::array<uint8_t, 262> frame{0x1e, 0x28, 0, type, 0, uint8_t(length)};
        for (unsigned i = 0; i < length; ++i) frame[6 + i] = body[i];
        for (unsigned i = 0; i < size - 2; ++i) frame[size - 2 + (i & 1)] ^= frame[i];
        outgoing.insert(outgoing.end(), frame.begin(), frame.begin() + size);
        return true;
    }

    bool sendE3g(uint8_t type, uint8_t sequence, const uint8_t* data, size_t length) {
        if (length > 0xfc || outgoing.size() + length + 4 > 1024) return false;
        auto checksum = uint8_t(length ^ type ^ sequence);
        outgoing.insert(outgoing.end(), {uint8_t(length), type, sequence});
        for (size_t i = 0; i < length; ++i) {
            checksum ^= data[i];
            outgoing.push_back(data[i]);
        }
        outgoing.push_back(checksum);
        return true;
    }

    bool sendE3gData(uint8_t type, const uint8_t* data, size_t length) {
        const auto sequence = uint8_t(outgoingSequence + 1);
        if (!sendE3g(type, sequence, data, length)) return false;
        outgoingSequence = sequence;
        return true;
    }

    void receiveE3g(uint8_t byte) {
        if (!inputSize && byte > 0xfc) return;
        input[inputSize++] = byte;
        const unsigned length = input[0];
        if (inputSize != length + 4) return;
        uint8_t checksum = 0;
        for (unsigned i = 0; i < inputSize; ++i) checksum ^= input[i];
        inputSize = 0;
        if (checksum) return;

        ++frames;
        const uint8_t type = input[1] & 0x3f;
        const uint8_t sequence = input[2];
        const auto* data = input.data() + 3;
        if ((input[1] & 0x40) || !type || type > 5) return;
        if (type == 5) {
            if (length == 1 && data[0] == 0x0b) {
                ++resyncs;
                e3gSequenceSeen = 0;
                fragmentSize = 0;
                vserPaused = false;
            } else if (length == 2 && data[0] == 0x0c) {
                ++vserControls;
            }
            return;
        }
        if ((type == 3 && length > 2) || (type == 4 && length > 1)) return;
        const auto channel = type - 1;
        const auto mask = uint8_t(1 << channel);
        const bool duplicate = (e3gSequenceSeen & mask) && sequence == e3gSequences[channel];
        const bool vserData = type == 2 && length >= 2 && data[0] == 6;
        if (vserData && (data[1] != length - 2 ||
            (!duplicate && data[1] > vserCapacity - vserInput.size()))) return;
        if (input[1] & 0x80) {
            if (!sendE3g(type + 0x45, sequence, nullptr, 0)) return;
            ++acks;
        }
        if (duplicate) return;
        e3gSequenceSeen |= mask;
        e3gSequences[channel] = sequence;
        if (type == 1) {
            fragmentSize = length;
            std::copy_n(data, length, fragments.begin());
            handleEci(sequence);
        } else if (vserData) {
            vserInput.insert(vserInput.end(), data + 2, data + length);
            ++vserRecords;
        } else {
            if (type == 4 && length == 1 && (data[0] == 8 || data[0] == 9))
                vserPaused = data[0] == 8;
            ++vserControls;
        }
    }

    static bool validCallSlot(uint8_t slot) { return slot >= 1 && slot <= 8; }

    bool sendEci(uint16_t id, const uint8_t* fields, size_t count) {
        if (count > 249) return false;
        const auto sequence = uint8_t((outgoingSequence + 1) & 7);
        std::array<uint8_t, 254> body{uint8_t(id >> 8), uint8_t(id), uint8_t(count + 3)};
        for (size_t i = 0; i < count; ++i) body[3 + i] = fields[i];
        if (wire == Wire::E3g) return sendE3gData(6, body.data(), count + 3);
        body[count + 3] = 1;
        body[count + 4] = 0x40 | sequence;
        if (!send(0x83, body.data(), count + 5)) return false;
        outgoingSequence = sequence;
        return true;
    }

    void linkStart() {
        outgoingSequence = (outgoingSequence + 1) & 7;
        const std::array<uint8_t, 3> body{1, 1, uint8_t(0xc0 | outgoingSequence)};
        send(0x82, body);
    }

    void handleDial(const uint8_t* fields, unsigned length) {
        if (!length) return;
        const auto kind = fields[0];
        unsigned position = 1;
        const auto takeString = [&](unsigned& size) {
            if (position == length) return false;
            size = fields[position++];
            if (size > 31 || size > length - position) return false;
            position += size;
            return true;
        };
        unsigned number = 0, extra = 0;
        if (!takeString(number) || !number) return;
        if (wire == Wire::Fbus) {
            if (position == length) return;
            ++position;
            if (!takeString(extra) || !takeString(extra)) return;
        }
        if (position != length) return;
        dialNumber.assign(fields + 2, fields + 2 + number);
        dialKind = kind;
        ++dials;
    }

    void handle(uint8_t type, const uint8_t* body, unsigned length) {
        ++frames;
        if (type == 0x7f || (type != 0x82 && type != 0x83 && type != 0x84)) return;
        if (length < 2) return;
        const auto remaining = body[length - 2];
        const auto sequenceByte = body[length - 1];
        const auto sequence = uint8_t(sequenceByte & 7);
        const auto payloadSize = length - 2;
        if (!remaining) return;
        if (type == 0x82 && remaining == 1 && payloadSize == 1 && body[0] == 1) {
            ++resyncs;
            haveSequence = false;
            fragmentSize = pendingFragments = fragmentType = 0;
            vserPaused = false;
            linkStart();
            return;
        }
        if (type == 0x82) {
            if (remaining == 1 && payloadSize == 1 && (body[0] == 2 || body[0] == 3)) {
                vserPaused = body[0] == 2;
                if (!(sequenceByte & 0x80) && send(0x7f, std::array<uint8_t, 2>{type, sequence})) ++acks;
            }
            return;
        }
        const bool duplicate = haveSequence && sequence == lastSequence;
        if (!duplicate) {
            if (sequenceByte & 0x40) {
                fragmentSize = 0;
                pendingFragments = remaining;
                fragmentType = type;
            }
            if (fragmentType != type || remaining != pendingFragments || payloadSize > fragments.size() - fragmentSize)
                return;
            if (!(sequenceByte & 0x40) && (!haveSequence || sequence != ((lastSequence + 1) & 7)))
                return;
        }
        if (!duplicate && type == 0x84 && remaining == 1 &&
            fragmentSize + payloadSize > vserCapacity - vserInput.size() + 2) return;
        if (!(sequenceByte & 0x80) && send(0x7f, std::array<uint8_t, 2>{type, sequence})) ++acks;
        if (duplicate) return;
        haveSequence = true;
        lastSequence = sequence;
        for (unsigned i = 0; i < payloadSize; ++i) fragments[fragmentSize++] = body[i];
        if (--pendingFragments != 0) return;
        if (type == 0x84) {
            if (fragmentSize < 2) return;
            if (fragments[0] != 1) {
                ++vserControls;
                return;
            }
            if (fragments[1] != fragmentSize - 2) return;
            vserInput.insert(vserInput.end(), fragments.begin() + 2, fragments.begin() + fragmentSize);
            ++vserRecords;
        } else {
            handleEci(sequenceByte);
        }
    }

    void handleEci(uint8_t sequence) {
        if (fragmentSize < 3 || fragments[2] != fragmentSize) return;
        eciId = unsigned(fragments[0]) << 8 | fragments[1];
        if (eci < requests.size()) requests[eci] = {eciId, resyncs, sequence};
        ++eci;
        if (eciId == 2003) handleDial(fragments.data() + 3, fragmentSize - 3);
        if (eciId == 2014 && fragmentSize == 4 && validCallSlot(fragments[3])) {
            ++hangups;
            hangupSlot = fragments[3];
        }
    }
};

}
