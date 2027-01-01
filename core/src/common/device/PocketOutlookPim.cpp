#include "PocketOutlookPim.h"

#include <algorithm>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <thread>

#include "../sync/ActiveSyncPartnership.h"
#include "../sync/PalmPimData.h"
#include "../sync/PimMerge.h"
#include "../sync/PocketOutlookKind.h"
#include "../sync/PocketOutlookSync.h"
#include "../sync/PwiNote.h"
#include "../sync/SyncManager.h"
#include "../sync/SynceRapi.h"
#include "WindowsMobilePim.h"

namespace frondDevice {

namespace {

using namespace frondSync;
using namespace frondSync::pocketOutlook;
using Stage = Progress::Stage;

constexpr uint16_t replicationPort = 5678;
constexpr int sliceMs = 50;
constexpr size_t readAtOnce = 16;           // records, between two looks for a cancel
constexpr size_t mostBytes = 64 << 20;      // of one kind
constexpr int mostRefusals = 2;             // each one ends the connections
// Beside the partnership and per kind in the profile.
constexpr char markKey[] = "replication-mark", cutKey[] = "replication-cut", refusedKey[] = "refused", theirsKey[] = "theirs";
// The records the handheld was given in the sync that has this mark, with what it had before.
constexpr char sentKey[] = "sent";
constexpr char gone[] = "The handheld stopped answering during the sync. Sync again.";

struct Fail {
    Error error;
};
[[noreturn]] void Stop(ErrorCode code, const std::string& why, const std::string& path = {}) { throw Fail{{code, path, 0, true, why}}; }
void Must(bool ok, const std::string& why, ErrorCode code = ErrorCode::failed) {
    if (!ok) Stop(code, why.empty() ? "The sync profile couldn't be updated." : why);
}

class Replication final : public OutlookReplication {
   public:
    Replication(const OutlookPimSession& s, std::unique_ptr<ByteLink> first, std::unique_ptr<ByteLink> second)
        : alive(s.alive), givenUp(s.givenUp), network(*s.network), command(*this, std::move(first)), data(*this, std::move(second)),
          rra(command, data, {int(mobilePimWaits.answer.count()), int(mobilePimWaits.listed.count())}) {}

   private:
    class Stream final : public SyncStream {
       public:
        Stream(Replication& of, std::unique_ptr<ByteLink> made) : of(of), link(std::move(made)) {}
        ~Stream() override { link->Close(); }
        std::chrono::steady_clock::time_point Now() const override {
            return std::chrono::steady_clock::time_point(
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(of.network.NowNs())));
        }
        long Read(uint8_t* out, size_t max, int ms) override {
            for (const auto end = Now() + std::chrono::milliseconds(ms);;) {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Now()).count();
                if (const long n = link->Read(out, max, int(std::clamp<long long>(left, 0, sliceMs)))) return n;
                if (left <= 0) return 0;
                if (!of.alive() || of.givenUp()) return -1;
            }
        }
        bool Write(const uint8_t* bytes, size_t size) override {
            for (auto last = Now(); size;) {
                const long n = link->Write(bytes, size, sliceMs);
                if (n < 0 || !of.alive() || of.givenUp() || Now() - last > mobilePimWaits.answer) return false;
                if (n) bytes += n, size -= size_t(n), last = Now();
            }
            return true;
        }
        void Abort() override { link->Close(); }

       private:
        Replication& of;
        std::unique_ptr<ByteLink> link;
    };
    const std::function<bool()> alive, givenUp;
    NetworkLink& network;
    Stream command, data;

   public:
    RraClient& Client() override { return rra; }
    RraClient rra;
};

// A record of the handheld's as it was linked or sent. revision is the profile's then, never 0.
struct Was {
    uint32_t id{0};
    int64_t record{0}, revision{0};
    std::string text;
    std::optional<RraRecord> raw;
};
Was Known(uint32_t id, int64_t record, int64_t revision, const std::string& text) { return {id, record, revision, text, Unpack(Record(text))}; }

// One kind, as it was read, and the profile's side of it.
struct Part {
    explicit Part(const Kind& kind, uint32_t type, PimAction action, std::optional<RraValue> zone)
        : shape(kind, std::move(zone)), type(type), action(action) {}
    const Kind& Of() const { return shape.kind; }

    Shape shape;
    uint32_t type;
    unsigned connection{0};
    PimAction action;
    std::map<uint32_t, Bytes> objects;  // each record as the handheld sent it
    std::map<uint32_t, bool> cut;       // and whether it left some of it out
    std::map<uint32_t, std::string> unchanged;  // id and note path, if any
    std::set<uint32_t> vanished;
    unsigned untyped{0}, heldBack{0}, occurrences{0};
    bool unfinished{false}, deletesWait{false};
    bool complete{false};               // it listed all it has
    std::map<uint32_t, RraRecord> raws;  // of the guests
    std::map<uint32_t, PimGuest> guests;
    std::set<uint32_t> left;            // there, and passed over
    std::set<std::string> paths;        // of its notes, as keys
    std::set<int64_t> theirs;           // memos that go there when nobody chose to sync memos with it
    unsigned unsupported{0}, privates{0};
    std::map<uint32_t, PimLink> links;
    std::map<uint32_t, RraRecord> before;  // what the links' records were
    std::map<int64_t, int64_t> revisions;  // of the profile's records of this kind, deleted ones too
    // Links that aren't in the profile as they count here, and what is settled by them.
    std::vector<PimLink> added, heldLinks;
    std::vector<int64_t> settled, former;
    std::set<int64_t> held;  // linked before, and a list that isn't whole doesn't have them, so they can still be there
    bool writes{false};
    bool news{false};  // one of those says something new
    bool chosen{true};
    std::vector<std::string> refused;  // versions the handheld refused, the last one at the end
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

class Job {
   public:
    Job(OutlookPimSession& s, const SyncRequest& request, const JobControl& control, SyncJudge& judge, JobReport& report)
        : s(s), request(request), control(control), judge(judge), report(report), profile(s.hand ? s.hand->profile : ownProfile) {
        if (control.deadlineMs) deadline = NowNs() + control.deadlineMs * 1000000;
    }

    void Run(bool preview) {
        Open();
        incremental = !preview && !request.expected && !control.beforeFirstWrite;
        std::vector<const Kind*> wanted;
        for (const auto& kind : kindList)
            if (judge.Action(kind.kind, profile.GetPimAction(key, kind.kind)) != PimAction::skip) wanted.push_back(&kind);
        const std::string pairing = profile.ActiveSyncPairing(key);
        if (!preview && !wanted.empty() && pairing.empty())
            Stop(ErrorCode::refused, "The handheld was connected as a guest. Ask for a partnership in Sync first.");
        if (!wanted.empty()) {
            for (const auto* kind : wanted) subscribed.push_back(kind->kind);
            ReadMark();
            Reuse();
            Rra();
        }
        // A preview and a sync bound to its token must cover the same kinds.
        const auto failed = [&](const Kind& kind, const Error& error) {
            if (preview || request.expected || !s.alive() || error.code == ErrorCode::cancelled || error.code == ErrorCode::timedOut ||
                error.code == ErrorCode::disconnected) throw Fail{error};
            if (failure.ok()) failure = error;
            if (s.hand && wanted.size() > 1) profile.Log(key, std::string("ActiveSync: Pocket Outlook: ") + kind.folder + ": " + error.message);
        };
        for (const auto* kind : wanted) try {
            const auto type = TypeOf(Rra(), *kind);
            if (!type) {
                if (!kind->notes) Stop(ErrorCode::unsupported, std::string("The handheld doesn't sync ") + kind->plural + ".");
                continue;
            }
            std::optional<RraValue> zone;
            if (kind->zoned && !(zone = RraZone(ReadActiveSyncTimeZone(s.client))))
                Stop(s.alive() ? ErrorCode::badData : ErrorCode::disconnected, "Couldn't read the handheld's time zone.");
            Part part(*kind, *type, judge.Action(kind->kind, profile.GetPimAction(key, kind->kind)), std::move(zone));
            Read(part);
            ReadProfile(part);
            parts.push_back(std::move(part));
        } catch (const Fail& f) {
            failed(*kind, f.error);
        } catch (const std::runtime_error&) {
            failed(*kind, {ErrorCode::failed, {}, 0, true, "Couldn't read the handheld's organiser."});
        }
        if (parts.empty() && !failure.ok()) throw Fail{failure};
        const std::string token = Token();
        if (!preview && request.expected && *request.expected != token)
            Stop(ErrorCode::changed, "The handheld or the profile changed since the preview.");
        judge.wait = [&](bool answered) { return Wait(answered), true; };
        Plan(token);
        if (preview || parts.empty()) {
            report.message = Joined(parts.empty() ? "Nothing to sync." : "Preview only.");
            return;
        }
        Go(Stage::preparing);
        if (report.plan->writes && control.beforeFirstWrite && !control.beforeFirstWrite(&*report.plan))
            Stop(ErrorCode::cancelled, "Stopped before the first write.");
        // Answers take time. The profile is quick to look at again, and each record is once more before its write.
        if (judge.Asked())
            for (auto& p : parts) Read(p);
        for (auto& p : parts) ReadProfile(p);
        if (Token() != token) Stop(ErrorCode::changed, "The handheld or the profile changed during the sync. Sync again.");
        Go(Stage::preparing);
        judge.Again();
        began = true;
        s.shield(true);
        std::string error;
        // Refused while changes from the handheld wait in the other profile.
        if (!request.within) Must(library.Assign(key, info.id, error, "winmo"), error, ErrorCode::refused);
        if (report.plan->writes) Prepare();
        for (auto& p : parts) {
            try {
                refusals = 0;
                Write(p);
                if (s.hand) Count(p);
            } catch (const Fail& f) {
                // Refusals aren't a cut, and a full handheld needs the deletes to make room.
                if (p.writes && p.action == PimAction::desktopOverwrites && f.error.code == ErrorCode::refused && refusals > mostRefusals) {
                    SetMark(true);
                    SetCut(p.Of().kind, false);
                }
                if (s.hand && f.error.code == ErrorCode::refused && refusals > mostRefusals) {
                    p.unfinished = true;
                    ++judge.Receipt(p.Of().kind).unsupported;
                    Count(p);
                    continue;
                }
                if (f.error.code == ErrorCode::uncertain) throw;
                failed(p.Of(), f.error);
                continue;
            }
            if (p.writes) {
                SetMark(true);
                SetCut(p.Of().kind, false);
            }
        }
        Finish();
        if (!failure.ok()) throw Fail{failure};
    }
    bool began{false};  // the pass that writes

   private:
    std::string Joined(std::string text) {
        if (request.within) return text;
        const std::string note = profile.UpgradeNote();
        return note.empty() ? text : text + " " + note;
    }
    uint64_t NowNs() const {
        if (s.network) return s.network->NowNs();
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    void Go(Stage stage, const std::string& item = {}, uint64_t done = 0) {
        if (!s.alive()) Stop(ErrorCode::disconnected, "The link to the handheld is gone.");
        if (began) return;
        if (control.progress) control.progress({stage, item, done, {}});
        if (s.cancelled()) Stop(ErrorCode::cancelled, "Cancelled.");
        if (deadline && NowNs() >= deadline) Stop(ErrorCode::timedOut, "The sync took too long.");
    }
    // While a question is open. The connections for replication need nothing, a handheld leaves them open while they're quiet.
    void Wait(bool answered) {
        const bool up = s.idle(answered ? 0 : 20);
        if (s.cancelled()) Stop(ErrorCode::cancelled, "Cancelled.");
        if (!up) Stop(ErrorCode::disconnected, "The link to the handheld is gone.");
        if (deadline && NowNs() >= deadline) Stop(ErrorCode::timedOut, "The sync took too long.");
    }

    void Open() {
        if (s.hand) {
            if (!request.within) Stop(ErrorCode::refused, "This sync has to go on within the one in hand.");
            key = s.hand->key;
            return;
        }
        std::string error;
        Must(library.Open(request.root.empty() ? SyncManager::Get().Root() : request.root, error), error);
        if (s.guid.empty()) Stop(ErrorCode::refused, "The handheld has no id of its own, so it can't have a partnership.");
        key = request.deviceKey.empty() ? "winmo:" + s.guid : MachineDeviceKey(request.deviceKey);
        const auto assigned = library.FindAssignment(key);
        const std::string wanted = !request.profile.empty() ? request.profile : assigned ? std::string() : "Default";
        auto chosen = wanted.empty() ? library.FindProfile(assigned->profileId) : library.FindProfile(wanted);
        if (!chosen && !wanted.empty()) {
            chosen.emplace();
            Must(library.CreateProfile(wanted, *chosen, error), error);
        }
        if (!chosen) Stop(ErrorCode::notFound, "The handheld's sync profile is gone. Choose one in Sync.");
        if (!request.within) Must(lock.Acquire(library.Root(), chosen->id, error), error, ErrorCode::busy);
        const auto current = library.FindProfile(chosen->id);
        if (!current || current->folder != chosen->folder) Stop(ErrorCode::changed, "The sync profile changed.");
        info = *current;
        Must(profile.Open(library.ProfilePath(info), error), error);
    }
    std::string ScopeOf(const Part& p) const { return Scope(key, p.Of()); }
    void Set(const std::string& scope, const char* name, const std::string& value) {
        std::string error;
        Must(profile.SetDeviceValue(scope, name, value, &error), error);
    }

    // ---- The connections

    RraClient& Rra() {
        if (s.replication && s.replication->Ended()) s.replication.reset();
        if (s.replication) return s.replication->Client();
        ++connection;
        if (s.hand) {
            s.replication = s.hand->connect();
            auto& rra = s.replication->Client();
            On([&] { PocketOutlookSubscribe(rra, subscribed); });
            return rra;
        }
        const auto listener = s.network->Listen(replicationPort);
        if (!listener) Stop(ErrorCode::busy, "Port 5678 is in use.");
        uint32_t started = 0;
        if (!FrondRapiStartReplication(s.client, &started) || !started) {
            if (!s.alive()) Stop(ErrorCode::disconnected, "The link to the handheld is gone.");
            Stop(ErrorCode::failed, "The handheld didn't start its organiser sync.");
        }
        std::unique_ptr<ByteLink> made[2];
        const uint64_t end = NowNs() + uint64_t(mobilePimWaits.replication.count()) * 1000000;
        for (int have = 0; have < 2;) {
            Go(Stage::preparing);
            if (NowNs() >= end) Stop(ErrorCode::timedOut, "The handheld didn't connect for its organiser sync.");
            if ((made[have] = listener->Accept(20))) ++have;
        }
        auto fresh = std::make_unique<Replication>(s, std::move(made[0]), std::move(made[1]));
        auto& rra = fresh->rra;
        s.replication = std::move(fresh);
        On([&] { PocketOutlookSubscribe(rra, {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos}); });
        return rra;
    }
    // The ones from the last sync can have ended since.
    void Reuse() {
        if (!s.replication) return;
        auto& rra = Rra();
        try {
            // Takes in what it has said since. It can only be asked about a record it has, and ending connections that
            // still work can hang it.
            for (const auto& type : rra.KnownTypes()) rra.Mark(type.id, {});
            for (const auto& type : rra.KnownTypes())
                if (const auto& ids = rra.Ids(type.id); !ids.empty()) {
                    if (!rra.Answers(type.id, *ids.begin())) s.replication.reset();
                    return;
                }
        } catch (const std::runtime_error&) {
            s.replication.reset();
        }
    }
    // A call over them. One that fails ends them, and a write may have been done then.
    template <class F>
    void On(F call, SyncReceipt* writes = nullptr) {
        try {
            call();
        } catch (const RraRefused&) {
            throw;
        } catch (const std::runtime_error&) {
            s.replication.reset();
            if (writes) {
                ++writes->unconfirmed;
                Stop(ErrorCode::uncertain, "The handheld's answer to a change was lost. Sync again to finish.");
            }
            if (!s.alive()) Stop(ErrorCode::disconnected, "The link to the handheld is gone.");
            if (s.cancelled()) Stop(ErrorCode::cancelled, "Cancelled.");
            Stop(ErrorCode::failed, gone);
        }
    }

    // ---- Reading

    void ReadMark() {
        ours = s.hand ? s.hand->pairedBefore : FindLegacyPartnership(s.client, profile.PcId(), s.guid) == LegacyPartnership::ours;
        const auto mark = ours ? LegacySyncMark(s.client, profile.PcId(), s.guid) : std::nullopt;
        const auto stored = "," + profile.DeviceValue(key, markKey) + ",";
        // With any other mark, or none, its records may not be the ones that were linked, as after a reset.
        known = mark && stored.find("," + std::to_string(*mark) + ",") != std::string::npos;
        restored = mark && !known && stored != ",,";
        current = known ? mark : std::nullopt;
        const auto cut = profile.DeviceValue(key, cutKey);
        for (const auto& kind : kindList)
            if (cut == "1" || ("," + cut).find("," + std::string(kind.folder) + ",") != std::string::npos) wasCut.insert(kind.kind);
    }

    // Trust the change list only for the same partnership after a completed sync. Previews
    // read everything so their token also catches changes the handheld didn't announce.
    void Read(Part& p) {
        auto& rra = Rra();
        p.connection = connection;
        const std::string item = PimKindName(p.Of().kind);
        bool late = false;
        On([&] {
            try {
                rra.Listed(p.type), rra.Seen(p.type);
            } catch (const RraSilent&) {
                if (s.replication->Ended() || !s.alive() || s.cancelled()) throw;
                late = true;
            }
        });
        // Only this list is missing. The connections still work for the other kinds, and ending them can hang the handheld.
        if (late) Stop(ErrorCode::failed, gone);
        p.objects.clear(), p.cut.clear();
        size_t bytes = 0;
        const auto read = [&](const std::vector<uint32_t>& ids) {
            for (size_t from = 0; from < ids.size(); from += readAtOnce) {
                Go(Stage::reading, item, bytes);
                On([&] {
                    rra.Read(p.type, {ids.begin() + long(from), ids.begin() + long(std::min(ids.size(), from + readAtOnce))}, [&](RraObject object) {
                        bytes += object.data.size();
                        p.cut[object.id] = object.cut;
                        p.objects[object.id] = std::move(object.data);
                    });
                });
                if (bytes > mostBytes) Stop(ErrorCode::unsupported, "The handheld has too much to sync at once.", item);
            }
        };
        const auto& listed = rra.Ids(p.type);
        std::set<uint32_t> wanted = listed;
        std::vector<uint32_t> missing;
        p.unchanged.clear();
        std::string error;
        if (known) {
            const auto at = ScopeOf(p);
            const bool useMarks = incremental && p.action == PimAction::synchronize && !wasCut.count(p.Of().kind) &&
                                  profile.PendingPimWrites(at, error).empty() && profile.PimLinks(at + "/former", error).empty();
            Must(error.empty(), error);
            for (const auto& link : profile.PimLinks(at, error)) {
                const auto id = link.guestId;
                if (!listed.count(id)) {
                    missing.push_back(id);
                    continue;
                }
                if (!useMarks || rra.Changed(p.type).count(id)) continue;
                auto raw = Unpack(link.guestHash);
                if (!raw || p.shape.Elsewhere(*raw)) continue;
                const auto local = profile.FindPimRecord(link.recordId);
                if (!local || Shape::Gone(*local) || local->revision != link.revision) continue;
                wanted.erase(id);
                p.unchanged.emplace(id, p.Of().notes ? RraNoteKey(RraNotePath(*raw)) : std::string());
            }
            Must(error.empty(), error);
        }
        read({wanted.begin(), wanted.end()});
        // An unknown number can suppress the whole reply, so never mix it with listed records.
        read(missing);
        p.vanished.clear();
        for (const auto id : wanted)
            if (!p.objects.count(id)) p.vanished.insert(id);
        p.complete = rra.Complete(p.type);
    }

    // A record as links keep them. Nothing for one that stays on the handheld; shown says whether its user sees it there.
    // was is what it's linked with.
    std::optional<RraRecord> Decode(const Part& p, uint32_t id, const Bytes& data, bool cut, const RraRecord* was, bool& shown) const {
        shown = true;
        RraRecord raw;
        std::string error;
        if (!p.Of().notes) {
            if (cut || !DecodeRraRecord(data, raw, error)) return std::nullopt;
            return p.shape.Here(std::move(raw));
        }
        RraObject object;
        object.id = id, object.data = data, object.cut = cut;
        bool unknown = false;
        auto note = ReadRraNote(object, unknown);
        if (!note) return std::nullopt;
        shown = RraNoteIsShown(RraNotePath(*note));
        if (was && !RraNoteHasText(*note)) KeepRraNoteText(*note, *was);
        if (!was && p.shape.NoteOf(*note).empty()) return std::nullopt;
        return note;
    }

    bool IsFile(const Part& p, const PimRecord& local) const {
        return p.Of().notes && !p.theirs.count(local.id) && (local.extras.count(noteFileField) || local.category == "WM5 Notes");
    }
    // Without a rule private memos stay out of this.
    bool Stays(const Part& p, const PimRecord& local) const {
        return p.Of().notes && ((local.secret && !judge.Rule(PimKind::memos)) || IsFile(p, local));
    }
    static std::string Digest(const Bytes& data) { return PalmDigest(data); }

    // What each of the handheld's records is linked with. The ones it was linked with before, or that say the same on both
    // sides, count too, and the pass that writes saves them.
    void ReadProfile(Part& p) {
        const auto& shape = p.shape;
        const bool notes = p.Of().notes;
        const std::string at = ScopeOf(p);
        std::string error;
        p.raws.clear(), p.guests.clear(), p.left.clear(), p.paths.clear(), p.theirs.clear(), p.links.clear(), p.before.clear();
        p.revisions.clear(), p.added.clear(), p.heldLinks.clear(), p.settled.clear(), p.former.clear(), p.held.clear(), p.refused.clear();
        p.unsupported = p.privates = p.untyped = p.heldBack = p.occurrences = 0;
        p.unfinished = !p.vanished.empty();
        p.deletesWait = p.action == PimAction::handheldOverwrites && wasCut.count(p.Of().kind);
        p.left.insert(p.vanished.begin(), p.vanished.end());
        for (const auto& [id, path] : p.unchanged) {
            p.left.insert(id);
            if (notes) p.paths.insert(path);
        }
        p.news = false;
        p.chosen = !notes || judge.Rule(PimKind::memos) || (s.hand && s.hand->sendMemos ? *s.hand->sendMemos : profile.PimActionChosen(key, PimKind::memos));

        std::vector<PimRecord> records;
        Must(profile.ReadPimRecords(p.Of().kind, true, records, error), error);
        std::map<int64_t, const PimRecord*> locals;
        for (const auto& r : records) p.revisions[r.id] = r.revision, locals[r.id] = &r;
        const auto find = [&](int64_t record) { return locals.count(record) ? locals.at(record) : nullptr; };

        std::map<uint32_t, PimLink> stored;
        std::map<uint32_t, Was> links;
        std::map<int64_t, Was> former, pending;
        std::map<uint32_t, int64_t> hints;
        for (const auto& link : profile.PimLinks(at + "/former", error)) {
            const bool hint = link.guestHash.find_first_of("?!") == 0;
            const auto id = FormerId(hint ? link.guestHash.substr(1) : link.guestHash);
            if (id) hints[id] = link.recordId;
            former[link.recordId] = Known(known ? FormerId(link.guestHash) : 0, link.recordId, link.revision, link.guestHash);
            p.former.push_back(link.recordId);
        }
        for (auto& link : profile.PimLinks(at, error)) {
            auto was = Known(link.guestId, link.recordId, link.revision, link.guestHash);
            if (known) links[link.guestId] = std::move(was), stored[link.guestId] = std::move(link);
            else {
                hints[was.id] = was.record;
                was.id = 0;
                p.former.push_back(link.recordId);
                former[link.recordId] = std::move(was);
            }
        }
        for (const auto& sent : profile.PendingPimWrites(at, error)) {
            pending[sent.recordId] = Known(0, sent.recordId, sent.revision, sent.guestHash);
            p.settled.push_back(sent.recordId);
        }
        Must(error.empty(), error);
        if (known && wasCut.count(p.Of().kind)) Undone(p, links);

        std::set<int64_t> linked;
        for (const auto& [id, link] : links) linked.insert(link.record);
        const auto keep = [&](uint32_t id, Was was) {
            was.id = id;
            linked.insert(was.record);
            links[id] = std::move(was);
        };
        if (notes) {
            for (const auto& record : Split(profile.DeviceValue(at, theirsKey), ',')) p.theirs.insert(std::strtoll(record.c_str(), nullptr, 10));
            for (const auto* from : {&former, &pending})
                for (const auto& [record, was] : *from) p.theirs.insert(record);
            p.theirs.insert(linked.begin(), linked.end());
        }

        // Everything it has, and which of it is new.
        std::vector<uint32_t> others;
        for (const auto& [id, data] : p.objects) {
            const auto link = links.find(id);
            const auto* was = link != links.end() && link->second.raw ? &*link->second.raw : nullptr;
            bool shown = true;
            auto raw = Decode(p, id, data, p.cut.at(id), was, shown);
            if (raw && link == links.end() && shape.Plain(shape.View(*raw)).empty()) raw.reset();
            if (raw && notes) p.paths.insert(RraNoteKey(RraNotePath(*raw)));
            if (!raw) {
                p.left.insert(id);
                if (p.action == PimAction::handheldOverwrites && (!notes || p.cut.at(id))) p.unfinished = true;
                if (notes && shown) ++p.untyped;
                p.unsupported += shown;
                bool unknown = false;
                RraObject object;
                object.id = id, object.data = data, object.cut = true;
                if (const auto note = notes ? ReadRraNote(object, unknown) : std::nullopt) p.paths.insert(RraNoteKey(RraNotePath(*note)));
                continue;
            }
            if (p.Of().kind == PimKind::calendar) p.occurrences += RraChangedOccurrences(*raw, was);
            p.raws.emplace(id, std::move(*raw));
            if (link == links.end()) others.push_back(id);
        }

        // An edit that was sent without an answer.
        for (auto& [id, link] : links) {
            const auto sent = pending.find(link.record);
            const auto raw = p.raws.find(id);
            if (sent == pending.end() || raw == p.raws.end() || !sent->second.raw || !shape.Same(raw->second, shape.Here(*sent->second.raw))) continue;
            link.raw = sent->second.raw, link.text = sent->second.text, link.revision = sent->second.revision;
        }
        const auto match = [&](const auto& each) {
            for (auto it = others.begin(); it != others.end();) it = each(*it) ? others.erase(it) : std::next(it);
        };
        match([&](uint32_t id) { return Before(p, id, former, pending, linked, find, keep); });
        std::multimap<std::string, const PimRecord*> plain;
        for (const auto& r : records)
            if (!others.empty() && !Shape::Gone(r) && !linked.count(r.id) && !Stays(p, r)) plain.emplace(shape.Common(shape.View(shape.Shown(r))), &r);
        match([&](uint32_t id) {
            auto& raw = p.raws.at(id);
            const auto all = RraCategories(raw);
            for (auto [it, end] = plain.equal_range(shape.Common(shape.View(raw))); it != end; ++it) {
                const auto& r = *it->second;
                if (linked.count(r.id) || !shape.Matches(raw, r) || (all.empty() ? !r.category.empty() : std::find(all.begin(), all.end(), r.category) == all.end())) continue;
                ShowRraCategory(raw, r.category);
                keep(id, {id, r.id, r.revision, {}, raw});
                return true;
            }
            return false;
        });
        // A reset can reuse numbers. Look for another record that kept both its number and its contents.
        bool confirmed = false;
        for (const auto& [id, link] : links) {
            if (confirmed || hints.empty()) break;
            const auto hint = hints.find(id);
            if (hint == hints.end() || hint->second != link.record || stored.count(id)) continue;
            const auto& old = former.at(link.record).raw;
            const auto current = p.raws.find(id);
            if (current != p.raws.end() && old && shape.Same(*old, current->second)) confirmed = true;
        }
        // Only the old partnership or a match against a former link counts. A record added in
        // the first sync after a reset says nothing about the numbers before the reset.
        const auto trusted = [&](const Was& was) {
            if (restored) return false;
            return confirmed || (known ? was.text.find('!') == 0 : ours && was.text.find(':') == was.text.npos);
        };
        Renamed(p, others, records, former, pending, linked, hints, trusted, keep);
        for (const auto& [record, sent] : pending)
            if (!linked.count(record) && !p.complete)
                Stop(ErrorCode::incomplete, "The handheld didn't list all of its records, and one of them may be from a sync that was cut short.", p.Of().type);
        if (!p.complete)
            for (const auto& [record, was] : former)
                if (!linked.count(record)) p.held.insert(record);
        // A renumbered edit on a short list may belong to one of the missing links.
        if (!p.complete && !p.held.empty()) {
            std::set<std::string> waiting;
            for (const auto record : p.held)
                if (const auto* local = find(record))
                    for (const auto& name : PimMatchKeys(*local)) waiting.insert(name);
            match([&](uint32_t id) {
                for (const auto& name : PimMatchKeys(shape.View(p.raws.at(id))))
                    if (waiting.count(name)) {
                        p.left.insert(id);
                        ++p.unsupported;
                        return true;
                    }
                return false;
            });
        }
        // Save an uncertain number before a new partnership could make it look like a known one.
        if (!known && !ours && !former.empty()) p.news = true;
        // Keep the evidence for a record missing from a short list.
        if (!p.complete)
            for (const auto& [id, record] : hints) {
                const auto& was = former.at(record);
                if (p.held.count(record) && trusted(was))
                    p.heldLinks.push_back({uint32_t(record), record, was.revision, "!" + std::to_string(id) + ":" + Record(was.text)});
            }

        match([&](uint32_t id) {
            // Files of Notes sync as files, and a private memo's stays what it is.
            const bool file = notes && RraNoteIsFile(RraNotePath(p.raws.at(id)));
            const bool stays = notes && p.action == PimAction::desktopOverwrites && RraNoteIsKept(p.raws.at(id));
            if (!file && !stays && !(notes && IsPrivateFile(p, p.raws.at(id), records))) return false;
            p.unsupported += stays && !file;
            p.left.insert(id);
            p.raws.erase(id);
            return true;
        });
        for (auto& [id, link] : links) Link(p, id, link, *Existing(find(link.record)), stored);
        for (const auto id : others) {
            if (HoldsDeletes(p)) {
                HoldDelete(p, id);
                continue;
            }
            const auto& raw = p.raws.at(id);
            p.guests.emplace(id, PimGuest{shape.View(raw), Pack(raw), id});
        }
        for (const auto& [id, link] : stored)
            p.news |= !p.links.count(id);
        if (notes && !judge.Rule(PimKind::memos) && p.chosen)
            for (const auto& r : records) p.privates += r.secret && !Shape::Gone(r) && !linked.count(r.id);
        // A memo for the Files folder stays too when the profile's own aren't sent, unless it has a file already.
        if (notes && s.hand)
            for (const auto& r : records)
                if (!Shape::Gone(r) && (IsFile(p, r) ? !p.chosen && s.hand->sendMemos && !r.secret && !r.extras.count(noteFileField)
                                                     : !linked.count(r.id) && (r.secret || (!p.chosen && s.hand->sendMemos && !p.theirs.count(r.id))))) ++p.heldBack;
        for (const auto& version : Split(profile.DeviceValue(at, refusedKey), ','))
            if (Current(p, version)) p.refused.push_back(version);
    }
    // When the desktop overwrites, the sync after one that was cut off deletes nothing on the handheld. The record is passed
    // over with its link as it is, and the sync after that deletes it.
    bool HoldsDeletes(const Part& p) const { return p.action == PimAction::desktopOverwrites && wasCut.count(p.Of().kind); }
    static void HoldDelete(Part& p, uint32_t id) {
        p.left.insert(id);
        p.raws.erase(id);
        p.deletesWait = true;
    }
    static const PimRecord* Existing(const PimRecord* local) {
        if (!local) throw std::runtime_error("Missing mapped profile record");
        return local;
    }

    // After a sync that was cut off, the handheld can be back at a moment in the middle of it, as an emulated one is from
    // a saved state. What it was given then may not be there any more, which isn't a change of its user's.
    void Undone(Part& p, std::map<uint32_t, Was>& links) {
        const auto value = profile.DeviceValue(ScopeOf(p), sentKey);
        const auto colon = value.find(':');
        const bool ours = colon != value.npos && ("," + profile.DeviceValue(key, markKey) + ",").find("," + value.substr(0, colon) + ",") != std::string::npos;
        std::map<int64_t, std::string> sent;
        if (ours)
            for (const auto& each : Split(value.substr(colon + 1), ','))
                sent[std::strtoll(each.c_str(), nullptr, 10)] = each.substr(each.find('=') + 1);
        for (auto it = links.begin(); it != links.end();) {
            const auto given = sent.find(it->second.record);
            const auto now = p.objects.find(it->first);
            // With no record of what was sent, the missing copy may never have reached the handheld.
            if (now == p.objects.end() && (!ours || (given != sent.end() && given->second.empty()))) {
                if (p.complete && !p.vanished.count(it->first)) {
                    it = links.erase(it);
                    continue;
                }
                // Until a complete list arrives, keep the link and treat the profile copy as unsent.
                it->second.revision = 0;
            }
            if (now != p.objects.end() && ours && given != sent.end() && given->second == Digest(now->second)) {
                bool shown = true;
                if (auto raw = Decode(p, it->first, now->second, p.cut.at(it->first), nullptr, shown))
                    it->second.revision = 0, it->second.raw = std::move(raw), it->second.text.clear();
            }
            ++it;
        }
    }

    // One that was linked or sent before, just as it is now. For a private memo, or a note that syncs as a file, a second
    // record would do harm, so less is enough.
    template <class Find, class Keep>
    bool Before(Part& p, uint32_t id, const std::map<int64_t, Was>& former, const std::map<int64_t, Was>& pending,
                const std::set<int64_t>& linked, const Find& find, const Keep& keep) {
        const auto& shape = p.shape;
        const auto& raw = p.raws.at(id);
        const auto hash = shape.Hash(raw);
        const bool file = p.Of().notes && RraNoteIsFile(RraNotePath(raw));
        for (const bool exact : {true, false})
            for (const auto* from : {&pending, &former})
                for (const auto& [record, was] : *from) {
                    const auto* local = find(record);
                    if (!local || !was.raw || linked.count(record)) continue;
                    const bool same = shape.Hash(shape.Here(*was.raw)) == hash;
                    const bool about = p.Of().notes && (local->secret || file) &&
                                       ((was.id && was.id == id) || Shape::SamePath(*was.raw, raw) || shape.NoteOf(*was.raw) == shape.NoteOf(raw));
                    if (exact ? !same : !about) continue;
                    // A write without an answer is no proof that this one came from here, so nothing is deleted by it.
                    if (from == &pending && Shape::Gone(*local) && !former.count(record)) continue;
                    keep(id, was);
                    return true;
                }
        return false;
    }

    // One that was changed on one side since it was linked, or that has less on one side. Only when no other can be meant,
    // and when nothing is lost by it.
    template <class Trusted, class Keep>
    void Renamed(Part& p, std::vector<uint32_t>& others, const std::vector<PimRecord>& records, const std::map<int64_t, Was>& former,
                 const std::map<int64_t, Was>& pending, const std::set<int64_t>& linked, const std::map<uint32_t, int64_t>& hints,
                 const Trusted& trusted, const Keep& keep) {
        const auto& shape = p.shape;
        if (others.empty() || p.action != PimAction::synchronize) return;
        std::map<std::string, int> names, basics;
        std::map<std::string, std::vector<const PimRecord*>> localNames, localBasics;
        const bool more = !p.Of().more.empty();
        for (const auto id : others) {
            ++names[shape.NameOf(shape.View(p.raws.at(id)))];
            if (more) ++basics[shape.Basics(p.raws.at(id))];
        }
        for (const auto& r : records) {
            if (Shape::Gone(r) || Stays(p, r)) continue;
            localNames[shape.NameOf(r)].push_back(&r);
            if (more && !linked.count(r.id)) localBasics[shape.Basics(shape.Shown(r))].push_back(&r);
        }
        const auto meant = [&](const RraRecord& raw) -> const PimRecord* {
            if (more)
                if (const auto found = localBasics.find(shape.Basics(raw)); found != localBasics.end() && found->second.size() == 1 && basics[found->first] == 1)
                    return found->second.front();
            const auto view = shape.View(raw);
            const auto name = shape.NameOf(view);
            if (name.empty() || names[name] != 1 || localNames[name].size() != 1) return nullptr;
            const auto* local = localNames[name].front();
            for (const auto* from : {&pending, &former})
                if (const auto was = from->find(local->id); was != from->end() && was->second.raw && was->second.revision == local->revision && shape.Alike(*local, view))
                    return local;
            return nullptr;
        };
        for (auto it = others.begin(); it != others.end();) {
            auto& raw = p.raws.at(*it);
            // With an unchanged profile, a unique name and the former number, a handheld edit can
            // use the old link. Leave both sides alone until we can tell which record it is.
            const auto hint = hints.find(*it);
            if (hint != hints.end() && !linked.count(hint->second) && !pending.count(hint->second)) {
                const auto& was = former.at(hint->second);
                const auto name = shape.NameOf(shape.View(raw));
                if (was.raw && !name.empty() && names[name] == 1 && localNames[name].size() == 1 &&
                    localNames[name].front()->id == was.record && localNames[name].front()->revision == was.revision &&
                    shape.NameOf(shape.View(*was.raw)) == name && !(p.Of().notes && RraNoteIsFile(RraNotePath(raw)))) {
                    if (trusted(was) && p.complete) {
                        auto link = was;
                        link.text = Record(link.text);
                        keep(*it, std::move(link));
                    } else if (p.complete) {
                        // A reused number is only a possible match. Let the merge ask about it.
                        ++it;
                        continue;
                    } else {
                        p.held.insert(was.record);
                        p.left.insert(*it);
                        ++p.unsupported;
                    }
                    it = others.erase(it);
                    continue;
                }
            }
            const auto* local = meant(raw);
            if (!local || linked.count(local->id)) {
                ++it;
                continue;
            }
            auto shown = raw;
            ShowRraCategory(shown, local->category);
            const auto ours = shape.Shown(Shape::Uncategorized(*local)), theirs = shape.Shown(PimAsSaid(Shape::Uncategorized(shape.View(raw)), *local));
            const auto all = RraCategories(shown);
            const bool among = !all.empty() && all.front() == local->category;
            if (shape.Covers(theirs, ours) && (among || local->category.empty())) keep(*it, {0, local->id, local->revision, Pack(ours), ours});
            else if (shape.Covers(ours, theirs) && (among || all.empty())) raw = shown, keep(*it, {0, local->id, 0, Pack(shown), shown});
            else {
                ++it;
                continue;
            }
            it = others.erase(it);
        }
    }
    // A note with the text of a private memo that goes through the Files folder, so it was moved out of there.
    bool IsPrivateFile(const Part& p, const RraRecord& raw, const std::vector<PimRecord>& records) const {
        const auto text = p.shape.NoteOf(raw);
        return std::any_of(records.begin(), records.end(), [&](const PimRecord& r) {
            const auto was = r.extras.find(noteTextField);
            return r.secret && !Shape::Gone(r) && IsFile(p, r) &&
                   (p.shape.NoteText(r) == text || (was != r.extras.end() && std::string(was->second.begin(), was->second.end()) == text));
        });
    }

    // Settles what a link and its two records come to, for the merge.
    void Link(Part& p, uint32_t id, Was& link, const PimRecord& local, const std::map<uint32_t, PimLink>& stored) {
        const auto& shape = p.shape;
        const bool notes = p.Of().notes, dead = Shape::Gone(local);
        const auto found = p.raws.find(id);
        if (link.text.empty() && link.raw) link.text = Pack(*link.raw);
        if (found != p.raws.end()) {
            auto& raw = found->second;
            if (link.raw) {
                auto& was = *link.raw;
                if (Shape::Holds(was, unseenCategoryId) && RraCategories(raw).empty()) Shape::Drop(was, rraCategoriesId), shape.SetUnseen(raw, true);
                if (const auto shown = RraCategories(was); !shown.empty()) ShowRraCategory(raw, shown.front());
                // It's in another zone now, so what it shows has moved. That comes in as an edit, but after one here the times
                // stay as they were linked until that one is there.
                if (shape.Elsewhere(was) && (dead || local.revision != link.revision))
                    if (const auto old = Zoned(raw, was); shape.Same(old, was)) raw = old;
            }
            const bool same = link.raw && shape.Same(raw, *link.raw) && !(notes && dead && RraNoteContentsDiffer(raw, *link.raw));
            // An edit from here that couldn't go there is one still.
            if (!same && !dead && link.raw && shape.Waits(*link.raw, local)) link.revision = 0;
            const bool stays = !dead && Stays(p, local);
            if (stays || (dead && same && notes && RraNoteIsKept(raw))) {
                p.privates += stays && local.secret;
                p.unsupported += !stays;
                p.left.insert(id);
                p.raws.erase(id);
            } else if (dead && HoldsDeletes(p)) {
                HoldDelete(p, id);
            } else {
                auto hash = Pack(raw);
                if (same) link.text = hash;
                p.guests.emplace(id, PimGuest{shape.View(raw), std::move(hash), id});
            }
        }
        // An old link can include the revision of an edit that a drawing or repeat kept off the handheld.
        if (!p.raws.count(id) && !p.left.count(id) && !dead && link.raw && shape.Waits(*link.raw, local)) link.revision = 0;
        if (link.raw) p.before[id] = *link.raw;
        p.links[id] = {id, link.record, link.revision, link.text};
        const auto old = stored.find(id);
        const bool moved = old == stored.end() || old->second.recordId != link.record || old->second.revision != link.revision;
        if (moved || old->second.guestHash != link.text) p.added.push_back(p.links[id]);
        p.news |= moved;
    }
    static RraRecord Zoned(RraRecord raw, const RraRecord& as) {
        Shape::Drop(raw, rraZoneId);
        for (const auto& value : as.values)
            if (value.id == rraZoneId) raw.values.push_back(value);
        return raw;
    }

    // Whether what was refused is still as it was.
    static bool Current(const Part& p, const std::string& version) {
        const auto colon = version.find(':');
        if (colon == version.npos) return false;
        if (version.compare(0, colon, "handheld") == 0) return p.objects.count(uint32_t(std::strtoul(version.c_str() + colon + 1, nullptr, 10)));
        const auto local = p.revisions.find(std::strtoll(version.c_str(), nullptr, 10));
        return local != p.revisions.end() && std::to_string(local->second) == version.substr(colon + 1);
    }

    // Stands for everything the plan came from.
    std::string Token() const {
        std::string text = judge.Text() + "\n" + key + (known ? "\n" : "?\n");
        for (const auto& p : parts) {
            text += std::string(p.Of().folder) + " " + PimActionName(p.action) + (p.complete ? "" : "?") + (p.chosen ? "" : "-") + "\n";
            for (const auto& [id, data] : p.objects) text += std::to_string(id) + " " + Digest(data) + "\n";
            for (const auto id : p.left) text += "?" + std::to_string(id) + "\n";
            for (const auto& [id, l] : p.links) {
                const auto guest = p.guests.find(id);
                text += "l" + std::to_string(id) + " " + std::to_string(l.recordId) + " " + std::to_string(l.revision) +
                        (guest != p.guests.end() && guest->second.hash == l.guestHash ? "=" : "") + "\n";
            }
            for (const auto& [id, revision] : p.revisions) text += "c" + std::to_string(id) + " " + std::to_string(revision) + "\n";
        }
        return Digest(Bytes(text.begin(), text.end()));
    }

    // ---- The merge

    class Book final : public PimBook {
       public:
        Book(Job& job, Part& p, bool writes) : job(job), p(p), shape(p.shape), writes(writes), paths(p.paths) {}

        bool Direct() const override { return writes; }
        bool WaitForList() const {
            return p.action == PimAction::handheldOverwrites && (!p.complete || p.unfinished || p.deletesWait);
        }
        bool Has(uint32_t id) const override { return p.left.count(id) || !p.complete || WaitForList(); }
        bool Leaves(const PimRecord& local) const override {
            return WaitForList() || p.held.count(local.id) ||
                   (p.Of().notes && (job.Stays(p, local) || (!p.chosen && !p.theirs.count(local.id)) ||
                                     (p.action == PimAction::handheldOverwrites && !Fits(local))));
        }
        bool Keeps(uint32_t id) const override {
            const auto raw = p.raws.find(id);
            return kept.count(id) || (p.Of().notes && raw != p.raws.end() && RraNoteIsKept(raw->second));
        }
        // Only what changed on the handheld, when it's known what the two had in common.
        void Take(const PimGuest& from, PimRecord& to) const override {
            const auto& raw = p.raws.at(from.id);
            const auto link = p.links.find(from.id);
            const auto was = p.before.find(from.id);
            const bool based = to.id && link != p.links.end() && was != p.before.end() && link->second.recordId == to.id &&
                               link->second.revision == to.revision && !Shape::Gone(to);
            const auto category = to.category;
            p.Of().apply(raw, to, based ? &was->second : nullptr);
            if (Shape::Holds(raw, unseenCategoryId)) to.category = category;
            to.deleted = to.archived = false;
        }
        bool Same(const PimRecord& local, const PimGuest& guest, bool anyCategory) const override {
            const auto& raw = p.raws.at(guest.id);
            PimRecord as = local;
            if (anyCategory) as.category = guest.record.category;
            auto edited = shape.Edited(raw, as);
            if (Shape::Holds(raw, unseenCategoryId)) Shape::Drop(edited, rraCategoriesId);
            return shape.Same(raw, edited) && !shape.Waits(raw, as);
        }

        bool Put(uint32_t id, const PimRecord& record, uint32_t& newId, std::string& hash, std::string& error) override {
            newId = 0;
            const auto had = id ? p.raws.at(id) : shape.Here({});
            auto raw = shape.Edited(had, record);
            // The handheld keeps a drawing, and a repeat the profile can't hold, whatever it's sent.
            if (shape.Waits(raw, record)) return true;
            const std::string version = std::to_string(record.id) + ":" + std::to_string(record.revision);
            Bytes bytes;
            if (!id || EncodeRraRecord(raw) != EncodeRraRecord(had)) {
                if (p.Of().notes) {
                    const auto own = id ? RraNoteKey(RraNotePath(had)) : std::string();
                    NameRraNote(raw, had, [&](const std::string& path) { return path != own && paths.count(path); }, Refused(version));
                    std::string why;
                    const auto whole = WriteRraNote(raw, why);
                    if (!whole) return true;
                    bytes = *whole;
                    paths.erase(own);
                    paths.insert(RraNoteKey(RraNotePath(raw)));
                } else {
                    bytes = EncodeRraRecord(Shape::Sent(raw, had));
                }
                if (raw.values.empty() || !RraClient::Fits(bytes.size())) return true;
            }
            if (bytes.empty() || !writes) {
                newId = id ? id : --made;
                hash = Pack(raw);
                return true;
            }
            if (Later(version)) return true;
            // Found again by what it says when the answer is lost.
            if (!profile().SetPendingPimWrite(scope, {record.id, record.revision, Pack(raw)}, error)) return false;
            try {
                job.On([&] { newId = job.Rra().Write(p.type, id, bytes); }, &receipt());
            } catch (const RraRefused&) {
                if (!profile().ClearPendingPimWrite(scope, record.id, error)) return false;
                Refuse(version, id);
                return true;
            }
            Settle(newId, raw);
            Forgive(version);
            given = std::to_string(record.id) + "=" + (id ? Digest(p.objects.at(id)) : "") + ",";
            hash = Pack(raw);
            p.raws[newId] = std::move(raw);
            p.objects[newId] = std::move(settled);
            return true;
        }
        bool Linked(const PimRecord& record, std::string& error) override {
            if (!writes) return true;
            if (!given.empty()) {
                job.sent += given;
                given.clear();
                if (!profile().SetDeviceValue(scope, sentKey, job.sent, &error)) return false;
            }
            return profile().ClearPendingPimWrite(scope, record.id, error);
        }
        bool Remove(uint32_t id, std::string&) override {
            if (!writes) return true;
            const auto link = p.links.find(id);
            const auto version = link == p.links.end() ? "handheld:" + std::to_string(id)
                                                       : std::to_string(link->second.recordId) + ":" + std::to_string(p.revisions.at(link->second.recordId));
            if (Later(version)) return kept.insert(id), true;
            try {
                job.On([&] { job.Rra().Delete(p.type, id); }, &receipt());
            } catch (const RraRefused&) {
                kept.insert(id);
                Refuse(version, id);
                return true;
            }
            Forgive(version);
            p.objects.erase(id);
            return true;
        }

        void Still(uint32_t id, const PimRecord& local) override {
            if (!writes) return;
            if (local.id) {
                const auto read = p.revisions.find(local.id);
                const auto now = profile().FindPimRecord(local.id);
                if (read == p.revisions.end() || !now || now->revision != read->second || local.revision != read->second) Changed();
            }
            if (!id) return;
            std::optional<Bytes> now;
            auto& rra = job.Rra();
            job.On([&] { rra.Read(p.type, {id}, [&](RraObject object) { now = std::move(object.data); }); });
            const auto read = p.objects.find(id);
            if (now.has_value() != (read != p.objects.end()) || (now && *now != read->second)) Changed();
        }

        // What was refused and not tried again waits its turn.
        void Finish() {
            if (!tried && p.refused.size() > 1) std::rotate(p.refused.begin(), p.refused.begin() + 1, p.refused.end()), SaveRefused();
        }

       private:
        SyncProfile& profile() const { return job.profile; }
        SyncReceipt& receipt() const { return job.judge.Receipt(p.Of().kind); }
        [[noreturn]] void Changed() const {
            if (job.s.hand && !job.request.expected) {
                p.unfinished = true;
                throw RetryRecord{};
            }
            Stop(ErrorCode::changed, "The handheld or the profile changed during the sync. Sync again.", p.Of().type);
        }
        bool Fits(const PimRecord& local) const {
            auto raw = shape.Shown(local);
            NameRraNote(raw, raw, [](const std::string&) { return false; }, false);
            std::string why;
            return WriteRraNote(raw, why).has_value();
        }
        // The handheld can store a record a little differently, which isn't a change of its user's. raw becomes what it has.
        void Settle(uint32_t id, RraRecord& raw) {
            shape.SetUnseen(raw, !RraCategories(raw).empty());
            settled.clear();
            auto& rra = job.Rra();
            const bool fresh = rra.Fresh(p.type).count(id);
            bool cut = false;
            const auto read = [&] { rra.Read(p.type, {id}, [&](RraObject object) { cut = object.cut, settled = std::move(object.data); }); };
            std::optional<RraRecord> now;
            try {
                read();
                bool shown = true;
                now = job.Decode(p, id, settled, cut, &raw, shown);
                if (now) now = Zoned(std::move(*now), raw);
                // Asking once more gives it time to say that someone changed it just now.
                if (now && !shape.Same(*now, raw)) read();
            } catch (const std::runtime_error&) {
                now.reset();  // it has the record, and what comes next finds out about the link
            }
            if (!now || (rra.Fresh(p.type).count(id) && (!fresh || !shape.Same(*now, raw)))) return;
            if (const auto shown = RraCategories(raw); !shown.empty()) {
                ShowRraCategory(*now, shown.front());
                shape.SetUnseen(*now, RraCategories(*now).empty());
            }
            raw = std::move(*now);
        }

        bool Refused(const std::string& version) const { return std::find(p.refused.begin(), p.refused.end(), version) != p.refused.end(); }
        // One that was refused before is tried again, but only the one that waited longest, as it ends the connections.
        bool Later(const std::string& version) {
            if (!Refused(version)) return false;
            if (tried || p.refused.front() != version) return true;
            tried = true;
            return false;
        }
        void Refuse(const std::string& version, uint32_t id) {
            p.refused.erase(std::remove(p.refused.begin(), p.refused.end(), version), p.refused.end());
            p.refused.push_back(version);
            tried = true;
            SaveRefused();
            // It usually closes the connections itself. The next kind gets new ones if it needs any.
            const auto& open = job.s.replication;
            if (id && open && !open->Ended() && open->Client().Answers(p.type, id)) return;
            job.s.replication.reset();
            if (++job.refusals > mostRefusals) Stop(ErrorCode::refused, "The handheld refused several records. It may be full.", p.Of().type);
        }
        void Forgive(const std::string& version) {
            const auto at = std::find(p.refused.begin(), p.refused.end(), version);
            if (at != p.refused.end()) p.refused.erase(at), SaveRefused();
        }
        void SaveRefused() {
            std::string text;
            for (const auto& version : p.refused) text += version + ",";
            job.Set(scope, refusedKey, text);
        }

        Job& job;
        Part& p;
        const Shape& shape;
        const bool writes;
        const std::string scope{job.ScopeOf(p)};
        std::set<std::string> paths;
        std::set<uint32_t> kept;  // it refused to delete them
        std::string given;        // for the list of what it was given
        Bytes settled;
        bool tried{false};
        uint32_t made{0xffffffff};
    };

    void Merge(Part& p, bool writes, PimSyncCounts& counts) {
        Book book(*this, p, writes);
        std::string error;
        auto& receipt = judge.Receipt(p.Of().kind);
        receipt.unsupported += p.unsupported;
        receipt.privates += p.privates;
        const bool ok = MergePim(profile, p.Of().kind, p.action, ScopeOf(p), p.links, p.guests, book, judge, counts, error);
        if (!ok && error == pimRecordChanged) Stop(ErrorCode::changed, "The handheld or the profile changed during the sync. Sync again.", p.Of().type);
        Must(ok, error);
        if (writes) book.Finish();
    }

    // Makes the profile's links the ones that count.
    void Relink(const Part& p) {
        const auto at = ScopeOf(p);
        std::string error;
        for (const auto& link : profile.PimLinks(at, error))
            if (!p.links.count(link.guestId)) Must(profile.RemovePimLink(at, link.guestId, error), error);
        Must(error.empty(), error);
        for (const auto& link : p.added) Must(profile.SavePimLink(at, link, error), error);
        for (const auto& link : p.heldLinks) Must(profile.SavePimLink(at + "/former", link, error), error);
    }

    // The merge with its questions, in a transaction that's taken back.
    void Plan(const std::string& token) {
        auto& plan = report.plan.emplace();
        Transaction undo(profile);
        for (auto& p : parts) {
            Relink(p);
            PimSyncCounts counts;
            Merge(p, false, counts);
            const auto kind = p.Of().kind;
            plan.parts.push_back({{kind}, counts.uploaded, counts.downloaded, counts.deleted, counts.conflicts});
            // Any of these changes the partnership's mark there.
            p.writes = !judge.Receipt(kind).touched.empty() || p.news || (known && wasCut.count(kind)) ||
                       (p.deletesWait && HoldsDeletes(p)) ||
                       (p.action != PimAction::synchronize && !judge.Receipt(kind).deferred);
            plan.writes |= p.writes;
            if (!p.complete) plan.complete = false;
            if (p.unsupported)
                plan.note += (plan.note.empty() ? "" : " ") + std::to_string(p.unsupported) + " of the handheld's " + PimKindName(kind) + " can't be shown here and stay as they are.";
        }
        plan.changes = judge.changes;
        plan.removals = judge.removals;
        plan.token = token;
    }

    // ---- Writing

    // The mark on the handheld is the one from the last sync, or the one that sync was cut off setting.
    // The one before it counts too until all of it is done, for a handheld that's put back to before a sync that was cut off.
    void SetMark(bool done) {
        const auto next = uint32_t(std::random_device{}()) | 1u;
        Set(key, markKey, (current ? std::to_string(*current) + "," : std::string()) + std::to_string(next));
        for (int tries = 3;;) try {
            SetLegacySyncMark(s.client, profile.PcId(), s.guid, next);
            break;
        } catch (const LegacyCallFailed&) {
            if (!--tries) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        if (done) Set(key, markKey, std::to_string(next));
        current = next;
    }
    void SetCut(PimKind kind, bool now) {
        if (now) wasCut.insert(kind);
        else wasCut.erase(kind);
        std::string names;
        for (const auto each : wasCut) names += std::string(PocketOutlookName(each)) + ",";
        Set(key, cutKey, names);
    }

    // The partnership, the links as they count now, and then the mark that says so.
    void Prepare() {
        std::string error;
        if (!s.hand) {
            partner = EnsureLegacyPartnership(s.client, profile.PcId(), s.guid);
            if (!partner) Stop(ErrorCode::refused, "Both partnerships on the handheld belong to other computers. Delete one there to sync Pocket Outlook.");
            report.changed |= !ours;
            Must(profile.ConfirmActiveSyncPairing(key, error), error);
        }
        if (!known) {
            std::vector<PimKind> all;
            for (const auto& kind : kindList) all.push_back(kind.kind);
            Must(PocketOutlookStartAgain(profile, key, all, error), error);
        }
        Transaction change(profile);
        for (auto& p : parts) {
            Relink(p);
            for (const auto id : p.settled) Must(profile.ClearPendingPimWrite(ScopeOf(p), id, error), error);
        }
        change.Commit();
        report.changed = true;
        SetMark(false);
    }

    void Write(Part& p) {
        if (!p.writes) {
            PimSyncCounts counts;
            return Merge(p, true, counts);
        }
        const auto kind = p.Of().kind;
        const auto at = ScopeOf(p);
        std::string error;
        if (control.progress) control.progress({Stage::writing, PimKindName(kind), 0, {}});
        sent = std::to_string(*current) + ":";
        Set(at, sentKey, sent);
        SetCut(kind, true);
        PimSyncCounts counts;
        Merge(p, true, counts);
        // Only now is it safe to say what is stored. What waits or stays there is listed as changed again.
        std::vector<uint32_t> stored;
        // A new connection has no history of changes since the read, so none is made for this. Leave those flags for
        // the next sync.
        if (s.replication && !s.replication->Ended() && connection == p.connection && !p.unfinished) {
            auto& rra = s.replication->Client();
            for (const auto& link : profile.PimLinks(at, error))
                if (const auto raw = p.raws.find(link.guestId); rra.Changed(p.type).count(link.guestId) && raw != p.raws.end() && Pack(raw->second) == link.guestHash)
                    stored.push_back(link.guestId);
            Must(error.empty(), error);
            On([&] { rra.Mark(p.type, stored); });
        }
        if (!judge.Receipt(kind).deferred && !p.unfinished && !p.deletesWait && p.complete) {
            Transaction change(profile);
            for (const auto record : p.former)
                if (const auto local = profile.FindPimRecord(record); !p.held.count(record) && (!p.Of().notes || !local || !local->secret))
                    Must(profile.RemovePimLink(at + "/former", uint32_t(record), error), error);
            change.Commit();
            Must(profile.FinishPimAction(key, kind, p.action, error), error);
        }
    }

    void Count(const Part& p) {
        auto& counts = s.hand->counts;
        const auto& receipt = judge.Receipt(p.Of().kind);
        counts.toDevice += receipt.toDevice;
        counts.fromDevice += receipt.fromDevice;
        counts.deleted += receipt.deleted;
        counts.conflicts += receipt.conflicts;
        counts.skipped += receipt.skipped + receipt.unsupported - p.untyped;
        counts.heldBack += p.heldBack;
        counts.untyped += p.untyped;
        counts.changedOccurrences += p.occurrences;
        counts.unfinished |= p.unfinished || !p.complete;
        counts.deletesWait |= p.deletesWait;
        if (p.occurrences) profile.Log(key, "Pocket Outlook: Changed occurrences stay on the handheld.");
        if (receipt.unsupported > p.untyped) profile.Log(key, std::string("Pocket Outlook: Skipped records in ") + p.Of().folder + ".");
        if (!p.Of().notes || !p.complete || p.unfinished || p.deletesWait) return;
        std::string error;
        std::set<std::string> files;
        for (const auto& link : profile.PimLinks(ScopeOf(p), error)) {
            const auto raw = Unpack(link.guestHash);
            if (!raw) return;
            const auto path = RraNotePath(*raw);
            if (RraNoteIsFile(path)) files.insert(RraNoteFile(path));
        }
        Must(error.empty(), error);
        counts.files = std::move(files);
    }

    void Finish() {
        std::string error;
        if (!request.within && failure.ok()) {
            auto now = library.FindAssignment(key);
            if (!now || now->profileId != info.id) Stop(ErrorCode::changed, "The sync profile changed.");
            now->lastSync = NowSeconds();
            if (partner) now->userId = partner;
            Must(library.FinishAssignment(*now, error), error);
        }
        unsigned to = 0, from = 0, removed = 0, left = 0;
        for (const auto& r : judge.Receipts(s.kinds)) to += r.toDevice, from += r.fromDevice, removed += r.deleted, left += r.deferred;
        report.message = std::to_string(to) + " sent, " + std::to_string(from) + " received, " + std::to_string(removed) + " deleted" +
                         (left ? ", " + std::to_string(left) + " waiting." : ".");
        if (!request.within) profile.Log(key, "Organiser sync: " + report.message + (failure.ok() ? "" : " " + failure.message));
        report.message = Joined(report.message);
    }

    OutlookPimSession& s;
    const SyncRequest& request;
    const JobControl& control;
    SyncJudge& judge;
    JobReport& report;
    uint64_t deadline{0};
    SyncLibrary library;
    ProfileSyncLock lock;
    SyncProfile ownProfile;
    SyncProfile& profile;
    Error failure;
    ProfileInfo info;
    std::string key;
    std::vector<Part> parts;
    std::vector<PimKind> subscribed;
    bool incremental{false};
    bool ours{false};                 // our partnership was there
    bool known{false};                // its records are the ones that were linked
    bool restored{false};             // two different marks, as with an older saved state
    std::optional<uint32_t> current;  // the mark it has
    std::set<PimKind> wasCut;
    std::string sent;
    uint32_t partner{0};
    unsigned connection{0};
    int refusals{0};
};

}  // namespace

Result<JobReport> SyncPocketOutlook(OutlookPimSession& session, const SyncRequest& request, const JobControl& control,
                                    SyncJudge judge, bool preview) {
    Result<JobReport> r;
    Job job(session, request, control, judge, r.value);
    try {
        job.Run(preview);
    } catch (const Fail& f) {
        r.error = f.error;
    } catch (const std::runtime_error&) {
        if (session.alive()) r.error = {ErrorCode::failed, {}, 0, true, "The handheld's partnership or the sync profile couldn't be read or updated."};
        else r.error = {ErrorCode::disconnected, {}, 0, true, "The link to the handheld is gone."};
    }
    session.shield(false);
    if (!preview) r.value.receipts = job.began ? judge.Receipts(session.kinds, r.ok()) : SyncJudge().Receipts(session.kinds, false);
    if (!r.ok() && r.value.changed) r.value.rollback = JobReport::Rollback::notPossible;
    return r;
}

}  // namespace frondDevice
