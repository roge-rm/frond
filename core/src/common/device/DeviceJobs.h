#ifndef FROND_DEVICE_JOBS_H
#define FROND_DEVICE_JOBS_H

// Longer work on a device. A job runs inside its call, on the session's thread, and so do its callbacks. They
// can't use the session, apart from Cancel. No job assumes the device can be put back as it was.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../sync/PimRules.h"
#include "DeviceError.h"
#include "DeviceInfo.h"

namespace frondDevice {

using frondSync::SyncChange;
using frondSync::SyncDecision;
using frondSync::SyncDirection;
using frondSync::SyncReceipt;
using frondSync::SyncRemovals;
using frondSync::SyncRule;
using frondSync::SyncRuleSet;
using frondSync::SyncSide;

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
    // Each change with what may be decided about it, those that can't be done included. The counts above leave
    // those out.
    std::vector<SyncChange> changes{};
    std::vector<SyncRemovals> removals{};  // the batches of deletions that are asked about as one
    bool complete{true};  // false when the device can't list everything first, so more may come up during the sync
    bool writes{false};   // the device would be changed
    // Stands for the records on both sides, their links and the rules. The same plan later means none of them changed.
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
    // What to do about one change: each conflict, and every change with a preview rule. It answers right away or in a
    // second or so. With nothing yet it's asked again, once the device had what it needs to stay on the line. An
    // answer the change doesn't allow counts as defer. Unset, a conflict goes by the usual merge and what a preview
    // rule asks about is deferred.
    std::function<std::optional<SyncDecision>(const SyncChange&)> decide{};
    // The same for a large batch of deletions, or each batch with askAllRemovals. Allowed, its records aren't asked about one by one. Unset, a batch
    // under a rule or askAllRemovals is deferred.
    std::function<std::optional<bool>(const SyncRemovals&)> decideRemovals{};
    uint64_t deadlineMs{0};  // for the whole job, 0 for none
    // For clients that only ask about uncertain links. Otherwise decide gets those too.
    std::function<std::optional<SyncDecision>(const SyncChange&)> decideMatch{};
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
    std::vector<SyncReceipt> receipts{};  // of a sync, one for each kind the device has or a rule was given for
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
    // What each kind may do. One without a rule goes by the profile's PimAction. Kinds with the same store need the
    // same rule. Give the preview and its sync the same ones.
    SyncRuleSet rules{};
    bool previewAll{false};  // as if every kind had a preview rule
    // Every batch of deletions is asked about, by kind and side, with or without a rule. Nothing else is.
    bool askAllRemovals{false};
    // Palm only, for a profile that lost its links, as after a recovery. The first time all of a kind was read, records
    // that say the same on both sides, category and privacy included, are linked one for one where neither has a link.
    // Every batch of deletions is asked about in that sync.
    bool linkIdentical{false};
    // What was decided on the preview, by the id of a change or of removals (apply or defer). Needs expected,
    // except with PhonePimSession. These go before JobControl's questions.
    std::map<std::string, SyncDecision> decisions{};
    // For a caller in the middle of a longer sync of its own with this device, on a borrowed session, as Frond's sync
    // manager. It holds the profile's lock, and does the log, the last sync and an overwrite's recovery copy itself.
    bool within{false};
    // Palm only, and only with within: this profile was the last to finish a sync with the handheld, so the marks there
    // say what changed since and only that is read.
    bool trustMarks{false};
};

}  // namespace frondDevice

#endif
