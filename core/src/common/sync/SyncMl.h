#ifndef FROND_SYNC_SYNC_ML_H
#define FROND_SYNC_SYNC_ML_H

// The server side of SyncML 1.0 and 1.1 in XML, merging a phone's contacts, calendar and tasks with a sync
// profile by the same rules as a Palm's conduit. Symbian phones are the clients: they ask the PC for
// a sync over HTTP and send their changes first.
//
// Each session has one profile transaction, from the merge until the phone has reported what it did
// with the PC's changes. The links, the anchor and the records are kept together or not at all, and a
// phone whose session broke off sends the same changes again. A link keeps the phone's last copy of
// the item, so a write only changes the fields the profile knows.
//
// The phone's Last anchor has to be the one its last finished session here ended with. Otherwise
// it is told to send everything: links stay for items that are still the same ones, items
// that say the same are linked, and nothing is deleted from the profile for being absent.
//
// With separateStores an item that's missing from a full list never deletes anything. Its record waits, as one the
// phone deleted does without allowProfileDeletes. What waits is kept in the profile, so it outlasts the anchor.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "PimRules.h"
#include "PimSync.h"
#include "SyncStore.h"

namespace frondSync {

class SyncJudge;

struct SyncMlStore {
    std::string name;            // the PC's name for the database, which the phone is set up with
    std::vector<PimKind> kinds;  // what the phone's database holds
    std::string type, version;   // the items' MIME type
    // Takes the phone's changes and never sends it an item or a delete. What changed in the profile waits for a sync
    // without this.
    bool receiveOnly{false};
};

// The phone said no, or can't be synced with this key.
struct SyncMlRefusal : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Something left as it is on both sides until the caller chooses, or a later sync settles it.
struct SyncMlWaiting {
    enum class Why {
        match,     // a phone item that may be this record: they look alike, or it has the ID of the record's item
        deleted,   // the phone deleted it
        edited,    // the phone deleted it, and the record was changed in the profile
        archived,  // the phone only took it off itself, as an archive or soft delete
        missing,   // not in the phone's list, which doesn't say that it was deleted
        unsure,    // a new record that may be on the phone already, from an add it didn't answer
    };
    Why why{Why::match};
    std::string store;
    // For this phone, store and both sides as they are now. A choice made for an older version doesn't fit any more.
    // allowed has the choices: handheld takes the phone's side and computer the profile's. So for one that's gone from
    // the phone handheld deletes the record and computer sends it to the phone again. Private records are blanked.
    SyncChange change;
    uint32_t phoneId{0};
    std::string phoneRevision;  // changes with what the phone's copy says. The record has its own revision
    bool mayBeThere{false};     // for missing: the phone's list may have left the item out
};

struct SyncMlResult {
    std::map<PimKind, PimSyncCounts> counts;
    unsigned phoneOnly{0};  // phone items the profile can't hold, left on the phone
    unsigned pcOnly{0};     // profile records the phone can't hold
    unsigned refused{0};    // changes refused or missing an answer or mapping
    // The phone can confirm a write before a whole store commits or an Add gets its mapping.
    bool deviceChanged{false};
    std::map<PimKind, unsigned> unconfirmed{};
    struct Detail {
        unsigned unsupported{0}, refused{0};
        unsigned deferred{0};   // waiting for an answer, see waiting
        unsigned skipped{0};    // deletions on the phone that the profile didn't take, also in waiting
        bool confirmed{false};  // a change on the phone, even if the profile rolls back
        bool finished{false};   // this kind's store committed
    };
    std::map<PimKind, Detail> details{};
    // With separateStores, those that weren't synced and why. Their anchor, links and records are as they were.
    std::map<std::string, std::string> left{};
    // With separateStores: what waits, and the ids of the choices that were used. A store that was left out has what its
    // last sync left, as long as the record is still there.
    std::vector<SyncMlWaiting> waiting{};
    std::set<std::string> used{};
    // Choices for what waits in a store that was left out, so they weren't looked at. Give them again.
    std::set<std::string> untried{};
    // The stores that are compared in full next time as far as Frond knows, and why. Also set when a sync broke off and
    // for stores that were left out.
    std::map<std::string, std::string> compareAll{};
};

class SyncMlServer {
   public:
    // Incoming items have total 0. A positive total precedes a reply carrying writes.
    using Progress = std::function<void(const std::string& store, int done, int total)>;
    // scope keeps this phone's links and anchors apart from other devices'.
    SyncMlServer(SyncProfile& profile, std::string deviceKey, std::string scope, std::vector<SyncMlStore> stores,
                 Progress progress = {});
    ~SyncMlServer();
    SyncJudge* decisions{nullptr};  // optional answers for possible matches, borrowed during Handle
    // For phones Frond doesn't know. A store the phone refuses or doesn't send whole is left out and the others go on,
    // where otherwise the sync stops. Throws SyncMlRefusal if none is left, or if another phone used this scope before.
    // Set before the first Handle.
    bool separateStores{false};
    // With separateStores: the phone has a session for each store, so one it doesn't ask for may still come. Nothing is
    // left out for that until LeaveRest, and a session whose store can't be synced is ended in the ordinary way.
    bool ownSessions{false};
    // With separateStores: whether a deletion on the phone deletes the record, if nobody changed it since. Off, it waits
    // and is reported. A record with changes waits either way.
    bool allowProfileDeletes{false};
    // With separateStores, answers to what waited after an earlier sync, by change id. Those that don't fit what's there
    // now do nothing and aren't in the result's used.
    std::map<std::string, SyncDecision> choices;
    // Drops a session that didn't finish, as when the link broke.
    void Stop();
    // The reply to one message. Throws std::runtime_error, with the session's changes dropped.
    std::string Handle(const std::string& request);
    // Call when a reply has gone out, so a cut before the next request leaves a count by kind.
    void ReplySent();
    // With ownSessions, once the phone has stopped: leaves out the stores that haven't been synced. A session that
    // didn't finish is dropped.
    void LeaveRest(const std::string& why);
    // Changes for the phone are out, and it hasn't finished the session.
    bool Writing() const;
    // Whether a store's session has ended and its changes are in the profile.
    bool Finished(const std::string& store) const;
    const SyncMlResult& Result() const { return result; }
    // For the stores that aren't in synced: what waits there, and the choices for it as untried.
    static void AddLeftOut(SyncProfile& profile, const std::string& deviceKey, const std::string& scope, const std::vector<SyncMlStore>& synced,
                           const std::map<std::string, SyncDecision>& choices, SyncMlResult& result);
    // Whether any kind in the store isn't set to be left alone.
    static bool Wanted(SyncProfile& profile, const std::string& deviceKey, const SyncMlStore& store);

   private:
    struct Session;
    void Leave(const std::string& name, const std::string& why);
    SyncProfile& profile;
    const std::string deviceKey, scope;
    const std::vector<SyncMlStore> stores;
    const Progress progress;
    std::unique_ptr<Session> session;
    std::map<std::string, bool> finished;
    SyncMlResult result;
};

// Splits a byte stream into HTTP POST requests.
class SyncMlHttp {
   public:
    enum class Event { none, expectContinue, request };
    void Add(const uint8_t* data, size_t size) { buffer.append(reinterpret_cast<const char*>(data), size); }
    // The next event; request has the body then. Throws std::runtime_error for a request it can't take.
    Event Next(std::string& body);
    void Reset();
    static std::string Continue() { return "HTTP/1.1 100 Continue\r\n\r\n"; }
    static std::string Reply(const std::string& body);

   private:
    std::string buffer;
    size_t length{0};
    bool inBody{false};
};

}  // namespace frondSync

#endif
