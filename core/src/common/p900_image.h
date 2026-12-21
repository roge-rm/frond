#ifndef FROND_P900_IMAGE_H
#define FROND_P900_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

namespace p900Image {

inline constexpr size_t norBytes = 32u << 20;
inline constexpr size_t rolfOffset = 0x1d00000;
inline constexpr size_t p800CoreNorBytes = 16u << 20;
inline constexpr size_t p800DriveNorBytes = 32u << 20;
inline constexpr size_t p800RolfOffset = 12u << 20;

enum class Model { unknown, p800, p900, p910 };

Model DetectCore(const std::filesystem::path& path);

enum class Status {
    unrelated, invalidCore, wrongModel, otherFirmware, missingRolf, invalidRolf,
    missingCDrive, invalidCDrive, accessoryFirmware, accepted
};

struct Firmware {
    std::vector<uint8_t> nor;
    std::vector<uint8_t> cDrive;
};

Status InspectCore(std::string_view input, bool allowOther = false);
Status Import(std::string_view core, std::string_view rolf, std::string_view cDrive,
              bool allowOther, Firmware& firmware);
Status ImportP800(std::string_view core, std::string_view rolf, std::string_view cDrive,
                  Firmware& firmware);
const char* Error(Status status);
const char* ErrorP800(Status status);
Status ImportP910(std::string_view core, std::string_view rolf, std::string_view cDrive,
                  Firmware& firmware);
const char* ErrorP910(Status status);
const char* StagedImportError(const std::filesystem::path& path, bool staged = true, bool ritaChosen = true);

}  // namespace p900Image

#endif
