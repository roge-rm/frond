#ifndef FROND_POCKET_OUTLOOK_PIM_H
#define FROND_POCKET_OUTLOOK_PIM_H

// The organiser sync of a Pocket PC 2003 session (WindowsMobileDevice.cpp), owned or borrowed, over replication
// (Rra.h). A preview reads everything. Ordinary syncs can use the change list with a known partnership.

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../sync/PocketOutlookSync.h"
#include "DeviceJobs.h"
#include "DeviceLink.h"

typedef struct FrondRapi FrondRapi;

namespace frondDevice {

// The handheld's two connections for replication. The session keeps them between syncs, as a handheld can hang when
// they end and then starts no more of them.
class OutlookReplication {
   public:
    virtual ~OutlookReplication() = default;
    virtual frondSync::RraClient& Client() = 0;
    virtual bool Ended() const { return false; }
};

// ActiveSync owns the profile lock and accepts the two connections on the guest network.
struct OutlookInHand {
    frondSync::SyncProfile& profile;
    std::string key;
    bool pairedBefore;
    std::optional<bool> sendMemos;
    frondSync::PocketOutlookCounts& counts;
    std::function<std::unique_ptr<OutlookReplication>()> connect;
};

// What it needs of the session, all on the session's thread.
struct OutlookPimSession {
    NetworkLink* network;  // listens on port 5678 unless ActiveSync has the connections
    const OutlookInHand* hand;
    FrondRapi* client;
    std::unique_ptr<OutlookReplication>& replication;
    std::string guid;                  // empty when the handheld has none
    std::vector<PimKind> kinds;        // to give receipts for
    std::function<bool()> alive;       // keeps the link alive, false once it's gone. It never waits
    std::function<bool()> givenUp;     // a cancel has waited too long for the answer in hand
    std::function<bool(int ms)> idle;  // waits that long, false after a cancel or without the link
    std::function<bool()> cancelled;
    std::function<void(bool on)> shield;  // a cancel waits while it's on
};

Result<JobReport> SyncPocketOutlook(OutlookPimSession& session, const SyncRequest& request, const JobControl& control,
                                    frondSync::SyncJudge judge, bool preview);

}  // namespace frondDevice

#endif
