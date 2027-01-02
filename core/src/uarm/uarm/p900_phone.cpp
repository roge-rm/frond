#include "p900_phone.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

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

P900Phone::Message P900Phone::request(const Request& request, bool hasCard, bool registered) {
    if (request.service == 0x62 && request.signal >= 0x433a && request.signal <= 0x433d) return phoneLockRequest(request);
    if (hasCard && request.service == 0x49 && (request.signal == 0x0532 ||
                                               (request.signal == 0x0533 && request[0] == 0x18)))
        return cardLockRequest(request);
    if (request.service == 0x69 && request.signal != 0x1301) return phoneBookRequest(request, hasCard);
    if (request.service == 0x68) return messageRequest(request, hasCard, registered);
    if ((request.service == 0x60 || request.service == 0x62) && request.signal >= 0x4141 && request.signal <= 0x414c)
        return callRequest(request, registered);
    if (request.service == 0x6d) {
        // The network name list.
        const auto home = homeNetwork();
        const bool known = request.size >= 3 && std::equal(home.begin(), home.end(), request.data);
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
    if (hasCard && request.service == 0x49 && request.signal == 0x0533) {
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
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x50)
        return cardFile(0x16a8, 0x50, {request[4], 0});
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x1e) {
        // The card's service table, two bits for each service with 3 for present and on: PIN can be
        // turned off, contacts, messages, own numbers and message settings.
        Bytes table(17);
        for (unsigned service : {1, 2, 4, 9, 12}) table[(service - 1) / 4] |= uint8_t(3 << (service - 1) % 4 * 2);
        return cardFile(0x1682, 0x1e, table);
    }
    // The provider name, 60 letters and a length. The card has none, so the network's name shows.
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x52)
        return cardFile(0x16aa, 0x52, Bytes(62));
    // Optional card files, none on this card. b1 and b2 are names of 30 wide letters after a length and
    // coding, 9a is 17 bytes after a flag.
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && (request[0] == 0xb1 || request[0] == 0xb2))
        return cardFile(request[0] == 0xb1 ? 0x16de : 0x16df, request[0], Bytes(0x7f - 4));
    // How many emergency numbers the card adds. It has none.
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x4d)
        return cardFile(0x16ac, 0x4d, {0});
    // The price of a call. The card has none.
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x3b)
        return {0x1697, {0x3b, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0x9a)
        return cardFile(0x16cd, 0x9a, Bytes(0x16 - 4));
    // The card's own name for a network and location area, by record number. 0 is none.
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && request[0] == 0xb3 &&
        request.size >= 10) {
        Bytes out(request.data + 4, request.data + 10);
        out[5] = 0;
        return cardFile(0x16e0, 0xb3, out);
    }
    // One flag for each line, kept on the card. The phone writes it with 4f.
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && request.size == 6 &&
        (request[0] == 0x4e || request[0] == 0x4f) && request[4] < lineFlags.size()) {
        auto& flag = lineFlags[request[4]];
        if (request[0] == 0x4f) flag = request[5];
        return cardFile(request[0] == 0x4e ? 0x16a6 : 0x16a7, request[0], {request[4], flag});
    }
    // The channels of the network's news messages the card asks for. It has none.
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && (request[0] == 0x75 || request[0] == 0x76))
        return cardFile(request[0] == 0x75 ? 0x16a1 : 0x16a2, request[0], Bytes(0x2d - 4));
    // The operator's list of services for each line. The card has no such file, so the read fails.
    if (hasCard && request.service == 0x49 && request.signal == 0x0533 && (request[0] == 0x57 || request[0] == 0x58)) {
        Bytes out(0x24);
        out[0] = request[0];
        return {0x16ab, out};
    }
    // The channels kept in the phone, a count and 20 entries of 28 bytes that start with the channel.
    if (request.service == 0x3a && request.signal == 0x01f5 && request[0] == 0x0c) {
        Bytes out(0x232);
        out[0] = 0x0c;
        out[1] = channels[0];
        for (unsigned i = 0; i < 2 * maxChannels; i++) out[2 + i / 2 * 28 + i % 2] = channels[1 + i];
        return {0x1647, out};
    }
    if (request.service == 0x3a && request.signal == 0x01f4 && request[0] == 0x0c && request.size == 0x232 &&
        request[1] <= maxChannels) {
        channels = {request[1]};
        for (unsigned i = 0; i < 2u * request[1]; i++) channels[1 + i] = request[2 + i / 2 * 28 + i % 2];
        return {0x1646, {0x0c}};
    }
    // The phone's name and software revision, as text. The P910i's connectivity server needs a dash after
    // the name and keeps what is before it.
    if (request.service == 0x3a && request.signal == 0x13a2) {
        Bytes out(0x17);
        putText(out, 0, 22, std::string(request.model) + "-R1A");
        return {0x13a3, out};
    }
    if (request.service == 0x3a && request.signal == 0x13a0) {
        Bytes out(0x16);
        putText(out, 0, 21, "R1A");
        return {0x13a1, out};
    }
    // The serial number. The last byte only goes back.
    if (request.service == 0x3a && request.signal == 0x139c && request.size == 0x10) {
        Bytes out(15, '0');
        out.push_back(request[15]);
        return {0x139d, out};
    }
    // The software's date and version, as text. The last byte only goes back.
    if (request.service == 0x3a && request.signal == 0x139e && request.size == 0x1c) {
        Bytes out(0x1c);
        putText(out, 0, 10, "R1A");
        putText(out, 11, 15, "R1A");
        out[0x1b] = request[0x1b];
        return {0x139f, out};
    }
    // Whether the account has a second line. It hasn't.
    if (request.service == 0x69 && request.signal == 0x1301) return {0x1288, {0, 1, 0}};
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
    // One of two switches in the voice service. The reply carries nothing.
    if (request.service == 0x30 && (request.signal == 0x09ac || request.signal == 0x09ad)) return {0x0966, {}};
    // Sound for ringing and calls: ringing starts and stops, and the voice path opens. 0 is done.
    // Without the last answer the phone never lets go of a call it has answered.
    if (request.service == 0x30 && request.signal == 0x0a3a) return {0x09e1, {0}};
    if (request.service == 0x30 && request.signal == 0x0a3b) return {0x09e2, {0}};
    if (request.service == 0x30 && request.signal == 0x0a80) return {0x0a22, {0}};
    // What the phone is telling its owner about, for its own lights and the outer keys.
    if (request.service == 0x74 && request.signal == 0xc50a) return {noReply, {}};
    if (request.service == 0x74 && request.signal == 0xd6d8 && request.size == 1) return {noReply, {}};
    // Bluetooth goes on or off. The phone asks five times without the answer.
    if (request.service == 0x0b && (request.signal == 0x3201 || request.signal == 0x3202) && !request.size)
        return {uint16_t(request.signal + 13), {}};
    // Packet service attach mode: 0 when needed, 1 whenever possible.
    if (request.service == 0x61 && request.signal == 0x4271) {
        attachMode = request[0] == 1;
        return {noReply, {}};
    }
    // Which way messages go first, 1 for GPRS and 0 for a call channel. Both start with the client's number.
    if (request.service == 0x61 && ((request.signal == 0x42ce && request.size == 5 && request[4] <= 1) ||
                                    (request.signal == 0x42cf && request.size == 4))) {
        Message reply{uint16_t(request.signal == 0x42ce ? 0x2136 : 0x2137), {request.data, request.data + 4}};
        if (request.signal == 0x42ce) messageBearer = request[4];
        reply.data.push_back(0);
        if (request.signal == 0x42cf) reply.data.push_back(messageBearer);
        return reply;
    }
    // Whether packet service is held on to while there is no connection.
    if (request.service == 0x61 && request.signal == 0x42cc && request.size == 6)
        return {0x2134, {request[0], request[1], request[2], request[3], 0}};
    // Which way data goes, 1 for packets. The reply is a status.
    if (request.service == 0x28 && request.signal == 0x48a8) return {0x490c, {0}};
    if (request.service == 0x42) return packetRequest(request, registered);
    if (request.service == 0x61 && request.signal == 0x4272) return {0x4273, {attachMode, 0}};
    // A battery reading passed on by the battery and power server.
    if (request.service == 0x6b && request.signal == 0xc39f) return {noReply, {}};
    if (request.service == 0x61 && request.signal == 0x426d) return {0x24bd, {0, 0, 0}};
    return {};
}

void P900Phone::keepFrom(const P900Phone& old, bool master) {
    card = old.card;
    stores = old.stores;
    messageSettings = old.messageSettings;
    lineFlags = old.lineFlags;
    signal = old.signal;
    channels = old.channels;
    phoneBook = old.phoneBook;
    line.KeepMessages(old.line);
    if (!master) {
        attachMode = old.attachMode;
        messageBearer = old.messageBearer;
        messageReference = old.messageReference;
        phoneLock = old.phoneLock;
        phoneCode = old.phoneCode;
    }
    turnedOn();
}

uint8_t P900Phone::cardState() const {
    using State = frondRadio::SimLock::State;
    switch (card.CardState()) {
    case State::PukNeeded: return 1;
    case State::Blocked: return 2;
    case State::PinNeeded: return 3;
    default: return 4;
    }
}

P900Phone::Message P900Phone::cardLockRequest(const Request& request) {
    using Result = frondRadio::SimLock::Result;
    // The card's state, and whether it is without a PIN.
    if (request.signal == 0x0533) return {0x1681, {0x18, 1, 0, cardState(), 0, !card.Enabled()}};
    const auto code = [&](unsigned at) {
        std::string text;
        for (unsigned i = 0; i < codeBytes && request[at + i]; ++i) text += char(request[at + i]);
        return text;
    };
    // The item says what to do. Two codes follow each other.
    const std::string first = code(4), second = code(4 + codeBytes);
    const bool one = request.size == 4 + codeBytes, two = request.size == 4 + 2 * codeBytes;
    Result result;
    unsigned pin = 0;
    switch (request[0]) {
    case 0x10: case 0x12:
        if (!one) return {};
        result = card.Enable(request[0] == 0x12, first);
        break;
    case 0x13: case 0x15:
        if (!one) return {};
        pin = request[0] == 0x15;
        result = card.Enter(pin, first);
        break;
    case 0x11: case 0x17:
        if (!two) return {};
        pin = request[0] == 0x17;
        result = card.Change(pin, first, second);
        break;
    case 0x14: case 0x16:
        if (!two) return {};
        pin = request[0] == 0x16;
        result = card.Unblock(pin, first, second);
        break;
    case 0x72:
        // The tries left for a PIN and its PUK, each after a flag that the card has it.
        if (request.size != 9 || request[4] < 1 || request[4] > 2) return {};
        pin = request[4] - 1;
        return {0x1652, {0x72, 1, 0, cardState(), request[4], 1, card.PinTries(pin), 1, card.PukTries(pin)}};
    default: return {};
    }
    // The card's error: 12 for a wrong code and 11 when the PUK is needed.
    const bool done = result == Result::Ok;
    return {0x1652, {request[0], done, uint8_t(done ? 0 : result == Result::Wrong ? 12 : 11), cardState()}};
}

P900Phone::Message P900Phone::phoneBookRequest(const Request& request, bool hasCard) {
    if (request.signal == 0x12fa) {
        if (!hasCard || request[0]) return {};
        Bytes out{0, 1, 0, 0, 0, 0};
        const auto state = phoneBookState();
        std::copy(state.begin(), state.end(), out.begin() + 3);
        return {0x1281, out};
    }
    // The other requests and replies are a record after one byte. It starts with the result and an error in
    // a reply. The card's lists are 1 for contacts and 3 for its own numbers.
    constexpr uint8_t contacts = 1, own = 3;
    constexpr uint8_t noSuchEntry = 0x1a, badValue = 0x1b, notAllowed = 0x14;
    Bytes record(request.data + std::min(1u, request.size), request.data + request.size);
    const auto need = [&](size_t size) { return record.size() == size; };
    const auto word = [&](size_t at) { return unsigned(record[at] | record[at + 1] << 8); };
    const auto putWord = [&](size_t at, unsigned value) {
        record[at] = uint8_t(value);
        record[at + 1] = uint8_t(value >> 8);
    };
    const auto reply = [&](uint16_t signal, uint8_t error = 0) {
        record[0] = !error;
        record[1] = error;
        record.insert(record.begin(), 1);
        return Message{signal, record};
    };
    // Numbers have two digits in a byte, low half first, and a type of 1 for an international one.
    constexpr std::string_view letters = "0123456789*#p?";
    const auto number = [&](size_t at, unsigned digits, uint8_t type) {
        std::string text(type == 1 ? "+" : "");
        for (unsigned i = 0; i < digits; ++i) {
            const unsigned digit = record[at + i / 2] >> (i & 1 ? 4 : 0) & 15;
            if (digit < letters.size()) text += letters[digit];
        }
        return text;
    };
    const auto putNumber = [&](size_t at, size_t length, size_t type, std::string_view text) {
        const bool plus = !text.empty() && text[0] == '+';
        if (plus) text.remove_prefix(1);
        std::fill_n(record.begin() + at, 0x29, 0xff);
        for (size_t i = 0; i < text.size(); ++i) {
            auto& byte = record[at + i / 2];
            const auto digit = uint8_t(letters.find(text[i]));
            byte = i & 1 ? uint8_t((byte & 15) | digit << 4) : uint8_t(0xf0 | digit);
        }
        record[length] = uint8_t(text.size());
        record[type] = plus;
        record[type + 1] = 1;
    };
    const auto putName = [&](size_t at, const std::vector<uint16_t>& name) {
        for (size_t i = 0; i < name.size(); ++i) putWord(at + i * 2, name[i]);
    };
    switch (request.signal) {
    case 0x134f: {
        // Read one: index at 2, number at 4, its type at 2d and length at 2f, name length at 30, name at 33,
        // list at 125 and the kind of own number at 126.
        if (!need(0x127)) return {};
        const auto* entry = record[0x125] == contacts ? phoneBook.Get(word(2)) : nullptr;
        const std::string mineText(line.Number().empty() ? std::string(VirtualSim::number) : std::string(line.Number()));
        const frondRadio::SimPhoneBook::Entry mine{mineText, {}};
        if (record[0x125] == own && record[0x126] == 0) entry = &mine;
        if (!hasCard || !entry) return reply(0x12d5, noSuchEntry);
        putNumber(4, 0x2f, 0x2d, entry->number);
        putWord(0x30, unsigned(entry->name.size()));
        putName(0x33, entry->name);
        return reply(0x12d5);
    }
    case 0x1350: {
        if (!need(0x127)) return {};
        if (!hasCard || record[0x125] != contacts) return reply(0x12d6, notAllowed);
        frondRadio::SimPhoneBook::Entry entry;
        const unsigned digits = std::min<unsigned>(record[0x2f], 2 * 0x29), letters = std::min(word(0x30), 0x79u);
        entry.number = number(4, digits, record[0x2d]);
        for (unsigned i = 0; i < letters; ++i) entry.name.push_back(uint16_t(word(0x33 + i * 2)));
        return reply(0x12d6, phoneBook.Set(word(2), std::move(entry)) ? 0 : badValue);
    }
    case 0x1351: {
        if (!need(5)) return {};
        if (!hasCard || record[4] != contacts) return reply(0x12d7, notAllowed);
        return reply(0x12d7, phoneBook.Set(word(2), {}) ? 0 : badValue);
    }
    case 0x1352: {
        // Find a number, at fe with its length at 129. The entry's index goes to fc, its name to 5.
        if (!need(0x12b)) return {};
        const auto wanted = number(0xfe, std::min<unsigned>(record[0x129], 2 * 0x29), record[0x127]);
        const auto index = hasCard ? phoneBook.Find(wanted) : 0;
        if (!index) return reply(0x12d8, noSuchEntry);
        const auto& entry = *phoneBook.Get(index);
        putWord(2, unsigned(entry.name.size()));
        putName(5, entry.name);
        putNumber(0xfe, 0x129, 0x127, entry.number);
        putWord(0xfc, index);
        return reply(0x12d8);
    }
    case 0x12e3:
        // Empty a list.
        if (!need(0x127)) return {};
        if (!hasCard || record[0x125] != contacts) return reply(0x126a, notAllowed);
        phoneBook.Clear();
        return reply(0x126a);
    case 0x1353:
        // The longest name, for the list at 3.
        if (!need(4)) return {};
        if (!hasCard) return reply(0x12d9, noSuchEntry);
        record[2] = frondRadio::SimPhoneBook::maxName;
        return reply(0x12d9);
    case 0x1355: {
        // The first free entry from the index at 3 on, for the list at 2.
        if (!need(5)) return {};
        const auto index = hasCard && record[2] == contacts ? phoneBook.Free(word(3)) : 0;
        putWord(3, index);
        return reply(0x12db, index ? 0 : noSuchEntry);
    }
    case 0x4c90:
    case 0x4d58: {
        // The entries in use and in all, for the list at 6. The P800 has its own signals for it.
        const uint16_t answer = request.signal + 0x64;
        if (!need(7)) return {};
        const bool numbers = record[6] == own;
        if (!hasCard) return reply(answer, noSuchEntry);
        putWord(2, record[6] == contacts ? phoneBook.Used() : numbers);
        putWord(4, record[6] == contacts ? frondRadio::SimPhoneBook::capacity : numbers);
        return reply(answer);
    }
    default: return {};
    }
}

P900Phone::Message P900Phone::phoneLockRequest(const Request& request) {
    constexpr uint8_t done = 5, wrong = 6;
    const auto matches = [&](unsigned at) {
        for (unsigned i = 0; i < codeBytes; ++i) {
            if (request[at + i] != uint8_t(phoneCode[i])) return false;
            if (!phoneCode[i]) break;
        }
        return true;
    };
    switch (request.signal) {
    case 0x433a: {
        // The new code, then the old one.
        const bool good = request.size == 2 * codeBytes && matches(codeBytes);
        if (good) {
            std::copy_n(request.data, codeBytes, phoneCode.begin());
            phoneCode.back() = 0;
        }
        return {0x1741, {good ? done : wrong}};
    }
    case 0x433b: return {0x1742, {phoneLock, !phoneLocked}};
    case 0x433c:
        if (matches(0)) phoneLocked = false;
        return {0x1743, {matches(0) ? done : wrong}};
    default:
        if (!matches(1) || request[0] > 3) return {0x1744, {wrong}};
        phoneLock = request[0];
        return {0x1744, {done}};
    }
}

P900Phone::Message P900Phone::packetRequest(const Request& request, bool registered) {
    Message reply{0, {request[0], request[1], request[2], request[3]}};
    if (request.signal == 0x4300 && request.size == 0x7e) {
        // Opens the connection. 2 is on its way, a later 0x2171 with 0 is done.
        reply.signal = 0x2168;
        reply.data.insert(reply.data.end(), {contextId, uint8_t(registered ? 2 : 1)});
        if (registered) {
            contextOpen = true;
            tellContext(0);
            calls.push_back({contextDone, {request[0], request[1], request[2], request[3], contextId, 0},
                             laterClocks, request.channel, request.service});
            tellContext(3, laterClocks);
        }
    } else if (request.signal == 0x4301 && request.size == 5) {
        reply.signal = 0x2169;
        reply.data.push_back(0);
        endContext();
    } else if (request.signal == 0x4307 && request.size == 5) {
        // Bytes sent and received, and a result.
        reply.signal = 0x216f;
        for (const uint32_t count : dataCount)
            for (unsigned shift = 0; shift < 32; shift += 8) reply.data.push_back(uint8_t(count >> shift));
        reply.data.push_back(0);
    }
    return reply;
}

void P900Phone::endContext() {
    if (!contextOpen) return;
    // The phone isn't told that a connection still on its way is there.
    calls.erase(std::remove_if(calls.begin(), calls.end(), [](const Message& message) {
        return message.signal == contextDone || message.signal == contextEvent;
    }), calls.end());
    tellContext(5);
    contextOpen = false;
}

void P900Phone::tellContext(uint8_t status, uint32_t delay) {
    // Status, connection, address kind and address, two name servers and a cause.
    calls.push_back({contextEvent, {status, contextId, 0, 0, 15, 2, 0, 10, 3, 2, 0, 10, 0, 0, 0, 0, 0}, delay});
}

std::array<uint8_t, 0x32> P900Phone::defaultMessageSettings() {
    // The bits of the first byte are clear for the values that are there: service centre, protocol,
    // coding and how long a message is kept, 24 hours. An address is text, its type and its plan.
    std::array<uint8_t, 0x32> out{};
    out[0] = 0xe1;
    const auto centre = VirtualSim::number.substr(1);
    std::copy(centre.begin(), centre.end(), out.begin() + 0x18);
    out[0x18 + 0x15] = out[0x18 + 0x16] = 1;
    out[0x31] = 167;
    return out;
}

P900Phone::Message P900Phone::messageRequest(const Request& request, bool hasCard, bool registered) {
    // Whether the phone's own message store is full. A message it just got is then kept and sent again
    // when there is room.
    if (request.signal == 0x15eb) {
        messageRoom = request[0] == 0;
        if (!messageRoom) smsDeadline = 0;
        return {noReply, {}};
    }
    if (request.signal == 0x0460) return hasCard ? storeRequest(request) : Message{};
    if (request.signal != 0x2087) return {};
    Message reply{0x1720, {request.data, request.data + request.size}};
    auto& data = reply.data;
    if ((request[0] == 0 || request[0] == 0x0c) && request.size == 0xb8) {
        using Result = frondRadio::MessagingRouter::Result;
        const uint8_t* record = request.data + 4;
        const unsigned centre = record[1], size = record[13];
        auto result = Result::Unavailable;
        if (registered && centre <= 10 && size <= recordBytes - 14) {
            Bytes pdu{uint8_t(centre ? centre + 1 : 0)};
            if (centre) pdu.insert(pdu.end(), record + 2, record + 3 + centre);
            pdu.insert(pdu.end(), record + 14, record + 14 + size);
            result = line.SendSms(pdu);
        }
        const bool sent = result == Result::Accepted;
        data[1] = sent;
        // The network's cause: an unassigned number, or no service.
        data[2] = sent ? 0 : 7;
        data[3] = sent ? 0 : result == Result::UnknownNumber ? 1 : 38;
        data[0xb6] = messageReference;
        messageReference += sent;
        return reply;
    }
    if ((request[0] == 7 || request[0] == 8) && request.size == 0x35) {
        // The card holds one set of message settings.
        data[1] = hasCard && request[2] == 1;
        if (data[1] && request[0] == 7) std::copy(messageSettings.begin(), messageSettings.end(), data.begin() + 3);
        if (data[1] && request[0] == 8) std::copy_n(data.begin() + 3, messageSettings.size(), messageSettings.begin());
        return reply;
    }
    return {};
}

P900Phone::Message P900Phone::storeRequest(const Request& request) {
    Message reply{0x171e, {request.data, request.data + request.size}};
    auto& data = reply.data;
    const unsigned index = request[3];
    if (request[2] >= stores.size()) return {};
    auto& store = stores[request[2]];
    const bool valid = index >= 1 && index <= store.size();
    if (request[0] == 0 && request.size == 0xbb) {
        data[1] = valid;
        data[6] = valid && !store[index - 1].empty();
        if (data[6]) std::copy(store[index - 1].begin(), store[index - 1].end(), data.begin() + 9);
        return reply;
    }
    if (request[0] == 1 && request.size == 0xbb) {
        // Index 0 takes the first free place.
        const auto free = std::find_if(store.begin(), store.end(), [](const auto& entry) { return entry.empty(); });
        const auto place = valid ? store.begin() + index - 1 : index ? store.end() : free;
        data[1] = data[6] = place != store.end();
        if (place != store.end()) {
            place->assign(request.data + 9, request.data + 9 + recordBytes);
            data[3] = uint8_t(place - store.begin() + 1);
        }
        return reply;
    }
    if (request[0] == 2 && request.size == 4) {
        data[1] = valid;
        if (valid) store[index - 1].clear();
        return reply;
    }
    if (request[0] == 5 && request.size == 9) {
        // The store, its size and how many are unread, read, unsent and sent.
        data[1] = 1;
        data[3] = request[2];
        data[4] = uint8_t(store.size());
        std::fill(data.begin() + 5, data.end(), 0);
        for (const auto& entry : store)
            if (!entry.empty()) ++data[5 + (entry[0] == 3 ? 0 : entry[0] == 1 ? 1 : entry[0] == 7 ? 2 : 3)];
        return reply;
    }
    return {};
}

void P900Phone::callEnded(uint8_t cause) {
    // This call has ended, then there are none.
    if (guestCall) calls.insert(calls.end(), {{0xc423, {callId, cause, 0, 0, 0, 0, 0, 0}}, {0xc3b0, {}, laterClocks}});
    guestCall = false;
}

void P900Phone::endCall() {
    line.HangUp();
    callEnded(16);
}

P900Phone::Message P900Phone::callRequest(const Request& request, bool registered) {
    using Call = frondRadio::PhoneLine::Call;
    const auto hold = [this](bool held) {
        if (!line.SetHeld(held)) return;
        calls.push_back({uint16_t(held ? 0xc3b4 : 0xc422), {callId}});
    };
    switch (request.signal) {
    case 0x4141:
        endCall();
        return {noReply, {}};
    case 0x4142: case 0x4143: case 0x414a: {
        // Dial with the number shown or hidden, or an emergency call.
        std::string number;
        for (unsigned i = 0; request.signal != 0x414a && i < numberBytes && request[i]; ++i) number += char(request[i]);
        if (request.signal == 0x414a) number = "112";
        if (request.signal != 0x414a && request[0x23] != 1) break;
        Bytes call(0x26);
        call[0] = guestCall ? callId + 1 : callId;
        putText(call, 2, numberBytes, number);
        calls.push_back({0xc3ae, call});
        if (guestCall) {
            // The line takes one call, so there is no channel for a second.
            calls.push_back({0xc423, {callId + 1, 34, 0, 0, 0, 0, 0, 0}});
            return {noReply, {}};
        }
        guestCall = true;
        if (registered && line.Dial(number, dialled)) calls.push_back({0xc3b3, {}});
        else callEnded(1);
        return {noReply, {}};
    }
    case 0x4144:
        if (line.Answer()) calls.push_back({0xc422, {callId}});
        return {noReply, {}};
    case 0x4148:
        if (!line.SetKeyTone(char(request[0]))) return {0x22c4, {}};
        return {0x22c5, {0xff}};
    case 0x4149:
        line.SetKeyTone(0);
        return {0x22c6, {}};
    case 0x414b:
        hold(!line.Held());
        return {noReply, {}};
    case 0x414c: {
        // The network's own codes for calls: 0 ends the held or waiting call, 1 the active one, 2 swaps.
        const bool first = !request[1] || request[1] == '0' + callId;
        if (request[0] == '0' && !request[1]) {
            if (line.Held() || line.State() == Call::Incoming) endCall();
        } else if (request[0] == '1' && first) {
            if (!request[1] && line.Held()) hold(false);
            else endCall();
        } else if (request[0] == '2' && !request[1]) hold(!line.Held());
        else break;
        return {noReply, {}};
    }
    }
    return {};
}

std::vector<P900Phone::Message> P900Phone::callEvents(uint64_t clocks) {
    using Line = frondRadio::PhoneLine;
    dialled = nanoseconds(clocks);
    const bool outgoing = line.State() == Line::Call::Outgoing;
    if (const auto event = line.Poll(dialled)) {
        switch (*event) {
        case Line::Event::Ringing: {
            Bytes call(0x28);
            putText(call, 0, numberBytes, line.PeerNumber());
            call[0x25] = callId;
            calls.push_back({0xc3b5, call});
            guestCall = true;
            break;
        }
        // Being connected, then connected.
        case Line::Event::Answered: calls.insert(calls.end(), {{0xc3af, {callId}}, {0xc422, {callId}}}); break;
        case Line::Event::Ended: callEnded(outgoing ? 17 : 16); break;
        }
    } else if (guestCall && line.State() == Line::Call::Idle) callEnded(16);
    return std::exchange(calls, {});
}

P900Phone::Message P900Phone::incomingSms(uint64_t clocks) {
    if (smsDeadline) {
        // The phone doesn't answer each message. With no word of a full store in time, it took this one.
        if (clocks < smsDeadline) return {};
        smsDeadline = 0;
        line.AcceptSms();
    }
    if (!messageRoom) return {};
    const auto pdu = line.PendingSms(nanoseconds(clocks));
    if (!pdu) return {};
    const unsigned centre = pdu->empty() ? 0 : pdu->front();
    // The record reserves bytes 2 to 12 for the centre and needs a nonempty TPDU after byte 13.
    if (pdu->size() <= 1u + centre || centre > 11 || pdu->size() - 1 - centre > recordBytes - 14) {
        line.RejectSms();
        return {};
    }
    Message message{0xc3ef, Bytes(recordBytes)};
    auto& record = message.data;
    record[0] = 3;  // Received and not read.
    if (centre) {
        record[1] = uint8_t(centre - 1);
        std::copy_n(pdu->begin() + 1, centre, record.begin() + 2);
    } else {
        const auto digits = cardDigits(VirtualSim::number.substr(1), 6);
        record[1] = uint8_t(digits.size());
        record[2] = 0x91;
        std::copy(digits.begin(), digits.end(), record.begin() + 3);
    }
    record[13] = uint8_t(pdu->size() - 1 - centre);
    std::copy(pdu->begin() + 1 + centre, pdu->end(), record.begin() + 14);
    smsDeadline = clocks + smsTimeout;
    return message;
}

std::vector<P900Phone::Message> P900Phone::networkStatus(bool registered) const {
    if (!registered) return {{0xc441, {2}}, {0xc38f, {0, 0}}};
    Bytes home{0};
    for (auto byte : homeNetwork()) home.push_back(byte);
    home.push_back(1);  // The home network.
    // The card is ready, then the network, the signal bars and the card's files being ready.
    return {{0xc3bb, {cardState()}}, {0xc442, home}, {0xc38f, {signalBars(), 0}}, {0xc38a, {}}};
}

bool P900Phone::setSignal(unsigned value) {
    const auto bars = signalBars();
    signal = uint8_t(std::min(value, maxSignal));
    return signalBars() != bars;
}
