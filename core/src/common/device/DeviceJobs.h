#ifndef FROND_DEVICE_JOBS_H
#define FROND_DEVICE_JOBS_H

// Longer work on a device. A job runs inside its call, on the session's thread, and so do its callbacks. They
// can't use the session, apart from Cancel. No job assumes the device can be put back as it was.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "DeviceError.h"
#include "DeviceInfo.h"

namespace frondDevice {

struct Progress {
    enum class Stage { preparing, reading, writing, waitingForUser, reconnecting, finishing };
    Stage stage{Stage::preparing};
    std::string item{};               // the file or record set in hand
    uint64_t done{0};                 // bytes moved so far
    std::optional<uint64_t> total{};  // not set when nobody knows
};

struct Prompt {
    std::string text{};
    std::vector<std::string> choices{};
};

// What a sync would do. Entries cover more than one kind when they share a store.
struct SyncPlan {
    struct Part {
        std::vector<PimKind> kinds;
        unsigned toDevice{0}, fromDevice{0}, deleted{0}, conflicts{0};
    };
    std::vector<Part> parts{};
    bool writes{false};  // the device would be changed
    // Stands for the records on both sides. The same plan later means neither side changed.
    std::string token{};
    std::string note{};
};

struct JobControl {
    std::function<void(const Progress&)> progress{};
    // Asked once, before the first file on the device changes; false ends the job with cancelled and nothing
    // written. Programs may be closed by then and are started again. plan is null for jobs that have none.
    std::function<bool(const SyncPlan* plan)> beforeFirstWrite{};
    // The index of the choice, -1 to stop the job. Unset, a job that has to ask ends with refused.
    std::function<int(const Prompt&)> prompt{};
    uint64_t deadlineMs{0};  // for the whole job, 0 for none
};

struct Skipped {
    std::string path{};
    ErrorCode why{ErrorCode::none};
    int32_t native{0};
};

struct JobReport {
    enum class Rollback { notNeeded, done, notPossible };
    std::string message{};
    std::vector<Skipped> skipped{};
    // Something on the device was changed. With an error as well, the job was only partly done unless rollback is
    // done.
    bool changed{false};
    Rollback rollback{Rollback::notNeeded};
    std::optional<SyncPlan> plan{};
};

struct BackupRequest {
    std::string volume{};
    std::string folder{};      // on the host, empty or missing
    bool closePrograms{true};  // those with files open there, started again after; never in a read-only session
};

struct RestoreRequest {
    std::string folder{};  // what Backup made
    bool closePrograms{true};
};

struct Package {
    std::string name{};  // its file name
    std::vector<uint8_t> data{};
    std::string volume{};
};

// Where a staged package went. The user, or the device's installer, still has to install it.
struct StagedPackage {
    std::string volume{}, path{};
};

struct SyncRequest {
    std::string root{};       // the sync folder, empty for the sync manager's
    std::string profile{};    // empty: the one assigned to the device, else Default
    std::string deviceKey{};  // the caller's id for the device, empty: one from the device
    // PreviewSync's token: the sync ends with changed when either side isn't as it was then.
    std::optional<std::string> expected{};
};

}  // namespace frondDevice

#endif
