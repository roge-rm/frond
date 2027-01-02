#pragma once

// A real Sony Ericsson P800, P900 or P910i on a serial port the caller supplies, synced with the code Frond uses for its
// emulated ones. No threads, sockets or emulator.
//
// 1. Connect and IdentifyMRouter. Both only read, but the phone writes files of its own whenever it connects.
// 2. A first receive-only sync with device/PhonePimSession.h. It brings the phone's records in, and the phone says what
//    it is and which formats it takes.
// 3. With that, kept by the caller, a sync can go both ways once the user agreed to it.
//
// A sync of any kind changes the phone, also a receive-only one: it makes Remote sync settings with the name in
// MRouterSync, the phone shows the sync, and it keeps its own note of it with those settings. The settings stay, as the
// next sync needs them. A phone that hasn't said what it takes is receive only.

#include <functional>
#include <memory>

#include "ConSvrSync.h"
#include "MRouterLink.h"
#include "PhoneStores.h"

namespace frondModem { class MRouterCable; }

namespace frondSync {

// The PC's side of the phone's cable connection: mRouter's greeting, PPP and the phone's registration. The phone starts
// it when it's in PC connect mode, so that has to be on. Failures throw, as ObexLinkError if it was the link.
//
// The phone expects answers for as long as it's connected, so call Serve while nothing else runs.
class MRouterClient {
   public:
    explicit MRouterClient(MRouterLink& link);
    ~MRouterClient();
    MRouterClient(const MRouterClient&) = delete;
    MRouterClient& operator=(const MRouterClient&) = delete;

    // Opens the link if it isn't and waits for the phone to register. step is called about every 5 ms and may throw to
    // stop. False if the phone did that in a way Frond doesn't know, and then nothing else can be done with it.
    //
    // A phone that lost its last connection without an end to it can take five minutes before it starts another. Turning
    // PC connect mode off and on may be needed.
    bool Connect(unsigned timeoutMs = 60000, const std::function<void()>& step = {});

    // The phone is there and has registered.
    bool Connected() const;

    // Answers the phone for this long. Returns early once it's gone.
    void Serve(unsigned ms);

    // Ends the connection, which takes the phone up to 2 s, and closes the link within another 2 s. Only closes the link
    // after a failure or a Cancel. Each open link is closed once, and the client can Connect again. Also done by the
    // destructor, so Cancel the link first if that may not wait.
    void Close() noexcept;

    // For the jobs: runs the link for 5 ms.
    void Pump();
    frondNet::MRouterNetwork& Network() { return network; }
    uint64_t Now() { return link.Now(); }

   private:
    MRouterLink& link;
    frondNet::MRouterNetwork network;
    std::unique_ptr<frondModem::MRouterCable> cable;
    std::vector<uint8_t> waiting;  // for the phone, not yet taken by the link
    uint64_t taken = 0;            // when the link last took any
    bool open = false, failed = false;
};

// Adds what the connected phone says without a sync: its maker, the services it registered, whether its sync service
// answers and the stores that one offers. Only reads. What it doesn't say stays unknown, such as its model, software,
// ID and formats. Throws if the connection breaks, keeping what was learned before it.
void IdentifyMRouter(MRouterClient& client, PhoneIdentity& phone);

// The stores to sync, with PSeriesSyncStores' names. All are receive only without allowWrites. With it, so are those
// where phone doesn't say that it takes their format, which it only does in a sync.
PhoneStores ChooseMRouterStores(const PhoneIdentity& phone, bool allowWrites = false);

struct MRouterSync {
    std::string name{"Frond"};  // of the Remote sync settings on the phone, up to 20 letters, digits and spaces
    PhoneIdentity* phone{nullptr};  // needed, from IdentifyMRouter or an earlier sync, and gets what the phone says in this one
    std::vector<SyncMlStore> stores;  // from ChooseMRouterStores
    PhoneSyncOptions options;
    std::function<void()> step;  // called about every 5 ms until the sync begins to write, and may throw to stop it
    std::function<void(const std::string&)> trace;
};

// Syncs the stores the profile doesn't skip, one after the other. A store that finished is saved, also if a later one
// fails, and partial has what came of it then. Settings of the same name for something else are left alone, and the sync
// is refused. Key and scope as in SyncPhoneStores.
SyncMlResult SyncMRouterPhone(MRouterClient& client, SyncProfile& profile, const std::string& key, const std::string& scope,
                              const MRouterSync& sync, SyncMlServer::Progress progress = {}, SyncMlResult* partial = nullptr);

}  // namespace frondSync
