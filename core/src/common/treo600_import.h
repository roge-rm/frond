#ifndef FROND_TREO600_IMPORT_H
#define FROND_TREO600_IMPORT_H

#include <cstddef>
#include <string>
#include <string_view>

namespace treo600Firmware {

constexpr size_t flashBytes = 8u << 20;

// The radio model in a flash image's token list ("CROW" for GSM, "SPCS" for Sprint), empty when it has none.
std::string_view RadioModel(std::string_view flash);

// Whether the file is a Treo 600 ROM updater, as its PRC or the zip it came in.
bool IsUpdater(const std::string& inputPath);

// Writes the flash image inside a GSM updater to a new file. An empty return value means success.
std::string ImportUpdater(const std::string& inputPath, const std::string& outputPath);

}  // namespace treo600Firmware

#endif
