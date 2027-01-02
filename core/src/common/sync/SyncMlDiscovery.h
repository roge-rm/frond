#pragma once

#include "ObexClient.h"
#include "PhoneIdentity.h"
#include "SyncMl.h"

namespace frondSync {

struct SyncMlDiscovery {
    struct Store {
        std::string name, type;  // as the phone knows it, and the MIME type of its items
    };
    // What this computer calls itself. Stock Nokia 9300, 9300i and 9500 refuse any other name.
    std::string computer{"PC Suite"};
    std::vector<Store> stores{{"Contacts", "text/x-vcard"}, {"Calendar", "text/x-vcalendar"}};
};

// Reads the phone's stores and formats, which SyncML 1.1 only gives inside a sync. So this starts a two-way sync and
// hangs up before the phone may send its records. Ask the user first.
//
// It gets no profile, so nothing changes on our side. No record is sent or accepted either way. The phone shows
// that it's syncing, and may ask for permission, log a failed sync or keep notes of its own about it. The stock Nokias
// kept their anchors: a sync after this was still an ordinary one. That isn't known for other phones.
//
// If this or a later sync throws an ObexRefusal with status 0xd0, the phone may only be busy, so try again after a few
// seconds. A stock 9500 did that to a sync 2 s after another one, and took it after 4 s. A phone that doesn't take
// this computer's name gives the same status every time.
//
// Adds what it learns to phone. Anything the phone doesn't answer stays unknown, including stores it has but weren't
// asked for. A stock Nokia that has already synced with this computer name only says which stores it has. Throws if the
// phone refuses the sync, the link breaks or a reply is bad, keeping what was learned before it. Check
// client.Reusable() before the next job.
void DiscoverStoresByStartingSync(ObexClient& client, const SyncMlDiscovery& request, PhoneIdentity& phone);

// Adds what one of the phone's messages says about itself, for a phone that connects to this computer as a SyncML client.
// stores have the PC's names for its databases. A message it can't read adds nothing.
void LearnFromSyncMl(const std::string& message, const std::vector<SyncMlStore>& stores, PhoneIdentity& phone);

}  // namespace frondSync
