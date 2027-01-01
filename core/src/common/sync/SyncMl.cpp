#include "SyncMl.h"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <set>
#include <stdexcept>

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

}  // namespace

struct SyncMlServer::Session {
    struct Incoming {
        std::string text;
        bool deleted{false};
    };
    struct Store {
        const SyncMlStore* info{nullptr};
        std::string client;  // the phone's name for the database
        std::string target;  // the PC's name as the phone writes it
        std::string bad;     // why the changes sent can't be taken, with separate stores
        std::string scope, next;
        bool slow{false}, trusted{false}, forceSlow{false};
        bool synced{false};  // the phone has sent its Sync
        std::map<PimKind, PimAction> actions;
        std::map<uint32_t, Incoming> items;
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
    size_t maxMessage{0};
    SyncMlResult result;

    // The merge, for one database.
    SyncProfile& profile;
    bool open{false};
    const std::string scope;  // the server's
    Session(SyncProfile& profile, std::string scope) : profile(profile), scope(std::move(scope)) {}
    ~Session() {
        if (open) profile.RollBackPimChange();
    }

    void Check(bool ok, const std::string& error) {
        if (!ok) throw std::runtime_error(error.empty() ? "Could not update the sync profile." : error);
    }
    void Link(Store& s, uint32_t phoneId, const PimRecord& r, const std::string& view) {
        std::string error;
        Check(profile.SavePimLink(s.scope, {phoneId, r.id, r.revision, view}, error), error);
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

    void Merge(Store& s, SyncJudge* decisions) {
        std::string error;
        std::map<uint32_t, PimLink> links;
        for (auto& link : profile.PimLinks(s.scope, error)) links.emplace(link.guestId, std::move(link));
        Check(error.empty(), error);
        std::set<int64_t> matched;
        std::vector<uint32_t> unlinked;
        const auto action = [&](PimKind kind) {
            const auto it = s.actions.find(kind);
            return it == s.actions.end() ? PimAction::skip : it->second;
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
            if (s.slow && !s.trusted && !SameVItem(link.guestHash, text)) {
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
            if (act == PimAction::skip) continue;
            if (state == VItem::mapped) {
                if (const auto same = byKey.find(VItemDeviceKey(guest)); same != byKey.end()) {
                    auto& r = records[same->second];
                    Link(s, id, r, text);
                    matched.insert(r.id);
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
        for (const auto& [id, guest] : unmatched) {
            const auto& text = s.items.at(id).text;
            auto [decision, local] = recovery.Find(id, guest, decisions);
            // The profile's version can't go to the phone.
            if (s.info->receiveOnly && decision == SyncDecision::computer) decision = SyncDecision::defer;
            if (decision == SyncDecision::computer || decision == SyncDecision::handheld)
                Check(recovery.Remember(profile, local->id, error), error);
            if (decision == SyncDecision::defer) {
                // The phone may omit unchanged items on the next incremental sync.
                s.forceSlow = true;
                ++result.details[guest.kind].deferred;
            } else if (decision == SyncDecision::handheld) {
                SaveIncoming(s, id, guest, text, *local, nullptr);
                matched.insert(local->id);
            } else if (decision == SyncDecision::computer) {
                const auto before = writes.size();
                const auto unsupported = result.pcOnly;
                Push(s, *local, id, text, false);
                matched.insert(local->id);
                // An unsupported or refused replacement has no link to retry against.
                if (result.pcOnly != unsupported) s.forceSlow = true;
                if (writes.size() != before) writes.back().recovery = true;
            } else {
                const auto added = SaveIncoming(s, id, guest, text, PimRecord{}, nullptr);
                Check(recovery.Remember(profile, added, error), error);
                if (decision == SyncDecision::both) ++result.counts[guest.kind].conflicts;
            }
        }
        for (const auto& r : records) {
            if (matched.count(r.id) || recovery.Held(r.id)) continue;
            if (action(r.kind) == PimAction::handheldOverwrites) DeleteLocal(r);
            else Push(s, r, 0, "", false);
        }
    }

    void MergeAll(SyncJudge* decisions) {
        // Without a Sync, the phone's missing items would look like deleted ones.
        for (const auto& [name, store] : stores)
            if (!store.synced) throw std::runtime_error("The phone ended the sync without sending its " + name + ".");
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
                if (!w.answered || remove || w.accepted || w.recovery) w.store->forceSlow = true;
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
        }
        if (!phone.empty()) Check(profile.SetDeviceValue(deviceKey, "syncml-phone:" + scope, phone, &error), error);
        Check(profile.CommitPimChange(error), error);
        open = false;
    }
};

SyncMlServer::SyncMlServer(SyncProfile& profile, std::string deviceKey, std::string scope, std::vector<SyncMlStore> stores,
                           Progress progress)
    : profile(profile), deviceKey(std::move(deviceKey)), scope(std::move(scope)), stores(std::move(stores)),
      progress(std::move(progress)) {}

SyncMlServer::~SyncMlServer() = default;

bool SyncMlServer::Wanted(SyncProfile& profile, const std::string& deviceKey, const SyncMlStore& store) {
    return std::any_of(store.kinds.begin(), store.kinds.end(),
                       [&](PimKind kind) { return profile.GetPimAction(deviceKey, kind) != PimAction::skip; });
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
            session.reset();
            session = std::make_unique<Session>(profile, scope);
            session->id = sessionId;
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
        if (separateStores && s.phone.empty() && !phone.empty()) {
            // Hashed, as it's often the IMEI.
            s.phone = Sha256Hex(reinterpret_cast<const uint8_t*>(phone.data()), phone.size());
            const auto kept = profile.DeviceValue(deviceKey, "syncml-phone:" + scope);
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
            result.left.emplace(name, why);  // first, as why can be the store's own
            s.stores.erase(name);
        };
        const auto refused = [](const std::string& code) { return "The phone refused it (" + code + ")."; };

        bool last = false, alerted = false;
        for (const auto& c : body->children) {
            const auto ref = c.Text("CmdID");
            if (c.name == "Final") {
                last = true;
            } else if (c.name == "Put") {
                status(ref, c.name, 200, "", c.Text("Item/Source/LocURI"));
            } else if (c.name == "Get") {
                const std::string path = first ? "./devinf10" : "./devinf11";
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
                store.trusted = !kept.empty() && kept == c.Text("Item/Meta/Anchor/Last");
                bool full = !store.trusted;
                for (const auto kind : info->kinds) {
                    const auto action = store.actions[kind] = profile.GetPimAction(deviceKey, kind);
                    if (action == PimAction::desktopOverwrites || action == PimAction::handheldOverwrites ||
                        (action == PimAction::synchronize && kinds.find("," + std::string(PimKindName(kind)) + ",") == std::string::npos))
                        full = true;
                }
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
                        if (!ParseId(source, id)) {
                            status(change.Text("CmdID"), change.name, 400, "", source);
                            store->second.bad = "The phone's item IDs aren't numbers Frond can keep.";
                            continue;
                        }
                        if (++s.incoming > maxItems) throw std::runtime_error("The phone sent too many items.");
                        if (item.Find("MoreData")) store->second.bad = "The phone sent an item in parts.";
                        const auto* data = item.Find("Data");
                        store->second.items[id] = {data ? data->text : std::string(), remove};
                        status(change.Text("CmdID"), change.name, add ? 201 : 200, "", source);
                    }
                }
                if (progress) progress(info->name, int(s.incoming), 0);
            } else if (c.name == "Map") {
                for (const auto& item : c.children) {
                    if (item.name != "MapItem") continue;
                    uint32_t id;
                    if (!ParseId(item.Text("Source/LocURI"), id)) continue;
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
                    if (separateStores && reply == 1) {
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
                        if (at == s.stores.end()) leave(store.name, "The phone didn't offer it.");
                        else if (!at->second.synced) leave(store.name, "The phone ended the sync without sending it.");
                        else if (!at->second.bad.empty()) leave(store.name, at->second.bad);
                    }
                    if (s.stores.empty()) throw SyncMlRefusal("The phone didn't sync any of the stores.");
                }
                if (s.stores.empty()) throw std::runtime_error("The phone asked to sync something Frond doesn't know.");
                s.MergeAll(decisions);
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
                for (const auto& [kind, action] : store.actions)
                    if (action != PimAction::skip) result.details[kind].finished = true;
            }
            for (const auto& [kind, detail] : s.result.details) {
                result.details[kind].unsupported += detail.unsupported;
                result.details[kind].refused += detail.refused;
                result.details[kind].deferred += detail.deferred;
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
        session.reset();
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
