#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace frondSync {

// SyncML 1.1 and its embedded DevInf document over OBEX.
std::vector<uint8_t> EncodeSyncMlWbxml(const std::string& xml);
std::string DecodeSyncMlWbxml(const std::vector<uint8_t>& bytes);

}
