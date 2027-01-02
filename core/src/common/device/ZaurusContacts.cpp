#include "ZaurusContacts.h"

#include <algorithm>
#include <array>
#include <set>

namespace frondDevice {
namespace {
using namespace std::string_literals;
constexpr unsigned maxContacts = 4096;
constexpr size_t maxRecord = 64 * 1024, maxTotal = 16 * 1024 * 1024;
const auto prefix = "\0\0\0\0\0\x96"s;
const auto padding = "\0\xff\xff\xff\xff"s;

Error Fail(ErrorCode code, const char* message) { return {code, {}, 0, true, message}; }
void Require(bool ok) {
    if (!ok) throw Fail(ErrorCode::badData, "Invalid Zaurus contact data.");
}
uint32_t Number(const std::string& b, size_t pos, size_t length) {
    Require(pos <= b.size() && length <= b.size() - pos);
    uint32_t n = 0;
    while (length) n = n * 256 + uint8_t(b[pos + --length]);
    return n;
}
std::string Little(uint32_t n, unsigned length) {
    std::string out;
    while (length--) {
        out.push_back(char(n));
        n >>= 8;
    }
    return out;
}
uint16_t Sum(const std::string& bytes) {
    uint16_t total = 0;
    for (uint8_t b : bytes) total += b;
    return total;
}

void CheckText(const std::string& field) {
    Require(field.size() <= 4096);
    for (size_t pos = 0; pos < field.size();) {
        const uint8_t c = field[pos++];
        Require(c != 0);
        if (c < 0x80) continue;
        Require(c >= 0xc2 && c <= 0xf4);
        unsigned left = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        Require(left <= field.size() - pos);
        const uint8_t next = field[pos];
        Require((c != 0xe0 || next >= 0xa0) && (c != 0xed || next < 0xa0) &&
                (c != 0xf0 || next >= 0x90) && (c != 0xf4 || next < 0x90));
        while (left--) Require((field[pos++] & 0xc0) == 0x80);
    }
}

constexpr std::pair<unsigned, const char*> columns[] = {
    {6, "nameTitle"}, {7, "lastName"}, {8, "firstName"}, {9, "middleName"}, {10, "suffix"},
    {15, "company"}, {17, "department"}, {18, "title"}, {22, "state"}, {23, "city"},
    {24, "street"}, {25, "postalCode"}, {26, "country"}, {27, "webpage"},
    {36, "state2"}, {37, "city2"}, {38, "street2"}, {39, "postalCode2"}, {40, "country2"},
    {50, "note"}
};
constexpr std::pair<unsigned, unsigned> phones[] = {
    {19, 0}, {34, 1}, {20, 2}, {33, 7}, {42, 4}, {21, 7}, {32, 6}
};

ZaurusContact Decode(uint32_t id, std::string bytes) {
    Require(bytes.compare(0, 3, "ADR") == 0 && Number(bytes, 3, 2) == 1 && Number(bytes, 5, 2) == 52);
    std::array<std::string, 52> fields;
    size_t pos = 7;
    for (auto& field : fields) {
        auto size = Number(bytes, pos, 4);
        pos += 4;
        Require(size <= bytes.size() - pos);
        field = bytes.substr(pos, size);
        pos += size;
    }
    Require(pos == bytes.size() && fields[0].size() == 1 && fields[1].size() == 5 &&
            fields[2].size() == 5 && fields[3].size() == 4 &&
            Number(fields[3], 0, 4) == id && fields[45].size() == 1);
    // Four DTM fields, then the stock Address Book columns in item order.
    for (size_t i = 4; i < fields.size(); ++i) {
        if (i == 45) continue;
        if (i == 46 || i == 47) {
            Require(fields[i].empty() || fields[i].size() == 4);
            continue;
        }
        CheckText(fields[i]);
    }
    ZaurusContact contact{id, {}, std::move(bytes), {}};
    static constexpr std::pair<unsigned, const char*> skipped[] = {
        {4, "category"}, {12, "last name pronunciation"},
        {13, "first name pronunciation"}, {14, "full name pronunciation"},
        {16, "company pronunciation"}, {28, "office"}, {29, "profession"},
        {30, "assistant"}, {31, "manager"}, {35, "home fax"}, {44, "spouse"},
        {48, "nickname"}, {49, "children"}, {51, "groups"}
    };
    for (auto [i, label] : skipped)
        if (!fields[i].empty()) contact.omitted.push_back(label);
    auto compact = [](std::string name) {
        name.erase(std::remove(name.begin(), name.end(), ' '), name.end());
        return name;
    };
    const auto first = compact(fields[8]), last = compact(fields[7]), full = compact(fields[5]);
    if ((!first.empty() || !last.empty()) && !full.empty() && full != first + last && full != last + first)
        contact.omitted.push_back("full name");
    const auto file = compact(fields[11]);
    if (!file.empty() && file != full && file != last && file != first && file != compact(fields[15]) &&
        file != last + "," + first)
        contact.omitted.push_back("file as");
    if (!fields[27].empty() && !fields[41].empty()) contact.omitted.push_back("home webpage");
    if (!fields[43].empty() && fields[43] != fields[42]) contact.omitted.push_back("other email");
    if (fields[45][0] != '0' && fields[45][0] != '\0') contact.omitted.push_back("gender");
    for (unsigned i : {46, 47})
        if (fields[i].find_first_not_of('\0') != std::string::npos)
            contact.omitted.push_back(i == 46 ? "birthday" : "anniversary");
    auto& out = contact.fields;
    for (auto [i, key] : columns)
        if (!fields[i].empty()) out.emplace(key, fields[i]);
    if (fields[7].empty() && fields[8].empty() && !fields[5].empty()) out["lastName"] = fields[5];
    if (fields[27].empty() && !fields[41].empty()) out["webpage"] = fields[41];
    unsigned slot = 0;
    for (auto [i, label] : phones) {
        ++slot;
        if (fields[i].empty()) continue;
        out["phone" + std::to_string(slot)] = fields[i];
        out["phoneLabel" + std::to_string(slot)] = std::to_string(label);
    }
    return contact;
}
}  // namespace

void ZaurusContact::ClearMapped(std::map<std::string, std::string>& fields) {
    for (auto column : columns) fields.erase(column.second);
    for (size_t i = 1; i <= std::size(phones); ++i) {
        fields.erase("phone" + std::to_string(i));
        fields.erase("phoneLabel" + std::to_string(i));
    }
}

void ZaurusContacts::Check() {
    if (stop && stop()) throw Fail(ErrorCode::cancelled, "Zaurus transfer cancelled.");
    if (!live) throw Fail(ErrorCode::disconnected, "Reconnect the Zaurus.");
}

void ZaurusContacts::Transfer(char* bytes, size_t length, bool send) {
    auto start = link.NowNs();
    while (length) {
        Check();
        const auto elapsed = (link.NowNs() - start) / 1000000;
        if (elapsed >= uint64_t(timeoutMs)) throw Fail(ErrorCode::timedOut, "The Zaurus stopped responding.");
        const int wait = std::min(100, timeoutMs - int(elapsed));
        auto* data = reinterpret_cast<uint8_t*>(bytes);
        long n = send ? link.Write(data, length, wait) : link.Read(data, length, wait);
        Check();
        if (n < 0) throw Fail(ErrorCode::disconnected, "The Zaurus connection closed.");
        Require(size_t(n) <= length);
        if (n) start = link.NowNs();
        bytes += n;
        length -= n;
    }
}

void ZaurusContacts::Send(std::string bytes) {
    bytes.insert(0, prefix);
    Transfer(bytes.data(), bytes.size(), true);
}
std::string ZaurusContacts::Receive(size_t size) {
    std::string bytes(size, '\0');
    Transfer(bytes.data(), size, false);
    return bytes;
}
uint8_t ZaurusContacts::Header() {
    Require(Receive(6) == prefix);
    return uint8_t(Receive(1)[0]);
}

std::string ZaurusContacts::Ask(std::string command, size_t limit) {
    Send("\1\1"s + padding + Little(command.size(), 2) + command + Little(Sum(command), 2));
    Require(Header() == 6);
    Send("\5");
    auto control = Header();
    const bool refused = control == 24;
    if (refused) {
        Send("\5");
        control = Header();
    }
    std::string reply;
    for (unsigned sequence = 1; control == 1; ++sequence) {
        const auto header = Receive(8);
        Require(sequence <= 255 && uint8_t(header[0]) == sequence && header.compare(1, 5, padding) == 0);
        const auto size = Number(header, 6, 2);
        Require(size && size <= 4096 && size <= limit - reply.size());
        auto data = Receive(size);
        Require(Sum(data) == Number(Receive(2), 0, 2));
        reply += data;
        Send("\6");
        control = Header();
    }
    Require(control == 5 && reply.size() >= 3);
    if (refused || reply.compare(0, 3, "ANG") == 0) {
        Require(reply.size() == 4 && reply.compare(0, 3, "ANG") == 0);
        throw Error{ErrorCode::refused, {}, uint8_t(reply[3]), true, "The Zaurus refused the request."};
    }
    return reply;
}

void ZaurusContacts::Identify() {
    if (timeoutMs <= 0) throw Fail(ErrorCode::badData, "Invalid Zaurus timeout.");
    auto unsupported = Fail(ErrorCode::unsupported, "Unrecognised Zaurus contact format.");
    if (Ask("RAY", 64) != "AAY\0\x10\0"s || Ask("RVP\0\0\1\0"s, 32) != "AEX") throw unsupported;
    negotiated = true;
    auto info = Ask("RIG", 128);
    if (info.size() != 27 || info.compare(0, 13, "AIG\x08\0SL-C3000"s) ||
        info.compare(13, 5, "\xff\xff\x31\xff\x21"s) ||
        (info.compare(18, 2, "en") && info.compare(18, 2, "ja")) ||
        info.substr(21) != "\xff\0\0\0\0\0"s || (uint8_t(info[20]) & 0xf0)) throw unsupported;
    if (info[20] & 3) throw Fail(ErrorCode::locked, "The Zaurus requires a passcode.");
    // Week start and 12-hour time are user preferences.
    info[20] = 0;
    const auto format = Ask("RFT\1\7", 64);
    if (format != "AFT\1\x31"s + std::string(10, 0)) throw unsupported;
    fingerprint = info + format;
}

bool ZaurusContacts::Active() {
    auto answer = Ask("RMG\1\7", 128);
    Require(answer.size() == 52 && answer.compare(0, 3, "AMG") == 0 && uint8_t(answer.back()) <= 1);
    return answer.back() == 1;
}
Error ZaurusContacts::Open() {
    try {
        Identify();
        if (!Active()) return Fail(ErrorCode::refused, "Contact sync is off on the Zaurus.");
        return {};
    } catch (const Error& error) {
        live = false;
        return error;
    }
}

Error ZaurusContacts::Enable(const std::function<bool()>& confirm) {
    bool sent = false;
    try {
        Identify();
        if (Active()) return Fail(ErrorCode::alreadyExists, "Contact sync is already on.");
        if (!confirm || !confirm()) return Fail(ErrorCode::cancelled, "Contact sync was declined.");
        if (Active()) return Fail(ErrorCode::alreadyExists, "Contact sync is already on.");
        sent = true;
        Require(Ask("RSS\1\7\1", 32) == "AEX" && Active());
        return {};
    } catch (const Error& error) {
        live = false;
        if (sent)
            return {ErrorCode::uncertain, {}, 0, false, "Reconnect to check whether contact sync was enabled."};
        return error;
    }
}

std::vector<uint32_t> ZaurusContacts::List() {
    const auto list = Ask("RLR\7", 5 + 4 * maxContacts);
    const auto count = Number(list, 3, 2);
    Require(list.compare(0, 3, "ALR") == 0 && count <= maxContacts && list.size() == 5 + count * 4);
    std::set<uint32_t> seen;
    std::vector<uint32_t> ids;
    for (unsigned i = 0; i < count; ++i) {
        auto id = Number(list, 5 + i * 4, 4);
        Require(id && seen.insert(id).second);
        ids.push_back(id);
    }
    return ids;
}

Result<std::vector<ZaurusContact>> ZaurusContacts::Read(const std::function<bool()>& cancelled) {
    stop = cancelled;
    try {
        if (!Active()) throw Fail(ErrorCode::refused, "Contact sync is off on the Zaurus.");
        auto ids = List();
        std::vector<ZaurusContact> entries;
        size_t room = maxTotal;
        for (auto id : ids) {
            auto record = Ask("RDR\7\1\0"s + Little(id, 4), std::min(room, maxRecord));
            room -= record.size();
            entries.push_back(Decode(id, std::move(record)));
        }
        if (ids != List()) throw Fail(ErrorCode::changed, "The Zaurus contact list changed.");
        stop = {};
        return {{}, std::move(entries)};
    } catch (const Error& error) {
        stop = {};
        live = false;
        return {error};
    }
}

Error ZaurusContacts::Close() {
    if (!live || !negotiated) return {};
    try {
        Require(Ask("RQT\0\0\0"s, 32) == "AEX");
        live = false;
        return {};
    } catch (const Error& error) {
        live = false;
        return error;
    }
}
}  // namespace frondDevice
