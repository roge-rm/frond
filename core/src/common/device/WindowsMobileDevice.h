#ifndef FROND_WINDOWS_MOBILE_DEVICE_H
#define FROND_WINDOWS_MOBILE_DEVICE_H

// Windows Mobile and Pocket PC handhelds as a Session, over ActiveSync's RAPI. Opening one makes no partnership
// and changes nothing on the handheld.
//
// The volumes are the internal storage, "\", and one for each folder at its root that is a storage of its own,
// "\Storage Card". Windows CE doesn't tell a card from a built-in flash store, so all of those say removable, and
// it has no id for them over RAPI: Volume::media is empty and a swapped card can't be told from the one before.
//
// A handheld before Windows Mobile 5 is asked every few seconds whether it's still there, so give the session time
// with Idle at least that often.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "DeviceLink.h"
#include "DeviceSession.h"

typedef struct FrondRapi FrondRapi;

namespace frondDevice {

struct WindowsMobileOptions {
    Access access{Access::readOnly};
    // modern is Windows Mobile 5 and 6: the handheld connects to this side's port 990 twice. legacy is Pocket PC
    // 2003 and before: it connects to port 5679, and this side to its port 990.
    enum class Route { modern, legacy } route{Route::modern};
    int openMs{90000};     // for the handheld's first connection
    int idleMs{15000};     // a call without any progress for this long ends the session
    int cancelMs{5000};    // for the answer in hand after a cancel; past it the session is unusable
    int rapiMs{20000};     // legacy: for the handheld to take the connection to its port 990
    int unlockMs{300000};  // for the user to unlock a Windows Mobile 6 handheld
    // The handheld's password, wrongTries is 0 the first time. Nothing ends the open. One that's empty, too long (255
    // characters, 39 for Windows Mobile 5) or has a zero in it is asked for again. Unset, a handheld with a password
    // ends with locked. The answer is wiped once it's sent.
    std::function<std::optional<std::u16string>(const DeviceInfo& device, int wrongTries)> askPassword{};
    // True before the password goes to the link and false after its reply: leave the link's bytes out of any log.
    std::function<void(bool)> passwordOnLink{};
    // Windows Mobile 6 takes the password on its own screen. True when that wait starts, false when it ends.
    std::function<void(bool)> unlockWait{};
};

// Waits for the handheld, reads who it is and opens RAPI. Close the network from another thread to give up early,
// which has to end its listeners and connections too. The network has to outlive the session.
Result<std::unique_ptr<Session>> OpenWindowsMobile(NetworkLink& network, const WindowsMobileOptions& options = {});

// A session for a few calls on a RAPI client that's connected already, as an ActiveSync session has one. It asks the
// handheld nothing first and leaves the client open, which has to outlive it. The client's own stream keeps the time
// limits and the link alive, and only the session may use it meanwhile. It can always write. partSize is the most
// one request reads or writes of a file. With replication, where a handheld before Windows Mobile 5 can reach port
// 5678, the session syncs its organiser too. That's the only port it uses there, and it has to outlive the session.
std::unique_ptr<Session> BorrowWindowsMobile(FrondRapi* client, uint32_t partSize = 16384, NetworkLink* replication = nullptr);

// The same in Frond's own ActiveSync session on Windows Mobile 5 or 6, for the organiser part of its sync.
struct ActiveSyncInHand;  // WindowsMobilePim.h
std::unique_ptr<Session> BorrowWindowsMobile(FrondRapi* client, const ActiveSyncInHand& session);

}  // namespace frondDevice

#endif
