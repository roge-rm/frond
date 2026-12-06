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

// custom: an image Frond has no profile for (CustomImage), taken with --any-firmware.
enum class Os { pocketPc2003Se, mobile5, mobile6, mobile61, mobile614, mobile65, mobile653, custom };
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

// An image with no profile that is still built for the Device Emulator board: B000FF, ARMv4 or ARMv4I, loaded
// in SDRAM with the board's OEMAddressTable and OAL name. Taken with --any-firmware under a CustomImage profile.
bool IsCustomImage(const uint8_t* data, size_t size, std::string& error);
// The profiles for custom images: edition and screen size, chosen by the user. Null for a size the Device
// Emulator doesn't offer. Ids are "custom-pocketpc-240x320", "custom-smartphone-176x220" and so on.
const ImageProfile* CustomImage(Edition edition, unsigned width, unsigned height);
inline constexpr unsigned customRamMib = 64;
struct ScreenSize {
    unsigned width, height;
};
// The screen sizes a custom image can take, the ones the SDK images use.
const std::vector<ScreenSize>& CustomScreenSizes();
// "Windows CE 6.0" from the kernel's version, or "Windows CE" when it can't be read.
std::string CustomImageName(const uint8_t* data, size_t size);
// The OS the board's keys follow: the profile's, or for a custom image pocketPc2003Se when its kernel is older
// than Windows CE 5 (Pocket PC 2003 takes Fn as 0x63, WM5 and later 0x21).
Os KeyboardOs(const ImageProfile& profile, const uint8_t* data, size_t size);
// Whether the image keeps its Storage size where the board can set it (FindStorageVariable).
bool HasStorageVariable(const uint8_t* data, size_t size);
// The apps keep a custom image as "other-<the first 16 hex digits of its SHA-256>.bin".
std::string OtherImageId(const uint8_t* data, size_t size);
bool IsOtherImageId(std::string_view id);
// An other-<hash> id whose image has a profile now (a later release added it); null for any other id.
const ImageProfile* FindImageByOtherId(std::string_view id);
// The profile an installed image id runs with: a profile id, or an other id whose hash has one.
const ImageProfile* FindInstalledImage(std::string_view id);
// An other id with no profile: the machine takes --any-firmware, --mde-screen and --mde-edition.
bool IsCustomImageId(std::string_view id);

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
    // The OAL reads its video mode from the 0xde12de34 block at PA 0x30020044, not the 2003 SE BOOT mailbox.
    // Images that aren't record images always do (WM5, WM 6.x); PlanBoot sets it for CE 5 record images too.
    bool videoArgs = false;
};

// The spans borrow the supplied image. On failure boot is left unchanged.
bool PlanBoot(const uint8_t* data, size_t size, BootImage& boot, std::string& error);

// The image bytes are borrowed for the duration of the callback. A later image can
// fail validation, so callers should publish their results only after Import succeeds.
using ImageVisitor = std::function<bool(const ImageProfile&, const uint8_t*, size_t)>;
bool Import(const std::string& path, const ImageVisitor& visit, std::string& error);

} // namespace deviceEmulator

#endif
