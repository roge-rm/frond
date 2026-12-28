#ifndef FROND_NOKIA_S80_IMAGE_H
#define FROND_NOKIA_S80_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Nokia Series 80 2.0 firmware (9300, 9300i, 9500): the core (.c01), one language pack (.lNN) and
// the user disk (.uNN) as Nokia's flash files.
namespace nokiaS80Image {

constexpr std::size_t maxFlashFileBytes = 40u << 20;

enum class Model { unknown, nokia9300, nokia9300i, nokia9500 };

enum class Status {
    unrelated, invalidCore, otherFirmware, wrongModel, missingLanguage, invalidLanguage,
    otherLanguage, missingUser, invalidUser, accepted
};

struct Firmware {
    Model model{Model::unknown};
    std::string version;
    std::vector<uint8_t> core;       // The ROM image linked at 0x50000000.
    std::vector<uint8_t> extension;  // The language's own ROM image, linked after the core.
    std::vector<uint8_t> rofs;
    std::vector<uint8_t> rofx;
    std::vector<uint8_t> user;  // The whole FAT16 volume.

    // The core and the extension as the boot loader leaves them in memory.
    std::vector<uint8_t> rom() const;
};

// True for a flash file with a ROFS, so other firmware checks can be skipped.
bool LooksLikeCore(std::string_view input);
Model DetectCore(std::string_view input);
// Fills firmware only when the whole set is accepted for the wanted model.
Status Import(std::string_view core, std::string_view language, std::string_view user,
              Model wanted, Firmware& firmware);
const char* Error(Status status);

}  // namespace nokiaS80Image

#endif
