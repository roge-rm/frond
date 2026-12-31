#ifndef FROND_PSION_DEVICE_H
#define FROND_PSION_DEVICE_H

// EPOC Release 3 to 5 Psions and their relatives (Series 5, 5mx, Revo, Osaris, Geofox One) as a Session, over
// the Psion Link Protocol. SIBO machines aren't taken.
//
// PLP has no timeout of its own while nothing is asked, so Idle sends nothing: it only acks and answers what the
// Psion sends. A Psion that restarts its link (switched off and on, or put to sleep) ends the session.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "DeviceLink.h"
#include "DeviceSession.h"

namespace frondPlp {
class Host;
}

namespace frondDevice {

struct PsionOptions {
    Access access{Access::readOnly};
    // How to set the port up first; not set, it's used as it is.
    std::optional<SerialSetup> serial{SerialSetup{}};
    int openMs{15000};   // for the Psion to answer
    int idleMs{15000};   // a call without any progress for this long ends the session
    int cancelMs{5000};  // for the answer in hand after a cancel; past it the session is unusable
    // The clock the Psion compares its own with, seconds since 1970; the host's when unset. It isn't changed.
    std::function<uint32_t()> hostTime;
    // Oregon Osaris: Time and Calc stay open in jobs, as it can't start them again.
    bool keepClockAndCalculator{false};
    // Geofox One: closing Agenda over the link after a sync crashes its window server, so changed alarms are
    // registered when the user next opens it.
    bool agendaAlarmsOnOpen{false};
    // Only for a caller that can put the whole Psion back as it was and does so after any failed change, as an
    // emulator with a checkpoint. A replaced file with no room for a second copy is then written in place, and an
    // error can leave it cut short. Off, it fails with noSpace and the old file stays.
    bool checkpointed{false};
    // Whether it has Contacts, for a caller that knows the model. Not set, its programs say so.
    std::optional<bool> hasContacts;
    bool overInfrared{false};  // what the sync's status says it goes over
    // Takes the end of a failed sync, for a caller that puts the whole Psion back. It calls what it gets once that's
    // done, with the text for the profile's log and the status, and no file is written back over the link.
    std::function<void(std::function<void(std::string message)> end)> syncFailed;
};

// Connects and reads who it is. Close the link from another thread to give up early.
Result<std::unique_ptr<Session>> OpenPsion(SerialLink& link, const PsionOptions& options = {});

// A Psion whose link the caller carries itself, as an emulated one's bytes move while it runs.
class PsionLine : public Link {
   public:
    // Lets the Psion run a little, at most ms, and returns so what came of it can be looked at. False once the link
    // is gone for good. Not called again after that.
    virtual bool Wait(int ms) = 0;
};
// A session over a link the caller made, started and keeps: a link that still works stays up when the session ends.
// host's clock is line's. serial isn't used, and hostTime only when it's set.
Result<std::unique_ptr<Session>> OpenPsion(frondPlp::Host& host, PsionLine& line, const PsionOptions& options = {});

// What a read-only session lets through to the Psion's servers, which is every request its jobs and calls make.
// Anything not known to only read is kept back.
bool PsionOnlyReads(const std::string& server, const std::vector<uint8_t>& message);

}  // namespace frondDevice

#endif
