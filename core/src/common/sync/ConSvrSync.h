#pragma once

// A SyncML sync of a Sony Ericsson P800, P900 or P910i over its PC link. It sets up and starts the phone's own Remote
// sync through ConSvr, and the phone then connects to the PC as a SyncML client, once for each database.

#include <functional>
#include <string>
#include <vector>

#include "ConSvr.h"
#include "PhoneIdentity.h"
#include "PhoneStores.h"
#include "net/MRouterNetwork.h"

namespace frondSync {

// The PC's names for the databases of these phones, and the item types they use.
const std::vector<SyncMlStore>& PSeriesSyncStores();
ConSvr::Task PSeriesTask(const std::string& store);

struct ConSvrSync {
    std::string name{"Frond"};  // of the phone's Remote sync settings
    bool replace{true};         // settings of that name that are for something else
    // One for every database the settings have, and those that are enabled are synced. Each of these needs its store.
    std::vector<ConSvr::Task> tasks;
    std::vector<SyncMlStore> stores;
    PhoneSyncOptions options;
    int stopSeconds{0};         // how long the phone may take to end its sync after a failure, or 0 for its usual time
    PhoneIdentity* learn{nullptr};  // takes what the phone says about itself and its stores
    std::function<void(const std::string&)> trace;  // the phone's messages
};

// How the link is run while the sync waits. Each call moves it on by 5 ms.
struct ConSvrPump {
    std::function<void()> step;  // throws to stop the sync, and isn't used any more once it writes to the phone
    std::function<void()> run;   // never stops it. Used from the first write on, and to end the phone's sync
    // In nanoseconds, for every time limit. Without it the steps are counted, and the phone's service has the computer's.
    std::function<uint64_t()> clock;
};

// A sync that runs for more than 6 hours or 10000 messages fails as if the link broke.
//
// Throws when it fails, and the changes of a database that didn't finish are dropped. Those that did stay. partial, if
// set, has the result so far then.
SyncMlResult SyncOverConSvr(frondNet::MRouterNetwork& network, SyncProfile& profile, const std::string& key, const std::string& scope,
                            const ConSvrSync& sync, const ConSvrPump& pump, SyncMlServer::Progress progress = {},
                            SyncMlResult* partial = nullptr);

}  // namespace frondSync
