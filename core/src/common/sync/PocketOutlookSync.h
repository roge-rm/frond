#ifndef FROND_POCKET_OUTLOOK_SYNC_H
#define FROND_POCKET_OUTLOOK_SYNC_H

// Syncs Pocket Outlook's records with the profile's over replication (Rra.h), before Windows Mobile 5. The same
// rules as over AirSync: both changed keeps both, a change wins over a delete.

#include <string>
#include <vector>

#include "AirSync.h"
#include "Rra.h"
#include "SyncStore.h"

namespace frondSync {

struct PocketOutlookCounts : AirSyncCounts {
    unsigned skipped{0};     // records one side couldn't take
    bool unfinished{false};  // something has to wait for the next sync
    bool deletesWait{false};  // and so do deletes, as this sync wasn't to make any
};

// The kinds this can sync out of these.
std::vector<PimKind> PocketOutlookKinds(const std::vector<PimKind>& kinds);
// Contacts, Tasks: how the log and the profile call it.
const char* PocketOutlookName(PimKind kind);
// The handheld's store isn't known to be the one from the last sync, as after a reset, a new partnership or an
// older backup. What was linked of these kinds is then matched again by what's in it, and nothing counts as deleted
// there. With sameHandheld only their last sync was cut off, and what the handheld refused stays known.
bool PocketOutlookStartAgain(SyncProfile& profile, const std::string& deviceKey, const std::vector<PimKind>& kinds, std::string& error,
                             bool sameHandheld = false);
// One sync of this kind, only with a partnership of our own, on a connection of its own, so what goes wrong with one
// kind leaves the others alone. Throws std::runtime_error. Each record is stored before the handheld hears of it, so
// the next sync goes on wherever this one stops. RraRefused means the handheld refused a record for the first time
// and closed the connection, with everything before that done. Without deletes nothing is deleted on either side.
PocketOutlookCounts SyncPocketOutlookRecords(RraClient& handheld, SyncProfile& profile, const std::string& deviceKey, PimKind kind,
                                             bool deletes = true);

}  // namespace frondSync

#endif
