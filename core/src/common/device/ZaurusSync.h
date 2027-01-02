#pragma once

#include "DeviceLink.h"
#include "DeviceSession.h"

namespace frondDevice {

// Stock SL-C3000 only. Accept one TCP 4245 connection from the paired handheld after
// the user starts sync. Lend it unread until the session is destroyed, then close it.
// Close from another thread to cancel opening. Use a new connection after interruption.
// timeoutMs limits time without progress. The ROM version is unknown.
// Match the stock SL-C3000 model and version bytes, en or ja, RVP 1.0 and the
// store 7 AFT response (49 and ten zero bytes after the store count). Check the
// 52 fields in each record. These checks can't identify the firmware build.
// Contact sync off gives refused with native zero. A format mismatch gives unsupported.
// The pairing key is supplied by the caller. The link can't distinguish two units.
//
// Use a persistent deviceKey for this pairing, an existing profile and an explicit receive
// rule for contacts. PreviewSync returns the token required in SyncRequest::expected.
// On a new link confirm the same paired unit, then pass the same key, profile and rules.
// The token covers the full records, including fields that the library can't represent.
// Sync needs readWrite to import on the computer. Neither call deletes or writes on the Zaurus.
Result<std::unique_ptr<Session>> OpenZaurusSync(ByteLink& link, Access access = Access::readOnly,
                                              int timeoutMs = 10000);

// Separate connection. Enabling contacts builds the handheld's sync index. The worker
// asks first, only when inactive. Show the unknown ROM version and ask to enable contacts.
// A missing callback declines. After the callback the worker checks the link and status
// again. Answer promptly. No keepalive runs while waiting. On uncertain, check on a new connection.
Error EnableZaurusContacts(ByteLink& link, const std::function<bool()>& confirmStockC3000ContactsUnknownRom,
                           int timeoutMs = 10000);

}  // namespace frondDevice
