#include "MagicCapSync.h"

#include <algorithm>
#include <array>
#include <codecvt>
#include <cstdio>
#include <locale>
#include <set>
#include <stdexcept>

#include "PimRecovery.h"
#include "Sha256.h"

namespace frondSync {
namespace {

using Link = MagicCap::Link;
using Collection = Link::PimCollection;

struct GuestRecord {
    uint32_t id;
    PimRecord record;
    std::string hash;
};

void Require(bool ok, const std::string& error) {
    if (!ok) throw std::runtime_error(error);
}

uint32_t Word(const Bytes& bytes, size_t offset = 0) {
    Require(offset <= bytes.size() && bytes.size() - offset >= 4, "Short Magic Cap word.");
    uint32_t value = 0;
    for (size_t i = offset; i < offset + 4; ++i) value = (value << 8) | bytes[i];
    return value;
}

using Unicode = std::wstring_convert<std::codecvt_utf8_utf16<char16_t>, char16_t>;

std::string Text(const Bytes& bytes) {
    Require(bytes.size() % 2 == 0, "Invalid Magic Cap UTF-16 field.");
    std::u16string text;
    for (size_t i = 0; i < bytes.size(); i += 2)
        text.push_back(char16_t((unsigned(bytes[i]) << 8) | bytes[i + 1]));
    Unicode converter;
    auto result = converter.to_bytes(text);
    Require(converter.converted() == text.size(), "Incomplete Magic Cap UTF-16 field.");
    return result;
}

const std::string& Field(const PimRecord& record, const char* name) {
    static const std::string empty;
    auto found = record.fields.find(name);
    return found == record.fields.end() ? empty : found->second;
}

std::u16string WireText(const std::string& value) {
    Unicode converter;
    auto text = converter.from_bytes(value);
    Require(converter.converted() == value.size(), "Incomplete profile UTF-8 field.");
    return text;
}

// Modified Julian day 40587 is 1970-01-01.
constexpr int unixDay = 40587;
std::string Day(int32_t day) {
    if (day < 0 || day > 2973483) return {};
    const int z = day - unixDay + 719468;
    const int era = z / 146097;
    const int doe = z - era * 146097;
    const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int mp = (5 * doy + 2) / 153;
    const int month = mp + (mp < 10 ? 3 : -9);
    const int year = era * 400 + yoe + (month <= 2);
    const int date = doy - (153 * mp + 2) / 5 + 1;
    char formatted[32];
    std::snprintf(formatted, sizeof(formatted), "%04d-%02d-%02d", year, month, date);
    return formatted;
}

int32_t Day(const std::string& text) {
    int year{}, month{}, day{};
    Require(text.size() == 10 && std::sscanf(text.c_str(), "%4d-%2d-%2d", &year, &month, &day) == 3 &&
                year >= 1858 && year <= 9999 && month >= 1 && month <= 12 && day >= 1 && day <= 31,
            "Magic Cap requires a valid date.");
    year -= month <= 2;
    const int era = year / 400;
    const int yoe = year - era * 400;
    const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int32_t result = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468 + unixDay;
    Require(Day(result) == text, "Magic Cap requires a valid date.");
    return result;
}

std::string Clock(uint32_t time) {
    if (time >= 86400) return {};
    char formatted[8];
    std::snprintf(formatted, sizeof(formatted), "%02u:%02u", time / 3600, time / 60 % 60);
    return formatted;
}

uint32_t Clock(const std::string& time) {
    unsigned hour{}, minute{};
    Require(time.size() == 5 && std::sscanf(time.c_str(), "%2u:%2u", &hour, &minute) == 2 &&
                hour < 24 && minute < 60 && Clock(hour * 3600 + minute * 60) == time,
            "Magic Cap requires a valid local time.");
    return hour * 3600 + minute * 60;
}

GuestRecord Decode(PimKind kind, const Link::Reply& reply) {
    const auto& fields = reply.fields;
    GuestRecord guest{};
    Require(!fields.empty() && fields.front().size() == 4, "Magic Cap omitted its object ID.");
    guest.id = Word(fields[0]);
    Require(guest.id != 0, "Magic Cap returned a zero object ID.");
    auto& record = guest.record;
    record.kind = kind;
    auto& mapped = record.fields;
    if (kind == PimKind::contacts) {
        Require(fields.size() == 4, "Invalid Magic Cap contact.");
        mapped["firstName"] = Text(fields[1]);
        mapped["lastName"] = Text(fields[2]);
        if (mapped["firstName"].empty() && mapped["lastName"].empty())
            mapped["company"] = Text(fields[3]);
    } else if (kind == PimKind::memos) {
        Require(fields.size() == 2, "Invalid Magic Cap note.");
        mapped["text"] = Text(fields[1]);
    } else {
        Require(fields.size() == 5 && fields[4].size() == 28, "Invalid Magic Cap Datebook item.");
        mapped["summary"] = Text(fields[1]);
        mapped["location"] = Text(fields[2]);
        mapped["note"] = Text(fields[3]);
        const auto& numeric = fields[4];
        const auto flags = Word(numeric, 20);
        mapped["date"] = Day(int32_t(Word(numeric)));
        if (kind == PimKind::tasks) {
            mapped["dueDate"] = Day(int32_t(Word(numeric, 8)));
            mapped["complete"] = (flags & 2) ? "1" : "0";
        } else {
            mapped["endDate"] = Day(int32_t(Word(numeric, 4)));
        }
        mapped["startTime"] = (flags & 1) ? Clock(Word(numeric, 12)) : "";
        mapped["endTime"] = (flags & 1) ? Clock(Word(numeric, 16)) : "";
        record.extras["magiccap.datebook"] = numeric;
    }
    Bytes snapshot;
    for (auto field = fields.begin() + 1; field != fields.end(); ++field) {
        snapshot.push_back(uint8_t(field->size() >> 8));
        snapshot.push_back(uint8_t(field->size()));
        snapshot.insert(snapshot.end(), field->begin(), field->end());
    }
    guest.hash = Sha256Hex(snapshot.data(), snapshot.size());
    return guest;
}

void Apply(const PimRecord& guest, PimRecord& record) {
    for (const auto& [name, value] : guest.fields) {
        if (value.empty()) record.fields.erase(name);
        else record.fields[name] = value;
    }
    for (const auto& [key, value] : guest.extras) record.extras[key] = value;
}

bool BeginPut(Link& link, Collection collection, uint32_t id, const PimRecord& record,
              const PimRecord* current) {
    if (record.kind == PimKind::contacts) {
        auto name = Field(record, "firstName");
        const auto& last = Field(record, "lastName");
        if (!name.empty() && !last.empty()) name += ' ';
        name += last;
        if (name.empty()) name = Field(record, "company");
        Require(!name.empty(), "Magic Cap needs a contact name.");
        return link.beginWritePimTitle(collection, id, WireText(name));
    }
    if (record.kind == PimKind::memos)
        return link.beginWritePimTitle(collection, id, WireText(Field(record, "text")));

    Link::DatebookFields fields;
    fields.title = WireText(Field(record, "summary"));
    fields.place = WireText(Field(record, "location"));
    fields.notes = WireText(Field(record, "note"));
    const bool task = record.kind == PimKind::tasks;
    const auto& date = Field(record, "date");
    const auto& due = Field(record, task ? "dueDate" : "endDate");
    if (task && date.empty() && due.empty()) {
        Require(fields.place.empty() && fields.notes.empty() && Field(record, "complete") != "1",
                "An undated Magic Cap to-do can only be written with its title.");
        return link.beginWritePimTitle(collection, id, fields.title);
    }
    const std::array sharedFields{"date", "startTime", "endTime", "location", "note",
                                  task ? "dueDate" : "endDate", task ? "complete" : "date"};
    if (current && std::all_of(sharedFields.begin(), sharedFields.end(), [&](const char* name) {
            return Field(record, name) == Field(*current, name);
        }))
        return link.beginWritePimTitle(collection, id, fields.title);

    fields.startDate = Day(date.empty() ? due : date);
    fields.endDate = fields.deadline = due.empty() ? fields.startDate : Day(due);
    fields.specificTime = !Field(record, "startTime").empty();
    if (fields.specificTime) {
        fields.startTime = Clock(Field(record, "startTime"));
        fields.endTime = Field(record, "endTime").empty() ? fields.startTime : Clock(Field(record, "endTime"));
    }
    if (current) {
        const auto& numeric = current->extras.at("magiccap.datebook");
        if (due == Field(*current, task ? "dueDate" : "endDate")) {
            fields.endDate = int32_t(Word(numeric, 4));
            fields.deadline = int32_t(Word(numeric, 8));
            Require(fields.endDate == fields.deadline,
                    "This Magic Cap item has separate end and deadline dates.");
        }
        if (fields.specificTime) {
            if (Field(record, "startTime") == Field(*current, "startTime")) fields.startTime = Word(numeric, 12);
            if (Field(record, "endTime") == Field(*current, "endTime")) fields.endTime = Word(numeric, 16);
        }
    }
    fields.checked = task && Field(record, "complete") == "1";
    return link.beginWriteDatebook(collection, id, fields);
}

void Merge(SyncProfile& profile, const Assignment& assignment, PimKind kind, Collection collection,
           const MagicCapExchange& exchange, PimSyncCounts& counts) {
    const auto& device = assignment.deviceKey;
    const auto action = profile.GetPimAction(device, kind);
    if (action == PimAction::skip) return;
    const std::string scope = device + "/" + assignment.generation + "/" + PimKindName(kind);
    std::string error;
    auto check = [&](bool ok) { Require(ok, error.empty() ? "Magic Cap sync failed." : error); };
    auto request = [&](const std::function<bool(Link&)>& prepare) {
        Link::Reply reply;
        check(exchange(prepare, reply, error));
        return reply;
    };
    auto enumerate = [&] {
        std::map<uint32_t, GuestRecord> guests;
        for (unsigned position = 1; position <= UINT16_MAX; ++position) {
            const auto reply = request([&](Link& link) { return link.beginReadPim(collection, uint16_t(position)); });
            if (reply.endOfCollection) return guests;
            auto guest = Decode(kind, reply);
            Require(guests.emplace(guest.id, std::move(guest)).second, "Duplicate Magic Cap object ID.");
        }
        throw std::runtime_error("Magic Cap returned too many records.");
    };

    const auto guests = enumerate();
    std::map<uint32_t, PimLink> links;
    for (auto link : profile.PimLinks(scope, error)) links.emplace(link.guestId, std::move(link));
    check(error.empty());
    std::map<uint32_t, PimLink> written;
    std::set<int64_t> matched;
    auto incoming = [&](const GuestRecord& guest, PimRecord record) {
        Apply(guest.record, record);
        record.kind = kind;
        record.deleted = record.archived = false;
        check(profile.SavePimRecord(record, error));
        check(profile.SavePimLink(scope, {guest.id, record.id, record.revision, guest.hash}, error));
        matched.insert(record.id);
        ++counts.downloaded;
        return record.id;
    };
    auto remove = [&](uint32_t id) {
        const auto reply = request([&](Link& link) { return link.beginRemovePim(collection, id); });
        Require(reply.fields.size() == 1 && Word(reply.fields[0]) == id, "Magic Cap deleted a different object.");
        check(profile.RemovePimLink(scope, id, error));
        ++counts.deleted;
    };
    auto push = [&](const PimRecord& record, uint32_t id, const PimRecord* current) {
        const auto reply = request([&](Link& link) { return BeginPut(link, collection, id, record, current); });
        Require(reply.fields.size() == 1, "Magic Cap did not return the written object ID.");
        const auto newId = Word(reply.fields[0]);
        Require(newId && (!id || id == newId), "Magic Cap wrote a different object.");
        Require(written.emplace(newId, PimLink{newId, record.id, record.revision, {}}).second,
                "Magic Cap reused a written object ID.");
        ++counts.uploaded;
    };

    PimRecovery recovery;
    std::vector<PimRecord> unlinked;
    if (action == PimAction::synchronize &&
        std::any_of(guests.begin(), guests.end(), [&](const auto& row) { return !links.count(row.first); })) {
        std::set<int64_t> linked;
        for (const auto& [id, link] : links) linked.insert(link.recordId);
        check(profile.ReadPimRecords(kind, false, unlinked, error));
        for (const auto& local : unlinked)
            if (!linked.count(local.id)) recovery.Add(local);
        for (const auto& [id, guest] : guests) {
            if (links.count(id)) continue;
            recovery.Consider(id, guest.record, [&](const PimRecord& local) {
                for (const auto& [name, value] : guest.record.fields)
                    if (Field(local, name.c_str()) != value) return false;
                return true;
            });
        }
    }

    for (const auto& [id, guest] : guests) {
        const auto link = links.find(id);
        if (link == links.end()) {
            if (action == PimAction::desktopOverwrites) remove(id);
            else {
                const auto [decision, local] = recovery.Find(id, guest.record);
                if (!local) incoming(guest, {});
                else if (decision == SyncDecision::both) {
                    const auto added = incoming(guest, {});
                    check(recovery.Remember(profile, added, error));
                    ++counts.conflicts;
                } else {
                    matched.insert(local->id);
                    if (decision != SyncDecision::defer) check(recovery.Remember(profile, local->id, error));
                    if (decision == SyncDecision::handheld) incoming(guest, *local);
                    if (decision == SyncDecision::computer) push(*local, id, &guest.record);
                    if (decision == SyncDecision::apply)
                        check(profile.SavePimLink(scope, {id, local->id, local->revision, guest.hash}, error));
                }
            }
            continue;
        }
        const auto record = profile.FindPimRecord(link->second.recordId);
        Require(record && record->kind == kind, "Missing linked Magic Cap profile record.");
        const bool guestChanged = guest.hash != link->second.guestHash;
        const bool localChanged = record->revision != link->second.revision;
        const bool gone = record->deleted || record->archived;
        matched.insert(record->id);
        if (action == PimAction::desktopOverwrites) {
            if (gone) remove(id);
            else push(*record, id, &guest.record);
        } else if (action == PimAction::handheldOverwrites) {
            if (guestChanged || localChanged || gone) incoming(guest, *record);
        } else if (!guestChanged) {
            if (gone) remove(id);
            else if (localChanged) push(*record, id, &guest.record);
        } else if (!localChanged || gone) {
            incoming(guest, *record);
        } else {
            auto projected = *record;
            Apply(guest.record, projected);
            if (projected.fields == record->fields && projected.extras == record->extras) {
                check(profile.SavePimLink(scope, {id, record->id, record->revision, guest.hash}, error));
            } else {
                // Keep the handheld's object and the desktop's edited record as separate copies.
                projected.id = projected.revision = 0;
                incoming(guest, projected);
                matched.erase(record->id);
                ++counts.conflicts;
            }
        }
    }
    for (const auto& [id, link] : links) {
        if (guests.count(id)) continue;
        const auto record = profile.FindPimRecord(link.recordId);
        Require(record && record->kind == kind, "Missing linked Magic Cap profile record.");
        check(profile.RemovePimLink(scope, id, error));
        if (!record->deleted && !record->archived &&
            (action == PimAction::desktopOverwrites ||
             (action == PimAction::synchronize && record->revision != link.revision))) continue;
        if (!record->deleted && !record->archived) {
            check(profile.DeletePimRecord(record->id, record->revision, error));
            ++counts.deleted;
        }
        matched.insert(record->id);
    }
    std::vector<PimRecord> records;
    check(profile.ReadPimRecords(kind, false, records, error));
    for (const auto& record : records) {
        if (record.archived || matched.count(record.id) || recovery.Held(record.id)) continue;
        if (action == PimAction::handheldOverwrites) {
            check(profile.DeletePimRecord(record.id, record.revision, error));
            ++counts.deleted;
        } else {
            push(record, 0, nullptr);
        }
    }
    if (!written.empty()) {
        const auto updated = enumerate();
        for (auto& [id, link] : written) {
            auto guest = updated.find(id);
            Require(guest != updated.end(), "The written Magic Cap object could not be read back.");
            link.guestHash = guest->second.hash;
            check(profile.SavePimLink(scope, link, error));
        }
    }
    check(profile.FinishPimAction(device, kind, action, error));
}

}  // namespace

bool SyncMagicCap(const SyncOptions& options, const std::string& communicator, const Bytes& owner,
                  const MagicCapExchange& exchange, PimSyncCounts& counts, std::string& error,
                  std::string& checkpoint) {
    SyncLibrary library;
    ProfileSyncLock lock;
    SyncProfile profile;
    counts = {};
    error.clear();
    bool open = false;
    try {
        const auto user = Text(owner);
        const auto key = options.machineKey.empty() ? "magiccap:" + communicator : MachineDeviceKey(options.machineKey);
        auto check = [&](bool ok) { Require(ok, error.empty() ? "Could not update the sync profile." : error); };
        check(library.Open(options.root.empty() ? DefaultSyncRoot() : options.root, error));
        const auto existing = library.FindAssignment(key);
        std::optional<ProfileInfo> selected;
        if (options.profile.empty() && existing) selected = library.FindProfile(existing->profileId);
        else {
            const auto name = options.profile.empty() ? "Default" : options.profile;
            selected = library.FindProfile(name);
            if (!selected) {
                ProfileInfo info;
                check(library.CreateProfile(name, info, error));
                selected = info;
            }
        }
        Require(bool(selected), "The device's sync profile is gone. Choose one in Sync.");
        check(lock.Acquire(library.Root(), selected->id, error));
        const auto current = library.FindProfile(selected->id);
        Require(current && current->folder == selected->folder, "The sync profile changed.");
        check(profile.Open(library.ProfilePath(*selected), error));
        check(library.Assign(key, selected->id, error, "magiccap"));
        auto assignment = library.FindAssignment(key);
        Require(assignment && assignment->profileId == selected->id, "The device's profile assignment changed.");
        check(profile.BeginPimChange(error));
        open = true;
        std::string nextCheckpoint;
        check(profile.AdvanceMagicCapCheckpoint("magiccap-checkpoint/" + key + "/" + assignment->generation,
                                                checkpoint, nextCheckpoint, error));
        for (const auto& [kind, collection] : {std::pair{PimKind::contacts, Collection::contacts},
                                              {PimKind::calendar, Collection::calendar},
                                              {PimKind::tasks, Collection::tasks},
                                              {PimKind::memos, Collection::memos}})
            Merge(profile, *assignment, kind, collection, exchange, counts);
        const auto latest = library.FindAssignment(key);
        Require(latest && latest->profileId == selected->id && latest->generation == assignment->generation,
                "The device's profile assignment changed.");
        check(profile.CommitPimChange(error));
        open = false;
        checkpoint = std::move(nextCheckpoint);
        assignment->userName = user;
        assignment->lastSync = NowSeconds();
        std::string ignored;
        library.FinishAssignment(*assignment, ignored);
        return true;
    } catch (const std::exception& failure) {
        if (open) profile.RollBackPimChange();
        counts = {};
        error = failure.what();
        return false;
    }
}

}  // namespace frondSync
