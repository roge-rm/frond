#ifndef FROND_CLIE_HHE_IMPORT_H
#define FROND_CLIE_HHE_IMPORT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace clieHheFirmware {

inline constexpr size_t maxArchiveSize = 32u << 20;

// The TJ models are i.MX1 machines. Their split ROMs have the same form, and their DALs take the card where it
// already is.
enum class Model { ux40, ux50, th55, vz90, tj25, tj27, tj35, tj37, nx60, nx70v, nx73v, nx80v, nz90 };
inline constexpr bool IsTj(Model model) { return model >= Model::tj25 && model <= Model::tj37; }

// The NX and NZ models run from NOR flash with a small and a big card. The others load a ROM image into RAM.
inline constexpr bool RunsFromFlash(Model model) {
    return model == Model::nx60 || model == Model::nx70v || model == Model::nx73v || model == Model::nx80v ||
           model == Model::nz90;
}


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
// For a model that runs from flash it builds the whole NOR: a small card, then the store with the DAL in it.
bool Build(const uint8_t* data, size_t size, RomImage& image, std::string& error,
           bool allowUnsupported = false);

// Reads the DAL and SonySysInfo from a split archive and verifies that their model IDs agree.
bool Inspect(const uint8_t* data, size_t size, SplitRomInfo& info, std::string& error,
             bool allowUnsupported = false);

}  // namespace clieHheFirmware

#endif
