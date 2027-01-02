#pragma once

#include "PhonePimSession.h"
#include "../device_type5.h"
#include "../sync/NokiaSync.h"

namespace frondDevice {

// One Series 80 SyncML service claimed by Sync Manager, synced both ways in the stores its stock software is known to have.
class SymbianPimSession final : public PhonePimSession {
   public:
    SymbianPimSession(frondSync::ObexClient& link, frondSync::SyncProfile& profile, const frondSync::Assignment& job,
                      int type = deviceTypeNokia9300)
        : PhonePimSession(link, profile, job,
                          deviceTypeIsNokiaS80v25(type) ? frondSync::PhoneStores{frondSync::NokiaSyncStores(), {}}
                                                        : frondSync::PhoneStores{},
                          "PC Suite", false) {
        if (!deviceTypeIsNokiaS80v25(type)) SetUnusable();
        if (!Usable()) return;
        info.family = Family::nokiaSymbian;
        info.maker = "Nokia";
        info.model = type == deviceTypeNokia9500 ? "9500" : type == deviceTypeNokia9300i ? "9300i" : "9300";
        info.nativeType = type;
    }
};

}  // namespace frondDevice
