#include "SyncMl.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>

#include "PhoneWaits.h"
#include "PimRecovery.h"
#include "Sha256.h"
#include "SyncMlDoc.h"
#include "VObject.h"

namespace frondSync {
namespace {

constexpr size_t maxHeader = 16u << 10, maxBody = 8u << 20;
constexpr size_t maxItems = 100000;
// A phone stores each item before it answers, so messages stay small.
constexpr size_t itemsPerMessage = 20, bytesPerMessage = 32u << 10;

bool ParseId(const std::string& text, uint32_t& id) {
    if (text.empty() || text.size() > 10 || text.find_first_not_of("0123456789") != std::string::npos) return false;
    const auto value = std::strtoull(text.c_str(), nullptr, 10);
    id = uint32_t(value);
    return value <= UINT32_MAX;
}

std::string Element(const char* name, const std::string& text) {
    return std::string("<") + name + ">" + EscapeXml(text) + "</" + name + ">";
}
std::string Location(const char* name, const std::string& uri) {
    return std::string("<") + name + ">" + Element("LocURI", uri) + "</" + name + ">";
}
std::string Bare(const std::string& name) { return name.compare(0, 2, "./") == 0 ? name.substr(2) : name; }

// Frond keeps the number, so an ID has to come back the same from it. 0 stands for none.
bool PlainId(const std::string& text, uint32_t& id) { return ParseId(text, id) && id && std::to_string(id) == text; }

std::string Hash(const std::string& text) { return Sha256Hex(reinterpret_cast<const uint8_t*>(text.data()), text.size()); }

// Whether a phone's item under the same ID is still the one it was, maybe edited.
bool StillItem(const std::string& before, const std::string& after) {
    if (before == after || SameVItem(before, after)) return true;
    VObject a, b;
    std::string error;
    if (!ParseVObject(before, a, error) || !ParseVObject(after, b, error) || a.kind != b.kind) return false;
    if (!a.Text("UID").empty() && !b.Text("UID").empty()) return false;
    PimRecord x, y;
    ReadVItem(before, x);
    ReadVItem(after, y);
    // The first key is the name. A shared phone number isn't enough.
    const auto one = PimMatchKeys(x), two = PimMatchKeys(y);
    return !one.empty() && !two.empty() && one[0] == two[0] && one[0].compare(0, 8, "address:") != 0;
}

// The same item, unchanged.
bool SameItem(const std::string& before, const std::string& after) { return before == after || SameVItem(before, after); }

// The records that may be on the phone already without a link: their IDs, or all.
struct Unsure {
    bool all{false};
    std::set<int64_t> ids;
    explicit Unsure(const std::string& text = {}) : all(text == "*") {
        for (size_t at = 0; !all && at < text.size();) {
            const auto end = std::min(text.find(',', at), text.size());
            ids.insert(std::strtoll(text.substr(at, end - at).c_str(), nullptr, 10));
            at = end + 1;
        }
    }
    bool Has(int64_t id) const { return all || ids.count(id); }
    bool Any() const { return all || !ids.empty(); }
    std::string Text() const {
        if (all) return "*";
        std::string out;
        for (const auto id : ids) out += (out.empty() ? "" : ",") + std::to_string(id);
        return out;
    }
};

// What a held row says about the phone's item.
// changed: there's an item under its ID that may be the same one or another.
constexpr char keptDeleted[] = "deleted", keptArchived[] = "archived", keptMissing[] = "missing", keptChanged[] = "changed";

constexpr char mayBeThere[] = "An item may already be on the phone from an earlier sync.";
constexpr size_t hashSize = 64;

}  // namespace

struct SyncMlServer::Session {
    struct Incoming {
        std::string text;
        bool deleted{false};
        bool archived{false};  // deleted there, but the PC is to keep it
        bool added{false};     // the phone calls it new
    };
    struct Store {
        const SyncMlStore* info{nullptr};
        std::string client;  // the phone's name for the database
        std::string target;  // the PC's name as the phone writes it
        std::string bad;     // why the changes sent can't be taken, with separate stores
        std::string scope, next;
        bool slow{false}, trusted{false}, forceSlow{false};
        bool synced{false};  // the phone has sent its Sync
        bool sendsAll{false};  // the phone itself asked for a full sync or has no anchor
        size_t received{0};
        std::optional<uint64_t> announced;  // the first NumberOfChanges
        uint64_t announcedSum{0};
        std::string why;  // why the next sync is a full one
        Unsure unsure, nextUnsure;
        // Of items the phone said it changed in a sync that broke off, as the next one is a full list.
        std::set<std::string> edited;
        std::map<PimKind, PimAction> actions;
        std::map<uint32_t, Incoming> items;
        std::set<uint32_t> archived;  // without separate stores, where items doesn't have them
        std::string waits;            // what waits now, see PhoneWaits.h
    };
    struct Write {
        Store* store{nullptr};
        PimKind kind{PimKind::contacts};
        const char* command{"Add"};
        uint32_t phoneId{0};  // for an Add, once the phone has mapped it
        std::string pcId;
        int64_t record{0}, revision{0};
        std::string send, view;
        bool answered{false}, accepted{false}, recovery{false};
        bool kept{false};  // the record waits until the phone has taken this
    };

    std::string id, lastMessage, lastReply;
    std::string phone;  // stands for the phone, set with separate stores
    int replies{0};
    std::map<std::string, Store> stores;
    size_t incoming{0};
    std::vector<Write> writes;
    size_t sent{0}, delivered{0};
    std::map<std::pair<int, int>, size_t> commands;  // our message and command numbers to a write
    std::map<std::pair<int, int>, std::string> alerts;  // and to the database an Alert was for
    bool merged{false}, opened{false}, ended{false};
    bool left{false};  // a store it was for was left out
    size_t maxMessage{0};
    SyncMlResult result;

    // The merge, for one database.
    SyncProfile& profile;
    bool open{false}, prepared{false};
    const std::string deviceKey, scope;  // the server's
    bool separate{false}, allowDeletes{false};
    std::set<int64_t> nowLinked;  // the records of the links made in this merge
    std::map<std::string, SyncDecision> choices;
    Session(SyncProfile& profile, std::string deviceKey, std::string scope)
        : profile(profile), deviceKey(std::move(deviceKey)), scope(std::move(scope)) {}
    ~Session() { Stop(nullptr); }

    // Takes back what wasn't finished. Adds that went out without a link stay marked.
    void Stop(SyncMlResult* out) {
        if (open) profile.RollBackPimChange();
        open = false;
        if (!prepared) return;
        prepared = false;
        for (const auto& [name, s] : stores) {
            auto unsure = s.unsure;
            bool added = false;
            for (size_t i = 0; i < sent; ++i)
                if (writes[i].store == &s && writes[i].command[0] == 'A') unsure.ids.insert(writes[i].record), added = true;
            // If this fails the mark for all of them stays, which is safe.
            profile.SetDeviceValue(deviceKey, "syncml-unsure:" + s.scope, unsure.Text());
            if (added && out) out->compareAll[name] = "The sync broke off while new items were being sent.";
        }
    }
    static void Full(Store& s, const char* why) {
        s.forceSlow = true;
        if (s.why.empty()) s.why = why;
    }

    void Check(bool ok, const std::string& error) {
        if (!ok) throw std::runtime_error(error.empty() ? "Could not update the sync profile." : error);
    }
    void Link(Store& s, uint32_t phoneId, const PimRecord& r, const std::string& view) {
        std::string error;
        Check(profile.SavePimLink(s.scope, {phoneId, r.id, r.revision, view}, error), error);
        nowLinked.insert(r.id);
    }
    void Unlink(Store& s, uint32_t phoneId) {
        std::string error;
        Check(profile.RemovePimLink(s.scope, phoneId, error), error);
    }
    int64_t SaveIncoming(Store& s, uint32_t phoneId, const PimRecord& guest, const std::string& text, PimRecord local,
                      const PimRecord* before) {
        ApplyVItem(guest, local, before);
        local.deleted = local.archived = false;
        std::string error;
        Check(profile.SavePimRecord(local, error), error);
        Link(s, phoneId, local, text);
        ++result.counts[local.kind].downloaded;
        return local.id;
    }
    void DeleteLocal(const PimRecord& r) {
        std::string error;
        Check(profile.DeletePimRecord(r.id, r.revision, error), error);
        ++result.counts[r.kind].deleted;
    }
    void PhoneOnly(PimKind kind) {
        ++result.phoneOnly;
        ++result.details[kind].unsupported;
    }
    void DeleteGuest(Store& s, PimKind kind, uint32_t phoneId) {
        if (s.info->receiveOnly) return;
        Write w;
        w.store = &s;
        w.kind = kind;
        w.command = "Delete";
        w.phoneId = phoneId;
        writes.push_back(std::move(w));
    }
    // Sends a record, over the phone's copy when it has one.
    void Push(Store& s, const PimRecord& r, uint32_t phoneId, const std::string& current, bool overwrite) {
        if (s.info->receiveOnly) return;  // the link keeps its old revision, so the change stays waiting
        VItemWrite item;
        if (!WriteVItem(r, current, item) && !(overwrite && !current.empty() && WriteVItem(r, "", item))) {
            ++result.pcOnly;
            ++result.details[r.kind].unsupported;
            return;
        }
        PimRecord had, has;
        if (phoneId && ReadVItem(current, had) == VItem::mapped && ReadVItem(item.view, has) == VItem::mapped &&
            VItemKey(had) == VItemKey(has))
            return Link(s, phoneId, r, current);
        if (maxMessage && EscapeXml(item.send).size() + 4096 > maxMessage) {
            ++result.pcOnly;
            ++result.details[r.kind].unsupported;
            return;
        }
        Write w;
        w.store = &s;
        w.kind = r.kind;
        w.command = phoneId ? "Replace" : "Add";
        w.phoneId = phoneId;
        w.record = r.id;
        w.revision = r.revision;
        w.send = std::move(item.send);
        w.view = std::move(item.view);
        writes.push_back(std::move(w));
    }

    // ---- With separate stores: records whose item is gone from the phone, which wait in the profile

    using Kept = std::map<int64_t, PimHeld>;  // by record
    Kept ReadKept(const Store& s) {
        std::string error;
        Kept out;
        for (auto& row : profile.HeldChanges(s.scope, error)) out.emplace(row.recordId, std::move(row));
        Check(error.empty(), error);
        return out;
    }
    void Keep(Store& s, Kept& kept, const PimLink& link, PimKind kind, const char* how) {
        PimHeld row;
        row.kind = kind;
        row.op = PimHeld::Op::remove;
        row.guestId = row.recordId = link.recordId;
        row.clientId = std::to_string(link.guestId);
        row.baseRevision = link.revision;
        row.baseHash = link.guestHash;
        row.codec = how;
        row.received = int64_t(std::time(nullptr));
        std::string error;
        Check(profile.SaveHeldChange(s.scope, row, error), error);
        kept[link.recordId] = std::move(row);
    }
    void Drop(Store& s, Kept& kept, int64_t record) {
        if (!kept.erase(record)) return;
        std::string error;
        Check(profile.RemoveHeldChange(s.scope, record, error), error);
    }
    static PimAction Action(const Store& s, PimKind kind) {
        const auto it = s.actions.find(kind);
        return it == s.actions.end() ? PimAction::skip : it->second;
    }
    static uint32_t PhoneId(const PimHeld& row) {
        uint32_t id = 0;
        return ParseId(row.clientId, id) ? id : 0;
    }

    // Saved before the merge, as the phone may say a deletion only once: the deletions, and that adds may follow.
    void Prepare() {
        std::string error;
        Check(profile.BeginPimChange(error), error);
        open = true;
        for (auto& [name, s] : stores) {
            auto kept = ReadKept(s);
            std::map<uint32_t, PimLink> links;
            for (auto& link : profile.PimLinks(s.scope, error)) links.emplace(link.guestId, std::move(link));
            Check(error.empty(), error);
            for (const auto& [id, item] : s.items) {
                if (!item.deleted) continue;
                // A record that waits already may have lost its ID to another item, which is the one that's gone now.
                const auto link = links.find(id);
                if (link == links.end()) continue;
                const auto row = kept.find(link->second.recordId);
                if (row != kept.end() && row->second.codec != keptDeleted) continue;
                const auto local = profile.FindPimRecord(link->second.recordId);
                if (local && Action(s, local->kind) != PimAction::skip)
                    Keep(s, kept, link->second, local->kind, item.archived ? keptArchived : keptDeleted);
            }
            s.unsure = Unsure(profile.DeviceValue(deviceKey, "syncml-unsure:" + s.scope));
            const auto before = profile.DeviceValue(deviceKey, "syncml-edited:" + s.scope);
            s.edited = Hashes(before);
            auto edited = s.edited;
            if (!s.slow && !s.info->receiveOnly)
                for (const auto& [id, item] : s.items)
                    if (!item.deleted && !item.added && links.count(id)) edited.insert(Hash(std::to_string(id) + "\n" + item.text));
            if (edited != s.edited) Check(profile.SetDeviceValue(deviceKey, "syncml-edited:" + s.scope, Join(edited), &error), error);
            if (!s.info->receiveOnly) Check(profile.SetDeviceValue(deviceKey, "syncml-unsure:" + s.scope, "*", &error), error);
        }
        Check(profile.CommitPimChange(error), error);
        open = false;
        prepared = true;
    }

    static std::set<std::string> Hashes(const std::string& text) {
        std::set<std::string> out;
        for (size_t at = 0; at + hashSize <= text.size(); at += hashSize) out.insert(text.substr(at, hashSize));
        return out;
    }
    static std::string Join(const std::set<std::string>& hashes) {
        std::string out;
        for (const auto& hash : hashes) out += hash;
        return out;
    }

    // ---- Without separate stores: records whose item the phone archived. They stay as they are until they're changed
    // in the profile or the item is back.

    struct Archived {
        uint32_t phoneId{0};
        int64_t revision{0};
    };
    using ArchivedRecords = std::map<int64_t, Archived>;
    ArchivedRecords ReadArchived(const Store& s) {
        ArchivedRecords out;
        const auto text = profile.DeviceValue(deviceKey, "syncml-archived:" + s.scope);
        for (const char* at = text.c_str(); *at;) {
            char* end = nullptr;
            int64_t n[3];
            for (auto& value : n) {
                value = std::strtoll(at, &end, 10);
                if (end == at || (*end != ':' && *end != ',')) throw std::runtime_error("The phone's sync state is damaged.");
                at = end + 1;
            }
            out[n[0]] = {uint32_t(n[1]), n[2]};
        }
        return out;
    }
    void SaveArchived(const Store& s, const ArchivedRecords& archived) {
        std::string text, error;
        for (const auto& [record, a] : archived)
            text += std::to_string(record) + ":" + std::to_string(a.phoneId) + ":" + std::to_string(a.revision) + ",";
        const auto name = "syncml-archived:" + s.scope;
        if (text != profile.DeviceValue(deviceKey, name)) Check(profile.SetDeviceValue(deviceKey, name, text, &error), error);
    }

    // Whether a full list really is one. Some phones only send changes whatever they're asked.
    bool Whole(const Store& s, const std::map<uint32_t, PimLink>& links, const Kept& kept) {
        if (!s.slow) return false;
        if (s.sendsAll) return true;
        bool all = true, any = false;
        for (const auto& [id, link] : links) {
            const auto item = s.items.find(id);
            if (item != s.items.end() && !item->second.deleted) {
                any = true;
                if (item->second.text == link.guestHash) return true;  // it had no reason to send this one
                continue;
            }
            const auto local = profile.FindPimRecord(link.recordId);
            if (!kept.count(link.recordId) && local && !local->deleted && !local->archived) all = false;
        }
        for (const auto& [record, row] : kept)
            if (row.codec == keptMissing) all = false;
        return all && any;
    }

    // Names a change for this phone and store only, and doesn't give away what a private record says.
    static std::string Name(const Store& s, const std::string& id) { return Hash(s.scope + "\n" + id); }
    std::optional<SyncDecision> Choice(const Store& s, const SyncChange& change) const {
        const auto it = choices.find(Name(s, change.id));
        return it == choices.end() ? std::nullopt : std::optional(it->second);
    }
    void Wait(Store& s, SyncMlWaiting::Why why, SyncChange change, uint32_t phoneId, const std::string& copy, bool mayBeThere = false,
              const std::string& text = {}) {
        change.id = Name(s, change.id);
        change.held = true;
        RedactSyncChange(change);
        PhoneWait w;
        w.why = int(why);
        w.kind = int(change.kind);
        for (const auto decision : change.allowed) w.allowed |= 1u << int(decision);
        w.record = change.computer->id;
        w.revision = change.computer->revision;
        w.phoneId = phoneId;
        w.mayBeThere = mayBeThere;
        w.id = change.id;
        if (!copy.empty()) w.phoneRevision = Name(s, copy);
        w.text = text;
        s.waits += WritePhoneWait(w);
        result.waiting.push_back({why, s.info->name, std::move(change), phoneId, w.phoneRevision, mayBeThere});
    }
    // For a store that isn't synced: what waits there as the last sync left it, and the choices nobody looked at. What's
    // off in the sync settings isn't listed.
    static void LeftOut(SyncProfile& profile, const std::string& deviceKey, const std::string& scope, const std::string& name,
                        const std::map<std::string, SyncDecision>& choices, SyncMlResult& result) {
        for (const auto& w : ReadPhoneWaits(profile.DeviceValue(deviceKey, phoneWaits + scope))) {
            if (choices.count(w.id)) result.untried.insert(w.id);
            const auto kind = PimKind(w.kind);
            const auto local = profile.FindPimRecord(w.record);
            if (!local || local->deleted || local->archived || profile.GetPimAction(deviceKey, kind) == PimAction::skip) continue;
            SyncMlWaiting out;
            out.why = SyncMlWaiting::Why(w.why);
            PimRecord guest;
            if (out.why == SyncMlWaiting::Why::match) {
                ReadVItem(w.text, guest);
                out.change = PossibleChange(*local, guest, w.phoneId);
            } else {
                out.change.computer = *local;
                out.change.what = out.why == SyncMlWaiting::Why::unsure ? SyncChange::What::add : SyncChange::What::remove;
                if (out.why == SyncMlWaiting::Why::unsure) out.change.to = SyncSide::device;
            }
            out.change.kind = kind;
            out.change.id = w.id;
            out.change.held = true;
            out.change.allowed.clear();
            // Once the record has changed, the next sync of the store asks again.
            for (const auto decision : {SyncDecision::defer, SyncDecision::handheld, SyncDecision::computer, SyncDecision::both})
                if (decision == SyncDecision::defer || (local->revision == w.revision && (w.allowed >> int(decision) & 1)))
                    out.change.allowed.push_back(decision);
            RedactSyncChange(out.change);
            out.store = name;
            out.phoneId = w.phoneId;
            out.phoneRevision = w.phoneRevision;
            out.mayBeThere = w.mayBeThere;
            result.waiting.push_back(std::move(out));
        }
    }

    // It waits for an answer about the item that has its ID.
    static bool InDoubt(const PimHeld& row) { return row.codec == keptChanged; }
    static bool Listed(const Store& s, const PimHeld& row) {
        const auto item = s.items.find(PhoneId(row));
        return item != s.items.end() && !item->second.deleted;
    }
    SyncChange KeptChange(const Store& s, const PimRecord& local, const PimHeld& row) const {
        SyncChange c;
        c.kind = local.kind;
        c.what = SyncChange::What::remove;
        c.computer = local;
        c.id = "gone:" + std::to_string(local.id) + ":" + std::to_string(local.revision) + ":" + row.clientId + ":" + row.codec +
               ":" + Hash(row.baseHash);
        c.allowed = {SyncDecision::defer};
        if (InDoubt(row) && Listed(s, row)) return c;  // asked about with its item
        if (allowDeletes) c.allowed.push_back(SyncDecision::handheld);
        else c.why = SyncChange::Why::deletes;
        if (!s.info->receiveOnly) c.allowed.push_back(SyncDecision::computer);
        return c;
    }
    void WaitMatch(Store& s, std::vector<SyncChange> asked, const PimRecord& local, const PimRecord& guest, uint32_t id) {
        // The record already waits with another item, so this one can't be settled yet.
        if (asked.empty()) {
            asked.push_back(PossibleChange(local, guest, id));
            asked[0].allowed = {SyncDecision::defer};
        }
        for (auto& c : asked) {
            if (s.info->receiveOnly)
                c.allowed.erase(std::remove(c.allowed.begin(), c.allowed.end(), SyncDecision::computer), c.allowed.end());
            const auto copy = "copy:" + c.id.substr(c.id.rfind(':') + 1);
            Wait(s, SyncMlWaiting::Why::match, std::move(c), id, copy, false, s.items.at(id).text);
        }
    }

    void Merge(Store& s, SyncJudge* decisions) {
        std::string error;
        std::map<uint32_t, PimLink> links;
        for (auto& link : profile.PimLinks(s.scope, error)) links.emplace(link.guestId, std::move(link));
        Check(error.empty(), error);
        Kept kept;
        bool whole = false;
        ArchivedRecords archived;
        nowLinked.clear();
        if (!separate) {
            archived = ReadArchived(s);
            for (const auto id : s.archived)
                if (const auto link = links.find(id); link != links.end() && !s.items.count(id))
                    archived[link->second.recordId] = {id, link->second.revision};
        }
        if (separate) {
            kept = ReadKept(s);
            // An item that's back under its old ID.
            for (auto it = kept.begin(); it != kept.end();) {
                const auto [record, row] = *it++;
                const auto id = PhoneId(row);
                const auto item = s.items.find(id);
                const auto local = profile.FindPimRecord(record);
                const auto link = links.find(id);
                const bool linked = link != links.end() && link->second.recordId == record;
                const bool back = item != s.items.end() && !item->second.deleted && (linked || link == links.end()) &&
                                  (InDoubt(row) ? SameItem(row.baseHash, item->second.text) : StillItem(row.baseHash, item->second.text));
                if (local && !back) continue;
                Drop(s, kept, record);
                if (!local || linked) continue;
                const PimLink again{id, record, row.baseRevision, row.baseHash};
                Check(profile.SavePimLink(s.scope, again, error), error);
                links.emplace(id, again);
            }
            whole = Whole(s, links, kept);
            // There's no item in doubt any more: it's gone as well, can't be compared or has a record of its own.
            for (auto& [record, row] : kept) {
                if (!InDoubt(row)) continue;
                const auto item = s.items.find(PhoneId(row));
                PimRecord now;
                if (item == s.items.end() ? !whole
                                          : !item->second.deleted && !links.count(item->first) &&
                                                ReadVItem(item->second.text, now) == VItem::mapped && now.kind == row.kind)
                    continue;
                row.codec = keptMissing;
                Check(profile.SaveHeldChange(s.scope, row, error), error);
            }
        }
        std::set<int64_t> matched;
        std::vector<uint32_t> unlinked;
        const auto action = [&](PimKind kind) {
            return Action(s, kind);
        };
        // The phone no longer has the item. A record changed in the profile goes back as a new one.
        const auto deletedOnPhone = [&](const PimLink& link, const PimRecord& local) {
            Unlink(s, link.guestId);
            const bool gone = local.deleted || local.archived;
            const auto act = action(local.kind);
            if (!gone && (act == PimAction::desktopOverwrites ||
                          (act == PimAction::synchronize && local.revision != link.revision)))
                return;
            matched.insert(local.id);
            if (!gone) DeleteLocal(local);
        };

        for (const auto& [id, link] : links) {
            const auto found = profile.FindPimRecord(link.recordId);
            const auto item = s.items.find(id);
            const bool present = item != s.items.end() && !item->second.deleted;
            if (!found) {
                Unlink(s, id);
                if (present) unlinked.push_back(id);
                continue;
            }
            const auto& local = *found;
            const auto act = action(local.kind);
            if (act == PimAction::skip) {
                matched.insert(local.id);
                continue;
            }
            const bool gone = local.deleted || local.archived;
            const bool localChanged = local.revision != link.revision;
            const bool overwrite = act == PimAction::desktopOverwrites;
            const bool edited = present && s.edited.count(Hash(std::to_string(id) + "\n" + item->second.text));
            if (separate) {
                // Not the item the record belongs to any more: it was deleted, isn't listed or its ID has another one.
                PimRecord now;
                const auto state = present ? ReadVItem(item->second.text, now) : VItem::unreadable;
                bool missing = present ? state != VItem::unreadable && now.kind != local.kind : s.slow, doubt = false;
                if (present && !missing && !edited && (s.slow || item->second.added)) {
                    const bool still = StillItem(link.guestHash, item->second.text);
                    // It may be the same one with another name, or edited since the phone lost its anchor.
                    if (act == PimAction::synchronize && s.slow && state == VItem::mapped)
                        doubt = !still || (!s.trusted && !SameItem(link.guestHash, item->second.text));
                    missing = !still && !doubt;
                }
                if (missing || doubt || kept.count(local.id)) {
                    if (!kept.count(local.id)) Keep(s, kept, link, local.kind, doubt ? keptChanged : keptMissing);
                    Unlink(s, id);
                    if (present) unlinked.push_back(id);
                    continue;
                }
            }
            if (const auto mark = archived.find(local.id); mark != archived.end()) {
                const bool still = present && StillItem(link.guestHash, item->second.text);
                if (gone || overwrite || still || mark->second.phoneId != id ||
                    (localChanged && act == PimAction::synchronize && !present)) {
                    archived.erase(mark);
                } else {
                    matched.insert(local.id);
                    // Another item has the ID now.
                    if (present) Unlink(s, id), unlinked.push_back(id);
                    continue;
                }
            }
            if (!present) {
                if (item != s.items.end() || (s.slow && s.trusted)) {
                    deletedOnPhone(link, local);
                } else if (s.slow) {
                    Unlink(s, id);
                } else {
                    matched.insert(local.id);
                    if (gone) DeleteGuest(s, local.kind, id);
                    else if (localChanged) Push(s, local, id, link.guestHash, overwrite);
                }
                continue;
            }
            const auto& text = item->second.text;
            PimRecord guest, before;
            const auto state = ReadVItem(text, guest);
            if (state == VItem::unreadable) {
                matched.insert(local.id);
                PhoneOnly(local.kind);
                continue;
            }
            if (guest.kind != local.kind) {
                if (s.slow && !s.trusted) Unlink(s, id);
                else deletedOnPhone(link, local);
                unlinked.push_back(id);
                continue;
            }
            // With separate stores what's left here is the same item, and one in doubt waits.
            if (s.slow && !s.trusted && (!separate || act != PimAction::synchronize) && !SameVItem(link.guestHash, text)) {
                Unlink(s, id);
                unlinked.push_back(id);
                continue;
            }
            const bool known = ReadVItem(link.guestHash, before) == VItem::mapped;
            const bool guestChanged = !known || VItemKey(before) != VItemKey(guest);
            matched.insert(local.id);
            if (overwrite) {
                if (gone) DeleteGuest(s, local.kind, id);
                else Push(s, local, id, text, true);
            } else if (state == VItem::deviceOnly) {
                PhoneOnly(local.kind);
                if (gone && text != link.guestHash) Unlink(s, id);
                else if (gone) DeleteGuest(s, local.kind, id);
                else Check(profile.SavePimLink(s.scope, {id, local.id, link.revision, text}, error), error);
            } else if (act == PimAction::handheldOverwrites) {
                if (guestChanged || localChanged || gone) SaveIncoming(s, id, guest, text, local, nullptr);
                else Link(s, id, local, text);
            } else if (!guestChanged) {
                if (gone) DeleteGuest(s, local.kind, id);
                else if (localChanged) Push(s, local, id, text, false);
                else if (text != link.guestHash) Link(s, id, local, text);
            } else if (!localChanged || gone) {
                SaveIncoming(s, id, guest, text, local, known ? &before : nullptr);
            } else if (VItemDeviceKey(guest) == VItemDeviceKey(local)) {
                Link(s, id, local, text);
            } else {
                // Both changed: the phone's version becomes a new profile record, the profile's goes over
                // as a new item.
                PimRecord copy = local;
                copy.id = copy.revision = 0;
                SaveIncoming(s, id, guest, text, copy, nullptr);
                matched.erase(local.id);
                ++result.counts[local.kind].conflicts;
            }
        }
        for (const auto& [id, item] : s.items)
            if (!item.deleted && !links.count(id)) unlinked.push_back(id);

        for (auto it = kept.begin(); it != kept.end();) {
            const auto [record, row] = *it++;
            const auto local = profile.FindPimRecord(record);
            if (action(local->kind) == PimAction::skip) continue;
            if (local->deleted || local->archived) {
                // Gone on both sides, unless the list may have left it out.
                if (row.codec != keptMissing || whole) Drop(s, kept, record);
                continue;
            }
            if (InDoubt(row) && Listed(s, row)) continue;  // asked about with its item
            const auto change = KeptChange(s, *local, row);
            const auto choice = Choice(s, change);
            const bool fits = choice && change.Allows(*choice);
            if (fits) result.used.insert(Name(s, change.id));
            if (fits ? *choice == SyncDecision::handheld
                     : allowDeletes && row.codec == keptDeleted && local->revision == row.baseRevision) {
                DeleteLocal(*local);
                Drop(s, kept, record);
            } else if (fits && *choice == SyncDecision::computer) {
                Drop(s, kept, record);  // and it goes out as a new one
            }
        }

        // Records in the profile that have no item on the phone.
        std::vector<PimRecord> records;
        std::multimap<std::string, size_t> byKey;
        std::set<int64_t> linked;
        for (const auto& link : profile.PimLinks(s.scope, error)) linked.insert(link.recordId);
        Check(error.empty(), error);
        for (const auto kind : s.info->kinds) {
            if (action(kind) == PimAction::skip) continue;
            std::vector<PimRecord> some;
            Check(profile.ReadPimRecords(kind, false, some, error), error);
            for (auto& r : some)
                if (!r.archived && !matched.count(r.id) && !linked.count(r.id)) {
                    byKey.emplace(VItemDeviceKey(r), records.size());
                    records.push_back(std::move(r));
                }
        }
        std::map<uint32_t, int64_t> waits;  // the records in doubt, by the phone's ID
        for (const auto& [record, row] : kept)
            if (InDoubt(row)) waits.emplace(PhoneId(row), record);
        std::map<uint32_t, PimRecord> unmatched;
        for (const auto id : unlinked) {
            const auto& text = s.items.at(id).text;
            PimRecord guest;
            const auto state = ReadVItem(text, guest);
            if (state == VItem::unreadable) {
                // Without an item type, charge the first enabled kind of this store.
                const auto enabled = std::find_if(s.actions.begin(), s.actions.end(),
                                                  [](const auto& a) { return a.second != PimAction::skip; });
                if (enabled == s.actions.end()) ++result.phoneOnly;
                else PhoneOnly(enabled->first);
                continue;
            }
            const auto act = action(guest.kind);
            if (act == PimAction::skip) {
                if (separate && !s.actions.count(guest.kind)) ++result.phoneOnly;  // it isn't meant for this store
                continue;
            }
            if (state == VItem::mapped) {
                if (const auto same = byKey.find(VItemDeviceKey(guest)); same != byKey.end()) {
                    auto& r = records[same->second];
                    Link(s, id, r, text);
                    matched.insert(r.id);
                    Drop(s, kept, r.id);
                    byKey.erase(same);
                    continue;
                }
            }
            if (act == PimAction::desktopOverwrites) DeleteGuest(s, guest.kind, id);
            else if (state == VItem::deviceOnly) PhoneOnly(guest.kind);
            else if (act == PimAction::synchronize) unmatched.emplace(id, std::move(guest));
            else SaveIncoming(s, id, guest, text, PimRecord{}, nullptr);
        }
        PimRecovery recovery;
        for (const auto& r : records)
            if (!matched.count(r.id) && action(r.kind) == PimAction::synchronize) recovery.Add(r);
        SyncJudge judge;
        judge.decideMatch = [&](const SyncChange& change) {
            const auto choice = Choice(s, change).value_or(SyncDecision::defer);
            return s.info->receiveOnly && choice == SyncDecision::computer ? SyncDecision::defer : choice;
        };
        if (separate) decisions = &judge;
        // First those that only wait for this item.
        std::vector<std::pair<uint32_t, const PimRecord*>> order;
        for (const auto& [id, guest] : unmatched)
            if (const auto record = waits.find(id); record != waits.end() && kept.count(record->second))
                for (const auto& r : records)
                    if (r.id == record->second && r.kind == guest.kind && action(r.kind) == PimAction::synchronize) order.push_back({id, &r});
        std::set<uint32_t> first;
        for (const auto& [id, r] : order) first.insert(id);
        for (const auto& [id, guest] : unmatched)
            if (!first.count(id)) order.push_back({id, nullptr});
        for (const auto& [id, known] : order) {
            const auto& guest = unmatched.at(id);
            const auto& text = s.items.at(id).text;
            judge.changes.clear();
            auto [decision, local] = known ? recovery.Ask(id, guest, *known, judge) : recovery.Find(id, guest, decisions);
            // The profile's version can't go to the phone.
            if (s.info->receiveOnly && decision == SyncDecision::computer) decision = SyncDecision::defer;
            if (separate && local) {
                for (const auto& c : judge.changes)
                    if (const auto choice = Choice(s, c);
                        choice && (decision == SyncDecision::defer ? *choice == decision : c.Allows(*choice)))
                        result.used.insert(Name(s, c.id));
                if (decision == SyncDecision::defer) WaitMatch(s, judge.changes, *local, guest, id);
                else if (decision == SyncDecision::handheld || (known && decision == SyncDecision::both)) Drop(s, kept, local->id);
            }
            if (decision == SyncDecision::computer || decision == SyncDecision::handheld)
                Check(recovery.Remember(profile, local->id, error), error);
            if (decision == SyncDecision::defer) {
                // The phone may omit unchanged items on the next incremental sync.
                Full(s, "A possible match is waiting for an answer.");
                ++result.details[guest.kind].deferred;
            } else if (decision == SyncDecision::handheld) {
                SaveIncoming(s, id, guest, text, *local, nullptr);
                matched.insert(local->id);
            } else if (decision == SyncDecision::computer) {
                const auto before = writes.size();
                const auto unsupported = result.pcOnly;
                const bool waited = kept.count(local->id);
                Push(s, *local, id, text, false);
                matched.insert(local->id);
                // An unsupported or refused replacement has no link to retry against.
                if (result.pcOnly != unsupported) Full(s, "The phone didn't take the version that was chosen.");
                if (writes.size() != before) writes.back().recovery = true, writes.back().kept = waited;
                else if (result.pcOnly == unsupported) Drop(s, kept, local->id);
            } else {
                const auto added = SaveIncoming(s, id, guest, text, PimRecord{}, nullptr);
                Check(recovery.Remember(profile, added, error), error);
                if (decision == SyncDecision::both) ++result.counts[guest.kind].conflicts;
            }
        }
        for (const auto& r : records) {
            const auto waiting = kept.find(r.id);
            const bool doubt = waiting != kept.end() && InDoubt(waiting->second);
            // It may be the item it looks like, or one from an add that wasn't answered.
            if (separate && recovery.Held(r.id) && (!doubt || (!whole && s.unsure.Has(r.id)))) s.nextUnsure.ids.insert(r.id);
            if (matched.count(r.id) || recovery.Held(r.id)) continue;
            if (action(r.kind) != PimAction::desktopOverwrites)
                if (const auto mark = archived.find(r.id); mark != archived.end()) {
                    if (mark->second.revision == r.revision) continue;
                    archived.erase(mark);
                }
            auto& detail = result.details[r.kind];
            if (const auto row = kept.find(r.id); row != kept.end()) {
                using Why = SyncMlWaiting::Why;
                const bool edited = r.revision != row->second.baseRevision;
                const auto& how = row->second.codec;
                if (doubt) Full(s, "A possible match is waiting for an answer.");
                const auto why = how == keptMissing || doubt ? Why::missing
                                 : how == keptArchived ? Why::archived
                                 : edited              ? Why::edited
                                                       : Why::deleted;
                ++(why == Why::missing || (why == Why::edited && allowDeletes) ? detail.deferred : detail.skipped);
                Wait(s, why, KeptChange(s, r, row->second), PhoneId(row->second), row->second.baseHash, why == Why::missing && !whole);
                if (!whole && s.unsure.Has(r.id)) s.nextUnsure.ids.insert(r.id);
                continue;
            }
            if (separate && !whole && s.unsure.Has(r.id)) {
                SyncChange c;
                c.kind = r.kind;
                c.what = SyncChange::What::add;
                c.to = SyncSide::device;
                c.computer = r;
                c.id = "unsure:" + std::to_string(r.id) + ":" + std::to_string(r.revision);
                c.allowed = {SyncDecision::defer};
                if (!s.info->receiveOnly) c.allowed.push_back(SyncDecision::computer);
                const auto choice = Choice(s, c);
                const bool fits = choice && c.Allows(*choice);
                if (fits) result.used.insert(Name(s, c.id));
                if (!fits || *choice != SyncDecision::computer) {
                    if (s.unsure.all) s.nextUnsure.all = true;
                    else s.nextUnsure.ids.insert(r.id);
                    if (s.why.empty()) s.why = "An item may already be on the phone from an earlier sync.";
                    ++detail.deferred;
                    Wait(s, SyncMlWaiting::Why::unsure, std::move(c), 0, {});
                    continue;
                }
            }
            if (action(r.kind) == PimAction::handheldOverwrites) DeleteLocal(r);
            else Push(s, r, 0, "", false);
        }
        if (separate) return;
        for (const auto record : nowLinked) archived.erase(record);
        for (auto it = archived.begin(); it != archived.end();) {
            const auto r = profile.FindPimRecord(it->first);
            it = r && !r->deleted && !r->archived ? std::next(it) : archived.erase(it);
        }
        SaveArchived(s, archived);
    }

    // Why the next sync of a store compares everything, from what the profile has. Empty if it may not have to.
    static std::string NextIsFull(SyncProfile& profile, const std::string& deviceKey, const std::string& scope) {
        const auto value = [&](const char* name) { return profile.DeviceValue(deviceKey, name + scope); };
        const auto why = value("syncml-why:");
        if (!value("syncml-unsure:").empty()) return why.empty() ? mayBeThere : why;
        if (!value("syncml-anchor:").empty()) return {};
        if (!why.empty()) return why;
        return value("syncml-kinds:").empty() ? "It hasn't been synced before." : "The last sync left something open.";
    }

    void MergeAll(SyncJudge* decisions) {
        // Without a Sync, the phone's missing items would look like deleted ones.
        for (const auto& [name, store] : stores)
            if (!store.synced) throw std::runtime_error("The phone ended the sync without sending its " + name + ".");
            else if (store.announced && *store.announced > store.received)
                throw std::runtime_error("The phone sent fewer items than it said for its " + name + ".");
        if (separate) Prepare();
        std::string error;
        Check(profile.BeginPimChange(error), error);
        open = true;
        for (auto& [name, store] : stores) Merge(store, decisions);
        for (const auto& w : writes)
            if (w.store->info->receiveOnly) throw std::logic_error("A receive only store has changes for the phone.");
        std::stable_sort(writes.begin(), writes.end(),
                         [](const Write& a, const Write& b) { return a.command[0] == 'D' && b.command[0] != 'D'; });
        // A Map can name either kind of ID, so a new item's number is never one of the phone's in this session.
        std::set<uint32_t> used;
        for (const auto& w : writes) used.insert(w.phoneId);
        uint32_t next = 0;
        for (auto& w : writes) {
            if (w.command[0] != 'A') continue;
            while (used.count(++next)) {}
            w.pcId = std::to_string(next);
        }
        merged = true;
    }

    void Finish(const std::string& deviceKey) {
        for (auto& w : writes) {
            const bool add = w.command[0] == 'A', remove = w.command[0] == 'D';
            auto& counts = result.counts[w.kind];
            if (!w.accepted || (add && !w.phoneId)) {
                // A change without an answer, or an item without its ID, is found again by a full sync.
                if (!w.answered) Full(*w.store, "The phone didn't answer for every change.");
                else if (w.accepted) Full(*w.store, "The phone didn't say which item it made of a new one.");
                else if (remove) Full(*w.store, "The phone refused a deletion.");
                else if (w.recovery) Full(*w.store, "The phone didn't take the version that was chosen.");
                if (add && (!w.answered || w.accepted)) w.store->nextUnsure.ids.insert(w.record);
                ++result.refused;
                ++result.details[w.kind].refused;
            } else if (remove) {
                Unlink(*w.store, w.phoneId);
                ++counts.deleted;
            } else {
                PimRecord r;
                r.id = w.record;
                r.revision = w.revision;
                Link(*w.store, w.phoneId, r, w.view);
                std::string error;
                if (w.kept) Check(profile.RemoveHeldChange(w.store->scope, w.record, error), error);
                ++counts.uploaded;
            }
        }
        std::string error;
        for (const auto& [name, s] : stores) {
            std::string kinds;
            for (const auto& [kind, act] : s.actions) {
                if (act == PimAction::skip) continue;
                kinds += std::string(kinds.empty() ? "" : ",") + PimKindName(kind);
                Check(profile.FinishPimAction(deviceKey, kind, act, error), error);
            }
            // With everything left alone the phone's changes weren't taken, so they aren't marked as seen.
            const auto anchor = s.forceSlow || kinds.empty() ? std::string() : s.next;
            Check(profile.SetDeviceValue(deviceKey, "syncml-anchor:" + s.scope, anchor, &error), error);
            Check(profile.SetDeviceValue(deviceKey, "syncml-kinds:" + s.scope, kinds, &error), error);
            // A kind that's off now wasn't compared, so what was unsure about it stays.
            auto unsure = s.nextUnsure;
            if (s.unsure.Any() && std::any_of(s.actions.begin(), s.actions.end(),
                                              [](const auto& a) { return a.second == PimAction::skip; })) {
                unsure.all |= s.unsure.all;
                for (const auto id : s.unsure.ids)
                    if (const auto r = profile.FindPimRecord(id); r && Action(s, r->kind) == PimAction::skip) unsure.ids.insert(id);
            }
            if (separate) {
                Check(profile.SetDeviceValue(deviceKey, "syncml-unsure:" + s.scope, unsure.Text(), &error), error);
                Check(profile.SetDeviceValue(deviceKey, "syncml-edited:" + s.scope, "", &error), error);
            }
            const bool full = s.forceSlow || (separate && unsure.Any());
            const std::string why = !full ? "" : s.why.empty() ? mayBeThere : s.why;
            if (full) result.compareAll[name] = why;
            if (!separate) continue;
            // For a sync that leaves this store out.
            Check(profile.SetDeviceValue(deviceKey, "syncml-why:" + s.scope, why, &error), error);
            Check(profile.SetDeviceValue(deviceKey, phoneWaits + s.scope, s.waits, &error), error);
        }
        if (!phone.empty()) Check(profile.SetDeviceValue(deviceKey, "syncml-phone:" + scope, phone, &error), error);
        Check(profile.CommitPimChange(error), error);
        open = prepared = false;
    }
};

SyncMlServer::SyncMlServer(SyncProfile& profile, std::string deviceKey, std::string scope, std::vector<SyncMlStore> stores,
                           Progress progress)
    : profile(profile), deviceKey(std::move(deviceKey)), scope(std::move(scope)), stores(std::move(stores)),
      progress(std::move(progress)) {}

SyncMlServer::~SyncMlServer() = default;

void SyncMlServer::Stop() {
    if (session) session->Stop(&result);
    session.reset();
    if (!separateStores) return;
    for (const auto& store : stores) {
        if (Finished(store.name) || result.compareAll.count(store.name)) continue;
        if (const auto why = Session::NextIsFull(profile, deviceKey, scope + "/syncml/" + store.name); !why.empty())
            result.compareAll[store.name] = why;
    }
}

void SyncMlServer::Leave(const std::string& name, const std::string& why) {
    const bool again = !result.left.emplace(name, why).second;
    const auto its = scope + "/syncml/" + name;
    if (const auto full = Session::NextIsFull(profile, deviceKey, its); !full.empty()) result.compareAll[name] = full;
    if (!again) Session::LeftOut(profile, deviceKey, its, name, choices, result);
}

void SyncMlServer::LeaveRest(const std::string& why) {
    Stop();
    for (const auto& store : stores)
        if (!Finished(store.name) && !result.left.count(store.name)) Leave(store.name, why);
}

bool SyncMlServer::Writing() const { return session && session->merged && session->sent; }

bool SyncMlServer::Wanted(SyncProfile& profile, const std::string& deviceKey, const SyncMlStore& store) {
    return std::any_of(store.kinds.begin(), store.kinds.end(),
                       [&](PimKind kind) { return profile.GetPimAction(deviceKey, kind) != PimAction::skip; });
}

void SyncMlServer::AddLeftOut(SyncProfile& profile, const std::string& deviceKey, const std::string& scope, const std::vector<SyncMlStore>& synced,
                              const std::map<std::string, SyncDecision>& choices, SyncMlResult& result) {
    const auto prefix = phoneWaits + scope + "/syncml/";
    std::string error;
    for (const auto& key : profile.DeviceValueNames(deviceKey, prefix, error)) {
        const auto name = key.substr(prefix.size());
        if (std::any_of(synced.begin(), synced.end(), [&](const SyncMlStore& s) { return s.name == name; })) continue;
        const auto before = result.waiting.size();
        const auto its = scope + "/syncml/" + name;
        Session::LeftOut(profile, deviceKey, its, name, choices, result);
        if (result.waiting.size() == before) continue;
        if (const auto why = Session::NextIsFull(profile, deviceKey, its); !why.empty()) result.compareAll[name] = why;
    }
}

bool SyncMlServer::Finished(const std::string& store) const { return finished.count(store) != 0; }

void SyncMlServer::ReplySent() {
    if (!session) return;
    while (session->delivered < session->sent)
        ++result.unconfirmed[session->writes[session->delivered++].kind];
}

std::string SyncMlServer::Handle(const std::string& request) {
    // A request after a reply also covers transports that only call Handle.
    ReplySent();
    try {
        SyncMlNode root;
        std::string error;
        if (!ParseSyncMlXml(request, root, error)) throw std::runtime_error("The phone's message can't be read: " + error);
        const auto* header = root.Find("SyncHdr");
        const auto* body = root.Find("SyncBody");
        if (root.name != "SyncML" || !header || !body) throw std::runtime_error("The phone's message isn't SyncML.");
        const auto protocol = header->Text("VerProto");
        if (protocol != "SyncML/1.0" && protocol != "SyncML/1.1")
            throw std::runtime_error("The phone uses a SyncML version Frond doesn't know.");
        const bool first = protocol == "SyncML/1.0";
        const auto sessionId = header->Text("SessionID"), messageId = header->Text("MsgID");
        if (!session || session->id != sessionId) {
            // A phone that starts over sends the last session's changes again.
            Stop();
            session = std::make_unique<Session>(profile, deviceKey, scope);
            session->id = sessionId;
            session->separate = separateStores;
            session->allowDeletes = allowProfileDeletes;
            session->choices = choices;
        } else if (session->lastMessage == messageId) {
            return session->lastReply;
        }
        auto& s = *session;
        s.lastMessage = messageId;
        const int reply = ++s.replies;
        if (uint32_t size; ParseId(header->Text("Meta/MaxMsgSize"), size)) s.maxMessage = std::max(size, 8192u);

        int command = 0;
        std::string statuses, content;
        const auto status = [&](const std::string& ref, const std::string& name, int code, const std::string& target,
                                const std::string& source, const std::string& extra = {}) {
            statuses += "<Status>" + Element("CmdID", std::to_string(++command)) + Element("MsgRef", messageId) +
                        Element("CmdRef", ref) + Element("Cmd", name) +
                        (target.empty() ? "" : Element("TargetRef", target)) +
                        (source.empty() ? "" : Element("SourceRef", source)) + Element("Data", std::to_string(code)) + extra +
                        "</Status>";
        };
        const std::string meta = " xmlns='syncml:metinf'";
        const auto me = header->Text("Target/LocURI"), phone = header->Text("Source/LocURI");
        if (separateStores && s.phone.empty()) {
            const auto kept = profile.DeviceValue(deviceKey, "syncml-phone:" + scope);
            if (phone.empty() && !kept.empty()) throw SyncMlRefusal("The phone didn't say which one it is.");
            // Hashed, as it's often the IMEI.
            if (!phone.empty()) s.phone = Hash(phone);
            if (!kept.empty() && kept != s.phone) throw SyncMlRefusal("This key belongs to another phone.");
        }
        status("0", "SyncHdr", header->Find("Cred") ? 212 : 200, me, phone);

        const auto find = [&](const std::string& name) -> const SyncMlStore* {
            for (const auto& store : stores)
                if (store.name == name || (separateStores && Bare(store.name) == Bare(name))) return &store;
            return nullptr;
        };
        // Before the merge only, as the writes point to their stores.
        const auto leave = [&](const std::string& name, const std::string& why) {
            Leave(name, why);  // first, as why can be the store's own
            s.stores.erase(name);
            s.left = true;
        };
        const auto refused = [](const std::string& code) { return "The phone refused it (" + code + ")."; };

        // 508 to the Alerts that asked for the sync: the phone doesn't know what it had before.
        std::set<std::string> forgot;
        for (const auto& c : body->children)
            if (uint32_t number; separateStores && !ownSessions && reply == 1 && c.name == "Status" && c.Text("Cmd") == "Alert" &&
                                 c.Text("Data") == "508" &&
                                 c.Text("MsgRef") == "1" && ParseId(c.Text("CmdRef"), number) && number && number <= stores.size())
                forgot.insert(stores[number - 1].name);

        bool last = false, alerted = false, described = false;
        for (const auto& c : body->children) {
            const auto ref = c.Text("CmdID");
            if (c.name == "Final") {
                last = true;
            } else if (c.name == "Put") {
                status(ref, c.name, 200, "", c.Text("Item/Source/LocURI"));
            } else if (c.name == "Get") {
                const std::string path = first ? "./devinf10" : "./devinf11";
                // Once a message, or the reply grows far past it.
                if (std::exchange(described, true)) {
                    status(ref, c.name, 406, path, "");
                    continue;
                }
                status(ref, c.name, 200, path, "");
                std::string info = "<DevInf xmlns='syncml:devinf'>" + Element("VerDTD", first ? "1.0" : "1.1") +
                                   "<Man>Frond</Man><Mod>Sync Manager</Mod><DevID>frond</DevID><DevTyp>workstation</DevTyp>";
                for (const auto& store : stores) {
                    const auto type = Element("CTType", store.type) + Element("VerCT", store.version);
                    info += "<DataStore>" + Element("SourceRef", store.name) + "<Rx-Pref>" + type + "</Rx-Pref><Tx-Pref>" + type +
                            "</Tx-Pref><SyncCap><SyncType>1</SyncType><SyncType>2</SyncType></SyncCap></DataStore>";
                }
                content += "<Results>" + Element("CmdID", std::to_string(++command)) + Element("MsgRef", messageId) +
                           Element("CmdRef", ref) + "<Meta><Type" + meta +
                           ">application/vnd.syncml-devinf+xml</Type></Meta><Item>" + Location("Source", path) + "<Data>" + info +
                           "</DevInf></Data></Item></Results>";
            } else if (c.name == "Alert") {
                const auto code = c.Text("Data");
                if (code == "222") {
                    status(ref, c.name, 200, "", "");
                    continue;
                }
                const auto target = c.Text("Item/Target/LocURI"), source = c.Text("Item/Source/LocURI");
                const auto* info = find(target);
                if (!info || (code != "200" && code != "201") || s.merged || result.left.count(info->name)) {
                    status(ref, c.name, info ? 406 : 404, target, source);
                    if (info && result.left.count(info->name)) s.left = true;
                    if (info && separateStores && !s.merged) leave(info->name, "The phone asked for another type of sync (" + code + ").");
                    continue;
                }
                const auto& name = info->name;
                alerted = true;
                Session::Store store;
                store.info = info;
                store.client = source;
                store.target = target;
                store.scope = scope + "/syncml/" + name;
                store.next = c.Text("Item/Meta/Anchor/Next");
                const auto kept = profile.DeviceValue(deviceKey, "syncml-anchor:" + store.scope);
                const auto kinds = "," + profile.DeviceValue(deviceKey, "syncml-kinds:" + store.scope) + ",";
                const auto before = c.Text("Item/Meta/Anchor/Last");
                store.trusted = !kept.empty() && kept == before && !forgot.count(name);
                store.sendsAll = code == "201" || before.empty();
                bool full = !store.trusted;
                for (const auto kind : info->kinds) {
                    const auto action = store.actions[kind] = profile.GetPimAction(deviceKey, kind);
                    if (action == PimAction::desktopOverwrites || action == PimAction::handheldOverwrites ||
                        (action == PimAction::synchronize && kinds.find("," + std::string(PimKindName(kind)) + ",") == std::string::npos))
                        full = true;
                }
                if (separateStores && !profile.DeviceValue(deviceKey, "syncml-unsure:" + store.scope).empty()) full = true;
                store.slow = full || code == "201";
                const auto anchor = "<Next>" + EscapeXml(store.next) + "</Next></Anchor>";
                // 508 with a slow Alert makes the phone send everything.
                status(ref, c.name, store.slow && code == "200" ? 508 : 200, target, source,
                       "<Item><Data><Anchor" + meta + ">" + anchor + "</Data></Item>");
                content += "<Alert>" + Element("CmdID", std::to_string(++command)) +
                           Element("Data", store.slow ? "201" : "200") + "<Item>" + Location("Target", source) +
                           Location("Source", target) + "<Meta><Anchor" + meta + ">" +
                           (kept.empty() ? "" : Element("Last", kept)) + anchor + "</Meta></Item></Alert>";
                s.alerts[{reply, command}] = name;
                s.stores[name] = std::move(store);
            } else if (c.name == "Sync") {
                const auto target = c.Text("Target/LocURI");
                const auto* info = find(target);
                const auto store = info ? s.stores.find(info->name) : s.stores.end();
                if (store == s.stores.end() || s.merged) {
                    status(ref, c.name, 404, target, c.Text("Source/LocURI"));
                    continue;
                }
                store->second.synced = true;
                if (const auto* number = c.Find("NumberOfChanges")) {
                    uint32_t count = 0;
                    if (ParseId(c.Text("NumberOfChanges"), count)) {
                        if (!store->second.announced) store->second.announced = count;
                        store->second.announcedSum += count;
                    } else if (!number->text.empty() || !number->children.empty()) {
                        store->second.bad = "The phone didn't say how many items it sent in a way Frond can read.";
                    }
                }
                status(ref, c.name, 200, target, c.Text("Source/LocURI"));
                for (const auto& change : c.children) {
                    const bool add = change.name == "Add", remove = change.name == "Delete";
                    if (!add && !remove && change.name != "Replace") {
                        if (change.name == "Atomic" || change.name == "Sequence" || change.name == "Copy")
                            store->second.bad = "The phone sent it in a way Frond can't read.";
                        continue;
                    }
                    for (const auto& item : change.children) {
                        if (item.name != "Item") continue;
                        const auto source = item.Text("Source/LocURI");
                        uint32_t id;
                        if (separateStores ? !PlainId(source, id) : !ParseId(source, id)) {
                            status(change.Text("CmdID"), change.name, 400, "", source);
                            store->second.bad = "The phone's item IDs aren't numbers Frond can keep.";
                            continue;
                        }
                        if (++s.incoming > maxItems) throw std::runtime_error("The phone sent too many items.");
                        if (item.Find("MoreData")) store->second.bad = "The phone sent an item in parts.";
                        const auto* data = item.Find("Data");
                        ++store->second.received;
                        const bool archived = remove && (change.Find("SftDel") || change.Find("Archive"));
                        if (!archived || separateStores)
                            store->second.items[id] = {data ? data->text : std::string(), remove, archived, add};
                        else store->second.archived.insert(id);
                        status(change.Text("CmdID"), change.name, add ? 201 : 200, "", source);
                    }
                }
                if (progress) progress(info->name, int(s.incoming), 0);
            } else if (c.name == "Map") {
                for (const auto& item : c.children) {
                    if (item.name != "MapItem") continue;
                    uint32_t id;
                    const auto source = item.Text("Source/LocURI");
                    if (separateStores ? !PlainId(source, id) : !ParseId(source, id)) continue;
                    const auto target = item.Text("Target/LocURI");
                    const auto* store = find(c.Text("Target/LocURI"));
                    // An Add is named by the PC's number. A Replace of an item the phone had lost is named by its old ID.
                    for (auto& w : s.writes) {
                        if (w.store->info != store) continue;
                        const bool add = w.command[0] == 'A';
                        if (add ? w.pcId != target : w.command[0] != 'R' || std::to_string(w.phoneId) != target) continue;
                        if (!add && w.phoneId != id) s.Unlink(*w.store, w.phoneId);
                        w.phoneId = id;
                        break;
                    }
                }
                status(ref, c.name, 200, c.Text("Target/LocURI"), c.Text("Source/LocURI"));
            } else if (c.name == "Status") {
                uint32_t message, number, code;
                if (!ParseId(c.Text("MsgRef"), message) || !ParseId(c.Text("CmdRef"), number) || !ParseId(c.Text("Data"), code))
                    continue;
                if (c.Text("Cmd") == "SyncHdr" && code >= 400)
                    throw SyncMlRefusal("The phone refused the sync (" + std::to_string(code) + ").");
                if (c.Text("Cmd") == "Alert" && code >= 400) {
                    // The first message answers the Alerts that asked for the sync, one for each store in order.
                    if (separateStores && !ownSessions && reply == 1) {
                        if (message == 1 && number && number <= stores.size() && code != 508) leave(stores[number - 1].name, refused(c.Text("Data")));
                        continue;
                    }
                    const auto alert = s.alerts.find({int(message), int(number)});
                    const auto store = alert == s.alerts.end() ? s.stores.end() : s.stores.find(alert->second);
                    // 508 agrees to a full sync, and says the phone doesn't know what it had before.
                    if (separateStores && code != 508 && store != s.stores.end() && !s.merged) {
                        leave(alert->second, refused(c.Text("Data")));
                        continue;
                    }
                    if (code != 508 || store == s.stores.end() || !store->second.slow || s.merged)
                        throw SyncMlRefusal("The phone refused the sync (" + std::to_string(code) + ").");
                    store->second.trusted = false;
                    continue;
                }
                const auto write = s.commands.find({int(message), int(number)});
                if (write == s.commands.end()) continue;
                auto& w = s.writes[write->second];
                // A pending status still needs a final answer. Keep the first final status.
                if (w.answered || code < 200 || code == 202) continue;
                if (!--result.unconfirmed.at(w.kind)) result.unconfirmed.erase(w.kind);
                if (code < 300) {
                    result.deviceChanged = true;
                    result.details[w.kind].confirmed = true;
                }
                w.answered = true;
                w.accepted = (code >= 200 && code < 300) || (w.command[0] == 'D' && (code == 404 || code == 410));
            } else {
                status(ref, c.name, 501, "", "");
            }
        }

        bool done = last, ended = false;
        const auto askMore = [&] {
            content += "<Alert>" + Element("CmdID", std::to_string(++command)) + "<Data>222</Data><Item>" +
                       Location("Target", phone) + Location("Source", me) + "</Item></Alert>";
        };
        if (!s.merged) {
            if (!last) {
                askMore();
            } else if (!alerted && !s.ended) {
                if (separateStores) {
                    for (const auto& store : stores) {
                        const auto at = s.stores.find(store.name);
                        if (at == s.stores.end()) {
                            if (!ownSessions) leave(store.name, "The phone didn't offer it.");
                        }
                        else if (!at->second.synced) leave(store.name, "The phone ended the sync without sending it.");
                        else if (!at->second.bad.empty()) leave(store.name, at->second.bad);
                        // A phone can give the whole number once, or that of each message.
                        else if (at->second.announced && *at->second.announced != at->second.received &&
                                 at->second.announcedSum != at->second.received)
                            leave(store.name, "The phone didn't send as many items as it said.");
                    }
                    if (s.stores.empty() && !ownSessions) throw SyncMlRefusal("The phone didn't sync any of the stores.");
                }
                if (s.stores.empty() && ownSessions && s.left) {
                    s.ended = true;
                } else {
                    if (s.stores.empty()) throw std::runtime_error("The phone asked to sync something Frond doesn't know.");
                    s.MergeAll(decisions);
                }
            }
        } else if (s.sent == s.writes.size()) {
            if (last) {
                s.Finish(deviceKey);
                ended = true;
            } else {
                askMore();
            }
        }
        if (s.merged && !ended && (!s.opened || s.sent < s.writes.size())) {
            // Every database gets its Sync, with or without changes, in the first message of this package.
            const bool opening = !s.opened;
            s.opened = true;
            size_t items = 0, bytes = 0;
            const auto limit = s.maxMessage ? std::min(bytesPerMessage, s.maxMessage / 2) : bytesPerMessage;
            std::map<std::string, std::string> changes;
            while (s.sent < s.writes.size() && items < itemsPerMessage &&
                   (!items || bytes + s.writes[s.sent].send.size() <= limit)) {
                const auto& w = s.writes[s.sent];
                const bool add = w.command[0] == 'A';
                s.commands[{reply, ++command}] = s.sent;
                changes[w.store->info->name] +=
                    std::string("<") + w.command + ">" + Element("CmdID", std::to_string(command)) +
                    (w.send.empty() ? "" : "<Meta><Type" + meta + ">" + EscapeXml(w.store->info->type) + "</Type></Meta>") +
                    "<Item>" + (add ? Location("Source", w.pcId) : Location("Target", std::to_string(w.phoneId))) +
                    (w.send.empty() ? "" : Element("Data", w.send)) + "</Item></" + w.command + ">";
                bytes += w.send.size();
                ++items;
                ++s.sent;
            }
            for (const auto& [name, store] : s.stores)
                if (opening || changes.count(name))
                    content += "<Sync>" + Element("CmdID", std::to_string(++command)) + Location("Target", store.client) +
                               Location("Source", store.target) + changes[name] + "</Sync>";
            done = s.sent == s.writes.size();
            if (progress) progress(s.stores.begin()->first, int(s.sent), int(s.writes.size()));
        }

        const std::string version = first ? "1.0" : "1.1";
        s.lastReply = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><SyncML xmlns='SYNCML:SYNCML" + version + "'><SyncHdr>" +
                      Element("VerDTD", version) + Element("VerProto", protocol) + Element("SessionID", sessionId) +
                      Element("MsgID", std::to_string(reply)) + Location("Target", phone) + Location("Source", me) +
                      "</SyncHdr><SyncBody>" + statuses + content + (done ? "<Final/>" : "") + "</SyncBody></SyncML>";
        if (ended) {
            for (const auto& [name, store] : s.stores) {
                finished[name] = true;
                result.compareAll.erase(name);  // from a session that broke off
                for (const auto& [kind, action] : store.actions)
                    if (action != PimAction::skip) result.details[kind].finished = true;
            }
            for (const auto& [kind, detail] : s.result.details) {
                result.details[kind].unsupported += detail.unsupported;
                result.details[kind].refused += detail.refused;
                result.details[kind].deferred += detail.deferred;
                result.details[kind].skipped += detail.skipped;
            }
            for (const auto& [kind, counts] : s.result.counts) {
                auto& total = result.counts[kind];
                total.downloaded += counts.downloaded;
                total.uploaded += counts.uploaded;
                total.deleted += counts.deleted;
                total.conflicts += counts.conflicts;
            }
            result.phoneOnly += s.result.phoneOnly;
            result.pcOnly += s.result.pcOnly;
            result.refused += s.result.refused;
            result.waiting.insert(result.waiting.end(), s.result.waiting.begin(), s.result.waiting.end());
            result.used.insert(s.result.used.begin(), s.result.used.end());
            for (const auto& [name, why] : s.result.compareAll) result.compareAll[name] = why;
            // Kept for a repeat of the last message.
            s.writes.clear();
            s.delivered = s.sent = 0;
            s.commands.clear();
            s.stores.clear();
            s.merged = false;
            s.ended = true;
        }
        return s.lastReply;
    } catch (...) {
        Stop();
        throw;
    }
}

SyncMlHttp::Event SyncMlHttp::Next(std::string& body) {
    if (!inBody) {
        const auto end = buffer.find("\r\n\r\n");
        if (end == std::string::npos) {
            if (buffer.size() > maxHeader) throw std::runtime_error("The phone's request header is too long.");
            return Event::none;
        }
        std::string header = buffer.substr(0, end);
        buffer.erase(0, end + 4);
        std::transform(header.begin(), header.end(), header.begin(),
                       [](unsigned char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : char(c); });
        const auto field = [&](const std::string& name) {
            const auto at = header.find("\r\n" + name + ":");
            if (at == std::string::npos) return std::string();
            const auto from = header.find_first_not_of(" \t", at + name.size() + 3);
            const auto to = std::min(header.find("\r\n", at + 2), header.size());
            return from < to ? header.substr(from, to - from) : std::string();
        };
        uint32_t size;
        auto text = field("content-length");
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
        if (header.compare(0, 5, "post ") != 0 || !ParseId(text, size) || size > maxBody)
            throw std::runtime_error("The phone's request isn't one Frond can answer.");
        if (field("content-type").find("wbxml") != std::string::npos)
            throw std::runtime_error("The phone uses binary SyncML, which Frond can't read.");
        length = size;
        inBody = true;
        if (field("expect").find("100-continue") != std::string::npos) return Event::expectContinue;
    }
    if (buffer.size() < length) return Event::none;
    body = buffer.substr(0, length);
    buffer.erase(0, length);
    inBody = false;
    return Event::request;
}

void SyncMlHttp::Reset() {
    buffer.clear();
    inBody = false;
}

std::string SyncMlHttp::Reply(const std::string& body) {
    return "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.syncml+xml\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\n\r\n" + body;
}

}  // namespace frondSync
