#pragma once

#include <cstdint>
#include <string>
#include <vector>

// What a connected phone has said about itself. Plain data, filled by IdentifyObex and DiscoverStoresByStartingSync, or
// IdentifyMRouter and a sync for the Sony Ericssons. Nothing here is guessed from a model name. Start with an empty one
// for each connection.

namespace frondSync {

enum class Known : uint8_t { unknown, no, yes };

struct PhoneFormat {
    std::string type, version;  // MIME type
};

struct PhoneStore {
    std::string asked;     // the name asked for, empty if the phone listed the store by itself
    std::string name;      // the phone's own name for it
    Known present{};       // a store its DevInf lists is present, even if it refused the name asked for
    Known toPhone{}, fromPhone{};
    Known formats{};       // yes if the two lists are the phone's own, preferred format first
    std::vector<PhoneFormat> receives, sends;
};

struct PhoneCapabilities {
    Known sync{}, files{}; // over OBEX never no, as each service only speaks for itself
    Known stores{};        // yes once the phone has answered for storeList. It may have others
    std::vector<PhoneStore> storeList;
    // No phone says these yet, so they stay unknown until they're tried.
    Known preview{}, remove{}, recovery{}, installer{};
};

struct PhoneIdentity {
    std::string maker, model, software;
    // Either is often the IMEI, so keep them private. They can differ, so pair by one of them only.
    std::string serial;                 // from the files service's capability object
    std::string deviceId;               // from DevInf
    std::vector<std::string> services;  // the OBEX targets or mRouter services the phone lists, as it writes them
    PhoneCapabilities can;
};

}  // namespace frondSync
