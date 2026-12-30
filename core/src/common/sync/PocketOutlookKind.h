#ifndef FROND_POCKET_OUTLOOK_KIND_H
#define FROND_POCKET_OUTLOOK_KIND_H

// What both syncs of Pocket Outlook's records share (PocketOutlookSync.cpp and device/PocketOutlookPim.cpp): the kinds,
// how a link keeps a record, and how records compare.

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "AirSync.h"
#include "PocketOutlookNote.h"
#include "PocketOutlookRecord.h"
#include "PimRecord.h"

namespace frondSync::pocketOutlook {

struct Kind {
    PimKind kind;
    const char* type;    // the handheld's name for it
    const char* folder;  // in the profile's scope
    const char* plural;
    const char* one;
    void (*apply)(const RraRecord& in, PimRecord& record, const RraRecord* had);
    void (*edit)(RraRecord& record, const PimRecord& from);
    // The fields only replication has, which PimItemHash doesn't look at.
    std::vector<const char*> more;
    bool (*keepsRepeat)(const RraRecord& raw);
    bool zoned{false};  // whether its records need the handheld's zone
    bool notes{false};  // files of Notes, which PocketOutlookNote.h turns into records
};
inline const Kind kindList[]{
    {PimKind::contacts, "Contact", "Contacts", "contacts", "A contact", ApplyRraContact, EditRraContact, {}, nullptr},
    {PimKind::tasks, "Task", "Tasks", "tasks", "A task", ApplyRraTask, EditRraTask,
     {"startDate", "dueTime", "alarmTime", "alarmDays", "repeatType", "repeatInterval", "repeatOn", "repeatWeekStart", "repeatStart",
      "repeatUntil", "repeatOccurrences"},
     RraTaskKeepsRepeat},
    {PimKind::calendar, "Appointment", "Calendar", "appointments", "An appointment", ApplyRraAppointment, EditRraAppointment,
     {"date", "startTime", "endTime", "endDate", "repeatType", "repeatInterval", "repeatOn", "repeatWeekStart", "repeatUntil",
      "repeatOccurrences", "exceptions"},
     RraAppointmentKeepsRepeat, true},
    {PimKind::memos, "Ink", "Notes", "notes", "A note", ApplyRraNote, EditRraNote, {}, nullptr, false, true}};

// Beside a record as it's kept, and never sent: it went to the handheld with a category that isn't known to be there. When
// the handheld shows none, that says nothing about the profile's.
constexpr uint16_t unseenCategoryId = 0xfff1;

inline std::string Scope(const std::string& deviceKey, const Kind& kind) { return "replication:" + deviceKey + "/" + kind.folder; }

inline std::optional<RraRecord> Unpack(const std::string& text) {
    Bytes bytes;
    RraRecord out;
    std::string error;
    if (!AirSyncUnbase64(text, bytes) || !DecodeRraRecord(bytes, out, error)) return std::nullopt;
    return out;
}
inline std::string Pack(const RraRecord& raw) { return AirSyncBase64(EncodeRraRecord(raw)); }

// A former link of the same handheld keeps the id it had there in front of the record, as "id:".
inline std::string Record(const std::string& text) { return text.substr(text.find(':') + 1); }
inline uint32_t FormerId(const std::string& text) {
    return text.find(':') == std::string::npos ? 0 : uint32_t(std::strtoul(text.c_str(), nullptr, 10));
}

inline std::vector<std::string> Split(const std::string& text, char by) {
    std::vector<std::string> out;
    for (size_t from = 0; from < text.size();) {
        const auto end = std::min(text.find(by, from), text.size());
        if (end > from) out.push_back(text.substr(from, end - from));
        from = end + 1;
    }
    return out;
}

inline std::optional<uint32_t> TypeOf(const RraClient& handheld, const Kind& kind) {
    for (const auto& each : handheld.KnownTypes())
        if (each.name == kind.type) return each.id;
    return std::nullopt;
}

// The records of one kind on a handheld in this zone.
class Shape {
   public:
    Shape(const Kind& kind, std::optional<RraValue> zone) : kind(kind), zone(std::move(zone)) {}

    PimRecord View(const RraRecord& raw) const {
        PimRecord out;
        out.kind = kind.kind;
        kind.apply(raw, out, nullptr);
        return out;
    }
    // What the profile can show of a record, for telling whether it changed. All its categories count, in any order.
    std::string Hash(const RraRecord& raw) const {
        auto view = View(raw);
        auto all = RraCategories(raw);
        std::sort(all.begin(), all.end());
        view.category.clear();
        for (const auto& one : all) view.category += one + ",";
        return kind.notes ? view.category + "\n" + Whole(view) : Whole(view);
    }
    // The same without categories, for finding a record in the profile that was never linked.
    std::string Plain(PimRecord view) const {
        view.category.clear();
        return Whole(view);
    }
    // For matching records that were never linked: what every handheld has, and then the rest the profile's says.
    std::string Common(const PimRecord& view) const { return Plain(PimBasics(view)); }
    bool Matches(const RraRecord& raw, const PimRecord& local) const {
        return Plain(PimAsSaid(View(raw), local)) == Plain(View(Shown(local)));
    }
    std::string Whole(const PimRecord& view) const {
        if (kind.notes) return MemoText(view);
        auto out = PimItemHash(view);
        for (const char* field : kind.more)
            if (const auto at = view.fields.find(field); !out.empty() && at != view.fields.end() && !at->second.empty())
                out += std::string(",") + field + "=" + at->second;
        return out;
    }
    static std::string MemoText(const PimRecord& view) {
        const auto at = view.fields.find("text");
        return at == view.fields.end() ? std::string() : at->second;
    }
    // What a record is called: enough to look for it, not to say it is the same one. A memo has its first line.
    std::string NameOf(const PimRecord& view) const {
        if (!kind.notes) return PimItemName(view);
        const auto text = MemoText(view);
        const auto from = text.find_first_not_of(" \t\r\n");
        return from == text.npos ? std::string() : text.substr(from, text.find_first_of("\r\n", from) - from) + "\n";
    }
    // At least half of the lines are the same.
    bool Alike(const PimRecord& a, const PimRecord& b) const {
        if (!kind.notes) return PimItemsAlike(a, b);
        const auto mine = Split(MemoText(a), '\n');
        auto other = Split(MemoText(b), '\n');
        const auto all = std::max(mine.size(), other.size());
        size_t same = 0;
        for (const auto& line : mine)
            if (const auto at = std::find(other.begin(), other.end(), line); at != other.end()) ++same, other.erase(at);
        return same && all - same <= same;
    }
    bool Same(const RraRecord& a, const RraRecord& b) const { return Hash(a) == Hash(b); }
    static bool Holds(const RraRecord& raw, uint16_t id) {
        return std::any_of(raw.values.begin(), raw.values.end(), [&](const RraValue& value) { return value.id == id; });
    }
    static void Drop(RraRecord& raw, uint16_t id) {
        raw.values.erase(std::remove_if(raw.values.begin(), raw.values.end(), [&](const RraValue& value) { return value.id == id; }), raw.values.end());
    }
    // Drops it once the handheld has shown a category.
    void SetUnseen(RraRecord& raw, bool unseen) const {
        if (kind.notes) return;  // a folder is always there
        Drop(raw, unseenCategoryId);
        if (unseen) raw.values.push_back({unseenCategoryId, 2, {1, 0}});
    }
    // The record with the handheld's zone as it is now, and whether it was another.
    RraRecord Here(RraRecord raw) const {
        Drop(raw, rraZoneId);
        if (zone) raw.values.push_back(*zone);
        return raw;
    }
    bool Elsewhere(const RraRecord& raw) const {
        return zone && std::none_of(raw.values.begin(), raw.values.end(), [&](const RraValue& value) { return value.id == rraZoneId && value.data == zone->data; });
    }
    // The record as the handheld would show it.
    RraRecord Shown(const PimRecord& local) const {
        auto out = Here({});
        kind.edit(out, local);
        return out;
    }
    static bool Gone(const PimRecord& record) { return record.deleted || record.archived; }
    // The fields that say when it is and how it repeats.
    std::map<std::string, std::string> Times(const PimRecord& view) const {
        std::map<std::string, std::string> out;
        for (const char* field : kind.more)
            if (const auto at = view.fields.find(field); at != view.fields.end() && !at->second.empty()) out.insert(*at);
        return out;
    }
    // The times and the note as they'd come back from the handheld, so both sides can be compared.
    std::map<std::string, std::string> TimesOf(const PimRecord& local) const { return Times(View(Shown(local))); }
    std::string NoteText(const PimRecord& local) const { return NoteOf(Shown(local)); }
    // What the profile has and the handheld won't take, once raw has everything else of it.
    bool KeepsTimes(const RraRecord& raw, const PimRecord& local) const {
        return kind.keepsRepeat && kind.keepsRepeat(raw) && TimesOf(PimAsSaid(View(raw), local)) != TimesOf(local);
    }
    bool KeepsNote(const RraRecord& raw, const PimRecord& local) const {
        if (!(kind.notes ? RraNoteIsKept(raw) : RraKeepsNote(raw))) return false;
        return NoteText(View(raw)) != NoteText(local) || (kind.notes && RraNoteMoves(raw, local));
    }
    // An edit that was made here and stays here, logged once.
    bool Waits(const RraRecord& raw, const PimRecord& local) const { return KeepsTimes(raw, local) || KeepsNote(raw, local); }
    std::string NoteOf(const RraRecord& raw) const {
        const auto view = View(raw);
        const auto at = view.fields.find(kind.notes ? "text" : "note");
        return at == view.fields.end() ? std::string() : at->second;
    }
    RraRecord Edited(RraRecord raw, const PimRecord& local) const {
        kind.edit(raw, local);
        return raw;
    }
    // What other handhelds and AirSync have of a record too.
    std::string Basics(const RraRecord& raw) const { return PimItemHash(PimBasics(Uncategorized(View(raw)))); }
    static PimRecord Uncategorized(PimRecord record) {
        record.category.clear();
        return record;
    }
    // Whether a has every value b has. When an appointment is, how one repeats and whether it's private have to be the
    // same, as an empty one of those says something too: all day, or no end.
    bool Covers(const RraRecord& a, const RraRecord& b) const {
        const auto whole = View(a), part = View(b);
        if (kind.notes) return MemoText(whole).compare(0, MemoText(part).size(), MemoText(part)) == 0;
        if (!kind.more.empty()) {
            if (whole.secret != part.secret) return false;
            const auto text = [](const PimRecord& view, const char* field) {
                const auto at = view.fields.find(field);
                return at == view.fields.end() ? std::string() : at->second;
            };
            const bool repeat = !text(whole, "repeatType").empty() && !text(part, "repeatType").empty();
            for (const char* field : kind.more) {
                // A count only goes with the end date, and doesn't have to be there.
                const std::string name = field;
                if (name != "repeatOccurrences" && (kind.kind == PimKind::calendar || (repeat && name.rfind("repeat", 0) == 0)) &&
                    text(whole, field) != text(part, field)) return false;
            }
            return std::all_of(part.fields.begin(), part.fields.end(), [&](const auto& field) {
                const auto at = whole.fields.find(field.first);
                return field.second.empty() || (at != whole.fields.end() && at->second == field.second);
            });
        }
        // The same text can be kept with a drawing on one side.
        const auto typed = part.fields.find("note"), other = whole.fields.find("note");
        const bool sameNote = typed != part.fields.end() && other != whole.fields.end() && typed->second == other->second;
        return std::all_of(b.values.begin(), b.values.end(), [&](const RraValue& value) {
            return value.type & rraEmpty || (value.id == rraNoteId && sameNote) || std::any_of(a.values.begin(), a.values.end(), [&](const RraValue& each) {
                return each.id == value.id && each.type == value.type && each.data == value.data;
            });
        });
    }
    // What a change says of it: what's different, as the handheld keeps the rest, and the categories, which it would
    // drop. It loses every property after a blob with an odd size, so one of those goes last.
    static RraRecord Sent(const RraRecord& raw, const RraRecord& had) {
        auto out = raw;
        out.values.erase(std::remove_if(out.values.begin(), out.values.end(), [&](const RraValue& value) {
            return value.id == rraZoneId || value.id == unseenCategoryId || (value.id != rraCategoriesId && std::any_of(had.values.begin(), had.values.end(), [&](const RraValue& each) {
                return each.id == value.id && each.type == value.type && each.data == value.data;
            }));
        }), out.values.end());
        std::stable_partition(out.values.begin(), out.values.end(), [](const RraValue& value) { return value.type != 65 || value.data.size() % 2 == 0; });
        return out;
    }
    static bool SamePath(const RraRecord& a, const RraRecord& b) { return RraNoteKey(RraNotePath(a)) == RraNoteKey(RraNotePath(b)); }

    const Kind& kind;
    const std::optional<RraValue> zone;
};

}  // namespace frondSync::pocketOutlook

#endif
