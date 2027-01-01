#include "NokiaSync.h"

#include "PhoneStores.h"

namespace frondSync {

SyncMlResult SyncNokiaPhone(ObexClient& link, SyncProfile& profile, const std::string& key,
                                 const std::string& scope, SyncMlServer::Progress progress,
                                 std::function<void(const std::string&)> trace) {
    return SyncNokiaPhone(link, profile, key, scope, std::move(progress), std::move(trace), nullptr);
}

SyncMlResult SyncNokiaPhone(ObexClient& link, SyncProfile& profile, const std::string& key,
                            const std::string& scope, SyncMlServer::Progress progress,
                            std::function<void(const std::string&)> trace, SyncMlResult* partial) {
    return SyncPhoneStores(link, profile, key, scope, "PC Suite", NokiaSyncStores(), false, std::move(progress),
                           std::move(trace), partial);
}

}  // namespace frondSync
