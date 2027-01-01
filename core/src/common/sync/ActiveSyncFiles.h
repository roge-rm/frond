#ifndef FROND_ACTIVE_SYNC_FILES_H
#define FROND_ACTIVE_SYNC_FILES_H

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "SynceRapi.h"

namespace frondSync {

class SyncProfile;

std::vector<std::string> ListActiveSyncFiles(const std::string& profileFolder);
void AddActiveSyncFile(const std::string& profileFolder, const std::string& name, const std::string& source);
void ExportActiveSyncFile(const std::string& profileFolder, const std::string& name, const std::string& destination);

// The handheld folder the profile's files go to, as UTF-8 ("\My Documents\Frond Sync"). deviceKey is
// the assignment's. Empty until the profile has exchanged files with that device.
std::string ActiveSyncGuestFolder(SyncProfile& profile, const std::string& deviceKey);

// For a handheld whose notes also sync by themselves (PocketOutlookSync.h), so each goes one way only.
struct ActiveSyncNotes {
    std::set<int64_t> memos;                      // the memos that sync there and not as files
    std::optional<std::set<std::string>> files;   // the files that are notes of those. Not known: no new memos
    bool newFiles{true};                          // whether a memo without a file can get one

    // From the exchange, for ImportActiveSyncNotes.
    bool waiting{false}, complete{false};
    std::set<std::string> unsettled;
    struct Pass {
        std::set<std::string> blocked, conflicts, fileOnly;
        unsigned unwrittenMemos{0}, memosWithoutRoom{0};
    } pass;
};

// An existing profile Files folder enables exchange with Frond Sync in the handheld's documents
// folder. device is the assignment's device key, a colon and the handheld's GUID. With notes, the memos wait for
// ImportActiveSyncNotes.
std::string ExchangeActiveSyncFiles(FrondRapi* client, SyncProfile& profile, const std::string& device,
                                    const std::string& profileFolder, bool syncNotes,
                                    ActiveSyncNotes* notes = nullptr);
// Makes and updates the memos from the notes that came. Call it once the handheld's own notes have synced, with memos
// and files as they are then. Returns what to add to the summary.
std::string ImportActiveSyncNotes(SyncProfile& profile, const std::string& profileFolder, ActiveSyncNotes& notes);

}  // namespace frondSync

#endif
