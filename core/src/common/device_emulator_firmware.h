#ifndef FROND_DEVICE_EMULATOR_FIRMWARE_H
#define FROND_DEVICE_EMULATOR_FIRMWARE_H

#include "device_emulator_storage.h"
#include "device_profile5.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace deviceEmulator {

enum class Os { pocketPc2003Se, mobile5, mobile6, mobile61, mobile614, mobile65, mobile653 };
enum class Edition { pocketPc, professional, standard };
enum class Model { classic, phone };

struct ImageProfile {
    const char* id;
    const char* fileName;
    const char* sha256;
    Os os;
    Edition edition;
    Model model;
    unsigned width, height, dpi, ramMib;
};

inline constexpr size_t maxImageSize = 96u << 20;

const ImageProfile* FindImage(std::string_view id);
const ImageProfile* FindImageByHash(std::string_view sha256);
bool IsImageCandidate(const uint8_t* prefix, size_t prefixSize, size_t imageSize);
std::string ImageLabel(const ImageProfile& profile);
DisplayMode ImageDisplayMode(const ImageProfile& profile);
bool HasCellular(const ImageProfile& profile);

// WM5 and WM 6.x images, whose Storage size can be set (device_emulator_storage.h).
bool HasStorageSetting(const ImageProfile& profile);
// The RAM a Storage size above the default has to leave (StorageFits). WM5 VGA can't draw Today
// with only the base 64 MiB bank left, so WM5 keeps 128.
unsigned StorageReserveMib(const ImageProfile& profile);
const ImageProfile* Identify(const uint8_t* data, size_t size, std::string& error);

struct BootSpan {
    uint32_t physical;
    const uint8_t* data;
    size_t size;
};

struct BootImage {
    uint32_t entry = 0;
    // The Pocket PC 2003 SE layout: an ARMv4 B000FF image with its own boot arguments. WM5 B000FF images
    // load into SDRAM the same way but boot like WM 6.x, so they leave this clear.
    bool record = false;
    std::vector<BootSpan> spans;
};

// The spans borrow the supplied image. On failure boot is left unchanged.
bool PlanBoot(const uint8_t* data, size_t size, BootImage& boot, std::string& error);

// The image bytes are borrowed for the duration of the callback. A later image can
// fail validation, so callers should publish their results only after Import succeeds.
using ImageVisitor = std::function<bool(const ImageProfile&, const uint8_t*, size_t)>;
bool Import(const std::string& path, const ImageVisitor& visit, std::string& error);

} // namespace deviceEmulator

#endif
