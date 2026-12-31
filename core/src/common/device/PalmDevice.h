#ifndef FROND_PALM_DEVICE_H
#define FROND_PALM_DEVICE_H

// Palm OS handhelds as a Session, over the HotSync protocol (DLP). The user starts it with the HotSync button.
// Opening one writes nothing on the handheld, not even a user name.
//
// The databases in the handheld's memory are Session's database calls. Memory cards are its volumes, on Palm OS 4 and
// up. The volume "RAM" stands for the handheld's memory: it has a size and is what Backup saves, and holds no files.
//
// Ending a session: a read-only one, or one that was cancelled, ends as an interrupted HotSync, so the handheld's last
// successful sync stays what it was. The handheld says so in an alert its user has to tap away.
//
// The handheld gives up on a quiet link, so give the session time with Idle every few seconds. While a sync's question
// is open the session keeps it there by itself, between the calls to JobControl's decide. beforeFirstWrite is called
// once and has to answer in a few seconds.
//
// PreviewSync and Sync do contacts, calendar, tasks and memos, in the older or the newer databases. The handheld needs
// a HotSync user. The profile is locked for as long as they run, so not with a RunHotSync on the same one. In a
// borrowed session the caller also sets the handheld's last sync computer and ends the HotSync.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "DeviceLink.h"
#include "DeviceSession.h"

namespace frondSync {
class DlpClient;
}

namespace frondDevice {

struct PalmOptions {
    Access access{Access::readOnly};
    // How the bytes travel. The framing, PADP or NetSync, is told from the handheld's first bytes.
    enum class Route { serial, infrared, usb, network } route{Route::serial};
    int openMs{120000};       // for the user to press the button
    int idleMs{30000};        // a call without any progress for this long ends the session
    int cancelMs{5000};       // for the answer in hand after a cancel; past it the session is unusable
    unsigned maxSpeed{115200};  // the most a SerialLink is changed to; it starts at 9600
    // Where the old copy of a database is kept while it's replaced on a handheld that can't rename one (Palm OS 2 and
    // before). Without it those can't be replaced. A copy stays here only when it may be the last one.
    std::string recoveryFolder{};
    // Sizes and times in a card's listings. They take a few calls for each file.
    bool listDetails{true};
};

struct PalmInfo {
    uint32_t romVersion{0};
    unsigned dlpMajor{1}, dlpMinor{0};
    uint32_t maxRecordSize{0};
    // The HotSync user: 0 and empty before the first HotSync.
    uint32_t userId{0};
    std::string userName{};
    // Microseconds since 1970 on the handheld's clock, 0 for never.
    int64_t lastSync{0}, lastSuccessfulSync{0};
    std::string memoryCard{};  // the name of its built-in memory card
    uint64_t romSize{0}, ramSize{0}, freeRam{0};
    bool cards{false};  // takes memory cards
};

class PalmSession : public Session {
   public:
    // As it was when the session opened. The "RAM" volume has the memory as it is now.
    const PalmInfo& Palm() const { return palm; }

   protected:
    using Session::Session;
    PalmInfo palm;
};

// Waits for the handheld and reads who it is. Close the link from another thread to give up early. It has to outlive
// the session.
//
// This one changes the port's speed as the handheld asks.
Result<std::unique_ptr<PalmSession>> OpenPalm(SerialLink& link, const PalmOptions& options = {});
// Bytes that need no speed: an emulated port, IrCOMM, or a USB handheld's bulk endpoints. On USB each Write has to be a
// transfer of its own, as a NetSync header and its message are two.
Result<std::unique_ptr<PalmSession>> OpenPalm(ByteLink& link, const PalmOptions& options);
// Network HotSync, on TCP port 14238. The handheld first looks for this side with a UDP packet to port 14237, which the
// caller answers.
Result<std::unique_ptr<PalmSession>> OpenPalm(NetworkLink& network, const PalmOptions& options = {});

// A session on a client that's open already, as in the middle of a HotSync. It reads who the handheld is, and neither
// starts nor ends the HotSync: that stays the caller's, with the client usable and nothing the session opened left open.
// Only the session may use the client meanwhile, and the client has to outlive it.
// If the answer to an open makes no sense, its handle isn't known and stays open until the HotSync ends.
// After a timeout or a lost link the client can't be used any more, as a late answer may still come: the caller has to
// end the HotSync.
//
// Of the options, access, recoveryFolder and listDetails count. The client keeps its own time limit, and a cancel waits
// for the answer in hand within it.
Result<std::unique_ptr<PalmSession>> BorrowPalm(frondSync::DlpClient& client, const PalmOptions& options = {});

// Whether a read-only session may send this DLP message.
bool PalmOnlyReads(const std::vector<uint8_t>& message);

}  // namespace frondDevice

#endif
