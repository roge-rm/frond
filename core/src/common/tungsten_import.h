#ifndef FROND_TUNGSTEN_IMPORT_H
#define FROND_TUNGSTEN_IMPORT_H

#include <string>

namespace tungstenFirmware {

enum class SplitRom { unknown, tungstenT, tungstenT2, earlyT };

// Recognises stock split archives by size and SHA-256.
SplitRom IdentifySplitRom(const std::string& inputPath);

// Writes a new NOR image at outputPath. An empty return value means success.
// Unverified ZIPs must still contain a supported release DAL.
std::string ImportSplitRom(const std::string& inputPath, const std::string& outputPath,
                           bool allowUnsupported = false);

}  // namespace tungstenFirmware

#endif
