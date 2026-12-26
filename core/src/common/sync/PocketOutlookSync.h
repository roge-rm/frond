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
    bool closed{false};      // the handheld refused something and closed the connection, so the next kind needs another
};

// The kinds this can sync out of these.
std::vector<PimKind> PocketOutlookKinds(const std::vector<PimKind>& kinds);
// Contacts, Tasks, Calendar, Notes: how the log and the profile call it.
const char* PocketOutlookName(PimKind kind);
// The handheld's store isn't known to be the one from the last sync, as after a reset, a new partnership or an
// older backup. What was linked of these kinds is then matched again by what's in it, and nothing counts as deleted
// there. With sameHandheld only their last sync was cut off, and what the handheld refused stays known.
bool PocketOutlookStartAgain(SyncProfile& profile, const std::string& deviceKey, const std::vector<PimKind>& kinds, std::string& error,
                             bool sameHandheld = false);
// Asks for the lists of these kinds. A connection does that only once, and can then sync each of them in turn. Throws
// std::runtime_error.
void PocketOutlookSubscribe(RraClient& handheld, const std::vector<PimKind>& kinds);
// Throws std::runtime_error when the handheld doesn't have this kind, or doesn't say what it has of it. The connection
// is still good for the others.
void PocketOutlookOffered(RraClient& handheld, PimKind kind);
// One sync of this kind, only with a partnership of our own. After an error the connection is no good any more, and
// the other kinds need another. Throws std::runtime_error. Each record is stored before the handheld hears of it, so
// the next sync goes on wherever this one stops. RraRefused means the handheld refused a record for the first time
// and closed the connection, with everything before that done. Without deletes nothing is deleted on either side.
// The calendar needs the handheld's TIME_ZONE_INFORMATION in base64. When that's another than the last time, the times
// in the profile move with the handheld's.
// Memos go against the notes of the handheld's Notes program. A note with more than typed text is never written or deleted,
// and one with no text, such as a recording, isn't looked at. The profile's own memos only go to a handheld that memos
// were chosen for (SyncProfile::PimActionChosen). A handheld without Notes syncs nothing.
PocketOutlookCounts SyncPocketOutlookRecords(RraClient& handheld, SyncProfile& profile, const std::string& deviceKey, PimKind kind,
                                             bool deletes = true, const std::string& zone = {});

}  // namespace frondSync

#endif
