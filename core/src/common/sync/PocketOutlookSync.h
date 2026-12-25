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
};

// The kinds this can sync out of these.
std::vector<PimKind> PocketOutlookKinds(const std::vector<PimKind>& kinds);
// The handheld's store isn't known to be the one from the last sync, as after a reset, a new partnership or an
// older backup. What was linked is then matched again by what's in it, and nothing counts as deleted there.
bool PocketOutlookStartAgain(SyncProfile& profile, const std::string& deviceKey, std::string& error);
// One sync of these kinds, only with a partnership of our own. Throws std::runtime_error. Each record is stored
// before the handheld hears of it, so the next sync goes on wherever this one stops.
PocketOutlookCounts SyncPocketOutlookRecords(RraClient& handheld, SyncProfile& profile, const std::string& deviceKey,
                                             const std::vector<PimKind>& kinds);

}  // namespace frondSync

#endif
