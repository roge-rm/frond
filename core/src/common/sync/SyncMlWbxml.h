#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace frondSync {

// SyncML 1.1 and its embedded DevInf document over OBEX.
std::vector<uint8_t> EncodeSyncMlWbxml(const std::string& xml);
// An embedded DevInf is left out, or kept as far as it can be read if devInf is set.
std::string DecodeSyncMlWbxml(const std::vector<uint8_t>& bytes, bool devInf = false);

}
