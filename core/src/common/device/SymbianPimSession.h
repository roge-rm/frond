#pragma once

#include "PhonePimSession.h"
#include "../device_type5.h"
#include "../sync/NokiaSync.h"

namespace frondDevice {

// One 9300 SyncML service claimed by Sync Manager, synced both ways in the stores its stock software is known to have.
class SymbianPimSession final : public PhonePimSession {
   public:
    SymbianPimSession(frondSync::ObexClient& link, frondSync::SyncProfile& profile, const frondSync::Assignment& job)
        : PhonePimSession(link, profile, job, {frondSync::NokiaSyncStores(), {}}, "PC Suite", false) {
        if (!Usable()) return;
        info.family = Family::nokiaSymbian;
        info.maker = "Nokia";
        info.model = "9300";
        info.nativeType = deviceTypeNokia9300;
    }
};

}  // namespace frondDevice
