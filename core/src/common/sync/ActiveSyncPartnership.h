#ifndef FROND_ACTIVE_SYNC_PARTNERSHIP_H
#define FROND_ACTIVE_SYNC_PARTNERSHIP_H

#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "PimRecord.h"

#include "SynceRapi.h"

namespace frondSync {

bool HasActiveSyncPartnership(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid);

// Creates or verifies this profile's desktop partnership without reusing someone else's slot.
// making runs before anything of a missing one is written to the device.
uint32_t EnsureActiveSyncPartnership(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid,
                                     const std::function<void()>& making);

// Makes this profile's partnership the current one, enables the Pocket Outlook providers Frond
// serves (kinds; the others are turned off) and asks the device to start a Desktop AirSync sync with it. The device resets the
// current partnership when it disconnects, so this runs on every connect.
void StartActiveSyncDesktopSync(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid,
                                const std::vector<PimKind>& kinds);

// Whether the device is in the middle of a desktop sync: WM5 refuses a change to the sync settings
// with "access denied" until it is done. Empty when it gave no answer. Sets the same providers as
// StartActiveSyncDesktopSync.
std::optional<bool> ActiveSyncDesktopSyncRunning(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid,
                                                 const std::vector<PimKind>& kinds);

// Asks for one more sync with the partnership StartActiveSyncDesktopSync set up on this
// connection. False when the device doesn't take it.
bool RepeatActiveSyncDesktopSync(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid);

// Before Windows Mobile 5 a partnership is only an id and a name in one of two registry slots. ours is this
// profile's, full is both slots in use by other computers. Writes nothing. Both calls throw when a slot can't be
// read, or another computer's has the same id and there would be two of them.
enum class LegacyPartnership { none, ours, full };
LegacyPartnership FindLegacyPartnership(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid);

// Makes this profile's partnership the current one, in an empty slot if it isn't there yet. A slot in use is
// never touched. Returns its id, or 0 with nothing written when both slots are in use by other computers.
uint32_t EnsureLegacyPartnership(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid);

// The device's TIME_ZONE_INFORMATION in base64 from its registry, or empty when it can't be read.
// source, if given, gets the registry key it came from.
std::string ReadActiveSyncTimeZone(FrondRapi* client, std::string* source = nullptr);

// A registry call for a partnership that failed while the connection is still up, where the same call can work later.
struct LegacyCallFailed : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// A number Frond keeps beside its partnership on the handheld, new for each sync, or nothing. The handheld loses it
// with its records in a hard reset, and has an earlier one after an older backup.
std::optional<uint32_t> LegacySyncMark(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid);
void SetLegacySyncMark(FrondRapi* client, uint32_t profileId, const std::string& deviceGuid, uint32_t mark);

}  // namespace frondSync

#endif
