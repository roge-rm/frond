#pragma once

#include "DeviceLink.h"
#include "DeviceSession.h"

namespace frondDevice {
// A docked Casio with PC Connect listening on the byte link.
Result<std::unique_ptr<Session>> OpenCasio(std::shared_ptr<ByteLink> link, Access access = Access::readOnly);
}
