#pragma once

#include "DeviceLink.h"
#include "DeviceSession.h"

namespace frondDevice {
// A docked Casio with PC Connect listening on the byte link.
// PreviewSync and Sync need an existing profile and a stable deviceKey for this pairing.
// Open readWrite for Sync in either direction. Reopen and preview after an uncertain write.
Result<std::unique_ptr<Session>> OpenCasio(std::shared_ptr<ByteLink> link, Access access = Access::readOnly);
}
