#pragma once

#include "ObexClient.h"
#include "PhoneIdentity.h"

namespace frondSync {

// Asks one OBEX service what it is, without writing anything on either side. Connects to target, reads the capability
// object if this is the files service, and disconnects. The link is closed after a refusal too.
//
// Returns whether this service has the target: yes if it names it in its reply, no if it says it has no such target,
// and unknown if it refuses for another reason or takes it without naming it. Each USB interface or Bluetooth channel
// is its own service, so a no here leaves phone as it was. A yes, or a service the phone lists, goes in phone.can.
//
// A broken link or a bad reply throws, and phone keeps what was learned before it. Check client.Reusable() before the
// next job.
Known IdentifyObex(ObexClient& client, std::string_view target, PhoneIdentity& phone);

}  // namespace frondSync
