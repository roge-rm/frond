#ifndef FROND_ACTIVE_SYNC_FILES_H
#define FROND_ACTIVE_SYNC_FILES_H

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

// An existing profile Files folder enables exchange with Frond Sync in the handheld's documents
// folder. device is the assignment's device key, a colon and the handheld's GUID.
std::string ExchangeActiveSyncFiles(FrondRapi* client, SyncProfile& profile, const std::string& device,
                                    const std::string& profileFolder, bool syncNotes);

}  // namespace frondSync

#endif
