#include "PocketOutlookSync.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

#include "PocketOutlookRecord.h"

namespace frondSync {
namespace {

struct Kind {
    PimKind kind;
    const char* type;    // the handheld's name for it
    const char* folder;  // in the profile's scope
    const char* plural;
    void (*apply)(const RraRecord& in, PimRecord& record, const RraRecord* had);
    void (*edit)(RraRecord& record, const PimRecord& from);
};
constexpr Kind kindList[]{{PimKind::contacts, "Contact", "Contacts", "contacts", ApplyRraContact, EditRraContact}};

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

class KindSync {
   public:
    KindSync(RraClient& handheld, SyncProfile& profile, const std::string& deviceKey, const Kind& kind, uint32_t type,
             PocketOutlookCounts& counts)
        : handheld(handheld), profile(profile), deviceKey(deviceKey), kind(kind), scope(Scope(deviceKey, kind)), type(type),
          action(profile.GetPimAction(deviceKey, kind.kind)), counts(counts) {}

    void Run() {
        Load();
        Fetch();
        // The linked ones first, so what is left on each side can be matched.
        std::vector<uint32_t> known, others;
        for (const auto& [id, raw] : incoming) (links.count(id) ? known : others).push_back(id);
        InBatches(known, [&](uint32_t id) { Known(id); });
        if (!others.empty())
            for (const auto& local : profile.PimRecords(kind.kind))
                if (!local.archived && !byRecord.count(local.id)) localPlain.emplace(Plain(View(Shown(local))), local.id);
        InBatches(others, [&](uint32_t id) { Match(id); });
        others.erase(std::remove_if(others.begin(), others.end(), [&](uint32_t id) { return links.count(id) || held.count(id); }), others.end());
        Recount(others);
        InBatches(others, [&](uint32_t id) { Unknown(id); });
        Missing();
        Send();
        // Every record of the handheld has its place now.
        if (!counts.unfinished) {
            std::string error;
            Change change(profile);
            for (const auto& [record, link] : former) Must(profile.RemovePimLink(scope + "/former", uint32_t(record), error), error);
            Must(profile.FinishPimAction(deviceKey, kind.kind, action, error), error);
            change.Commit();
        }
    }

   private:
    void Load() {
        std::string error;
        const auto read = [&](const std::string& from, const auto& take) {
            for (const auto& link : profile.PimLinks(from, error)) {
                auto raw = Unpack(link.guestHash);
                take(Linked{link.guestId, link.recordId, link.revision, raw.value_or(RraRecord{}), raw.has_value()});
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
        refused = profile.DeviceValue(scope, "refused");
    }

    // Reads what may have something new: changed on the handheld, not linked yet, changed here, or a write that
    // was cut off. What the handheld calls unchanged can only be trusted for a record that is linked.
    void Fetch() {
        const auto& ids = handheld.Ids(type);
        std::vector<uint32_t> wanted;
        for (const auto id : ids) {
            const auto link = links.find(id);
            bool read = action != PimAction::synchronize || link == links.end() || handheld.Changed(type).count(id) ||
                        !link->second.readable || pending.count(link->second.record);
            if (!read) {
                const auto local = profile.FindPimRecord(link->second.record);
                read = !local || local->deleted || local->archived || local->revision != link->second.revision;
            }
            if (read) wanted.push_back(id);
        }
        size_t total = 0;
        std::set<uint32_t> left(wanted.begin(), wanted.end());
        handheld.Read(type, wanted, [&](RraObject object) {
            total += object.data.size();
            if (total > mostBytes) throw std::runtime_error("The handheld has too much to sync at once.");
            left.erase(object.id);
            RraRecord record;
            std::string error;
            if (DecodeRraRecord(object.data, record, error)) {
                incoming.emplace(object.id, std::move(record));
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
        return PimItemHash(view);
    }
    // The same without categories, for finding a record in the profile that was never linked.
    static std::string Plain(PimRecord view) {
        view.category.clear();
        return PimItemHash(view);
    }
    bool Same(const RraRecord& a, const RraRecord& b) const { return Hash(a) == Hash(b); }
    // The record as the handheld would show it.
    RraRecord Shown(const PimRecord& local) const {
        RraRecord out;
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
        profile.Log(deviceKey, std::string("ActiveSync: Pocket Outlook: ") + kind.folder + ": " + why);
    }

    // Takes the handheld's record over the profile's. With had, only what changed since then.
    void Take(uint32_t id, PimRecord local, const RraRecord& raw, const RraRecord* had) {
        kind.apply(raw, local, had);
        local.deleted = local.archived = false;
        Save(local);
        auto kept = raw;
        ShowRraCategory(kept, local.category);
        Link(id, local, local.revision, kept);
        ++counts.fromDevice;
    }

    void Known(uint32_t id) {
        auto raw = incoming.at(id);
        auto link = links.at(id);
        const auto local = profile.FindPimRecord(link.record);
        if (!local) throw std::runtime_error("Missing mapped profile record");
        // A change that was sent without an answer: when the handheld has it, that is what it was last sent.
        if (const auto sent = pending.find(link.record); sent != pending.end()) {
            if (sent->second.readable && Same(raw, sent->second.raw)) link.revision = sent->second.revision, link.raw = raw, link.readable = true;
            std::string error;
            Must(profile.ClearPendingPimWrite(scope, link.record, error), error);
            pending.erase(sent);
        }
        if (const auto shown = RraCategories(link.raw); !shown.empty()) ShowRraCategory(raw, shown.front());
        const bool guestChanged = !link.readable || !Same(raw, link.raw);
        const bool localChanged = local->revision != link.revision;
        if (action == PimAction::desktopOverwrites) return Link(id, *local, link.revision, raw);
        if (action == PimAction::handheldOverwrites) {
            if (Gone(*local) || guestChanged || !Same(raw, Edited(raw, *local))) return Take(id, *local, raw, nullptr);
            return Link(id, *local, local->revision, raw);
        }
        // Something only the handheld understands may still have changed.
        if (!guestChanged) return Link(id, *local, link.revision, raw);
        if (Gone(*local)) return Take(id, *local, raw, nullptr);
        if (!localChanged) return Take(id, *local, raw, link.readable ? &link.raw : nullptr);
        if (Same(raw, Edited(raw, *local))) return Link(id, *local, local->revision, raw);
        // Both changed: the handheld's version becomes a record of its own, and the profile's goes back to the
        // handheld, so each side ends with both.
        PimRecord copy = *local;
        kind.apply(raw, copy, nullptr);
        copy.id = copy.revision = 0;
        Save(copy);
        ++counts.conflicts;
        Link(id, *local, link.revision, raw);
    }

    RraRecord Edited(RraRecord raw, const PimRecord& local) const {
        kind.edit(raw, local);
        return raw;
    }

    // How many of the handheld's records without a link share each name, to tell which can be found by it.
    void Recount(const std::vector<uint32_t>& ids) {
        for (const auto id : ids) ++names[PimItemName(View(incoming.at(id)))];
        if (ids.empty()) return;
        for (const auto& local : profile.PimRecords(kind.kind))
            if (!local.archived) localNames[PimItemName(local)].push_back(local.id);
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
        // record can have changed or gone since, and that stands.
        for (const auto* from : {&pending, &former})
            for (const auto& [record, was] : *from) {
                if (!was.readable || byRecord.count(record) || Hash(was.raw) != hash) continue;
                const auto local = profile.FindPimRecord(record);
                if (!local) continue;
                if (const auto shown = RraCategories(was.raw); !shown.empty()) ShowRraCategory(raw, shown.front());
                Link(id, *local, was.revision, raw);
                if (action != PimAction::synchronize) Known(id);
                return;
            }
        const auto all = RraCategories(raw);
        for (auto [at, end] = localPlain.equal_range(plain); at != end; ++at) {
            if (byRecord.count(at->second)) continue;
            const auto local = profile.FindPimRecord(at->second);
            if (!local || (all.empty() ? !local->category.empty() : std::find(all.begin(), all.end(), local->category) == all.end())) continue;
            ShowRraCategory(raw, local->category);
            return Link(id, *local, local->revision, raw);
        }
    }

    // One that is left after that: changed on the handheld since, or new.
    void Unknown(uint32_t id) {
        const auto raw = incoming.at(id);
        if (action == PimAction::desktopOverwrites) {
            extra.push_back(id);
            return;
        }
        if (const auto was = Renamed(raw)) {
            auto local = *profile.FindPimRecord(was->record);
            // An older copy of the handheld's can lack the note, which then goes back to it.
            const auto note = local.fields.find("note") == local.fields.end() ? std::string() : local.fields["note"];
            Take(id, local, raw, &was->raw);
            local = *profile.FindPimRecord(was->record);
            if (!note.empty() && !local.fields.count("note")) {
                local.fields["note"] = note;
                Save(local);
            }
            return;
        }
        PimRecord made;
        made.kind = kind.kind;
        Take(id, made, raw, nullptr);
    }

    // The record this one was linked or sent as before it changed on the handheld. Only one the profile left alone,
    // when no other can be meant and most of it is the same. Anything less stays a separate record.
    std::optional<Linked> Renamed(const RraRecord& raw) {
        const auto view = View(raw);
        const auto name = PimItemName(view);
        if (name.empty() || names[name] != 1 || localNames[name].size() != 1) return std::nullopt;
        const auto record = localNames[name].front();
        const auto local = profile.FindPimRecord(record);
        if (!local || Gone(*local) || byRecord.count(record)) return std::nullopt;
        for (const auto* from : {&pending, &former}) {
            const auto was = from->find(record);
            if (was != from->end() && was->second.readable && was->second.revision == local->revision && PimItemsAlike(*local, view))
                return was->second;
        }
        return std::nullopt;
    }

    // Linked records the handheld no longer lists. That only counts with a whole list, and once it has been asked
    // for each of them and had none.
    void Missing() {
        std::vector<uint32_t> gone;
        for (const auto& [id, link] : links)
            if (!handheld.Ids(type).count(id)) gone.push_back(id);
        const bool whole = handheld.Complete(type);
        if (!whole) counts.unfinished = true;
        if (whole && !gone.empty()) {
            std::set<uint32_t> there;
            handheld.Read(type, gone, [&](RraObject object) { there.insert(object.id); });
            if (!there.empty()) counts.unfinished = true;
            for (size_t from = 0; from < gone.size(); from += batch) {
                Change change(profile);
                for (size_t i = from; i < std::min(gone.size(), from + batch); ++i) {
                    if (there.count(gone[i])) heldRecords.insert(links.at(gone[i]).record);
                    else Deleted(gone[i]);
                }
                change.Commit();
            }
        } else for (const auto id : gone) heldRecords.insert(links.at(id).record);
        if (action != PimAction::handheldOverwrites) return;
        // Only in the profile, so it goes, unless it can be one the handheld has.
        if (counts.unfinished || !held.empty()) {
            counts.unfinished = true;
            return;
        }
        Change change(profile);
        std::string error;
        for (const auto& local : profile.PimRecords(kind.kind)) {
            if (local.archived || byRecord.count(local.id)) continue;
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
        if (Gone(*local) || action == PimAction::desktopOverwrites ||
            (action == PimAction::synchronize && local->revision != link.revision)) return;
        Must(profile.DeletePimRecord(local->id, local->revision, error), error);
        ++counts.deleted;
    }

    void Send() {
        if (action == PimAction::handheldOverwrites) return;
        for (const auto id : extra) {
            if (handheld.Fresh(type).count(id)) {
                counts.unfinished = true;
                continue;
            }
            handheld.Delete(type, id);
            ++counts.deleted;
        }
        for (auto& local : profile.PimRecords(kind.kind, true)) {
            if (heldRecords.count(local.id)) continue;
            const auto at = byRecord.find(local.id);
            if (at == byRecord.end()) {
                if (!Gone(local)) Put(local, 0, {});
                continue;
            }
            const auto id = at->second;
            const auto link = links.at(id);
            // Changed on the handheld while this went on: that has to be read first.
            if (handheld.Fresh(type).count(id)) {
                counts.unfinished = true;
                continue;
            }
            if (Gone(local)) {
                handheld.Delete(type, id);
                Change change(profile);
                Unlink(id);
                change.Commit();
                ++counts.deleted;
            } else if (local.revision != link.revision || action == PimAction::desktopOverwrites) Put(local, id, link.raw);
        }
        // The handheld can store a record a little differently from what it was sent. Without this that would look
        // like a change made there. One that was changed there in the meantime stays for the next sync.
        std::vector<std::pair<uint32_t, RraRecord>> kept;
        handheld.Read(type, written, [&](RraObject object) {
            RraRecord raw;
            std::string error;
            if (!DecodeRraRecord(object.data, raw, error) || handheld.Fresh(type).count(object.id)) return;
            kept.emplace_back(object.id, std::move(raw));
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
            if (const auto shown = RraCategories(link.raw); !shown.empty()) ShowRraCategory(raw, shown.front());
            Link(id, *profile.FindPimRecord(link.record), link.revision, std::move(raw));
        }
        change.Commit();
    }

    // Adds a record to the handheld (id 0), or changes the one it was last seen with.
    void Put(PimRecord& local, uint32_t id, const RraRecord& had) {
        std::string error;
        const auto raw = Edited(had, local);
        const auto bytes = EncodeRraRecord(raw);
        // The same version isn't tried again: the handheld ends the connection when it refuses one.
        const auto version = std::to_string(local.id) + ":" + std::to_string(local.revision) + ",";
        if (raw.values.empty() || refused.find("," + version) != std::string::npos || !RraClient::Fits(bytes.size())) {
            const auto name = PimItemName(local);
            return Skip("\"" + name.substr(0, name.find('\n')) + "\" can't go to the handheld.");
        }
        auto made = id;
        if (!id || bytes != EncodeRraRecord(had)) {
            Must(profile.SetPendingPimWrite(scope, {local.id, local.revision, Pack(raw)}, error), error);
            try {
                made = handheld.Write(type, id, bytes);
            } catch (const RraRefused&) {
                if (refused.empty() || refused.size() > 4096) refused = ",";
                refused += version;
                Must(profile.SetDeviceValue(scope, "refused", refused, &error), error);
                Must(profile.ClearPendingPimWrite(scope, local.id, error), error);
                throw;
            }
            written.push_back(made);
            ++counts.toDevice;
        }
        Change change(profile);
        // With the first of several categories taken away, the next one shows here too.
        if (const auto shown = View(raw); shown.category != local.category) {
            local.category = shown.category;
            Save(local);
        }
        Link(made, local, local.revision, raw);
        change.Commit();
    }

    RraClient& handheld;
    SyncProfile& profile;
    const std::string deviceKey;
    const Kind& kind;
    const std::string scope;
    const uint32_t type;
    const PimAction action;
    PocketOutlookCounts& counts;
    std::map<uint32_t, Linked> links;  // by the handheld's id
    std::map<int64_t, uint32_t> byRecord;
    std::map<int64_t, Linked> former, pending;  // by record
    std::map<uint32_t, RraRecord> incoming;
    std::set<uint32_t> held;          // left alone this time
    std::set<int64_t> heldRecords;    // the profile's side of those
    std::vector<uint32_t> written;    // to the handheld in this sync
    std::vector<uint32_t> extra;      // only on the handheld, with desktop overwrites
    std::map<std::string, int> names;
    std::map<std::string, std::vector<int64_t>> localNames;
    std::multimap<std::string, int64_t> localPlain;
    std::string refused;  // ",<record>:<revision>," for each
};

}  // namespace

std::vector<PimKind> PocketOutlookKinds(const std::vector<PimKind>& kinds) {
    std::vector<PimKind> out;
    for (const auto& each : kindList)
        if (std::find(kinds.begin(), kinds.end(), each.kind) != kinds.end()) out.push_back(each.kind);
    return out;
}

bool PocketOutlookStartAgain(SyncProfile& profile, const std::string& deviceKey, std::string& error) {
    if (!profile.BeginPimChange(error)) return false;
    for (const auto& kind : kindList) {
        const auto scope = Scope(deviceKey, kind);
        const auto links = profile.PimLinks(scope, error);
        bool ok = error.empty();
        for (const auto& link : links)
            ok = ok && profile.SavePimLink(scope + "/former", {uint32_t(link.recordId), link.recordId, link.revision, link.guestHash}, error) &&
                 profile.RemovePimLink(scope, link.guestId, error);
        if (!ok) return profile.RollBackPimChange(), false;
    }
    return profile.CommitPimChange(error);
}

PocketOutlookCounts SyncPocketOutlookRecords(RraClient& handheld, SyncProfile& profile, const std::string& deviceKey,
                                             const std::vector<PimKind>& kinds) {
    PocketOutlookCounts counts;
    std::vector<std::pair<const Kind*, uint32_t>> found;
    std::set<uint32_t> wanted;
    const auto types = handheld.Types();
    for (const auto& kind : kindList) {
        if (std::find(kinds.begin(), kinds.end(), kind.kind) == kinds.end()) continue;
        const auto type = std::find_if(types.begin(), types.end(), [&](const RraType& each) { return each.name == kind.type; });
        if (type == types.end()) throw std::runtime_error(std::string("The handheld doesn't sync ") + kind.plural + ".");
        found.push_back({&kind, type->id});
        wanted.insert(type->id);
    }
    if (found.empty()) return counts;
    handheld.Subscribe(wanted);
    for (const auto& [kind, type] : found) KindSync(handheld, profile, deviceKey, *kind, type, counts).Run();
    return counts;
}

}  // namespace frondSync
