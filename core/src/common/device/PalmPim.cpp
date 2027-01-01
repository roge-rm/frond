#include "PalmPim.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

#include "../sync/PalmPimData.h"
#include "../sync/PimMerge.h"
#include "../sync/PimSync.h"
#include "../sync/SyncManager.h"

namespace frondDevice {

namespace {

using namespace frondSync;
using Stage = Progress::Stage;

constexpr uint8_t readMode = 0x90, writeMode = 0xf0;  // both see private records
constexpr char linkedOnce[] = "pim-linked-identical", hotSyncCategories[] = "pim-categories";

struct Fail {
    Error error;
};
[[noreturn]] void Stop(ErrorCode code, const std::string& path, const std::string& why) { throw Fail{{code, path, 0, true, why}}; }
void Must(bool ok, const std::string& why, ErrorCode code = ErrorCode::failed) {
    if (!ok) Stop(code, {}, why.empty() ? "The sync profile couldn't be updated." : why);
}
void Must(const Error& e) {
    if (!e.ok()) throw Fail{e};
}

std::string HexId(uint32_t v) {
    char text[9];
    snprintf(text, sizeof text, "%08x", unsigned(v));
    return text;
}

// One kind's database, as it was read, and the profile's side of it.
struct Part {
    PalmPimDatabase db;
    DbInfo about;
    PimAction action{PimAction::synchronize};
    PalmCategories categories{Bytes{}};
    std::map<uint32_t, PimGuest> guests;  // those that are there, and archived ones
    std::set<uint32_t> deleted;
    std::set<uint32_t> unknown;  // not a record this can read, left alone
    unsigned unread{0};          // counted by the handheld and not found
    bool flagged{false};         // dirty or deleted ones the handheld still marks
    std::map<uint32_t, PimLink> links;
    std::map<int64_t, int64_t> revisions;  // of the profile's records of this kind, deleted ones too
    // From before the sync: links to save for adds that lost their answer and for identical records.
    std::vector<PimLink> added;
    std::set<uint32_t> photos;  // contacts there that had a photo at the end of the last sync
    std::vector<int64_t> settled;
    std::set<uint32_t> clean;  // linked and unmarked, so they weren't read and only have their link's hash
    bool first{false};  // the one read that links identical records
    bool sends{false};  // the plan changes records there
    bool anySize{false};  // for memos: any the line can carry, as a HotSync always sent them
};

class Transaction {
   public:
    explicit Transaction(SyncProfile& profile) : profile(profile) {
        std::string error;
        Must(profile.BeginPimChange(error), error);
    }
    ~Transaction() {
        if (open) profile.RollBackPimChange();
    }
    void Commit() {
        std::string error;
        Must(profile.CommitPimChange(error), error);
        open = false;
    }

   private:
    SyncProfile& profile;
    bool open{true};
};

class Handle {
   public:
    Handle(PalmPimSession& s, const Part& p, uint8_t mode) : s(s) {
        if (const int rc = s.dlp.OpenDB(0, mode, p.db.name, id)) throw Fail{s.failed(rc, p.db.name, false)};
    }
    ~Handle() { s.close(id); }
    uint8_t id{0};

   private:
    PalmPimSession& s;
};

// A record as the handheld would get it. False when it can't hold it, and why. categories gets a new one's name.
bool Encode(const Part& p, uint32_t maxRecordSize, const PimRecord& from, PalmCategories& categories, DlpRecord& out, std::string& why) {
    if (!EncodePalmPim(from, p.db.format, out.data, why)) return false;
    const auto fits = [&] { return out.data.size() + 16 <= dlpLargestRequest && out.data.size() <= maxRecordSize; };
    // A photo there's no room for stays in the profile.
    if (!fits() && !EncodePalmPim(WithoutPalmPhoto(from), p.db.format, out.data, why)) return false;
    // The argument's header and the record's own go around it in the request.
    why = "Palm record is too large to sync";
    if (!fits()) return false;
    if (p.db.kind == PimKind::memos && !p.anySize && out.data.size() > (p.db.format == PalmPimFormat::classic ? 4096u : 32768u)) return false;
    out.flags = from.secret ? recSecret : 0;
    out.category = categories.Slot(from.category);
    if (out.category < 16) return true;
    try {
        out.category = categories.Add(from.category);
    } catch (const std::runtime_error& e) {
        why = e.what();
        return false;
    }
    return true;
}

// A record's state for the check before a write.
std::string Mark(const std::string& hash, bool archived) { return archived ? hash + "/archived" : hash; }

class Book final : public PimBook {
   public:
    // handle is set for the pass that writes.
    // With strict a record that can't be sent ends the sync.
    Book(PalmPimSession& s, SyncProfile& profile, SyncJudge& judge, Part& p, std::string scope, const uint8_t* handle, bool& changed, bool strict)
        : s(s), profile(profile), judge(judge), p(p), scope(std::move(scope)), handle(handle), changed(changed), strict(strict), categories(p.categories) {
        for (const auto& [id, guest] : p.guests) marks[id] = Mark(guest.hash, guest.record.archived);
    }

    bool Direct() const override { return handle; }
    bool Has(uint32_t id) const override { return p.unknown.count(id) || (p.unread && !p.deleted.count(id) && !p.guests.count(id)); }
    void Take(const PimGuest& from, PimRecord& to) const override {
        ApplyPalmPim(from.record, p.db.format, to, p.photos.count(from.id));
        to.archived = from.record.archived;
    }

    // An edit whose answer was lost is there, and isn't one of the handheld's own.
    bool Same(const PimRecord& local, const PimGuest& guest, bool anyCategory) const override {
        PalmCategories with = categories;
        DlpRecord out;
        PimRecord as = local;
        std::string why;
        if (anyCategory) as.category = guest.record.category;
        return Encode(p, s.maxRecordSize, as, with, out, why) && PalmGuestHash(out, with) == guest.hash;
    }

    bool Put(uint32_t id, const PimRecord& record, uint32_t& newId, std::string& hash, std::string& error) override {
        newId = put = 0;
        PalmCategories with = categories;
        DlpRecord out;
        std::string why;
        if (!Encode(p, s.maxRecordSize, record, with, out, why)) {
            if (strict) Stop(ErrorCode::unsupported, p.db.name, why);
            return true;
        }
        out.uid = id;
        hash = PalmGuestHash(out, with);
        const auto now = marks.find(id);
        if (id && now != marks.end() && now->second == hash) return newId = id, true;
        if (!handle) {
            categories = with;
            newId = id ? id : --made;
            marks[newId] = hash;
            return true;
        }
        if (with.Block() != categories.Block()) {
            Bytes block;
            if (const int rc = s.dlp.ReadAppBlock(*handle, block)) throw Fail{s.failed(rc, p.db.name, false)};
            if (block != categories.Block()) Changed();
            Sent(s.dlp.WriteAppBlock(*handle, with.Block()));
            categories = with;
        }
        // Found again by its data when the answer is lost.
        if (!id && !profile.SetPendingPimWrite(scope, {record.id, record.revision, PalmRecordHash(out)}, error)) return false;
        Sent(s.dlp.WritePimRecord(*handle, out, newId));
        if (id && newId != id) Stop(ErrorCode::badData, p.db.name, "The handheld gave a record another ID.");
        marks[newId] = hash;
        sent[put = newId] = HasPalmPhoto(p.db.kind, p.db.format, out.data);
        return true;
    }
    // Which contacts there have a photo now, as far as links say. A change that waits doesn't count yet.
    std::set<uint32_t> Photos(const std::vector<PimLink>& links) const {
        std::set<uint32_t> ids;
        for (const auto& link : links) {
            const auto put = sent.find(link.guestId);
            const auto guest = p.guests.find(link.guestId);
            const bool taken = guest != p.guests.end() && guest->second.hash == link.guestHash;
            if (put != sent.end() ? put->second : taken && !p.clean.count(link.guestId) ? HasPalmPhoto(guest->second.record) : p.photos.count(link.guestId) != 0) ids.insert(link.guestId);
        }
        return ids;
    }
    const PalmCategories& Categories() const { return categories; }
    bool Linked(const PimRecord& record, std::string& error) override {
        if (!handle) return true;
        if (!profile.ClearPendingPimWrite(scope, record.id, error)) return false;
        if (p.db.kind != PimKind::contacts || !put || sent.at(put) == (p.photos.count(put) != 0)) return true;
        // Saved with the link, so an edit there after a sync that was cut off doesn't pass for a removed photo.
        if (sent.at(put)) p.photos.insert(put);
        else p.photos.erase(put);
        return profile.SetDeviceValue(scope, palmPhotosKey, WritePalmPhotos(p.photos), &error);
    }
    bool Remove(uint32_t id, std::string&) override {
        marks.erase(id);
        if (!handle) return true;
        const int rc = s.dlp.DeleteRecord(*handle, id);
        if (rc != dlpErrNotFound && rc != dlpErrDeleted) Sent(rc);
        return true;
    }

    void Still(uint32_t id, const PimRecord& local) override {
        if (!handle) return;
        if (local.id) {
            const auto read = p.revisions.find(local.id);
            const auto now = profile.FindPimRecord(local.id);
            if (read == p.revisions.end() || !now || now->revision != read->second || local.revision != read->second) Changed();
        }
        if (!id) return;
        DlpRecord now;
        uint16_t index = 0;
        const int rc = s.dlp.ReadConduitRecord(*handle, id, true, false, index, now);
        if (rc && rc != dlpErrNotFound && rc != dlpErrDeleted) throw Fail{s.failed(rc, p.db.name, false)};
        const bool there = !rc && !((now.flags & recDeleted) && !(now.flags & recArchived));
        const auto read = marks.find(id);
        if (there != (read != marks.end())) Changed();
        if (there && ((now.flags & recBusy) || now.uid != id || Mark(PalmGuestHash(now, categories), now.flags & recArchived) != read->second))
            Changed();
    }

   private:
    [[noreturn]] void Changed() const { Stop(ErrorCode::changed, p.db.name, "The handheld or the profile changed during the sync. Sync again."); }
    void Sent(int rc) {
        if (!rc) {
            changed = true;
            return;
        }
        const Error e = s.failed(rc, p.db.name, true);
        if (e.code == ErrorCode::uncertain) changed = true, ++judge.Receipt(p.db.kind).unconfirmed;
        throw Fail{e};
    }

    PalmPimSession& s;
    SyncProfile& profile;
    SyncJudge& judge;
    Part& p;
    const std::string scope;
    const uint8_t* const handle;
    bool& changed;
    const bool strict;
    PalmCategories categories;
    std::map<uint32_t, std::string> marks;
    std::map<uint32_t, bool> sent;  // whether with a photo
    uint32_t put{0};                // the last one, if it was written
    uint32_t made{0xffffffff};  // no real one has more than 24 bits
};

class Job {
   public:
    Job(PalmPimSession& s, const SyncRequest& request, const JobControl& control, SyncJudge& judge, JobReport& report)
        : s(s), request(request), control(control), judge(judge), report(report) {}

    void Run(bool preview) {
        Open();
        std::vector<DbInfo> list;
        Must(s.list(list));
        for (const auto& db : SelectPalmPimDatabases(list)) {
            Part p;
            p.db = db;
            p.action = judge.Action(db.kind, profile.GetPimAction(key, db.kind));
            if (p.action == PimAction::skip) continue;
            p.anySize = request.within;
            p.about = *std::find_if(list.begin(), list.end(), [&](const DbInfo& d) { return d.name == db.name; });
            Read(p);
            parts.push_back(std::move(p));
        }
        const std::string rules = judge.Text() + (request.linkIdentical ? "|i" : "");
        for (auto& p : parts) ReadProfile(p);
        const std::string token = Token(rules);
        if (!preview && request.expected && *request.expected != token)
            Stop(ErrorCode::changed, {}, "The handheld or the profile changed since the preview.");
        for (auto& p : parts) Preflight(p);
        for (const auto& p : parts) judge.askAllRemovals |= p.first;
        judge.wait = [&](bool answered) { return Must(s.wait(answered)), true; };
        Plan(token);
        if (preview || parts.empty()) {
            report.message = Joined(parts.empty() ? "Nothing to sync." : "Preview only.");
            return;
        }
        Must(s.go(Stage::preparing, {}, 0));
        if (report.plan->writes && control.beforeFirstWrite && !control.beforeFirstWrite(&*report.plan))
            Stop(ErrorCode::cancelled, {}, "Stopped before the first write.");
        // Answers take time. The profile is quick to look at again, and each record is once more before its write.
        if (judge.Asked())
            for (auto& p : parts) Read(p);
        for (auto& p : parts) ReadProfile(p);
        if (Token(rules) != token) Stop(ErrorCode::changed, {}, "The handheld or the profile changed during the sync. Sync again.");
        Must(s.go(Stage::preparing, {}, 0));
        judge.Again();
        began = true;
        s.shield(true);
        Assign();
        // Another desktop then compares everything on its next sync, as the flags it goes by are cleared here.
        if (report.plan->writes && !s.borrowed && s.user.lastSyncPc != profile.PcId()) {
            UserInfo now = s.user;
            now.lastSyncPc = profile.PcId();
            Ask(s.dlp.WriteUserInfo(now, 0x40), {});
        }
        for (auto& p : parts) Write(p);
        Finish();
    }
    bool began{false};  // the pass that writes

   private:
    void Ask(int rc, const std::string& database) {
        if (rc) throw Fail{s.failed(rc, database, false)};
    }
    std::string Joined(std::string text) {
        const std::string note = profile.UpgradeNote();
        return note.empty() ? text : text + " " + note;
    }

    void Open() {
        if (!s.user.userId) Stop(ErrorCode::refused, {}, "The handheld has no HotSync user yet. HotSync it once first.");
        std::string error;
        Must(library.Open(request.root.empty() ? SyncManager::Get().Root() : request.root, error), error);
        key = request.deviceKey.empty() ? "palm:" + HexId(s.user.userId) + ":" + s.user.name : MachineDeviceKey(request.deviceKey);
        const auto assigned = library.FindAssignment(key);
        const std::string wanted = !request.profile.empty() ? request.profile : assigned ? std::string() : "Default";
        auto chosen = wanted.empty() ? library.FindProfile(assigned->profileId) : library.FindProfile(wanted);
        if (!chosen && !wanted.empty()) {
            chosen.emplace();
            Must(library.CreateProfile(wanted, *chosen, error), error);
        }
        if (!chosen) Stop(ErrorCode::notFound, {}, "The handheld's sync profile is gone. Choose one in Sync.");
        if (!request.within) Must(lock.Acquire(library.Root(), chosen->id, error), error, ErrorCode::busy);
        const auto current = library.FindProfile(chosen->id);
        if (!current || current->folder != chosen->folder) Stop(ErrorCode::changed, {}, "The sync profile changed.");
        info = *current;
        Must(profile.Open(library.ProfilePath(info), error), error);
        // One that's new to the profile has no links in it.
        if (assigned && assigned->profileId == info.id) Scope(*assigned);
    }
    void Scope(const Assignment& a) { scope = key + "/" + HexId(s.user.userId) + "/" + a.generation; }
    std::string ScopeOf(const Part& p) const { return scope.empty() ? std::string() : scope + "/" + p.db.name; }

    // One record as it came.
    void Keep(Part& p, const DlpRecord& r) {
        if (!r.uid || p.guests.count(r.uid) || p.deleted.count(r.uid) || p.unknown.count(r.uid))
            Stop(ErrorCode::badData, p.db.name, "The handheld has two records with the same ID.");
        if (r.flags & recBusy) Stop(ErrorCode::busy, p.db.name, "A record is in use on the handheld.");
        p.flagged |= (r.flags & (recDeleted | recArchived | recDirty)) != 0;
        if ((r.flags & recDeleted) && !(r.flags & recArchived)) {
            p.deleted.insert(r.uid);
            return;
        }
        PimGuest guest;
        std::string why;
        if (!DecodePalmPim(p.db.kind, p.db.format, r.data, guest.record, why)) {
            // The rest of a HotSync doesn't go on without a record that's new here.
            if (request.within && !p.links.count(r.uid)) Stop(ErrorCode::unsupported, p.db.name, why);
            p.unknown.insert(r.uid);
            return;
        }
        guest.id = r.uid;
        guest.record.kind = p.db.kind;
        guest.record.category = p.categories.Name(r.category);
        guest.record.secret = r.flags & recSecret;
        guest.record.archived = r.flags & recArchived;
        guest.hash = PalmGuestHash(r, p.categories);
        p.guests.emplace(r.uid, std::move(guest));
    }

    // Only what the handheld marked as changed, and what has to be written there. False when that isn't enough.
    bool ReadMarked(Part& p, uint8_t handle) {
        const std::string at = ScopeOf(p), item = PimKindName(p.db.kind);
        if (!request.within || !request.trustMarks || at.empty() || p.action != PimAction::synchronize || p.links.empty()) return false;
        std::string error;
        const bool pending = !profile.PendingPimWrites(at, error).empty();
        Must(error.empty(), error);
        if (pending || profile.DeviceValue(at, hotSyncCategories) != p.categories.Hash()) return false;
        std::vector<uint32_t> ids;
        const auto cant = [](int rc) { return rc == dlpErrNotSupp || rc == dlpErrIllegalReq; };
        int rc = s.dlp.ReadRecordIds(handle, ids);
        if (!rc) rc = s.dlp.ResetRecordIndex(handle);
        if (cant(rc)) return false;
        Ask(rc, p.db.name);
        for (size_t i = 0;; ++i) {
            Must(s.go(Stage::reading, item, 0));
            DlpRecord r;
            rc = s.dlp.ReadNextModifiedRecord(handle, r);
            if (rc == dlpErrNotFound) break;
            if (cant(rc) || rc == dlpErrSize) return false;
            Ask(rc, p.db.name);
            if (i == 65535) Stop(ErrorCode::badData, p.db.name, "Too many Palm records");
            Keep(p, r);
        }
        std::set<uint32_t> there;
        for (const auto id : ids) {
            if (!id || !there.insert(id).second) Stop(ErrorCode::badData, p.db.name, "The handheld has two records with the same ID.");
            if (p.guests.count(id) || p.deleted.count(id) || p.unknown.count(id)) continue;
            const auto link = p.links.find(id);
            if (link == p.links.end()) return false;
            const auto local = profile.FindPimRecord(link->second.recordId);
            Must(local.has_value(), "Missing mapped profile record");
            if (local->revision == link->second.revision && !local->deleted && !local->archived) {
                PimGuest guest;
                guest.id = id;
                guest.record.kind = p.db.kind;
                guest.hash = link->second.guestHash;
                p.guests.emplace(id, std::move(guest));
                p.clean.insert(id);
                continue;
            }
            // The one to write goes by what's there now.
            DlpRecord r;
            uint16_t index = 0;
            if (s.dlp.ReadConduitRecord(handle, id, true, false, index, r) || r.uid != id) return false;
            Keep(p, r);
        }
        return true;
    }

    // Every record of one database, or with a caller that can tell only the changed ones.
    void Read(Part& p) {
        const std::string item = PimKindName(p.db.kind);
        Must(s.go(Stage::reading, item, 0));
        const auto clear = [&] {
            p.guests.clear(), p.deleted.clear(), p.unknown.clear(), p.clean.clear();
            p.unread = 0, p.flagged = false;
        };
        clear();
        if (request.within) ReadLinks(p);
        Handle handle(s, p, readMode);
        Bytes block;
        Ask(s.dlp.ReadAppBlock(handle.id, block), p.db.name);
        try {
            p.categories = PalmCategories(std::move(block));
        } catch (const std::runtime_error&) {
            Stop(ErrorCode::badData, p.db.name, "The handheld's category list is damaged.");
        }
        if (ReadMarked(p, handle.id)) return;
        clear();
        OpenDbInfo open;
        Ask(s.dlp.ReadOpenDBInfo(handle.id, open), p.db.name);
        uint64_t bytes = 0;
        for (unsigned i = 0; i < open.records; ++i) {
            Must(s.go(Stage::reading, item, bytes));
            DlpRecord r;
            const int rc = s.dlp.ReadPimRecordByIndex(handle.id, uint16_t(i), r);
            if (rc == dlpErrDeleted) {
                p.flagged = true;
                continue;
            }
            if (rc == dlpErrNotFound) {
                ++p.unread;
                continue;
            }
            Ask(rc, p.db.name);
            bytes += r.data.size();
            Keep(p, r);
        }
        // The profile's records go back to a handheld that's to be overwritten, and those that aren't wanted there go.
        if (p.action == PimAction::desktopOverwrites)
            for (auto it = p.guests.begin(); it != p.guests.end();) it = it->second.record.archived ? p.guests.erase(it) : std::next(it);
    }

    void ReadLinks(Part& p) {
        p.links.clear();
        const std::string at = ScopeOf(p);
        if (at.empty()) return;
        std::string error;
        for (auto& link : profile.PimLinks(at, error)) p.links.emplace(link.guestId, std::move(link));
        Must(error.empty(), error);
    }

    // And the links that are only missing, which the pass that writes saves.
    void ReadProfile(Part& p) {
        std::string error;
        ReadLinks(p);
        p.revisions.clear(), p.added.clear(), p.settled.clear();
        p.first = false;
        std::vector<PimRecord> records;
        Must(profile.ReadPimRecords(p.db.kind, true, records, error), error);
        for (const auto& r : records) p.revisions[r.id] = r.revision;
        const std::string at = ScopeOf(p);
        std::set<int64_t> linked;
        if (!at.empty()) {
            for (const auto& [id, link] : p.links) linked.insert(link.recordId);
            p.photos = ReadPalmPhotos(profile.DeviceValue(at, palmPhotosKey));
        }
        const auto add = [&](uint32_t id, int64_t record, int64_t revision) {
            p.added.push_back({id, record, revision, p.guests.at(id).hash});
            p.links[id] = p.added.back();
            linked.insert(record);
        };
        const auto free = [&](uint32_t id, const PimGuest& guest) { return !guest.record.archived && !p.links.count(id); };
        // A guest's hash begins with its record's.
        const auto recordHash = [](const PimGuest& guest) { return guest.hash.substr(0, guest.hash.find('/')); };
        if (!at.empty()) {
            const auto pending = profile.PendingPimWrites(at, error);
            Must(error.empty(), error);
            for (const auto& intent : pending) {
                p.settled.push_back(intent.recordId);
                if (linked.count(intent.recordId)) continue;
                for (const auto& [id, guest] : p.guests)
                    if (free(id, guest) && recordHash(guest) == intent.guestHash) {
                        add(id, intent.recordId, intent.revision);
                        break;
                    }
                // It could be one of those, and sent again there would be two.
                if (p.unread && !linked.count(intent.recordId))
                    Stop(ErrorCode::incomplete, p.db.name, "Some of the handheld's records couldn't be read, and one of them may be from a sync that was cut short.");
            }
        }
        p.first = request.linkIdentical && !p.unread && (at.empty() || profile.DeviceValue(at, linkedOnce).empty());
        if (!p.first) return;
        std::map<std::string, std::vector<const PimRecord*>> alike;
        for (auto r = records.rbegin(); r != records.rend(); ++r) {
            if (r->deleted || r->archived || judge.Protects(*r) || linked.count(r->id)) continue;
            PalmCategories with = p.categories;
            DlpRecord out;
            std::string why;
            if (!Encode(p, s.maxRecordSize, *r, with, out, why) || with.Block() != p.categories.Block()) continue;
            alike[PalmRecordHash(out)].push_back(&*r);
            // The handheld may just not have the photo.
            if (HasPalmPhoto(p.db.kind, p.db.format, out.data) && Encode(p, s.maxRecordSize, WithoutPalmPhoto(*r), with, out, why)) alike[PalmRecordHash(out)].push_back(&*r);
        }
        for (const auto& [id, guest] : p.guests) {
            if (!free(id, guest)) continue;
            const auto same = alike.find(recordHash(guest));
            if (same == alike.end()) continue;
            while (!same->second.empty() && linked.count(same->second.back()->id)) same->second.pop_back();
            if (same->second.empty()) continue;
            add(id, same->second.back()->id, same->second.back()->revision);
            same->second.pop_back();
        }
    }

    // Stands for everything the plan came from.
    std::string Token(const std::string& rules) const {
        std::string text = rules + "\n" + key + "\n" + HexId(s.user.userId) + "\n";
        for (const auto& p : parts) {
            text += p.db.name + " " + PimActionName(p.action) + " " + p.categories.Hash() + " " + std::to_string(p.unread) + "\n";
            for (const auto& [id, guest] : p.guests) text += std::to_string(id) + " " + Mark(guest.hash, guest.record.archived) + "\n";
            for (const auto id : p.unknown) text += "?" + std::to_string(id) + "\n";
            for (const auto& [id, l] : p.links)
                text += "l" + std::to_string(id) + " " + std::to_string(l.recordId) + " " + std::to_string(l.revision) + " " + l.guestHash + "\n";
            for (const auto& [id, revision] : p.revisions) text += "c" + std::to_string(id) + " " + std::to_string(revision) + "\n";
        }
        return PalmDigest(Bytes(text.begin(), text.end()));
    }

    // Before a handheld's records are replaced, all of the profile's have to fit.
    void Preflight(const Part& p) {
        if (p.action != PimAction::desktopOverwrites) return;
        std::vector<PimRecord> records;
        std::string error;
        Must(profile.ReadPimRecords(p.db.kind, false, records, error), error);
        PalmCategories with = p.categories;
        for (const auto& r : records) {
            DlpRecord out;
            std::string why;
            if (!r.archived && !Encode(p, s.maxRecordSize, r, with, out, why))
                Stop(ErrorCode::unsupported, p.db.name, request.within ? why : "The handheld can't hold every record of the profile, so its own aren't replaced.");
        }
        if (p.unread || !p.unknown.empty())
            Stop(ErrorCode::unsupported, p.db.name, "Some of the handheld's records can't be read, so they aren't replaced.");
    }

    void Merge(Part& p, const uint8_t* handle, PimSyncCounts& counts) {
        Book book(s, profile, judge, p, ScopeOf(p), handle, report.changed, request.within);
        std::string error;
        judge.Receipt(p.db.kind).unsupported += unsigned(p.unknown.size());
        Must(MergePim(profile, p.db.kind, p.action, ScopeOf(p), p.links, p.guests, book, judge, counts, error), error);
        if (handle) p.categories = book.Categories();
        if (!handle || p.db.kind != PimKind::contacts) return;
        const auto photos = book.Photos(profile.PimLinks(ScopeOf(p), error));
        Must(error.empty(), error);
        if (photos != p.photos) Must(profile.SetDeviceValue(ScopeOf(p), palmPhotosKey, WritePalmPhotos(photos), &error), error);
    }
    // Something of the kind waits or was passed over. The handheld's own marks for it stay then, as do records it only
    // keeps until the end of a sync.
    bool Left(const Part& p) {
        const auto& r = judge.Receipt(p.db.kind);
        return r.deferred || r.privates || r.skipped || p.unread || !p.unknown.empty();
    }
    bool Cleans(const Part& p) {
        const auto* rule = judge.Rule(p.db.kind);
        return (p.flagged || p.sends || request.within) && !Left(p) && (!rule || rule->To(SyncSide::device));
    }

    // The merge with its questions, in a transaction that's taken back.
    void Plan(const std::string& token) {
        auto& plan = report.plan.emplace();
        Transaction undo(profile);
        for (auto& p : parts) {
            PimSyncCounts counts;
            Merge(p, nullptr, counts);
            plan.parts.push_back({{p.db.kind}, counts.uploaded, counts.downloaded, counts.deleted, counts.conflicts});
            const auto& touched = judge.Receipt(p.db.kind).touched;
            p.sends = std::any_of(touched.begin(), touched.end(), [](const SyncReceipt::Touched& t) { return t.to == SyncSide::device; });
            plan.writes |= p.sends || Cleans(p);
            if (p.unread) plan.complete = false;
            if (const size_t n = p.unread + p.unknown.size())
                plan.note += (plan.note.empty() ? "" : " ") + std::to_string(n) + " of the handheld's " + PimKindName(p.db.kind) + " couldn't be read and stay as they are.";
        }
        plan.changes = judge.changes;
        plan.removals = judge.removals;
        plan.token = token;
    }

    void Assign() {
        std::string error;
        // Refused while changes from the handheld wait in the other profile.
        Must(library.Assign(key, info.id, error), error, ErrorCode::refused);
        const auto now = library.FindAssignment(key);
        if (!now || now->profileId != info.id) Stop(ErrorCode::changed, {}, "The handheld's sync profile changed.");
        assignment = *now;
        assignment.userId = s.user.userId;
        assignment.userName = s.user.name;
        Must(library.RememberAssignmentUser(assignment, error), error);
        Scope(assignment);
    }

    void Write(Part& p) {
        const std::string item = PimKindName(p.db.kind), at = ScopeOf(p);
        std::string error;
        Must(s.go(Stage::writing, item, 0));
        // Answers with a cancel made on the handheld.
        Ask(s.dlp.OpenConduit(), p.db.name);
        {
            Transaction all(profile);
            for (const auto& link : p.added) Must(profile.SavePimLink(at, link, error), error);
            for (const auto id : p.settled) Must(profile.ClearPendingPimWrite(at, id, error), error);
            if (p.first) Must(profile.SetDeviceValue(at, linkedOnce, "1", &error), error);
            // The next plain HotSync reads everything too, unless this one gets to its end.
            Must(profile.SetDeviceValue(at, hotSyncCategories, "", &error), error);
            all.Commit();
        }
        if (p.action == PimAction::desktopOverwrites && p.sends && !request.within) KeepOld(p);
        PimSyncCounts counts;
        Handle handle(s, p, p.sends || Cleans(p) ? writeMode : readMode);
        Merge(p, &handle.id, counts);
        if (Cleans(p)) {
            Ask(s.dlp.CleanUpDatabase(handle.id), p.db.name);
            report.changed = true;
            Ask(s.dlp.ResetSyncFlags(handle.id), p.db.name);
            if (request.within) Must(profile.SetDeviceValue(at, hotSyncCategories, p.categories.Hash(), &error), error);
        }
        if (!judge.Receipt(p.db.kind).deferred) Must(profile.FinishPimAction(key, p.db.kind, p.action, error), error);
    }
    // A copy of the whole database, as a HotSync keeps before it's overwritten.
    void KeepOld(const Part& p) {
        PalmDb db;
        Must(s.read(p.about, db));
        Bytes file, check;
        std::string error;
        Must(db.Write(file, &error), error);
        const std::string source = key + " / recovery " + PalmDigest(file);
        Must(profile.StoreRecovery(source, db, file, error), error);
        Must(profile.LoadBackup(source, db.name, check) && check == file, "The recovery copy couldn't be checked.");
    }

    void Finish() {
        std::string error;
        if (const auto now = library.FindAssignment(key); !request.within && now && now->profileId == info.id && now->generation == assignment.generation) {
            // The next HotSync stays a slow one if it was to be.
            assignment.slowNext = now->slowNext;
            assignment.lastSync = NowSeconds();
            Must(library.UpdateAssignment(assignment, error), error);
        }
        unsigned to = 0, from = 0, gone = 0, left = 0;
        for (const auto& r : judge.Receipts(s.kinds)) to += r.toDevice, from += r.fromDevice, gone += r.deleted, left += r.deferred;
        report.message = std::to_string(to) + " sent, " + std::to_string(from) + " received, " + std::to_string(gone) + " deleted" +
                         (left ? ", " + std::to_string(left) + " waiting." : ".");
        if (!request.within) profile.Log(key, "Organiser sync: " + report.message);
        report.message = Joined(report.message);
    }

    PalmPimSession& s;
    const SyncRequest& request;
    const JobControl& control;
    SyncJudge& judge;
    JobReport& report;
    SyncLibrary library;
    ProfileSyncLock lock;
    SyncProfile profile;
    ProfileInfo info;
    Assignment assignment;
    std::string key, scope;  // no scope for a handheld the profile doesn't know
    std::vector<Part> parts;
};

}  // namespace

Result<JobReport> SyncPalmOrganiser(PalmPimSession& session, const SyncRequest& request, const JobControl& control,
                                    SyncJudge judge, bool preview) {
    Result<JobReport> r;
    Job job(session, request, control, judge, r.value);
    try {
        job.Run(preview);
    } catch (const Fail& f) {
        r.error = f.error;
    } catch (const std::runtime_error&) {
        r.error = {ErrorCode::badData, {}, 0, true, "A record or the sync profile couldn't be read."};
    }
    session.shield(false);
    if (!preview) r.value.receipts = job.began ? judge.Receipts(session.kinds, r.ok()) : SyncJudge().Receipts(session.kinds, false);
    if (!r.ok() && r.value.changed) r.value.rollback = JobReport::Rollback::notPossible;
    return r;
}

}  // namespace frondDevice
