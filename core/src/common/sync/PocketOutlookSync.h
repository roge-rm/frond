#ifndef FROND_POCKET_OUTLOOK_SYNC_H
#define FROND_POCKET_OUTLOOK_SYNC_H

// Syncs Pocket Outlook's records with the profile's over replication (Rra.h), before Windows Mobile 5. The same
// rules as over AirSync: both changed keeps both, a change wins over a delete.

#include <optional>
#include <set>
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
    unsigned heldBack{0};    // the profile's own memos that stayed here, by sendMemos or because Notes can't have them
    unsigned untyped{0};     // notes that stay on the handheld, as they have no typed text
    // Of repeating appointments, with changes of their own that are new in this sync. They're only on the handheld.
    unsigned changedOccurrences{0};
    // The names in small letters of the files in Frond Sync that synced here as notes. Nothing when that isn't sure.
    std::optional<std::set<std::string>> files;
};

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
// The memos that sync with this handheld's notes as above, or did or will, and the names in small letters of the ones
// that are in Frond Sync. The files there leave them alone (ActiveSyncFiles.h). Throws std::runtime_error.
struct PocketOutlookNotes {
    std::set<int64_t> memos;
    std::set<std::string> files;
};
PocketOutlookNotes ReadPocketOutlookNotes(SyncProfile& profile, const std::string& deviceKey);

}  // namespace frondSync

#endif
