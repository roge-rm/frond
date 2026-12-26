#include "PocketOutlookSync.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

#include "PocketOutlookNote.h"
#include "PocketOutlookRecord.h"
#include "PwiNote.h"

namespace frondSync {
namespace {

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
const Kind kindList[]{
    {PimKind::contacts, "Contact", "Contacts", "contacts", "A contact", ApplyRraContact, EditRraContact, {}, nullptr},
    {PimKind::tasks, "Task", "Tasks", "tasks", "A task", ApplyRraTask, EditRraTask,
     {"startDate", "alarmTime", "alarmDays", "repeatType", "repeatInterval", "repeatOn", "repeatWeekStart", "repeatStart",
      "repeatUntil", "repeatOccurrences"},
     RraTaskKeepsRepeat},
    {PimKind::calendar, "Appointment", "Calendar", "appointments", "An appointment", ApplyRraAppointment, EditRraAppointment,
     {"date", "startTime", "endTime", "repeatType", "repeatInterval", "repeatOn", "repeatWeekStart", "repeatUntil",
      "repeatOccurrences", "exceptions"},
     RraAppointmentKeepsRepeat, true},
    {PimKind::memos, "Ink", "Notes", "notes", "A note", ApplyRraNote, EditRraNote, {}, nullptr, false, true}};

// Beside a record as it's kept, and never sent: it went to the handheld with a category that isn't known to be there. When
// the handheld shows none, that says nothing about the profile's.
constexpr uint16_t unseenCategoryId = 0xfff1;

// Records read before anything is done with them.
constexpr size_t mostBytes = 64 << 20;
// Records stored at a time, before the handheld is told.
constexpr size_t batch = 32;

std::string Scope(const std::string& deviceKey, const Kind& kind) { return "replication:" + deviceKey + "/" + kind.folder; }

void Must(bool ok, const std::string& error) {
    if (!ok) throw std::runtime_error(error.empty() ? "Could not update sync profile" : error);
}

class Change {
   public:
    explicit Change(SyncProfile& profile) : profile(profile) {
        std::string error;
        Must(profile.BeginPimChange(error), error);
    }
    ~Change() {
        if (active) profile.RollBackPimChange();
    }
    void Commit() {
        std::string error;
        Must(profile.CommitPimChange(error), error);
        active = false;
    }

   private:
    SyncProfile& profile;
    bool active{true};
};

// A link or an unfinished write keeps the whole record as the handheld has it, in base64.
struct Linked {
    uint32_t id{0};
    int64_t record{0}, revision{0};
    RraRecord raw;
    bool readable{false};
};

std::optional<RraRecord> Unpack(const std::string& text) {
    Bytes bytes;
    RraRecord out;
    std::string error;
    if (!AirSyncUnbase64(text, bytes) || !DecodeRraRecord(bytes, out, error)) return std::nullopt;
    return out;
}
std::string Pack(const RraRecord& raw) { return AirSyncBase64(EncodeRraRecord(raw)); }

// A former link of the same handheld keeps the id it had there in front of the record, as "id:".
std::string Record(const std::string& text) { return text.substr(text.find(':') + 1); }
uint32_t FormerId(const std::string& text) {
    return text.find(':') == std::string::npos ? 0 : uint32_t(std::strtoul(text.c_str(), nullptr, 10));
}

std::vector<std::string> Split(const std::string& text, char by) {
    std::vector<std::string> out;
    for (size_t from = 0; from < text.size();) {
        const auto end = std::min(text.find(by, from), text.size());
        if (end > from) out.push_back(text.substr(from, end - from));
        from = end + 1;
    }
    return out;
}

class KindSync {
   public:
    KindSync(RraClient& handheld, SyncProfile& profile, const std::string& deviceKey, const Kind& kind, uint32_t type,
             PocketOutlookCounts& counts, bool deletes, std::optional<RraValue> zone, std::optional<bool> sendMemos)
        : handheld(handheld), profile(profile), deviceKey(deviceKey), kind(kind), scope(Scope(deviceKey, kind)), type(type),
          action(profile.GetPimAction(deviceKey, kind.kind)), counts(counts), deletes(deletes), zone(std::move(zone)), sendMemos(sendMemos) {}

    void Run() {
        Load();
        Fetch();
        // The linked ones first, so what is left on each side can be matched.
        std::vector<uint32_t> known, others;
        for (const auto& [id, raw] : incoming) (links.count(id) ? known : others).push_back(id);
        InBatches(known, [&](uint32_t id) { Known(id); });
        if (!others.empty())
            for (const auto& local : profile.PimRecords(kind.kind))
                if (!local.archived && !byRecord.count(local.id) && !Stays(local)) localPlain.emplace(Plain(View(Shown(local))), local.id);
        if (kind.notes) InBatches(others, [&](uint32_t id) { SameNumber(id); });
        InBatches(others, [&](uint32_t id) { Match(id); });
        if (kind.notes)
            for (const bool exact : {true, false}) InBatches(others, [&](uint32_t id) { Again(id, exact); });
        others.erase(std::remove_if(others.begin(), others.end(), [&](uint32_t id) { return links.count(id) || held.count(id); }), others.end());
        Recount(others);
        InBatches(others, [&](uint32_t id) { Unknown(id); });
        Missing();
        // Every record of the handheld has its place now, except the ones left alone. What was linked or sent before
        // says nothing about a record someone makes later, also when the handheld refuses one below.
        if (!counts.unfinished) {
            std::string error;
            Change change(profile);
            for (const auto& [record, link] : former) {
                if (heldRecords.count(record)) continue;
                // A private memo's note can still come back with an older backup, and mustn't become another memo then.
                // With revision 0 it's no proof that a note is the same one.
                if (const auto local = profile.FindPimRecord(record); kind.notes && link.readable && local && local->secret && !byRecord.count(record))
                    Must(!link.revision || profile.SavePimLink(scope + "/former", {uint32_t(record), record, 0, Pack(link.raw)}, error), error);
                else Must(profile.RemovePimLink(scope + "/former", uint32_t(record), error), error);
            }
            for (const auto& [record, sent] : pending)
                if (!heldRecords.count(record)) Must(profile.ClearPendingPimWrite(scope, record, error), error);
            change.Commit();
        }
        Send();
        if (kind.notes && std::any_of(told.begin(), told.end(), [&](const std::string& about) { return !still.count(about); })) told = still, SaveTold();
        if (!counts.unfinished && !counts.deletesWait) {
            std::string error;
            Must(profile.FinishPimAction(deviceKey, kind.kind, action, error), error);
        }
    }

    // Tries what the handheld refused in an earlier sync, the one refused longest ago first. When it refuses one
    // again it closes the connection, and the others wait for the next sync.
    void Retry() {
        std::vector<std::string> left;
        for (const auto& version : refused)
            if (again.count(version) || againExtra.count(version) || waits.count(version)) left.push_back(version);
        if (left != refused) refused = left, SaveRefused();
        bool open = true;
        for (const auto& version : left) {
            if (waits.count(version)) continue;
            if (const auto extra = againExtra.find(version); extra != againExtra.end()) {
                if (handheld.Fresh(type).count(extra->second) || !handheld.Ids(type).count(extra->second)) counts.unfinished = true;
                else if (!open || !RemoveExtra(extra->second)) open = false, SkipExtra();
                else refused.erase(std::find(refused.begin(), refused.end(), version)), SaveRefused();
                continue;
            }
            auto local = *profile.FindPimRecord(again.at(version));
            const auto at = byRecord.find(local.id);
            if (at != byRecord.end() && (handheld.Fresh(type).count(at->second) || !handheld.Ids(type).count(at->second))) {
                counts.unfinished = true;
                continue;
            }
            if (open) try {
                if (!Gone(local)) Put(local, at == byRecord.end() ? 0 : at->second, at == byRecord.end() ? Here({}) : links.at(at->second).raw);
                else if (at != byRecord.end()) Remove(at->second);
                Settle();
                refused.erase(std::find(refused.begin(), refused.end(), version));
                SaveRefused();
                continue;
            } catch (const RraRefused&) {
                open = false;
                counts.closed |= !Gone(local) || !handheld.Answers(type, at->second);
                if (Gone(local)) Refuse(Version(local));
            }
            SkipLocal(local);
        }
    }

    // The files in Frond Sync that are notes of this, in small letters. Nothing when that isn't sure.
    std::optional<std::set<std::string>> Files() const {
        if (!kind.notes || counts.unfinished) return std::nullopt;
        std::set<std::string> out;
        for (const auto& [id, link] : links) {
            const auto now = paths.find(id);
            const auto path = now == paths.end() ? RraNotePath(link.raw) : now->second;
            if (RraNoteIsFile(path) && handheld.Ids(type).count(id)) out.insert(RraNoteFile(path));
        }
        return out;
    }

   private:
    void Load() {
        std::string error;
        const auto read = [&](const std::string& from, const auto& take) {
            for (const auto& link : profile.PimLinks(from, error)) {
                auto raw = Unpack(Record(link.guestHash));
                take(Linked{from == scope ? link.guestId : FormerId(link.guestHash), link.recordId, link.revision, raw.value_or(RraRecord{}), raw.has_value()});
            }
            Must(error.empty(), error);
        };
        read(scope, [&](Linked link) {
            byRecord[link.record] = link.id;
            links[link.id] = std::move(link);
        });
        read(scope + "/former", [&](Linked link) { former[link.record] = std::move(link); });
        for (const auto& each : profile.PendingPimWrites(scope, error)) {
            auto raw = Unpack(each.guestHash);
            pending[each.recordId] = {0, each.recordId, each.revision, raw.value_or(RraRecord{}), raw.has_value()};
        }
        Must(error.empty(), error);
        refused = Split(profile.DeviceValue(scope, "refused"), ',');
        if (!kind.notes) return;
        for (const auto& line : Split(profile.DeviceValue(scope, "alone"), '\n'))
            alone[uint32_t(std::strtoul(line.c_str(), nullptr, 10))] = line.substr(line.find(' ') + 1);
        for (const auto& version : Split(profile.DeviceValue(scope, "told"), ',')) told.insert(version);
        for (const auto& record : Split(profile.DeviceValue(scope, "theirs"), ',')) theirs.insert(std::strtoll(record.c_str(), nullptr, 10));
        // Those were on the handheld, so they can go there again.
        const auto before = theirs.size();
        for (const auto* from : {&former, &pending})
            for (const auto& [record, was] : *from) theirs.insert(record);
        if (theirs.size() != before) SaveTheirs();
        for (const auto& memo : profile.PimRecords(kind.kind))
            if (const auto file = memo.extras.find(noteFileField); file != memo.extras.end() && !HasNote(memo.id))
                files.insert(std::string(file->second.begin(), file->second.end()));
    }
    void SaveTheirs() {
        std::string text, error;
        for (const auto record : theirs) text += std::to_string(record) + ",";
        Must(profile.SetDeviceValue(scope, "theirs", text, &error), error);
    }
    // A memo that goes to the handheld even when nobody chose to sync memos with it.
    void Theirs(int64_t record) {
        if (kind.notes && theirs.insert(record).second) SaveTheirs();
    }
    // Logs it once for as long as it goes on.
    void Tell(const std::string& about, const std::string& what) {
        still.insert(about);
        if (!told.insert(about).second) return;
        SaveTold();
        Log(what);
    }
    void SaveTold() {
        std::string text, error;
        for (const auto& version : told) text += version + ",";
        Must(profile.SetDeviceValue(scope, "told", text, &error), error);
    }

    // Whether the memo has a note here, had one or is to get one. It then never goes through the Files folder too.
    bool HasNote(int64_t record) const { return byRecord.count(record) || theirs.count(record); }
    // Goes through the Files folder, as on Windows Mobile 5.
    bool IsFile(const PimRecord& local) const {
        return kind.notes && !HasNote(local.id) && (local.extras.count(noteFileField) || local.category == "WM5 Notes");
    }
    // Private memos stay out of this too.
    bool Stays(const PimRecord& local) const { return kind.notes && (local.secret || IsFile(local)); }
    bool Sendable(const PimRecord& local) const {
        std::string why;
        auto raw = Shown(local);
        if (!kind.notes) return true;
        NameRraNote(raw, raw, [](const std::string&) { return false; }, false);
        return WriteRraNote(raw, why).has_value();
    }
    // Notes are kept with what is known about them. Nothing for one that isn't a record, or has no text to show here:
    // that's a recording, a drawing or something this can't read, and it stays on the handheld by itself.
    std::optional<RraRecord> Read(const RraObject& object, std::string& error) {
        RraRecord record;
        if (object.cut && !kind.notes) return error = "It's too large.", std::nullopt;
        if (!kind.notes) return DecodeRraRecord(object.data, record, error) ? std::optional(std::move(record)) : std::nullopt;
        bool unknown = false;
        auto note = ReadRraNote(object, unknown);
        if (!note) return error = "It has no name.", std::nullopt;
        const auto link = links.find(object.id);
        const bool linked = link != links.end() && link->second.readable;
        if (linked && !RraNoteHasText(*note)) KeepRraNoteText(*note, link->second.raw);
        else if (!linked && (NoteOf(*note).empty() || (RraNoteIsFile(RraNotePath(*note)) && !WasLinked(object.id, *note)))) {
            alone[object.id] = RraNotePath(*note);
            aloneNow.push_back(object.id);
            if (!unknown && told.erase(unreadNote + std::to_string(object.id))) SaveTold();
            if (unknown && !RraNoteIsFile(RraNotePath(*note)))
                Tell(unreadNote + std::to_string(object.id), "\"" + RraNotePath(*note) + "\" has something that can't be read. It's only on the handheld.");
            return std::nullopt;
        }
        return note;
    }
    // Whether a note without a link, in the folder that syncs as files, can be one that had a link.
    bool WasLinked(uint32_t id, const RraRecord& note) const {
        if (files.count(RraNoteFile(RraNotePath(note)))) return false;
        for (const auto* from : {&former, &pending})
            for (const auto& [record, was] : *from)
                if (!byRecord.count(record) && (was.id == id || (was.readable && (SamePath(was.raw, note) || NoteOf(was.raw) == NoteOf(note))))) return true;
        return false;
    }
    static bool SamePath(const RraRecord& a, const RraRecord& b) { return RraNoteKey(RraNotePath(a)) == RraNoteKey(RraNotePath(b)); }
    void SaveAlone() {
        const auto& ids = handheld.Ids(type);
        for (auto at = alone.begin(); at != alone.end();) at = incoming.count(at->first) || (handheld.Complete(type) && !ids.count(at->first)) ? alone.erase(at) : std::next(at);
        std::string text, error;
        for (const auto& [id, path] : alone) text += std::to_string(id) + " " + path + "\n";
        if (text != profile.DeviceValue(scope, "alone")) Must(profile.SetDeviceValue(scope, "alone", text, &error), error);
        handheld.Mark(type, aloneNow);
        // Told again if it's still so.
        counts.untyped = 0;
        for (const auto& [id, path] : alone) {
            if (const auto unread = unreadNote + std::to_string(id); told.count(unread)) still.insert(unread);
            else if (RraNoteIsShown(path)) {
                ++counts.untyped;
                Tell(Version(id), "\"" + path + "\" has no typed text, so it's only on the handheld.");
            }
        }
    }

    // Reads what may have something new: changed on the handheld, not linked yet, changed here, or a write that
    // was cut off. What the handheld calls unchanged can only be trusted for a record that is linked.
    void Fetch() {
        const auto& ids = handheld.Ids(type);
        std::vector<uint32_t> wanted;
        std::set<uint32_t> apart;
        for (const auto id : ids) {
            const auto link = links.find(id);
            if (alone.count(id) && !handheld.Changed(type).count(id)) continue;
            if (kind.notes && link != links.end())
                if (const auto local = profile.FindPimRecord(link->second.record); local && !local->deleted && Stays(*local)) {
                    // Only for where it is now.
                    heldRecords.insert(local->id);
                    apart.insert(id);
                    wanted.push_back(id);
                    continue;
                }
            bool read = action != PimAction::synchronize || link == links.end() || handheld.Changed(type).count(id) ||
                        !link->second.readable || pending.count(link->second.record) || Elsewhere(link->second.raw);
            if (!read) {
                const auto local = profile.FindPimRecord(link->second.record);
                read = !local || (Gone(*local) && !RraNoteIsKept(link->second.raw)) || local->revision != link->second.revision;
            }
            if (read) wanted.push_back(id);
        }
        size_t total = 0;
        std::set<uint32_t> left(wanted.begin(), wanted.end());
        handheld.Read(type, wanted, [&](RraObject object) {
            left.erase(object.id);
            std::string error;
            if (apart.count(object.id)) {
                bool unknown = false;
                if (const auto note = ReadRraNote(object, unknown)) paths[object.id] = RraNotePath(*note);
                return;
            }
            auto record = Read(object, error);
            if (!record && error.empty()) return;
            total += kind.notes && record ? EncodeRraRecord(*record).size() : object.data.size();
            if (total > mostBytes) throw std::runtime_error("The handheld has too much to sync at once.");
            if (record) {
                incoming.emplace(object.id, Here(std::move(*record)));
                return;
            }
            // Left as it is on both sides.
            held.insert(object.id);
            Skip("A record from the handheld couldn't be read. " + error);
        });
        // Gone since the list was made: the next sync sees it.
        for (const auto id : left) held.insert(id), counts.unfinished = true;
        for (const auto id : held)
            if (const auto link = links.find(id); link != links.end()) heldRecords.insert(link->second.record);
        // Before a sync that was cut off these were linked, so what's left alone is known by its number.
        for (const auto& [record, was] : former)
            if (was.id && (held.count(was.id) || alone.count(was.id)) && !byRecord.count(record)) heldRecords.insert(record);
        if (kind.notes) SaveAlone();
    }

    void InBatches(const std::vector<uint32_t>& ids, const std::function<void(uint32_t)>& each) {
        for (size_t from = 0; from < ids.size(); from += batch) {
            const std::vector<uint32_t> some(ids.begin() + long(from), ids.begin() + long(std::min(ids.size(), from + batch)));
            Change change(profile);
            for (const auto id : some) each(id);
            change.Commit();
            // Only now is it safe to say so.
            std::vector<uint32_t> stored;
            for (const auto id : some)
                if (links.count(id)) stored.push_back(id);
            handheld.Mark(type, stored);
        }
    }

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

    void Link(uint32_t id, const PimRecord& local, int64_t revision, RraRecord raw) {
        std::string error;
        if (const auto old = byRecord.find(local.id); old != byRecord.end() && old->second != id) Unlink(old->second);
        if (const auto old = links.find(id); old != links.end()) byRecord.erase(old->second.record);
        Must(profile.SavePimLink(scope, {id, local.id, revision, Pack(raw)}, error), error);
        Must(profile.ClearPendingPimWrite(scope, local.id, error), error);
        pending.erase(local.id);
        if (theirs.erase(local.id)) SaveTheirs();
        links[id] = {id, local.id, revision, std::move(raw), true};
        byRecord[local.id] = id;
    }
    void Unlink(uint32_t id) {
        std::string error;
        const auto link = links.find(id);
        if (link == links.end()) return;
        Must(profile.RemovePimLink(scope, id, error), error);
        byRecord.erase(link->second.record);
        links.erase(link);
    }
    void Save(PimRecord& record) {
        std::string error;
        Must(profile.SavePimRecord(record, error), error);
    }
    void Skip(const std::string& why) {
        ++counts.skipped;
        Log(why);
    }
    void Log(const std::string& what) {
        profile.Log(deviceKey, std::string("ActiveSync: Pocket Outlook: ") + kind.folder + ": " + what);
    }

    void SkipLocal(const PimRecord& local) {
        Skip(Called(local) + (Gone(local) ? " can't be deleted on the handheld." : " can't go to the handheld."));
    }
    // The first part of its name that isn't empty, for the log.
    std::string Called(const PimRecord& local) const {
        if (kind.notes && local.secret) return kind.one;
        const auto name = NameOf(local);
        const auto from = name.find_first_not_of('\n');
        if (from == name.npos) return kind.one;
        auto line = name.substr(from, name.find('\n', from) - from);
        // The first line of a memo can be all of it.
        if (size_t end = 60; kind.notes && line.size() > end) {
            while ((uint8_t(line[end]) & 0xc0) == 0x80) --end;
            line = line.substr(0, end) + "...";
        }
        return "\"" + line + "\"";
    }

    // A version of a record the handheld refused. It's tried last from then on, until the record changes.
    static std::string Version(const PimRecord& local) { return std::to_string(local.id) + ":" + std::to_string(local.revision); }
    // The same for one that's only on the handheld.
    static std::string Version(uint32_t id) { return "handheld:" + std::to_string(id); }
    void Refuse(const std::string& version) {
        refused.erase(std::remove(refused.begin(), refused.end(), version), refused.end());
        refused.push_back(version);
        SaveRefused();
    }
    void SaveRefused() {
        std::string text, error;
        for (const auto& version : refused) text += version + ",";
        Must(profile.SetDeviceValue(scope, "refused", text, &error), error);
    }

    // Takes the handheld's record over the profile's. With had, only what changed since then. With waits, some
    // of what was changed in the profile's can't go to the handheld.
    void Take(uint32_t id, PimRecord local, const RraRecord& raw, const RraRecord* had, bool waits = false) {
        const auto category = local.category;
        kind.apply(raw, local, had);
        if (Holds(raw, unseenCategoryId)) local.category = category;
        local.deleted = local.archived = false;
        Save(local);
        auto kept = raw;
        ShowRraCategory(kept, local.category);
        auto edited = Edited(kept, local);
        if (Holds(raw, unseenCategoryId)) Drop(edited, rraCategoriesId);
        // No revision is 0.
        Link(id, local, waits && !Same(kept, edited) ? 0 : local.revision, kept);
        ++counts.fromDevice;
    }
    // Says what's new of a repeat that only the handheld can have.
    void TellRepeat(const RraRecord& raw, const RraRecord* had) {
        if (!kind.keepsRepeat || !kind.keepsRepeat(raw)) return;
        if (!had || !kind.keepsRepeat(*had)) Log(Called(View(raw)) + " repeats in a way that can't be shown here. It keeps that on the handheld.");
        if (kind.kind == PimKind::calendar) counts.changedOccurrences += RraChangedOccurrences(raw, had);
    }

    // The fields that say when it is and how it repeats.
    std::map<std::string, std::string> Times(const PimRecord& view) const {
        std::map<std::string, std::string> out;
        for (const char* field : kind.more)
            if (const auto at = view.fields.find(field); at != view.fields.end() && !at->second.empty()) out.insert(*at);
        return out;
    }
    // The handheld is in another zone than when this was linked, so what it shows has moved. The profile's moves along,
    // unless its times were changed here. Returns whether it did.
    bool Move(Linked& link, PimRecord& local) {
        const auto was = View(link.raw), now = View(Here(link.raw));
        bool moved = false;
        if (action == PimAction::synchronize && !Gone(local) && Times(was) != Times(now) && Times(was) == Times(View(Shown(local)))) {
            const bool changed = local.revision != link.revision;
            kind.apply(Here(link.raw), local, &link.raw);
            Save(local);
            if (!changed) link.revision = local.revision, moved = true;
        }
        link.raw = Here(link.raw);
        return moved;
    }

    // The times and the note as they'd come back from the handheld, so both sides can be compared.
    std::map<std::string, std::string> TimesOf(const PimRecord& local) const { return Times(View(Shown(local))); }
    std::string NoteText(const PimRecord& local) const { return NoteOf(Shown(local)); }

    // What the profile has and the handheld won't take, once raw has everything else of it.
    bool KeepsTimes(const RraRecord& raw, const PimRecord& local) const {
        return kind.keepsRepeat && kind.keepsRepeat(raw) && TimesOf(View(raw)) != TimesOf(local);
    }
    bool KeepsNote(const RraRecord& raw, const PimRecord& local) const {
        if (!(kind.notes ? RraNoteIsKept(raw) : RraKeepsNote(raw))) return false;
        return NoteText(View(raw)) != NoteText(local) || (kind.notes && RraNoteMoves(raw, local));
    }
    // An edit that was made here and stays here, logged once.
    bool Waits(const RraRecord& raw, const PimRecord& local) const { return KeepsTimes(raw, local) || KeepsNote(raw, local); }
    void TellKept(const PimRecord& local) {
        Log(Called(local) + (kind.notes ? " can't change on the handheld, where it has a drawing or more than text."
                                        : " can't change its note on the handheld, which has a drawing or more than text."));
    }
    std::string NoteOf(const RraRecord& raw) const {
        const auto view = View(raw);
        const auto at = view.fields.find(kind.notes ? "text" : "note");
        return at == view.fields.end() ? std::string() : at->second;
    }
    // Puts the times the handheld keeps in the profile's record. Returns whether they were others.
    bool TakeTimes(const RraRecord& raw, PimRecord& local) {
        if (!KeepsTimes(raw, local)) return false;
        const auto view = View(raw);
        for (const char* field : kind.more)
            if (const auto at = view.fields.find(field); at != view.fields.end()) local.fields[field] = at->second;
            else local.fields.erase(field);
        Log(Called(local) + " can't change when it is or how it repeats on the handheld. It has the handheld's times here now.");
        Save(local);
        return true;
    }

    void Known(uint32_t id) {
        auto raw = incoming.at(id);
        auto link = links.at(id);
        auto local = profile.FindPimRecord(link.record);
        if (!local) throw std::runtime_error("Missing mapped profile record");
        // A change that was sent without an answer: when the handheld has it, that is what it was last sent.
        if (const auto sent = pending.find(link.record); sent != pending.end()) {
            if (sent->second.readable && Same(raw, Here(sent->second.raw))) {
                link.revision = sent->second.revision, link.readable = true;
                link.raw = Elsewhere(sent->second.raw) ? sent->second.raw : raw;
            }
            std::string error;
            Must(profile.ClearPendingPimWrite(scope, link.record, error), error);
            pending.erase(sent);
        }
        const bool moved = link.readable && Elsewhere(link.raw) && Move(link, *local);
        if (Holds(link.raw, unseenCategoryId) && RraCategories(raw).empty()) Drop(link.raw, rraCategoriesId), SetUnseen(raw, true);
        if (const auto shown = RraCategories(link.raw); !shown.empty()) ShowRraCategory(raw, shown.front());
        // A deleted memo's note is only still there because it's kept, and any change to it brings the memo back.
        const bool guestChanged = !link.readable || !Same(raw, link.raw) || (kind.notes && Gone(*local) && RraNoteContentsDiffer(raw, link.raw));
        // What was changed here and couldn't go to the handheld.
        const bool waited = link.readable && !Gone(*local) && Waits(link.raw, *local);
        const bool edits = local->revision != link.revision, localChanged = edits || waited;
        if (!Gone(*local) || guestChanged) TellRepeat(raw, link.readable ? &link.raw : nullptr);
        if (action == PimAction::desktopOverwrites) return Link(id, *local, link.revision, raw);
        if (action == PimAction::handheldOverwrites) {
            if (Gone(*local) || guestChanged || !Same(raw, Edited(raw, *local)) || KeepsTimes(raw, *local) || KeepsNote(raw, *local)) return Take(id, *local, raw, nullptr);
            return Link(id, *local, local->revision, raw);
        }
        // Something only the handheld understands may still have changed.
        if (!guestChanged) {
            counts.fromDevice += moved;
            // Now it can. No revision is 0.
            const bool can = waited && ((KeepsNote(link.raw, *local) && !KeepsNote(raw, *local)) || (KeepsTimes(link.raw, *local) && !KeepsTimes(raw, *local)));
            return Link(id, *local, can ? 0 : link.revision, raw);
        }
        if (Gone(*local)) return Take(id, *local, raw, nullptr);
        if (localChanged && (!edits || (kind.notes && (KeepsNote(raw, *local) || !Sendable(*local))))) {
            // It can't go in this one, so with another there it becomes a record of its own.
            const auto apart = [&](const auto& ours, const auto& now, const auto& was) { return ours != now && (!link.readable || (now != was && ours != was)); };
            const auto now = View(raw), was = View(link.raw);
            if (apart(NoteText(*local), NoteText(now), NoteText(was)) || (!kind.more.empty() && apart(TimesOf(*local), TimesOf(now), TimesOf(was)))) {
                PimRecord copy = *local;
                Copy(copy);
                --counts.fromDevice;
            } else if (edits && KeepsNote(raw, *local)) TellKept(*local);
            return Take(id, *local, raw, link.readable ? &link.raw : nullptr, true);
        }
        if (!localChanged) return Take(id, *local, raw, link.readable ? &link.raw : nullptr);
        // Another text with the drawing there and another here can't become the same.
        auto edited = Edited(raw, *local);
        if (Holds(raw, unseenCategoryId)) Drop(edited, rraCategoriesId);
        const bool same = Same(raw, edited) && (NoteOf(raw) == NoteOf(link.raw) || !KeepsNote(raw, *local));
        PimRecord copy = *local;
        if (TakeTimes(edited, *local) && same) ++counts.fromDevice;
        if (same) return Link(id, *local, local->revision, raw);
        // Both changed: the handheld's version becomes a record of its own, and the profile's goes back to the
        // handheld, so each side ends with both.
        kind.apply(raw, copy, nullptr);
        if (Holds(raw, unseenCategoryId)) copy.category = local->category;
        Copy(copy);
        Link(id, *local, link.revision, raw);
    }
    // Saves it as a new record, for a conflict.
    void Copy(PimRecord& copy) {
        copy.id = copy.revision = 0;
        if (kind.notes) DetachPwiMemo(copy);  // the file stays with the first
        Save(copy);
        Theirs(copy.id);
        ++counts.conflicts;
    }

    RraRecord Edited(RraRecord raw, const PimRecord& local) const {
        kind.edit(raw, local);
        return raw;
    }

    // How many of the handheld's records without a link share each name, to tell which can be found by it.
    void Recount(const std::vector<uint32_t>& ids) {
        for (const auto id : ids) ++names[NameOf(View(incoming.at(id)))];
        if (ids.empty()) return;
        for (const auto& local : profile.PimRecords(kind.kind))
            if (!local.archived && !Stays(local)) localNames[NameOf(local)].push_back(local.id);
        if (kind.more.empty()) return;
        for (const auto id : ids) ++basics[Basics(incoming.at(id))];
        for (const auto& local : profile.PimRecords(kind.kind))
            if (!local.archived && !byRecord.count(local.id)) localBasics[Basics(Shown(local))].push_back(local.id);
    }
    // What other handhelds and AirSync have of a record too.
    std::string Basics(const RraRecord& raw) const { return PimItemHash(Uncategorized(View(raw))); }

    // Links a note to the memo it had before, and goes on from what they were then.
    void Adopt(uint32_t id, int64_t record) {
        const auto local = profile.FindPimRecord(record);
        if (!local) return;
        const auto raw = incoming.at(id);
        const auto had = former.find(record), sent = pending.find(record);
        const auto was = sent != pending.end() && (had == former.end() || (sent->second.readable && Same(raw, sent->second.raw))) ? sent->second : had->second;
        // Without proof that it's the same note, a deleted memo comes back and nothing is deleted there.
        if (Gone(*local) && (!was.revision || had == former.end()) && action != PimAction::desktopOverwrites) return Take(id, *local, raw, nullptr);
        Link(id, *local, was.revision, was.readable ? was.raw : raw);
        if (Gone(*local) || !local->secret) return Known(id);
        paths[id] = RraNotePath(raw);
        if (was.readable && !Same(raw, was.raw)) Log(leftAlone);
    }
    // The ones where a second memo would do harm: private ones, and notes in the folder that syncs as files. After a sync
    // that was cut off they're known by their number.
    void SameNumber(uint32_t id) {
        for (const auto& [record, was] : former) {
            if (was.id != id || byRecord.count(record)) continue;
            const auto local = profile.FindPimRecord(record);
            if (local && (local->secret || (was.readable && RraNoteIsFile(RraNotePath(incoming.at(id)))))) return Adopt(id, record);
        }
    }
    // The same for what has another number now and isn't exactly the same any more.
    void Again(uint32_t id, bool exact) {
        if (links.count(id) || held.count(id)) return;
        const auto& raw = incoming.at(id);
        for (const auto* from : {&former, &pending})
            for (const auto& [record, was] : *from) {
                if (!was.readable || byRecord.count(record)) continue;
                const auto local = profile.FindPimRecord(record);
                if (!local) continue;
                const auto before = View(was.raw), now = View(raw);
                const bool text = NoteOf(was.raw) == NoteOf(raw), alike = NameOf(before) == NameOf(now) || Alike(before, now);
                if (local->secret ? (exact ? text || SamePath(was.raw, raw) : alike) : exact && text && RraNoteIsFile(RraNotePath(raw))) return Adopt(id, record);
            }
    }

    // Links a record of the handheld to one the profile has too, exactly the same.
    void Match(uint32_t id) {
        auto raw = incoming.at(id);
        const auto hash = Hash(raw), plain = Plain(View(raw));
        if (plain.empty()) {
            held.insert(id);
            return Skip("A record from the handheld has nothing that can be shown here.");
        }
        // Sent before, without an answer. Then what the profile had when it was last on the handheld. The profile's
        // record can have changed or gone since, and that stands. Only a write without an answer is no proof that
        // this one came from here, so it never deletes one that wasn't linked before.
        const auto all = RraCategories(raw);
        std::optional<PimRecord> gone;
        for (const auto* from : {&pending, &former})
            for (const auto& [record, was] : *from) {
                if (!was.readable || byRecord.count(record) || Hash(Here(was.raw)) != hash) continue;
                const auto local = profile.FindPimRecord(record);
                if (!local) continue;
                if (kind.notes && local->secret) return Adopt(id, record);
                const auto linked = former.find(record);
                if (from == &pending && Gone(*local) && action == PimAction::synchronize && (linked == former.end() || linked->second.id != id)) {
                    gone = local;
                    continue;
                }
                if (const auto shown = RraCategories(was.raw); !shown.empty()) ShowRraCategory(raw, shown.front());
                const bool moved = Elsewhere(was.raw);
                if (Holds(was.raw, unseenCategoryId) && all.empty()) SetUnseen(raw, true);
                Link(id, *local, was.revision, moved ? was.raw : raw);
                if (moved || action != PimAction::synchronize) Known(id);
                return;
            }
        for (auto [at, end] = localPlain.equal_range(plain); at != end; ++at) {
            if (byRecord.count(at->second)) continue;
            const auto local = profile.FindPimRecord(at->second);
            if (!local || (all.empty() ? !local->category.empty() : std::find(all.begin(), all.end(), local->category) == all.end())) continue;
            ShowRraCategory(raw, local->category);
            TellRepeat(raw, nullptr);
            return Link(id, *local, local->revision, raw);
        }
        if (gone) TellRepeat(raw, nullptr), Take(id, *gone, raw, nullptr);
    }

    // One that is left after that: changed on the handheld since, or new.
    void Unknown(uint32_t id) {
        const auto raw = incoming.at(id);
        if (kind.notes && IsPrivateFile(raw)) {
            held.insert(id);
            return Tell(Version(id), leftAlone);
        }
        if (action == PimAction::desktopOverwrites) {
            if (kind.notes && RraNoteIsFile(RraNotePath(raw))) return;
            if (kind.notes && RraNoteIsKept(raw)) Log(Called(View(raw)) + " stays on the handheld, as it has a drawing or more than text.");
            else extra.push_back(id);
            return;
        }
        TellRepeat(raw, nullptr);
        bool copy = false;
        if (const auto found = Renamed(raw)) {
            auto local = *profile.FindPimRecord(*found);
            if (action == PimAction::handheldOverwrites) return Take(id, local, raw, nullptr);
            // Which of the two is newer can't be told, so one only goes over the other when nothing is lost by it.
            auto shown = raw;
            ShowRraCategory(shown, local.category);
            const auto ours = Shown(Uncategorized(local)), theirs = Shown(Uncategorized(View(raw)));
            const auto all = RraCategories(shown);
            const bool among = !all.empty() && all.front() == local.category;
            if (Covers(theirs, ours) && (among || local.category.empty())) return Take(id, local, raw, &ours);
            // No revision is 0, so the profile's goes to the handheld.
            if (Covers(ours, theirs) && (among || all.empty())) return Link(id, local, 0, shown);
            copy = true;
        }
        PimRecord made;
        made.kind = kind.kind;
        Take(id, made, raw, nullptr);
        if (copy) ++counts.conflicts, --counts.fromDevice;
    }

    // Whether it has the text of a private memo that goes through the Files folder, so it was moved out of there.
    bool IsPrivateFile(const RraRecord& raw) const {
        const auto text = NoteOf(raw);
        for (const auto& local : profile.PimRecords(kind.kind)) {
            const auto was = local.extras.find(noteTextField);
            if (local.secret && IsFile(local) && (NoteText(local) == text || (was != local.extras.end() && std::string(was->second.begin(), was->second.end()) == text))) return true;
        }
        return false;
    }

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

    // The profile's record this one was linked or sent as before one of them changed. Only one the profile left
    // alone since, when no other can be meant and most of it is the same. Anything less stays a separate record.
    std::optional<int64_t> Renamed(const RraRecord& raw) {
        // The same but for what came from elsewhere without the fields only replication has.
        if (const auto found = localBasics.find(Basics(raw)); found != localBasics.end() && found->second.size() == 1 && basics[found->first] == 1)
            if (const auto local = profile.FindPimRecord(found->second.front()); local && !Gone(*local) && !byRecord.count(local->id))
                return local->id;
        const auto view = View(raw);
        const auto name = NameOf(view);
        if (name.empty() || names[name] != 1 || localNames[name].size() != 1) return std::nullopt;
        const auto record = localNames[name].front();
        const auto local = profile.FindPimRecord(record);
        if (!local || Gone(*local) || byRecord.count(record)) return std::nullopt;
        for (const auto* from : {&pending, &former}) {
            const auto was = from->find(record);
            if (was != from->end() && was->second.readable && was->second.revision == local->revision && Alike(*local, view))
                return record;
        }
        return std::nullopt;
    }

    // Linked records the handheld no longer lists. That only counts with a whole list, and once it has been asked
    // for each of them and had none.
    void Missing() {
        std::vector<uint32_t> gone;
        for (const auto& [id, link] : links) {
            if (handheld.Ids(type).count(id)) continue;
            gone.push_back(id);
            if (!kind.notes) continue;
            if (const auto local = profile.FindPimRecord(link.record); local && !local->deleted && Stays(*local)) heldRecords.insert(local->id);
        }
        const bool whole = handheld.Complete(type);
        if (!whole) {
            counts.unfinished = true;
            // The handheld can have these without having said so.
            for (const auto* from : {&former, &pending})
                for (const auto& [record, was] : *from)
                    if (!byRecord.count(record)) heldRecords.insert(record);
        }
        if (whole && !gone.empty()) {
            std::set<uint32_t> there;
            handheld.Read(type, gone, [&](const RraObject& object) { there.insert(object.id); });
            if (!there.empty()) counts.unfinished = true;
            for (size_t from = 0; from < gone.size(); from += batch) {
                Change change(profile);
                for (size_t i = from; i < std::min(gone.size(), from + batch); ++i) {
                    if (kind.notes && heldRecords.count(links.at(gone[i]).record)) continue;
                    if (!deletes) counts.unfinished = true;
                    if (!deletes || there.count(gone[i])) heldRecords.insert(links.at(gone[i]).record);
                    else Deleted(gone[i]);
                }
                change.Commit();
            }
        } else for (const auto id : gone) heldRecords.insert(links.at(id).record);
        if (action != PimAction::handheldOverwrites) return;
        // Only in the profile, so it goes, unless it can be one the handheld has. One that can't be read would only
        // keep this from ever being done, so then they all stay.
        if (counts.unfinished || !held.empty()) return;
        if (!deletes) {
            counts.deletesWait = true;
            return;
        }
        Change change(profile);
        std::string error;
        for (const auto& local : profile.PimRecords(kind.kind)) {
            if (local.archived || byRecord.count(local.id) || Stays(local) || !Sendable(local)) continue;
            Must(profile.DeletePimRecord(local.id, local.revision, error), error);
            Must(profile.ClearPendingPimWrite(scope, local.id, error), error);
            ++counts.deleted;
        }
        change.Commit();
    }

    void Deleted(uint32_t id) {
        const auto link = links.at(id);
        const auto local = profile.FindPimRecord(link.record);
        if (!local) throw std::runtime_error("Missing mapped profile record");
        std::string error;
        Must(profile.ClearPendingPimWrite(scope, link.record, error), error);
        pending.erase(link.record);
        Unlink(id);
        // Changed here since: it goes back as a new one.
        if (Gone(*local)) return;
        if (action == PimAction::desktopOverwrites || (action == PimAction::synchronize && (local->revision != link.revision || (link.readable && Waits(link.raw, *local)))))
            return Theirs(local->id);
        Must(profile.DeletePimRecord(local->id, local->revision, error), error);
        ++counts.deleted;
    }

    // Deletes a linked record on the handheld.
    void Remove(uint32_t id) {
        handheld.Delete(type, id);
        Change change(profile);
        Unlink(id);
        change.Commit();
        ++counts.deleted;
    }

    // Deletes one that's only on the handheld. Returns false when it refuses that.
    bool RemoveExtra(uint32_t id) {
        try {
            handheld.Delete(type, id);
        } catch (const RraRefused& failure) {
            counts.closed |= !handheld.Answers(type, id);
            Refuse(Version(id));
            Log(failure.what());
            return false;
        }
        incoming.erase(id);
        ++counts.deleted;
        return true;
    }
    void SkipExtra() { Skip("A record can't be deleted on the handheld."); }
    bool Refused(const std::string& version) const { return std::find(refused.begin(), refused.end(), version) != refused.end(); }

    void Send() {
        if (action == PimAction::handheldOverwrites) return;
        for (const auto id : extra) {
            if (handheld.Fresh(type).count(id)) {
                counts.unfinished = true;
                continue;
            }
            const auto version = Version(id);
            if (!deletes) {
                counts.deletesWait = true;
                if (Refused(version)) waits.insert(version);
            } else if (Refused(version)) againExtra[version] = id;
            else if (!RemoveExtra(id)) SkipExtra();
        }
        // Deletes first, then changes and then new ones, as a full handheld ends the sync at the first it refuses.
        auto all = profile.PimRecords(kind.kind, true);
        const auto turn = [&](const PimRecord& local) { return Gone(local) ? 0 : byRecord.count(local.id) ? 1 : 2; };
        std::stable_sort(all.begin(), all.end(), [&](const auto& a, const auto& b) { return turn(a) < turn(b); });
        const bool chosen = !kind.notes || sendMemos.value_or(profile.PimActionChosen(deviceKey, kind.kind));
        for (auto& local : all) {
            // New ones with that category get no file either then.
            if (sendMemos == false && !Gone(local) && !local.secret && IsFile(local) && !local.extras.count(noteFileField)) ++counts.heldBack;
            if (kind.notes && local.secret && !Gone(local) && !byRecord.count(local.id) && (chosen || sendMemos)) {
                ++counts.heldBack;
                Tell("private", "Private memos stay in the profile.");
            }
            if (!local.deleted && Stays(local)) continue;
            const bool before = Refused(Version(local));
            if (heldRecords.count(local.id)) {
                if (before) waits.insert(Version(local));
                continue;
            }
            const auto at = byRecord.find(local.id);
            if (at == byRecord.end()) {
                if (Gone(local)) continue;
                if (!chosen && !theirs.count(local.id) && sendMemos) ++counts.heldBack;
                else if (before) again[Version(local)] = local.id;
                else if (chosen || theirs.count(local.id)) Put(local, 0, Here({}));
                else Tell("memos", "The profile's own memos stay here until syncing memos is chosen for this handheld.");
                continue;
            }
            const auto id = at->second;
            const auto link = links.at(id);
            // Changed or deleted on the handheld while this went on: that has to be read first.
            if (handheld.Fresh(type).count(id) || !handheld.Ids(type).count(id)) {
                counts.unfinished = true;
                continue;
            }
            if (kind.notes && Gone(local) && RraNoteIsKept(link.raw)) {
                if (local.revision == link.revision) continue;
                Log(Called(local) + " stays on the handheld, as it has a drawing or more than text.");
                Change change(profile);
                Link(id, local, local.revision, link.raw);
                change.Commit();
                continue;
            }
            if (Gone(local) && !deletes) {
                counts.deletesWait = true;
                if (before) waits.insert(Version(local));
            } else if (before) again[Version(local)] = local.id;
            else if (Gone(local)) {
                try {
                    Remove(id);
                } catch (const RraRefused& failure) {
                    counts.closed |= !handheld.Answers(type, id);
                    Refuse(Version(local));
                    SkipLocal(local);
                    Log(failure.what());
                }
            } else if (local.revision != link.revision || action == PimAction::desktopOverwrites) Put(local, id, link.raw);
        }
        Settle();
    }

    void Settle() {
        // The handheld can store a record a little differently from what it was sent. Without this that would look
        // like a change made there. One that was changed there in the meantime stays for the next sync.
        std::vector<std::pair<uint32_t, RraRecord>> kept;
        handheld.Read(type, written, [&](RraObject object) {
            std::string error;
            auto raw = Read(object, error);
            if (raw && !handheld.Fresh(type).count(object.id)) kept.emplace_back(object.id, Here(std::move(*raw)));
        });
        // Asking once more gives the handheld time to say that someone changed one just now.
        std::vector<uint32_t> odd;
        for (const auto& [id, raw] : kept)
            if (!Same(raw, links.at(id).raw)) odd.push_back(id);
        handheld.Read(type, odd, [](const RraObject&) {});
        Change change(profile);
        for (auto& [id, raw] : kept) {
            if (handheld.Fresh(type).count(id)) continue;
            const auto link = links.at(id);
            if (const auto shown = RraCategories(link.raw); !shown.empty()) {
                ShowRraCategory(raw, shown.front());
                SetUnseen(raw, RraCategories(raw).empty());
            }
            Link(id, *profile.FindPimRecord(link.record), link.revision, std::move(raw));
        }
        change.Commit();
        written.clear();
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

    // Adds a record to the handheld (id 0), or changes the one it was last seen with.
    void Put(PimRecord& local, uint32_t id, const RraRecord& had) {
        std::string error;
        auto raw = Edited(had, local);
        const bool sends = !id || EncodeRraRecord(raw) != EncodeRraRecord(had);
        Bytes bytes;
        if (!kind.notes) {
            bytes = EncodeRraRecord(Sent(raw, had));
            if (raw.values.empty() || !RraClient::Fits(bytes.size())) return SkipLocal(local);
        } else if (sends) {
            // The whole note goes over the one there, so that has to be the one that's known.
            bool known = !id;
            if (id) handheld.Read(type, {id}, [&](const RraObject& object) {
                std::string unread;
                const auto now = Read(object, unread);
                known = now && Same(*now, had) && !RraNoteContentsDiffer(*now, had);
            });
            if (!known || handheld.Fresh(type).count(id)) {
                counts.unfinished = true;
                return;
            }
            // The handheld refuses a name another note has.
            std::set<std::string> taken;
            for (const auto& [other, path] : alone) taken.insert(RraNoteKey(path));
            for (const auto& [other, theirs] : incoming)
                if (!links.count(other)) taken.insert(RraNoteKey(RraNotePath(theirs)));
            for (const auto& [other, link] : links)
                if (other != id) taken.insert(RraNoteKey(RraNotePath(link.raw)));
            NameRraNote(raw, had, [&](const std::string& path) { return taken.count(path) != 0; }, Refused(Version(local)));
            std::string why;
            const auto whole = WriteRraNote(raw, why);
            if (!whole) {
                // A new one just stays here. With a note there already, the two differ.
                ++(id ? counts.skipped : counts.heldBack);
                return Tell(Version(local), Called(local) + " " + why + (id ? ". It stays as it is there." : ". It stays in the profile."));
            }
            bytes = *whole;
        }
        auto made = id;
        if (sends) {
            Must(profile.SetPendingPimWrite(scope, {local.id, local.revision, Pack(raw)}, error), error);
            try {
                made = handheld.Write(type, id, bytes);
            } catch (const RraRefused&) {
                // A change to a record that has just been deleted there is refused too, and says nothing about it.
                if (!id || handheld.Has(type, id)) Refuse(Version(local));
                Must(profile.ClearPendingPimWrite(scope, local.id, error), error);
                throw;
            }
            // Until it's read back.
            SetUnseen(raw, !RraCategories(raw).empty());
            written.push_back(made);
            ++counts.toDevice;
        }
        if (KeepsTimes(raw, local)) Log(Called(local) + " can't change when it is or how it repeats on the handheld.");
        if (KeepsNote(raw, local)) TellKept(local);
        Change change(profile);
        // With the first of several categories taken away, the next one shows here too.
        if (const auto shown = View(raw); !kind.notes && shown.category != local.category) {
            local.category = shown.category;
            Save(local);
        }
        Link(made, local, local.revision, raw);
        change.Commit();
    }

    static constexpr char unreadNote[] = "unread:";
    static constexpr char leftAlone[] = "A note stays as it is on the handheld, as its memo is private here.";
    RraClient& handheld;
    SyncProfile& profile;
    const std::string deviceKey;
    const Kind& kind;
    const std::string scope;
    const uint32_t type;
    const PimAction action;
    PocketOutlookCounts& counts;
    const bool deletes;
    const std::optional<RraValue> zone;
    const std::optional<bool> sendMemos;
    std::map<uint32_t, Linked> links;  // by the handheld's id
    std::map<int64_t, uint32_t> byRecord;
    std::map<int64_t, Linked> former, pending;  // by record
    std::map<uint32_t, RraRecord> incoming;
    std::set<uint32_t> held;          // left alone this time
    std::set<int64_t> heldRecords;    // the profile's side of those
    std::vector<uint32_t> written;    // to the handheld in this sync
    std::vector<uint32_t> extra;      // only on the handheld, with desktop overwrites
    std::map<std::string, int> names, basics;
    std::map<std::string, std::vector<int64_t>> localNames, localBasics;
    std::multimap<std::string, int64_t> localPlain;
    std::vector<std::string> refused;       // versions, the last one refused at the end
    std::map<std::string, int64_t> again;   // of those, the ones to try again and their records
    std::map<std::string, uint32_t> againExtra;  // the same for the ones only on the handheld
    std::set<std::string> waits;            // and the ones for a later sync
    // Only for notes: the ones that are left on the handheld and their paths, those of them read just now, what has been
    // logged once and is still so, and the memos that go to the handheld when nobody chose to sync memos with it.
    std::map<uint32_t, std::string> alone;
    std::vector<uint32_t> aloneNow;
    std::set<std::string> told, still;
    std::set<int64_t> theirs;
    std::set<std::string> files;            // of the memos that go through the Files folder
    std::map<uint32_t, std::string> paths;  // where the notes of private memos are now
};

}  // namespace

std::vector<PimKind> PocketOutlookKinds(const std::vector<PimKind>& kinds) {
    std::vector<PimKind> out;
    for (const auto& each : kindList)
        if (std::find(kinds.begin(), kinds.end(), each.kind) != kinds.end()) out.push_back(each.kind);
    return out;
}

const char* PocketOutlookName(PimKind kind) {
    for (const auto& each : kindList)
        if (each.kind == kind) return each.folder;
    return "";
}

bool PocketOutlookStartAgain(SyncProfile& profile, const std::string& deviceKey, const std::vector<PimKind>& kinds, std::string& error,
                             bool sameHandheld) {
    if (!profile.BeginPimChange(error)) return false;
    for (const auto& kind : kindList) {
        if (std::find(kinds.begin(), kinds.end(), kind.kind) == kinds.end()) continue;
        const auto scope = Scope(deviceKey, kind);
        const auto links = profile.PimLinks(scope, error);
        const auto former = profile.PimLinks(scope + "/former", error);
        bool ok = error.empty();
        // The numbers mean nothing on another handheld.
        for (auto link : former) {
            if (sameHandheld || !FormerId(link.guestHash)) continue;
            link.guestHash = Record(link.guestHash);
            ok = ok && profile.SavePimLink(scope + "/former", link, error);
        }
        for (const auto& link : links)
            ok = ok && profile.SavePimLink(scope + "/former", {uint32_t(link.recordId), link.recordId, link.revision,
                                                               (sameHandheld ? std::to_string(link.guestId) + ":" : "") + link.guestHash}, error) &&
                 profile.RemovePimLink(scope, link.guestId, error);
        // Another handheld, or an emptied one, can take what this one refused.
        for (const char* value : {"refused", "alone"})
            ok = ok && (sameHandheld || profile.SetDeviceValue(scope, value, "", &error));
        if (!ok) return profile.RollBackPimChange(), false;
    }
    return profile.CommitPimChange(error);
}

static std::optional<uint32_t> TypeOf(const RraClient& handheld, const Kind& kind) {
    for (const auto& each : handheld.KnownTypes())
        if (each.name == kind.type) return each.id;
    return std::nullopt;
}

void PocketOutlookSubscribe(RraClient& handheld, const std::vector<PimKind>& kinds) {
    handheld.Types();
    std::set<uint32_t> types;
    for (const auto& kind : kindList)
        if (std::find(kinds.begin(), kinds.end(), kind.kind) != kinds.end())
            if (const auto type = TypeOf(handheld, kind)) types.insert(*type);
    handheld.Subscribe(types);
}

void PocketOutlookOffered(RraClient& handheld, PimKind wanted) {
    for (const auto& kind : kindList) {
        if (kind.kind != wanted) continue;
        const auto type = TypeOf(handheld, kind);
        if (!type && kind.notes) return;  // a Smartphone has no Notes
        if (!type) throw std::runtime_error(std::string("The handheld doesn't sync ") + kind.plural + ".");
        handheld.Listed(*type);
    }
}

PocketOutlookCounts SyncPocketOutlookRecords(RraClient& handheld, SyncProfile& profile, const std::string& deviceKey, PimKind wanted,
                                             bool deletes, const std::string& zone, std::optional<bool> sendMemos) {
    PocketOutlookCounts counts;
    const auto kind = std::find_if(std::begin(kindList), std::end(kindList), [&](const Kind& each) { return each.kind == wanted; });
    if (kind == std::end(kindList)) return counts;
    const auto rules = kind->zoned ? RraZone(zone) : std::nullopt;
    if (kind->zoned && !rules) throw std::runtime_error("Couldn't read the handheld's time zone.");
    if (handheld.KnownTypes().empty()) PocketOutlookSubscribe(handheld, {wanted});
    PocketOutlookOffered(handheld, wanted);
    const auto type = TypeOf(handheld, *kind);
    if (!type) return counts;
    KindSync sync(handheld, profile, deviceKey, *kind, *type, counts, deletes, rules, sendMemos);
    sync.Run();
    sync.Retry();
    counts.files = sync.Files();
    return counts;
}

PocketOutlookNotes ReadPocketOutlookNotes(SyncProfile& profile, const std::string& deviceKey) {
    PocketOutlookNotes out;
    std::string error;
    const auto kind = std::find_if(std::begin(kindList), std::end(kindList), [](const Kind& each) { return each.notes; });
    const auto scope = Scope(deviceKey, *kind);
    for (const auto& from : {scope, scope + "/former"})
        for (const auto& link : profile.PimLinks(from, error)) {
            out.memos.insert(link.recordId);
            const auto raw = Unpack(Record(link.guestHash));
            if (raw && RraNoteIsFile(RraNotePath(*raw))) out.files.insert(RraNoteFile(RraNotePath(*raw)));
        }
    for (const auto& sent : profile.PendingPimWrites(scope, error)) out.memos.insert(sent.recordId);
    Must(error.empty(), error);
    for (const auto& record : Split(profile.DeviceValue(scope, "theirs"), ',')) out.memos.insert(std::strtoll(record.c_str(), nullptr, 10));
    return out;
}

}  // namespace frondSync
