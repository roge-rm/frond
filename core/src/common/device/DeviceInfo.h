#ifndef FROND_DEVICE_INFO_H
#define FROND_DEVICE_INFO_H

// Who the device is and what it can do. Both are read while the session opens, before anything could change on
// the device. Callers ask here and never guess by family.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../sync/PimRecord.h"

namespace frondDevice {

using frondSync::PimKind;

enum class Family { unknown, palm, windowsMobile, psionEpoc, psionSibo, zaurus, sonyEricsson, nokiaSymbian, nokiaGeos, casio };

struct DeviceInfo {
    Family family{Family::unknown};
    std::string maker, model;  // empty when the device doesn't say
    std::string osVersion{};
    std::string name{};                     // the device's own name for itself
    std::optional<std::string> stableId{};  // the same each time this device connects, and no other's
    std::optional<uint32_t> nativeType{};   // the device's own model number
};

struct PimCapability {
    PimKind kind{PimKind::contacts};
    bool toDevice{false}, fromDevice{false}, preview{false};
    // Kinds with the same store are kept in one file or database on the device, so they sync and preview together.
    std::string store{};
};

// The databases in the device's own memory, see DeviceDatabases.h.
struct DatabaseCapability {
    bool list{false}, read{false}, install{false}, remove{false};
    // Where the device can rename a database, a replace needs room for both copies and always leaves a whole one there.
    // Elsewhere it's deleted first with a copy kept in a host folder, and this is false without that folder.
    bool replace{false};
};

struct Capabilities {
    bool readOnly{true};  // the session's own rule; changing capabilities below are then off
    bool files{false};
    DatabaseCapability databases{};
    // A real backup and restore of the family's own, never one made from file copies.
    bool backup{false}, restore{false};
    // Putting a package where the device's own installer finds it, and installing it, are two things.
    bool stagePackages{false}, installPackages{false};
    std::vector<std::string> packageTypes{};  // lower case, without the dot
    std::vector<PimCapability> pim{};
    // The device starts the transfer, so a job waits for its user and may not know its size.
    bool deviceStartsJobs{false};
};

}  // namespace frondDevice

#endif
