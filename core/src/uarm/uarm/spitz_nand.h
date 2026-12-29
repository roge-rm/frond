#ifndef SPITZ_NAND_H
#define SPITZ_NAND_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "device_type5.h"
#include "reschedule.h"

struct ArmMem;
struct MemoryBuffer;
struct NAND;
struct SpitzNand;

constexpr size_t spitzNandRawSize = 1024 * 32 * 528;
constexpr size_t spitzLargeNandRawSize = 1024 * 64 * 2112;
constexpr size_t spitzNandDbkSize = spitzNandRawSize + 1025 * 16;
constexpr size_t spitzLargeNandDbkSize = spitzLargeNandRawSize + 1025 * 16;

constexpr size_t spitzClamshell64RawSize = 4096 * 32 * 528;
constexpr size_t spitzClamshell128RawSize = 8192 * 32 * 528;
constexpr size_t spitzClamshell64DbkSize = spitzClamshell64RawSize + 4097 * 16;
constexpr size_t spitzClamshell128DbkSize = spitzClamshell128RawSize + 8193 * 16;

constexpr size_t spitzTosaRawSize = spitzClamshell64RawSize;
constexpr size_t spitzTosaDbkSize = spitzClamshell64DbkSize;

enum class SpitzNandModel { unknown, slC1000, slC3000, slC3100, slC3200, slC700, slC750, slC760, slC860, sl6000, slB500, sl5600 };

inline constexpr DeviceType5 spitzNandDevice(SpitzNandModel model) {
    switch (model) {
        case SpitzNandModel::slC1000: return deviceTypeAkita;
        case SpitzNandModel::slC3000: return deviceTypeSpitz;
        case SpitzNandModel::slC3100: return deviceTypeBorzoi;
        case SpitzNandModel::slC3200: return deviceTypeTerrier;
        case SpitzNandModel::slC700: return deviceTypeZaurusC700;
        case SpitzNandModel::slC750: return deviceTypeZaurusC750;
        case SpitzNandModel::slC760: return deviceTypeZaurusC760;
        case SpitzNandModel::slC860: return deviceTypeZaurusC860;
        case SpitzNandModel::sl6000: return deviceTypeTosa;
        case SpitzNandModel::slB500:
        case SpitzNandModel::sl5600: return deviceTypeZaurusB500;
        case SpitzNandModel::unknown: return deviceTypeInvalid;
    }
    return deviceTypeInvalid;
}

inline constexpr SpitzNandModel corgiNandModel(DeviceType5 type) {
    switch (type) {
        case deviceTypeZaurusC700: return SpitzNandModel::slC700;
        case deviceTypeZaurusC750: return SpitzNandModel::slC750;
        case deviceTypeZaurusC760: return SpitzNandModel::slC760;
        case deviceTypeZaurusC860: return SpitzNandModel::slC860;
        default: return SpitzNandModel::unknown;
    }
}

struct SpitzNandInfo {
    SpitzNandModel model{};
    uint32_t bootBytes{};
    uint32_t rootBytes{};
    uint32_t homeBytes{};
};

// How many initial bytes to read for metadata, or zero for an unsupported image size.
size_t spitzNandBootPrefixSize(size_t imageSize);
// Reads the partition table and model ID from the boot area of a raw NAND or DBK.
bool spitzReadNandInfoFromPrefix(const uint8_t* data, size_t prefixSize, size_t imageSize,
                               SpitzNandInfo& info);
bool spitzReadNandInfo(const uint8_t* data, size_t size, SpitzNandInfo& info);
// Whether a Poodle has no programmed home data. The stock JFFS2 cleanmarkers live in spare bytes.
bool spitzPoodleHomeIsBlank(const uint8_t* raw, size_t size, const SpitzNandInfo& info);

// Checks a firmware file without reading the NAND data beyond the boot area.
using SpitzNandReader = bool (*)(void* context, size_t offset, uint8_t* data, size_t size);
bool spitzValidateNandFile(size_t size, DeviceType5 model, SpitzNandReader read, void* context);


// Converts separate main and spare runs in a service backup to interleaved NAND pages.
bool spitzImportDbk(const uint8_t* data, size_t size, std::vector<uint8_t>& raw);
// Reads the stock Linux zImage from the Sharp logical boot partition.
bool spitzExtractKernel(const uint8_t* raw, size_t size, std::vector<uint8_t>& kernel);
// Sharp's NAND loader (MAINTE.BIN): the first 0x40000 bytes of the logical boot area, which the
// PROM copies to VA 0x210000. Fails when the area isn't mapped or doesn't start with an ARM branch.
constexpr size_t spitzLoaderSize = 0x40000;
bool spitzReadLoader(const uint8_t* raw, size_t size, std::vector<uint8_t>& loader);

// Whether a raw NAND holds Sharp's update mode: the loader, the maintenance zImage at logical
// 0x220000 and the maintenance INITRD.GZ at 0x360000, all three read by MAINTE.
bool spitzHasUpdateMode(const uint8_t* raw, size_t size);

enum class SpitzMaintenanceCopy { copied, badNand, badDbk, otherModel, noMaintenance, noSpace };
// Copies MAINTE.BIN, the maintenance zImage and INITRD.GZ with their version-block entries from a
// Sharp service backup (DBK) of the same model into a raw NAND, for NANDs built from an updater,
// which has none of them. The rest of the NAND is left as it was.
SpitzMaintenanceCopy spitzCopyMaintenance(std::vector<uint8_t>& raw, const uint8_t* dbk, size_t dbkSize);

SpitzNand* spitzNandInit(ArmMem* mem, Reschedule reschedule, uint8_t* raw, size_t size,
                         const MemoryBuffer* pageBuffer, SpitzNandModel model = SpitzNandModel::unknown);
void spitzNandDestroy(SpitzNand* controller);
// Whether the NAND's chip select is a 16-bit bus (MSC1 RBW3), where a word read is two bus beats
// that each read a NAND byte. Without it every word read is two beats.
void spitzNandSetBusWidth(SpitzNand* controller, bool (*sixteenBit)(void* context), void* context);
NAND* spitzNandGetNand(SpitzNand* controller);

template <typename T>
void spitzNandSave(SpitzNand* controller, T& savestate);

template <typename T>
void spitzNandLoad(SpitzNand* controller, T& loader);

#endif
