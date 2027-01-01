#ifndef FROND_TREO600_IMPORT_H
#define FROND_TREO600_IMPORT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace treo600Firmware {

constexpr size_t flashBytes = 8u << 20;

// The radio model in a flash image's token list ("CROW" for GSM, "SPCS" for Sprint), empty when it has none.
std::string_view RadioModel(std::string_view flash);

// Whether the file is a Treo 600 ROM updater, as its PRC or the zip it came in. A damaged zip still counts when the ROM's
// header in it can be read; MakeFlash then says it's damaged.
bool IsUpdater(const uint8_t* data, size_t size);
bool IsUpdater(const std::string& inputPath);

// The flash image inside a GSM updater, into memory or a new file. An empty return value means success.
std::string MakeFlash(const uint8_t* data, size_t size, std::vector<uint8_t>& flash);
std::string ImportUpdater(const std::string& inputPath, const std::string& outputPath);

// The ROM the boot code unpacks from a flash image, as Palm OS sees it. Empty when the image has none.
std::vector<uint8_t> RomImage(const uint8_t* flash, size_t size);

}  // namespace treo600Firmware

#endif
