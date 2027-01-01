#pragma once

#include "ObexClient.h"
#include "PhoneIdentity.h"

namespace frondSync {

// Asks one OBEX service what it is, without writing anything on either side. Connects to target, reads the capability
// object if this is the files service, and disconnects. Returns whether the phone accepted the target.
//
// A refusal is an answer. The sync and files capabilities become yes only if the phone names the target in its reply
// or lists the service, and no only if it says it has no such target. A broken link or a bad reply throws, and
// phone keeps what was learned before it. Check client.Reusable() before the next job.
bool IdentifyObex(ObexClient& client, std::string_view target, PhoneIdentity& phone);

}  // namespace frondSync
