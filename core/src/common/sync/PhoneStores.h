#pragma once

#include "ObexClient.h"
#include "PhoneIdentity.h"
#include "SyncMl.h"

// What a sync needs beside a PhoneIdentity: a key for the phone, the stores both sides can use, and the sync itself.
// device/PhonePimSession.h puts them together.

namespace frondSync {

enum class PhoneId { deviceId, serial };

// A key for this one phone, made from one of its two IDs. Empty if it hasn't given that ID, or only a placeholder like
// IMEI:000000000000000. If both are empty there is no stable ID, so the caller has to make up a key for each phone the
// user adds. Never use the model for it, as two of the same model would share anchors and links.
//
// The two IDs give different keys for the same phone. Pick one when the phone is first added, keep the key and use it
// from then on, also when the phone doesn't repeat its ID. The ID can't be read back from the key.
std::string PhonePairingKey(const PhoneIdentity& phone, PhoneId id);

struct PhoneStores {
    std::vector<SyncMlStore> use;
    std::map<std::string, std::string> left;  // stores that can't be used, or only in part, and why
};

// The stores to sync, from what the phone said in DiscoverStoresByStartingSync. Each has to be there, send its items,
// and have a format Frond reads, which are vCard 2.1 and vCalendar 1.0. Without allowWrites all are receive only. With
// it, so are those that don't say they take items in that format.
//
// If two stores have the same format, the one that was asked for by name is used. If that doesn't settle it neither is,
// so remove one from storeList to choose.
//
// A store that has both formats is used for contacts, or for the calendar if another store has the contacts. left says
// so too. Its other items stay on the phone.
//
// A 9300, 9300i or 9500 that has already synced doesn't repeat its formats. Frond knows them, so maker and model are
// enough there. For other phones keep the PhoneIdentity of the first discovery.
PhoneStores ChoosePhoneStores(const PhoneIdentity& phone, bool allowWrites = false);

// As in SyncMlServer.
struct PhoneSyncOptions {
    bool separateStores{false}, allowProfileDeletes{false};
    std::map<std::string, SyncDecision> choices{};
};

// Connects, syncs the stores the profile doesn't skip and disconnects. Stores have to be in the profile's use for this
// phone only, see PhonePairingKey. computer is the name used for the discovery.
// partial, if set, also has the phone's answers so far when this throws.
SyncMlResult SyncPhoneStores(ObexClient& link, SyncProfile& profile, const std::string& key, const std::string& scope,
                             const std::string& computer, const std::vector<SyncMlStore>& stores, const PhoneSyncOptions& options,
                             SyncMlServer::Progress progress = {}, std::function<void(const std::string&)> trace = {},
                             SyncMlResult* partial = nullptr);

}  // namespace frondSync
