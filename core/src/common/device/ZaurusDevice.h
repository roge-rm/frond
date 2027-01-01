#pragma once

#include <memory>
#include "DeviceLink.h"
#include "DeviceSession.h"

namespace frondDevice {

// Supply a connected PC Link stream (normally TCP 139) after the file server starts.
// The caller owns the link and closes it after the session. Use a fresh connection
// after an interrupted exchange. timeoutMs is the idle limit between bytes.
Result<std::unique_ptr<Session>> OpenZaurus(ByteLink& link, Access access = Access::readOnly, int timeoutMs = 10000);

}  // namespace frondDevice
