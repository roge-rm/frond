#ifndef FROND_DEVICE_EMULATOR_STORAGE_H
#define FROND_DEVICE_EMULATOR_STORAGE_H

// Header only, so the board can patch NOR without linking the image importer and zlib.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace deviceEmulator {

// WM 6.x keeps Storage in a RAMFMD RAM disk sized by a constant in the OAL (g_dwExtensionRAMFMDSize).
// The store comes out of the RAM above the base 64 MiB bank, so 64 MiB needs 128 MiB of RAM and 128 needs 192.
inline constexpr unsigned defaultStorageMib = 32;

inline bool StorageFits(unsigned storageMib, unsigned ramMib) {
    if (storageMib == defaultStorageMib) return true;
    return (storageMib == 64 || storageMib == 128) && ramMib >= 64 && storageMib <= ramMib - 64;
}

// NOR offset of the store size in a flat WM 6.x image (loaded at 0, VA 0x88000000), checked to hold
// 32 MiB. Zero when not found or not unique. The OAL routine that writes HKLM\Drivers\BlockDevice\RAMFMD
// Address and Size loads the key name and the variable's address from adjacent literal pool words.
inline size_t FindStorageSize(const uint8_t* data, size_t size) {
    constexpr uint32_t flatBase = 0x88000000;
    constexpr std::string_view recordMagic = "B000FF\n";
    if (!data || size < 0x30048 || size > (96u << 20)) return 0;
    const std::string_view image(reinterpret_cast<const char*>(data), size);
    if (image.substr(0, recordMagic.size()) == recordMagic) return 0;
    const char16_t key[] = u"Drivers\\BlockDevice\\RAMFMD";
    std::string pattern;
    for (const char16_t c : key) pattern += {char(c & 0xff), char(c >> 8)};
    std::vector<uint32_t> names;
    for (auto at = image.find(pattern); at != std::string_view::npos; at = image.find(pattern, at + 2))
        if (!(at & 1)) names.push_back(flatBase + uint32_t(at));
    const auto word = [&](size_t offset) {
        return uint32_t(data[offset]) | uint32_t(data[offset + 1]) << 8 | uint32_t(data[offset + 2]) << 16 |
               uint32_t(data[offset + 3]) << 24;
    };
    size_t found = 0;
    for (size_t offset = 0; !names.empty() && offset + 8 <= size; offset += 4) {
        if (std::find(names.begin(), names.end(), word(offset)) == names.end()) continue;
        const uint32_t variable = word(offset + 4);
        if (variable < flatBase || (variable & 3) || variable - flatBase > size - 4) continue;
        const size_t candidate = variable - flatBase;
        if (word(candidate) != defaultStorageMib << 20) continue;
        if (found && found != candidate) return 0;
        found = candidate;
    }
    return found;
}

}  // namespace deviceEmulator

#endif
