#ifndef FROND_WINDOWS_MOBILE_PIM_H
#define FROND_WINDOWS_MOBILE_PIM_H

// The organiser sync of a Windows Mobile 5 or 6 session (WindowsMobileDevice.cpp). The handheld runs it: it's asked to
// start, connects to port 26675 for each request, and says what changed there as it goes. So a preview only knows what
// would go to it and what was put off before, and the rest is asked about while it waits. What's put off is saved in the
// profile first, as the handheld won't send it again.

#include <functional>
#include <string>
#include <vector>

#include "../sync/ActiveSync.h"
#include "DeviceJobs.h"
#include "DeviceLink.h"

typedef struct FrondRapi FrondRapi;

namespace frondDevice {

// An ActiveSyncSession in the middle of its own sync. It has the partnership already and keeps the link alive by
// itself, and the sync asked for has to be one with SyncRequest::within. All of it has to outlive the borrowed session.
struct ActiveSyncInHand {
    std::string guid;
    const frondSync::GuestClock& clock;
    const frondSync::ActiveSyncSession::Waits& waits;
    // The handheld's connections to port 26675 go to this server until it's called with null, which returns once the
    // last of them is over.
    std::function<void(frondSync::AirSyncServer* server)> serve;
    std::function<bool()> ended;  // the link is gone
    const struct OutlookInHand* outlook{nullptr};  // Pocket PC 2003, in place of serve
};

// What it needs of the session, all on the session's thread.
struct MobilePimSession {
    NetworkLink* network;                  // null with inHand
    const ActiveSyncInHand* inHand;        // null for a session of its own
    FrondRapi* client;
    std::string guid;                      // all zeros when the handheld has none
    std::function<bool(int ms)> idle;      // keeps the link alive for that long, false once it's gone
    std::function<bool()> cancelled;
    std::function<void()>& meanwhile;      // set, it runs often during idle and calls to the client
    std::vector<PimKind> kinds;            // to give receipts for
};
// Shorter in tests. Not for inHand, which has its own.
extern frondSync::ActiveSyncSession::Waits mobilePimWaits;

Result<JobReport> SyncMobilePim(MobilePimSession& session, const SyncRequest& request, const JobControl& control,
                                frondSync::SyncJudge judge, bool preview);

}  // namespace frondDevice

#endif
