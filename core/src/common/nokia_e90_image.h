#ifndef FROND_NOKIA_E90_IMAGE_H
#define FROND_NOKIA_E90_IMAGE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Nokia E90 (RA-6) firmware: the core (.c00), a language pack (.v15, .v16 or another number) and the user
// disk (.01U) as Nokia's flash files. The versions it takes are in the table in the .cpp file.
namespace nokiaE90Image {

constexpr std::size_t maxFlashFileBytes = 96u << 20;

enum class Status {
    unrelated, missingCore, invalidCore, otherFirmware, missingLanguage, invalidLanguage, otherLanguage,
    missingUser, invalidUser, otherUser, accepted
};

struct Firmware {
    std::string version;
    std::vector<uint8_t> core;  // The inflated ROM image, linked at 0x80000000.
    // The PAPUBKEYS and PASUBTOC records the phone's loader leaves in memory for its secure side.
    std::vector<uint8_t> certificates, protectedApps;
    // The whole flash, 276 MB with each page's 64 spare bytes after its 2048 data bytes.
    std::vector<uint8_t> oneNand;
};

// True for a flash file with an OS core like the E90's, whatever its version.
bool LooksLikeCore(std::string_view input);
// Accepted, or why this core file can't be used.
Status DetectCore(std::string_view input);
// True for a core, language pack or user disk, whatever its version.
bool LooksLikePart(std::string_view input);
// Which of three files, given in any order, is the core, the language pack and the user disk.
std::array<unsigned, 3> Order(std::string_view first, std::string_view second, std::string_view third);
// Takes the files in any order. Fills firmware only when the whole set is accepted.
Status Import(std::string_view core, std::string_view language, std::string_view user, Firmware& firmware);
const char* Error(Status status);

}  // namespace nokiaE90Image

#endif
