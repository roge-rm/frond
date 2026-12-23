#ifndef FROND_CLIE_HHE_IMPORT_H
#define FROND_CLIE_HHE_IMPORT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace clieHheFirmware {

inline constexpr size_t maxArchiveSize = 32u << 20;

// tj25 is an i.MX1 machine. Its split ROM has the same form, and its DAL takes the card where it already is.
enum class Model { ux40, ux50, th55, vz90, tj25 };

struct SplitRomInfo {
    Model model{};
    size_t databaseCount{};
    bool supported{};
    bool bluetooth{};
    std::vector<uint8_t> dalBoot;
};

struct RomImage {
    SplitRomInfo info;
    std::vector<uint8_t> bytes;
    size_t cardOffset{};
    uint32_t paceDispatch{}, dspLibraryStart{}, dspLibraryEnd{};
};

// Builds the image with the DAL at offset zero and a Palm OS 5 ROM store after it.
bool Build(const uint8_t* data, size_t size, RomImage& image, std::string& error,
           bool allowUnsupported = false);

// Reads the DAL and SonySysInfo from a split archive and verifies that their model IDs agree.
bool Inspect(const uint8_t* data, size_t size, SplitRomInfo& info, std::string& error,
             bool allowUnsupported = false);

}  // namespace clieHheFirmware

#endif
