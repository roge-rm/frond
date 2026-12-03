#ifndef FROND_TREO650_IMPORT_H
#define FROND_TREO650_IMPORT_H

#include <string>

namespace treo650Firmware {

// Writes two new files. Returns an error message on failure.
std::string ImportUpdater(const std::string& inputPath, const std::string& iplPath,
                          const std::string& flashPath);

}

#endif
