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

// WM5 and WM 6.x keep Storage in a RAMFMD RAM disk sized by a constant in the OAL (g_dwExtensionRAMFMDSize).
// The store comes out of the RAM above the base 64 MiB bank, so on WM 6.x 64 MiB needs 128 MiB of RAM and
// 128 needs 192. reserveMib is the RAM a larger store has to leave; WM5 needs 128 (StorageReserveMib).
inline constexpr unsigned defaultStorageMib = 32;

inline bool StorageFits(unsigned storageMib, unsigned ramMib, unsigned reserveMib = 64) {
    if (storageMib == defaultStorageMib) return true;
    return (storageMib == 64 || storageMib == 128) && ramMib >= reserveMib && storageMib <= ramMib - reserveMib;
}

// Part of an image as the guest sees it at va.
struct StorageSegment {
    uint32_t va;
    const uint8_t* data;
    size_t size;
};

// The segment and offset of the store size, checked to hold 32 MiB. False when not found or not unique.
// The OAL routine that writes HKLM\Drivers\BlockDevice\RAMFMD Address and Size loads the key name and the
// variable's address from adjacent literal pool words.
inline bool FindStorageVariable(const std::vector<StorageSegment>& segments, size_t& index, size_t& offset) {
    const char16_t key[] = u"Drivers\\BlockDevice\\RAMFMD";
    std::string pattern;
    for (const char16_t c : key) pattern += {char(c & 0xff), char(c >> 8)};
    const auto word = [](const uint8_t* at) {
        return uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24;
    };
    std::vector<uint32_t> names;
    for (const auto& segment : segments) {
        const std::string_view bytes(reinterpret_cast<const char*>(segment.data), segment.size);
        for (auto at = bytes.find(pattern); at != std::string_view::npos; at = bytes.find(pattern, at + 2))
            if (!((segment.va + at) & 1)) names.push_back(segment.va + uint32_t(at));
    }
    bool found = false;
    for (size_t s = 0; s < segments.size() && !names.empty(); ++s) {
        const auto& segment = segments[s];
        for (size_t at = (4 - (segment.va & 3)) & 3; at + 8 <= segment.size; at += 4) {
            if (std::find(names.begin(), names.end(), word(segment.data + at)) == names.end()) continue;
            const uint32_t variable = word(segment.data + at + 4);
            if (variable & 3) continue;
            for (size_t v = 0; v < segments.size(); ++v) {
                const auto& target = segments[v];
                if (variable < target.va || target.size < 4 || variable - target.va > target.size - 4) continue;
                const size_t candidate = variable - target.va;
                if (word(target.data + candidate) != defaultStorageMib << 20) continue;
                if (found && (index != v || offset != candidate)) return false;
                found = true;
                index = v;
                offset = candidate;
            }
        }
    }
    return found;
}

// NOR offset of the store size in a flat WM 6.x image (loaded at 0, VA 0x88000000). Zero when not found.
inline size_t FindStorageSize(const uint8_t* data, size_t size) {
    constexpr uint32_t flatBase = 0x88000000;
    constexpr std::string_view recordMagic = "B000FF\n";
    if (!data || size < 0x30048 || size > (96u << 20)) return 0;
    if (std::string_view(reinterpret_cast<const char*>(data), size).substr(0, recordMagic.size()) == recordMagic)
        return 0;
    size_t index = 0, offset = 0;
    return FindStorageVariable({{flatBase, data, size}}, index, offset) ? offset : 0;
}

}  // namespace deviceEmulator

#endif
