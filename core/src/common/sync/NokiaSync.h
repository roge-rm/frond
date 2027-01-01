#pragma once

#include "ObexClient.h"
#include "SyncMl.h"

namespace frondSync {

inline const std::vector<SyncMlStore>& NokiaSyncStores() {
    static const std::vector<SyncMlStore> stores{
        {"./Contacts", {PimKind::contacts}, "text/x-vcard", "2.1"},
        {"./Calendar", {PimKind::calendar, PimKind::tasks}, "text/x-vcalendar", "1.0"}
    };
    return stores;
}

SyncMlResult SyncNokiaPhone(ObexClient& link, SyncProfile& profile, const std::string& key,
                           const std::string& scope, SyncMlServer::Progress progress = {},
                           std::function<void(const std::string&)> trace = {});

// Also returns the phone's answers so far if the link breaks.
SyncMlResult SyncNokiaPhone(ObexClient& link, SyncProfile& profile, const std::string& key,
                           const std::string& scope, SyncMlServer::Progress progress,
                           std::function<void(const std::string&)> trace, SyncMlResult* partial);

}  // namespace frondSync
