#ifndef FROND_DEVICE_APPLICATIONS_H
#define FROND_DEVICE_APPLICATIONS_H

#include <optional>
#include <string>
#include <vector>

#include "DeviceError.h"
#include "DeviceJobs.h"

namespace frondDevice {

struct ApplicationCapabilities {
    bool list{}, launch{}, install{}, replace{}, remove{}, stage{};
    std::vector<std::string> installTypes{}, stageTypes{};  // lower case, without the dot
};

// Opaque within one adapter and one listing. Never resolve an expired id by name.
struct ApplicationId {
    std::string token{};
};

struct Application {
    ApplicationId id{};
    std::string name{};
    bool rom{}, launch{}, replace{}, remove{};
    std::vector<std::string> related{};  // show these Palm databases before confirming removal
};

struct ApplicationInstall {
    enum class State { none, started, installed };
    State state{State::none};  // started leaves the installer to finish on the handheld
    bool needsReset{};
    JobReport report{};  // changed covers Frond's writes only
    std::optional<ApplicationId> existing{};  // alreadyExists, valid until the next listing
};

// One caller at a time on the owning worker. Running machines service requests between
// slices. Neither the UI nor the emulator thread waits for its own command or callback.
// Concurrent calls return busy. Callbacks run on the caller's worker and must not reenter.
// A reset or stop permanently disconnects this adapter. An unconfirmed write is uncertain.
// Keep application names and tokens out of logs.
class Applications {
   public:
    virtual ~Applications() = default;
    // Cancel from any thread without waiting. Each operation checks current capabilities.
    virtual void Cancel() = 0;
    virtual ApplicationCapabilities Can() const = 0;

    // A new listing or a change of machine invalidates earlier ids. Recheck the target
    // before use. Return notFound for stale ids. ROM entries allow only Launch.
    virtual Result<std::vector<Application>> List(const JobControl& control = {}) = 0;
    virtual Error Launch(const ApplicationId& id) = 0;

    // Pass a replacement id only after confirmation. Otherwise a collision returns
    // alreadyExists. A mismatched replacement returns changed without writing.
    // Preserve the original on failure or report incomplete or uncertain.
    virtual Result<ApplicationInstall> Install(const Package& package,
                                               const std::optional<ApplicationId>& confirmedReplacement = {},
                                               const JobControl& control = {}) = 0;

    // Refuse an unconfirmed removal or a change in the set of related databases.
    // On partial removal report incomplete and list the remaining databases in skipped.
    enum class Removal { cancel, confirmed };
    virtual Result<JobReport> Remove(const ApplicationId& id, Removal decision,
                                     const JobControl& control = {}) = 0;

    // Stage only copies the package. A card image must be writable and unmounted.
    virtual Result<StagedPackage> Stage(const Package& package, const JobControl& control = {}) = 0;
};

}  // namespace frondDevice

#endif
