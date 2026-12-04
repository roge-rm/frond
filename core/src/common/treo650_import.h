#ifndef FROND_TREO650_IMPORT_H
#define FROND_TREO650_IMPORT_H

#include <string>

namespace treo650Firmware {

// Writes two new files. Returns an error message on failure. anyUpdater ("Allow unsupported ROMs") also takes an
// updater that isn't the stock GSM 1.20 or Sprint 1.12 one, when it holds the same pieces. stock, if given, says
// whether the updater read was a stock one (from the same read as the import).
std::string ImportUpdater(const std::string& inputPath, const std::string& iplPath,
                          const std::string& flashPath, bool anyUpdater = false, bool* stock = nullptr);

}

#endif
