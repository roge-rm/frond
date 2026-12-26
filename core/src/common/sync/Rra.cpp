#include "Rra.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace frondSync {
namespace {
constexpr uint16_t objectState = 0x65, removeObject = 0x66, objectRequest = 0x67, notify = 0x69, reply = 0x6c, listTypes = 0x6f, subscribe = 0x70,
                   failed = 0x6e;
constexpr uint32_t stopMarker = 0xffffffff;
constexpr uint16_t int16Type = 2, int32Type = 3, uint16Type = 18, uint32Type = 19, textType = 31,
                   timeType = 64, blobType = 65;
// Pocket Outlook keeps a few thousand records at most, and one with a drawing in its notes stays well under this. A
// recording in Notes can be larger.
constexpr size_t mostTypes = 64, mostRecords = 65536, mostRecordBytes = 4 << 20, mostObjectBytes = 256 << 20, mostValues = 1024;
// Records asked for at a time.
constexpr size_t batch = 64;
// In an answer to a delete, and what the handheld says to a delete of a record it doesn't have.
constexpr uint32_t deletedFlags = 0x80000001, noSuchRecord = 0x80070057;

uint16_t Get16(const uint8_t* data) { return uint16_t(data[0] | data[1] << 8); }
uint32_t Get32(const uint8_t* data) { return uint32_t(Get16(data)) | uint32_t(Get16(data + 2)) << 16; }
void Put16(Bytes& out, uint16_t value) {
    out.push_back(uint8_t(value));
    out.push_back(uint8_t(value >> 8));
}
void Put32(Bytes& out, uint32_t value) {
    Put16(out, uint16_t(value));
    Put16(out, uint16_t(value >> 16));
}

// UTF-16 up to its ending zero, or to the end.
std::string Utf8(const uint8_t* data, size_t size) {
    std::string out;
    for (size_t at = 0; at + 2 <= size; at += 2) {
        uint32_t c = Get16(data + at);
        if (!c) break;
        if (c >= 0xd800 && c < 0xdc00 && at + 4 <= size && (Get16(data + at + 2) & 0xfc00) == 0xdc00) {
            at += 2;
            c = 0x10000 + ((c - 0xd800) << 10) + (Get16(data + at) - 0xdc00);
        } else if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
        if (c < 0x80) out.push_back(char(c));
        else {
            const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
            constexpr uint8_t first[]{0, 0xc0, 0xe0, 0xf0};
            out.push_back(char(first[more] | c >> (6 * more)));
            for (int i = more - 1; i >= 0; --i) out.push_back(char(0x80 | (c >> (6 * i) & 0x3f)));
        }
    }
    return out;
}

[[noreturn]] void Broken(const char* what) {
    throw std::runtime_error(std::string("The handheld sent something unexpected during Pocket Outlook sync (") + what + ").");
}
[[noreturn]] void Gone() { throw std::runtime_error("The handheld closed the Pocket Outlook connection."); }
[[noreturn]] void Silent() { throw std::runtime_error("The handheld stopped answering during Pocket Outlook sync."); }
}  // namespace

bool DecodeRraRecord(const Bytes& data, RraRecord& out, std::string& error) {
    out = {};
    const auto fail = [&](const char* why) {
        error = why;
        return false;
    };
    size_t at = 8;
    if (data.size() < at) return fail("The record is too short.");
    const uint32_t count = Get32(&data[0]);
    out.reserved = Get32(&data[4]);
    if (count > mostValues) return fail("The record has too many fields.");
    for (uint32_t i = 0; i < count; ++i) {
        if (data.size() - at < 4) return fail("The record is cut short.");
        RraValue value;
        value.type = Get16(&data[at]);
        value.id = Get16(&data[at + 2]);
        at += 4;
        const size_t left = data.size() - at;
        size_t size = 0;
        if (!(value.type & rraEmpty)) switch (value.type) {
            case int16Type: case uint16Type: size = 2; break;
            case int32Type: case uint32Type: size = 4; break;
            case timeType: size = 8; break;
            case textType:
                for (;; size += 2) {
                    if (left < size + 2) return fail("A text field has no end.");
                    if (!data[at + size] && !data[at + size + 1]) break;
                }
                size += 2;
                break;
            case blobType:
                if (left < 4) return fail("The record is cut short.");
                size = Get32(&data[at]);
                if (size > left - 4) return fail("A field is longer than the record.");
                at += 4;
                break;
            default: return fail("The record has a field of an unknown type.");
        }
        if (data.size() - at < size) return fail("The record is cut short.");
        value.data.assign(data.begin() + long(at), data.begin() + long(at + size));
        at += size;
        out.values.push_back(std::move(value));
    }
    out.rest.assign(data.begin() + long(at), data.end());
    return true;
}

Bytes EncodeRraRecord(const RraRecord& record) {
    Bytes out;
    Put32(out, uint32_t(record.values.size()));
    Put32(out, record.reserved);
    for (const auto& value : record.values) {
        Put16(out, value.type);
        Put16(out, value.id);
        if (value.type == blobType) Put32(out, uint32_t(value.data.size()));
        out.insert(out.end(), value.data.begin(), value.data.end());
    }
    out.insert(out.end(), record.rest.begin(), record.rest.end());
    return out;
}

std::string RraText(const RraValue& value) {
    return value.type == textType ? Utf8(value.data.data(), value.data.size()) : std::string();
}

Bytes RraTextData(const std::string& utf8) {
    Bytes out;
    if (utf8.empty()) return out;
    for (size_t i = 0; i < utf8.size();) {
        const uint8_t first = uint8_t(utf8[i++]);
        const int more = first < 0x80 ? 0 : first >= 0xc2 && first < 0xe0 ? 1 : (first & 0xf0) == 0xe0 ? 2 : first >= 0xf0 && first < 0xf5 ? 3 : -1;
        uint32_t c = more == 0 ? first : first & (0x3f >> std::max(more, 0));
        int left = std::max(more, 0);
        for (; left && i < utf8.size() && (uint8_t(utf8[i]) & 0xc0) == 0x80; --left) c = c << 6 | (uint8_t(utf8[i++]) & 0x3f);
        if (more < 0 || left || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) c = 0xfffd;
        if (!c) continue;
        if (c >= 0x10000) {
            Put16(out, uint16_t(0xd800 + ((c - 0x10000) >> 10)));
            c = 0xdc00 + ((c - 0x10000) & 0x3ff);
        }
        Put16(out, uint16_t(c));
    }
    Put16(out, 0);
    return out;
}

RraClient::RraClient(SyncStream& command, SyncStream& data, Waits waits) : command(command), data(data), waits(waits) {}

void RraClient::Send(uint16_t code, const Bytes& body) {
    Bytes out;
    Put16(out, code);
    Put16(out, uint16_t(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    if (!command.Write(out.data(), out.size())) Gone();
}

std::optional<RraClient::Command> RraClient::Next(int waitMs) {
    const auto end = command.Now() + std::chrono::milliseconds(waitMs);
    for (;;) {
        const size_t want = partial.size() < 4 ? 4 : 4 + size_t(Get16(&partial[2]));
        if (partial.size() == want) {
            Command out{Get16(&partial[0]), Bytes(partial.begin() + 4, partial.end())};
            partial.clear();
            return out;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - command.Now()).count();
        uint8_t bytes[1024];
        const long count = command.Read(bytes, std::min(sizeof(bytes), want - partial.size()), int(std::max<long long>(0, left)));
        if (count < 0) Gone();
        partial.insert(partial.end(), bytes, bytes + count);
        if (!count && left <= 0) return {};
    }
}

RraClient::Command RraClient::Reply(uint16_t to) {
    const auto end = command.Now() + std::chrono::milliseconds(waits.answerMs);
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - command.Now()).count();
        auto next = left > 0 ? Next(int(left)) : std::nullopt;
        if (!next) Silent();
        if (next->code == reply && next->data.size() >= 4 && Get32(&next->data[0]) == to) return std::move(*next);
        Handle(*next);
    }
}

// What the handheld says by itself, and its answers to writes. Commands it isn't known to send are passed over.
void RraClient::Handle(const Command& next) {
    const auto& in = next.data;
    if (next.code == objectState || next.code == failed) {
        if (in.size() < 16) Broken("a short answer");
        const bool good = next.code == objectState;
        answer = Answer{Get32(&in[0]), Get32(&in[4]), good ? Get32(&in[8]) : 0, good ? 0 : Get32(&in[8]) | 0x80000000u, Get32(&in[12])};
        return;
    }
    if (next.code != notify) return;
    if (in.size() < 4) Broken("a short notice");
    const uint32_t kind = Get32(&in[0]);
    if (kind == 0x02000000) {
        if (in.size() < 28) Broken("a short partner list");
        partners = Partners{Get32(&in[16]), {Get32(&in[20]), Get32(&in[24])}};
        return;
    }
    const bool update = kind == 0;
    if (!update && kind != 0x04000000 && kind != 0x06000000) return;
    if (in.size() < 16) Broken("a short record list");
    const uint32_t type = Get32(&in[4]), changed = Get32(&in[8]), bytes = Get32(&in[12]);
    if (bytes % 4 || bytes > in.size() - 16 || changed > bytes / 4) Broken("a bad record list");
    auto& listing = listings[type];
    if (kind == 0x06000000) listing.ended = true;
    // An update has the deleted records first, a list the ones that haven't changed.
    const size_t count = bytes / 4, first = count - changed;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t id = Get32(&in[16 + 4 * i]);
        if (update && i < first) {
            listing.ids.erase(id);
            listing.changed.erase(id);
            continue;
        }
        listing.ids.insert(id);
        if (i >= first) listing.changed.insert(id);
        if (update) listing.fresh.insert(id);
    }
    if (listing.ids.size() > mostRecords || listings.size() > mostTypes) Broken("too many records");
    if (!update) listing.listed = true;
    // Asked after each of its lists, and nothing it does later makes a short list whole.
    if (listing.ended && !update) listing.whole = !listing.updated && listing.ids.size() == listing.expected;
    if (update && !listing.ended) listing.updated = true;
}

bool RraClient::Complete(uint32_t type) const {
    const auto at = listings.find(type);
    return at != listings.end() && at->second.ended && at->second.whole;
}

std::vector<RraType> RraClient::Types() {
    Bytes ask;
    Put32(ask, 0x7c1);  // as ActiveSync 3.7.1 asks
    Send(listTypes, ask);
    const auto answer = Reply(listTypes).data;
    constexpr size_t header = 36, entry = 384;
    if (answer.size() < header) Broken("a short list of types");
    const uint32_t count = Get32(&answer[32]);
    if (count > mostTypes || count > (answer.size() - header) / entry) Broken("a bad list of types");
    types.clear();
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* at = &answer[header + entry * i];
        types.push_back({Get32(at + 364), Get32(at + 368), Get32(at + 372), Utf8(at + 4, 200), Utf8(at + 204, 160)});
    }
    return types;
}

void RraClient::Subscribe(const std::set<uint32_t>& wanted) {
    Bytes others;
    uint32_t count = 0;
    for (const auto& type : types)
        if (!wanted.count(type.id)) Put32(others, type.id), ++count;
    Bytes ask;
    Put32(ask, uint32_t(32 + others.size()));
    Put32(ask, 0xf0000001);
    for (const uint32_t word : {3u, 2u, 0u, 0u, 0u, count}) Put32(ask, word);
    ask.insert(ask.end(), others.begin(), others.end());
    for (const auto& type : types)
        if (wanted.count(type.id)) listings[type.id].expected = type.count;
    Send(subscribe, ask);
    Reply(subscribe);
    const auto complete = [&] {
        return std::all_of(types.begin(), types.end(), [&](const RraType& type) {
            if (!wanted.count(type.id)) return true;
            const auto at = listings.find(type.id);
            return at != listings.end() && at->second.ended;
        });
    };
    // It ends the lists of each type with an empty one. Without that they aren't complete.
    while (!complete()) {
        const bool listed = std::any_of(listings.begin(), listings.end(), [](const auto& each) { return each.second.listed; });
        const bool expected = std::any_of(types.begin(), types.end(), [&](const RraType& type) {
            return wanted.count(type.id) && type.count;
        });
        auto next = Next(expected && !listed ? waits.answerMs : waits.quietMs);
        if (next) Handle(*next);
        else if (expected && !listed) Silent();
        else break;
    }
}

void RraClient::Listed(uint32_t type) {
    auto& listing = listings[type];
    if (!listing.expected || listing.listed) return;
    while (!listing.listed) {
        auto next = Next(waits.answerMs);
        if (!next) Silent();
        Handle(*next);
    }
    while (!listing.ended) {
        auto next = Next(waits.quietMs);
        if (!next) break;
        Handle(*next);
    }
}

const std::set<uint32_t>& RraClient::Ids(uint32_t type) const {
    static const std::set<uint32_t> none;
    const auto at = listings.find(type);
    return at == listings.end() ? none : at->second.ids;
}

const std::set<uint32_t>& RraClient::Changed(uint32_t type) const {
    static const std::set<uint32_t> none;
    const auto at = listings.find(type);
    return at == listings.end() ? none : at->second.changed;
}

const std::set<uint32_t>& RraClient::Fresh(uint32_t type) const {
    static const std::set<uint32_t> none;
    const auto at = listings.find(type);
    return at == listings.end() ? none : at->second.fresh;
}

// Commands that come in the meantime are handled too, so the handheld never waits for room to send them.
void RraClient::ReadData(uint8_t* out, size_t size) {
    auto heard = data.Now();
    while (size) {
        const long count = data.Read(out, size, 100);
        if (count < 0) Gone();
        out += count;
        size -= size_t(count);
        while (auto next = Next(0)) Handle(*next);
        if (count) heard = data.Now();
        else if (data.Now() - heard > std::chrono::milliseconds(waits.answerMs)) Silent();
    }
}

// When it doesn't have one of them the handheld sends none, so those that didn't come are asked for again in
// halves. Only one that was asked for by itself is really not there.
void RraClient::Read(uint32_t type, const std::vector<uint32_t>& ids, const std::function<void(RraObject)>& each) {
    std::vector<std::vector<uint32_t>> groups;
    for (size_t from = 0; from < ids.size() || !groups.empty();) {
        std::vector<uint32_t> now;
        if (groups.empty()) while (now.size() < batch && from < ids.size()) now.push_back(ids[from++]);
        else now = std::move(groups.back()), groups.pop_back();
        Bytes ask;
        for (const uint32_t word : {0u, type, uint32_t(now.size())}) Put32(ask, word);
        for (const auto id : now) Put32(ask, id);
        std::set<uint32_t> waiting(now.begin(), now.end());
        Send(objectRequest, ask);
        for (;;) {
            uint8_t header[12];
            ReadData(header, sizeof(header));
            RraObject object;
            object.id = Get32(header);
            if (object.id == stopMarker) break;
            if (Get32(header + 4) != type || !waiting.erase(object.id)) Broken("a record that wasn't asked for");
            size_t whole = 0;
            for (bool last = false; !last;) {
                uint8_t chunk[4];
                ReadData(chunk, sizeof(chunk));
                const size_t size = Get16(chunk), padded = (size + 3) & ~size_t(3), at = object.data.size();
                last = Get16(chunk + 2) & 0x8000;
                if ((!size && !last) || (whole += size) > mostObjectBytes) Broken("a bad piece of a record");
                object.data.resize(at + padded);
                ReadData(object.data.data() + at, padded);
                object.cut |= at + size > mostRecordBytes;
                object.data.resize(object.cut ? at : at + size);
            }
            // One that was deleted not long ago comes with nothing in it.
            if (!object.data.empty()) each(std::move(object));
        }
        if (now.size() < 2 || waiting.empty()) continue;
        now.erase(std::remove_if(now.begin(), now.end(), [&](uint32_t id) { return !waiting.count(id); }), now.end());
        const auto half = now.begin() + long((now.size() + 1) / 2);
        if (half != now.end()) groups.emplace_back(half, now.end());
        groups.emplace_back(now.begin(), half);
    }
}

void RraClient::Mark(uint32_t type, const std::vector<uint32_t>& ids) {
    // What it has said by now, so a record it changed since it was read stays changed.
    while (auto next = Next(0)) Handle(*next);
    auto& listing = listings[type];
    for (const auto id : ids) {
        if (listing.fresh.count(id)) continue;
        Bytes mark;
        for (const uint32_t word : {type, id, id, 0u}) Put32(mark, word);
        Send(objectState, mark);
    }
}

uint32_t RraClient::Settled(uint32_t type, uint32_t id, int waitMs) {
    const auto end = command.Now() + std::chrono::milliseconds(waitMs);
    for (;;) {
        if (answer && answer->type == type && answer->id == id) break;
        answer.reset();
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - command.Now()).count();
        auto next = left > 0 ? Next(int(left)) : std::nullopt;
        if (!next) Silent();
        Handle(*next);
    }
    if (answer->error) {
        char text[100];
        std::snprintf(text, sizeof(text), "The handheld refused a record (error 0x%08x).", unsigned(answer->error));
        throw RraRefused(text);
    }
    return answer->own;
}

uint32_t RraClient::Write(uint32_t type, uint32_t id, const Bytes& record) {
    if (!Fits(record.size())) throw std::runtime_error("The record is too large for the handheld.");
    Bytes out;
    const size_t pad = (4 - record.size() % 4) % 4;
    for (const uint32_t word : {id, type, id ? 0x40u : 2u}) Put32(out, word);
    Put16(out, uint16_t(record.size()));
    Put16(out, uint16_t(0xffa0 | pad << 2));
    out.insert(out.end(), record.begin(), record.end());
    out.resize(out.size() + pad);
    answer.reset();
    if (!data.Write(out.data(), out.size())) Gone();
    // It takes several seconds over a large one.
    const auto own = Settled(type, id, waits.answerMs + int(record.size() / 2));
    auto& ids = listings[type].ids;
    if (id ? own != id : !own || own == stopMarker || !ids.insert(own).second) Broken("a record with the number of another one");
    return own;
}

bool RraClient::Has(uint32_t type, uint32_t id) {
    bool there = false;
    try {
        while (auto next = Next(0)) Handle(*next);
        Read(type, {id}, [&](const RraObject&) { there = true; });
    } catch (const std::runtime_error&) {
        return Ids(type).count(id) != 0;
    }
    return there;
}

bool RraClient::Answers(uint32_t type, uint32_t id) {
    try {
        Read(type, {id}, [](const RraObject&) {});
    } catch (const std::runtime_error&) {
        return false;
    }
    return true;
}

void RraClient::Delete(uint32_t type, uint32_t id) {
    Bytes ask;
    for (const uint32_t word : {0u, type, id, 1u}) Put32(ask, word);
    answer.reset();
    Send(removeObject, ask);
    try {
        if (Settled(type, id, waits.answerMs) != id || answer->flags != deletedFlags) Broken("an answer to something else");
    } catch (const RraRefused&) {
        if (answer->error != noSuchRecord) throw;
        // Then it's gone already, as long as the handheld doesn't have it after all.
        bool there = false;
        Read(type, {id}, [&](const RraObject&) { there = true; });
        if (there) throw;
    }
    auto& listing = listings[type];
    listing.ids.erase(id);
    listing.changed.erase(id);
}

}  // namespace frondSync
