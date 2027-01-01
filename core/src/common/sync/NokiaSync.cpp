#include "NokiaSync.h"

#include "SyncMlWbxml.h"

namespace frondSync {

SyncMlResult SyncNokiaPhone(ObexClient& link, SyncProfile& profile, const std::string& key,
                                 const std::string& scope, SyncMlServer::Progress progress,
                                 std::function<void(const std::string&)> trace) {
    return SyncNokiaPhone(link, profile, key, scope, std::move(progress), std::move(trace), nullptr);
}

SyncMlResult SyncNokiaPhone(ObexClient& link, SyncProfile& profile, const std::string& key,
                            const std::string& scope, SyncMlServer::Progress progress,
                            std::function<void(const std::string&)> trace, SyncMlResult* partial) {
    if (partial) *partial = {};
    std::vector<SyncMlStore> stores;
    for (const auto& store : NokiaSyncStores())
        if (SyncMlServer::Wanted(profile, key, store)) stores.push_back(store);
    if (stores.empty()) return {};

    constexpr std::string_view type = "application/vnd.syncml+wbxml";
    std::string alert = "<SyncML><SyncHdr><VerDTD>1.1</VerDTD><VerProto>SyncML/1.1</VerProto>"
                        "<SessionID>1</SessionID><MsgID>1</MsgID><Target><LocURI>/</LocURI></Target>"
                        "<Source><LocURI>PC Suite</LocURI></Source></SyncHdr><SyncBody>";
    unsigned command = 0;
    for (const auto& store : stores) {
        alert += "<Alert><CmdID>" + std::to_string(++command) + "</CmdID><Data>206</Data><Item><Source><LocURI>" +
                 store.name.substr(2) + "</LocURI></Source><Meta><Type>" + store.type + "</Type></Meta></Item></Alert>";
    }
    alert += "<Final/></SyncBody></SyncML>";
    SyncMlServer sync(profile, key, scope, stores, std::move(progress));
    try {
        link.Connect(obexSyncMlTarget);
        link.Put(type, EncodeSyncMlWbxml(alert));
        for (unsigned message = 0; message < 4096; ++message) {
            const auto request = DecodeSyncMlWbxml(link.Get());
            if (trace) trace(request);
            const auto reply = sync.Handle(request);
            if (std::all_of(stores.begin(), stores.end(), [&](const auto& store) { return sync.Finished(store.name); })) {
                // The phone's last package acknowledges our changes and ends the SyncML exchange.
                link.Finish();
                return sync.Result();
            }
            link.Put(type, EncodeSyncMlWbxml(reply), [&] { sync.ReplySent(); });
        }
        throw std::runtime_error("The phone did not finish its SyncML session.");
    } catch (...) {
        if (partial) *partial = sync.Result();
        throw;
    }
}

}  // namespace frondSync
