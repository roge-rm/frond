#include "p900_phone.h"

#include <algorithm>
#include <string>
#include <string_view>

#include "radio/VirtualSim.h"

namespace {
using Bytes = std::vector<uint8_t>;
using frondRadio::VirtualSim;

void putText(Bytes& out, size_t at, size_t room, std::string_view text) {
    std::copy_n(text.begin(), std::min(text.size(), room), out.begin() + at);
}

// Three bytes of swapped digits, with F for the third digit of a two digit network code.
Bytes homeNetwork() {
    const auto digit = [](unsigned i) { return uint8_t(VirtualSim::operatorCode[i] - '0'); };
    return {uint8_t(digit(0) | digit(1) << 4), uint8_t(digit(2) | 0xf0), uint8_t(digit(3) | digit(4) << 4)};
}

// Digits as a card stores them, low half first, with F after the last one.
Bytes cardDigits(std::string_view digits, size_t size) {
    Bytes out(size, 0xff);
    for (size_t i = 0; i < std::min(digits.size(), size * 2); ++i) {
        const auto digit = uint8_t(digits[i] - '0');
        out[i / 2] = i & 1 ? uint8_t((out[i / 2] & 0x0f) | digit << 4) : uint8_t(0xf0 | digit);
    }
    return out;
}

// A card file read ends with success, no error and the bytes of the file.
P900Phone::Message cardFile(uint16_t signal, uint8_t item, const Bytes& file) {
    P900Phone::Message reply{signal, {item, 1, 0, 0}};
    reply.data.insert(reply.data.end(), file.begin(), file.end());
    return reply;
}
}

P900Phone::Message P900Phone::request(const Request& request, bool card) {
    if (request.service == 0x6d) {
        // The network name list.
        const auto home = homeNetwork();
        const bool known = std::equal(home.begin(), home.end(), request.data) && request.size >= 3;
        switch (request.signal) {
        case 0x251c: return {0x2580, {1, 0}};
        case 0x251d: {
            Bytes out(home);
            out.push_back(request[0] || request[1]);
            return {0x2581, out};
        }
        case 0x251e: {
            // Country code and its initials.
            Bytes out(7);
            out[0] = 1;
            putText(out, 2, 3, "FR");
            out[6] = !known;
            return {0x2582, out};
        }
        case 0x251f: {
            // Short name at 3, long name at 19.
            Bytes out(0x45);
            std::copy(home.begin(), home.end(), out.begin());
            putText(out, 3, 8, VirtualSim::operatorName);
            putText(out, 19, 20, VirtualSim::operatorName);
            out[0x44] = !known;
            return {0x2583, out};
        }
        }
    }
    if (card && request.service == 0x49 && request.signal == 0x0533) {
        // The card's serial number, then its subscriber number: a length, 9 for an odd number of
        // digits and the digits.
        if (request[0] == 0x0c) return cardFile(0x169e, 0x0c, cardDigits(VirtualSim::iccid, 10));
        if (request[0] == 0x0d) {
            Bytes file = cardDigits("9" + std::string(VirtualSim::imsi), 8);
            file.insert(file.begin(), 8);
            return cardFile(0x1684, 0x0d, file);
        }
    }
    // Whether the card says calls on the given line are forwarded. They aren't.
    if (card && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x50)
        return cardFile(0x16a8, 0x50, {request[4], 0});
    if (card && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x1e) {
        // The card's service table, two bits for each service with 3 for present and on: PIN can be
        // turned off, contacts, messages, own numbers and message settings.
        Bytes table(17);
        for (unsigned service : {1, 2, 4, 9, 12}) table[(service - 1) / 4] |= uint8_t(3 << (service - 1) % 4 * 2);
        return cardFile(0x1682, 0x1e, table);
    }
    // The provider name, 60 letters and a length. The card has none, so the network's name shows.
    if (card && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x52)
        return cardFile(0x16aa, 0x52, Bytes(62));
    // Call forwarding as the phone last stored it for a line and a condition. It is off and has no number.
    if (request.service == 0x3a && request.signal == 0x01f5 && request[0] == 0x0d) {
        Bytes out(14, 0xff);
        out[0] = 0x0d;
        out[1] = request[1];
        out[2] = request[2];
        out[3] = 1;
        out[4] = 0x81;
        return {0x1647, out};
    }
    // The voice recognition version, empty. The phone reads the length even when the status is an error.
    if (request.service == 0x30 && request.signal == 0x0370) {
        Bytes out(0x37);
        out[0] = request[0];
        return {0x09cd, out};
    }
    // Packet service attach mode: 0 when needed, 1 whenever possible.
    if (request.service == 0x61 && request.signal == 0x4271) {
        attachMode = request[0] == 1;
        return {noReply, {}};
    }
    if (request.service == 0x61 && request.signal == 0x4272) return {0x4273, {attachMode, 0}};
    // A battery reading passed on by the battery and power server.
    if (request.service == 0x6b && request.signal == 0xc39f) return {noReply, {}};
    if (request.service == 0x61 && request.signal == 0x426d) return {0x24bd, {0, 0, 0}};
    return {};
}

std::vector<P900Phone::Message> P900Phone::networkStatus(bool registered) const {
    if (!registered) return {{0xc441, {2}}, {0xc38f, {0, 0}}};
    Bytes home{0};
    for (auto byte : homeNetwork()) home.push_back(byte);
    home.push_back(1);  // The home network.
    // The card is unlocked, then the network and five signal bars.
    return {{0xc3bb, {4}}, {0xc442, home}, {0xc38f, {5, 0}}};
}
