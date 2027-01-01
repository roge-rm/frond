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

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "PimSync.h"
#include "SyncStore.h"

namespace frondSync {

class SyncJudge;

struct SyncMlStore {
    std::string name;            // the PC's name for the database, which the phone is set up with
    std::vector<PimKind> kinds;  // what the phone's database holds
    std::string type, version;   // the items' MIME type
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
        bool confirmed{false};  // a change on the phone, even if the profile rolls back
        bool finished{false};   // this kind's store committed
    };
    std::map<PimKind, Detail> details{};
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
    // The reply to one message. Throws std::runtime_error, with the session's changes dropped.
    std::string Handle(const std::string& request);
    // Call when a reply has gone out, so a cut before the next request leaves a count by kind.
    void ReplySent();
    // Whether a store's session has ended and its changes are in the profile.
    bool Finished(const std::string& store) const;
    const SyncMlResult& Result() const { return result; }
    // Whether any kind in the store isn't set to be left alone.
    static bool Wanted(SyncProfile& profile, const std::string& deviceKey, const SyncMlStore& store);

   private:
    struct Session;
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
