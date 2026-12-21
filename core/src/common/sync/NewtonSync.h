#ifndef FROND_SYNC_NEWTON_SYNC_H
#define FROND_SYNC_NEWTON_SYNC_H

#include "SyncStore.h"
#include "newton/DockServices.h"

namespace frondSync {

class NewtonSync {
   public:
    ~NewtonSync();
    bool Run(frondNewton::DockProtocol& dock, const frondNewton::DockProgress& progress, std::string& summary);
    bool Settle(bool ok, frondNewton::DockProtocol& dock, std::string& summary);

   private:
    SyncLibrary library;
    ProfileSyncLock lock;
    SyncProfile profile;
    Assignment assignment;
    bool transaction{};
};

}  // namespace frondSync
#endif
