#ifndef FROND_SYNC_AIR_SYNC_H
#define FROND_SYNC_AIR_SYNC_H

// The desktop end of Desktop AirSync, which Windows Mobile 5 uses to sync Pocket Outlook with
// ActiveSync: Exchange ActiveSync 2.5 over HTTP (MS-ASHTTP, MS-ASCMD, MS-ASWBXML) on desktop
// port 26675. Contacts, calendar and tasks sync to the profile's PIM records.

#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "GuestClock.h"
#include "PimRules.h"
#include "SyncStore.h"
#include "SyncStream.h"

namespace frondSync {

struct AirSyncRequest {
    std::string method, target;
    std::map<std::string, std::string> headers;  // names in lower case
    Bytes body;
};

// A contact's numbers and addresses under the names AirSync and Pocket Outlook share. A record keeps them in
// seven slots with Palm labels, so every Windows CE handheld goes through here.
enum class ContactPhone { work, work2, home, home2, workFax, homeFax, radio, car, email, email2, email3, companyMain, pager, mobile };
// Puts these in the record. One of known with no value is cleared, any other is left alone.
void ApplyContactPhones(const std::map<ContactPhone, std::string>& phones, const std::set<ContactPhone>& known,
                        PimRecord& record);

constexpr size_t contactPhoneSlots = 7;
// The other way: the ones that have a value.
std::map<ContactPhone, std::string> ContactPhones(const PimRecord& record);

// The date of the nth occurrence, 1 being the start, of the profile's repeat fields. Empty when there's none.
std::string PimOccurrence(int type, int interval, int on, const std::string& start, int n);

// Seconds since 1970 on a handheld's clock to UTC and back, by its TIME_ZONE_INFORMATION in base64.
int64_t PimZoneToUtc(const std::string& zone, int64_t wall);
int64_t PimZoneToWall(const std::string& zone, int64_t utc);

// How two items are compared, for every Windows CE handheld. The hash is of what a handheld shows, or empty for
// an item it can't show. The name only looks for a record. Alike: at least half of the rest is the same.
std::string PimItemHash(const PimRecord& item);
std::string PimItemName(const PimRecord& item);
bool PimItemsAlike(const PimRecord& a, const PimRecord& b);

struct AirSyncResponse {
    int status{200};
    std::vector<std::pair<std::string, std::string>> headers;
    Bytes body;
    unsigned request{0};  // which request this answers, from 1
};

struct AirSyncCounts {
    unsigned toDevice{0}, fromDevice{0}, deleted{0}, conflicts{0};
};

// What was asked and answered in one connection, for all its folders. With someone to ask, a request is worked
// through with its questions left open, undone, and done again once they're answered: the profile isn't locked while a
// question waits, and a record edited meanwhile is a new question.
struct AirSyncReview {
    SyncJudge* judge{nullptr};
    bool uploadFirst{false};
    std::set<PimKind> collecting;  // folders awaiting the device's first upload
    std::map<std::string, SyncDecision> answers;  // by change id, a line end, and what it was asked about
    std::set<std::string> agreed;                 // records on their way to the device by an earlier answer
    std::map<std::string, std::string> batches;   // the deletions last asked about, by kind and side
    struct Waiting {
        PimKind kind;
        SyncChange::Why why;
    };
    std::map<std::string, Waiting> waiting;  // the changes last answered with defer, by id
    std::set<std::pair<PimKind, int64_t>> unfit;  // records the device can't hold
    // What a plan's decisions were made on. One about something that has changed since isn't used.
    struct Seen {
        std::set<std::string> changes;
        std::map<std::string, std::string> batches;
    };
    std::optional<Seen> seen;
    struct Question {
        std::string key;
        SyncChange change;
        SyncDecision usual;
    };
    struct Batch {
        std::string name, ids;
        PimKind kind;
        SyncSide from;
        unsigned count, linked;
        bool complete, held;
    };
    std::vector<Question> questions;
    std::vector<Batch> removals;

    SyncDecision Ask(SyncChange change, SyncDecision usual, const std::string& key);
    void Removals(PimKind kind, SyncSide from, unsigned count, unsigned linked, bool complete, bool held, const std::string& ids);
    bool Open() const { return !questions.empty() || !removals.empty(); }
    // Asks what is open. Not in a transaction.
    void AskOpen();

   private:
    void DecideBatch(const Batch& batch);
    bool Later() const { return !judge->planOnly && (judge->decide || judge->decideRemovals); }
    SyncDecision AskNow(SyncChange change, SyncDecision usual, const std::string& key);
};

// Thread-safe: each guest connection calls Handle or Serve from its own thread.
class AirSyncServer {
   public:
    // deviceKey scopes the links and sync keys; kinds are the folders offered.
    AirSyncServer(SyncProfile& profile, std::string deviceKey, std::vector<PimKind> kinds, const GuestClock* clock = nullptr);

    // Asks about every change, both ways. Set before the first request, and it has to outlive the server. Without one
    // the profile's actions apply. Its questions come on the thread of the request, one at a time.
    void SetJudge(SyncJudge& judge);
    // What would go to the device and what waits from before, into a judge that only plans. The device's own new
    // changes aren't known until it sends them. The profile stays as it is. Returns a token that stands for all it goes
    // by on this side, and from then on the judge's decisions only count for what this plan showed.
    std::string Plan(SyncJudge& plan);
    // Fills in the judge's receipts. Call once after the guest finished or went away.
    void FinishReceipts();

    AirSyncResponse Handle(const AirSyncRequest& request);
    // Answers requests on one keep-alive connection until it closes or Stop is called.
    void Serve(SyncStream& stream);
    void Stop();

    // The device's TIME_ZONE_INFORMATION in base64, as read from its registry. Calendar items
    // it sends update it too. Kept in the profile for later syncs.
    void SetDeviceTimeZone(const std::string& base64);

    // Ends the one-time overwrite actions of the folders that synced. Call once the guest has
    // finished; the device sends each kind of change in its own request, so the action holds
    // for the whole connection.
    bool FinishActions(std::string& error);

    // Appends each request and answer, for qualification captures.
    void SetTrace(FILE* file) { trace = file; }

    // True once every folder has synced with nothing left to send, or got an empty estimate
    // and no Sync in the quiet time after (10 s), or the guest posted SyncEnd. A request still
    // on its way in holds it off.
    bool Finished() const;
    // The guest ends its whole sync when a folder's key or the folder list's is no longer known, and
    // starts that one again in its next sync. True, once for each, when it should be asked to.
    bool StartAgain(bool ended = false);
    // A desktop connection can ask for a second round once the device has sent its own items.
    void UploadFirst();
    void SetEmptyEstimateQuiet(std::chrono::milliseconds time) { emptyEstimateQuiet = time; }
    // Time since the guest last sent or took anything; the time since construction before the first one.
    std::chrono::steady_clock::duration Idle() const;
    unsigned Requests() const;
    // Counts has everything done and sent. Unconfirmed is the part of it in answers the guest
    // may not have: it posts the new key, goes on to another folder or closes the connection
    // itself once it has one.
    AirSyncCounts Counts() const;
    AirSyncCounts Unconfirmed() const;
    // Changes that wait for an answer or a rule.
    unsigned Waiting() const;
    std::string LastError() const;
    // Set when the guest asks for the same answer again and again without taking it.
    std::string Failure() const;

   private:
    AirSyncResponse HandleLocked(const AirSyncRequest& request);
    Bytes FolderSync(const Bytes& body, int& status);
    Bytes Sync(const AirSyncRequest& frame, int& status);
    Bytes Estimate(const Bytes& body, int& status);
    void Count(const AirSyncCounts& more);
    void Refused(PimKind kind);
    bool ForgetOver(PimKind kind, std::string& error);
    void Trace(const std::string& text);
    void Active();
    bool RoundFinished() const;
    // The folder's PIM action, read once per connection.
    PimAction Action(PimKind kind);

    SyncProfile& profile;
    const std::string deviceKey;
    std::vector<PimKind> kinds;
    std::mutex handling;        // one request at a time
    mutable std::mutex mutex;   // what's below; not held while a question waits
    SyncJudge ownJudge;
    AirSyncReview review;
    bool asking{false};
    bool durable{false};  // a request can put changes off, so each is on the disk before its answer
    std::map<PimKind, std::vector<SyncReceipt::Touched>> given;  // in each folder's last answer
    void Give(PimKind kind);
    const GuestClock* clock;
    std::chrono::steady_clock::time_point Now() const { return clock ? clock->Now() : std::chrono::steady_clock::now(); }
    std::chrono::steady_clock::time_point last;
    unsigned requests{0};
    unsigned receiving{0};  // requests partly here
    bool syncEnd{false}, stopping{false};
    std::map<PimKind, bool> settled, overwriteQueued;
    std::set<PimKind> estimatedEmpty;
    std::chrono::milliseconds emptyEstimateQuiet{10000};
    std::map<PimKind, PimAction> actions;
    AirSyncCounts counts;
    std::map<PimKind, AirSyncCounts> sent;  // in each folder's last answer
    std::set<PimKind> lastSyncKinds;
    std::set<PimKind> stale, restarted;     // folders with an unknown key, and those asked to start again
    bool foldersStale{false}, foldersRestarted{false};  // the same for the folder list
    std::set<PimKind> taken;                // folders whose last answer the guest has
    std::string lastError, failure, timeZone;
    std::map<PimKind, int> refusals;  // of each folder's answer in a row
    // The last Sync request and its answer, to repeat when the guest retries a lost answer.
    std::string lastSyncTarget;
    Bytes lastSyncRequest, lastSyncResponse;
    FILE* trace{nullptr};
};

// The folder ServerId Frond gives a kind, and its item ServerIds as "<folder>:<record id>".
std::string AirSyncFolderId(PimKind kind);
// Call before the device gets a new partnership, which can follow a reset that wiped it.
bool AirSyncNewPartnership(SyncProfile& profile, const std::string& deviceKey, std::string& error);
// Call before a partnership is made on the device. The device can still have the folder list of one it
// lost and then syncs no folder, so the old list's key stops counting and it starts again from 0.
bool AirSyncNewFolderList(SyncProfile& profile, const std::string& deviceKey, std::string& error);

}  // namespace frondSync

#endif
