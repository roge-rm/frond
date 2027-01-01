#pragma once

#include "HostClipboard.h"
#include "storage/FatNames.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace frondDevice {

// CF_UNICODETEXT, little endian. The caller supplies the exact span through the
// terminating NUL. Refuse malformed text instead of replacing characters.
struct CeClipboard {
    static constexpr size_t maxUnits = 32768;  // Includes the terminator.

    static bool copy(const HostClipboard& host, const uint8_t* bytes, size_t size) {
        if (!bytes || size < 2 || size > 2 * maxUnits || size % 2 ||
            bytes[size - 2] || bytes[size - 1] || !host.active()) return false;
        std::u16string wide;
        for (size_t i = 0; i < size - 2; i += 2) {
            const char16_t unit = bytes[i] | (bytes[i + 1] << 8);
            if (!unit) return false;
            if (unit == u'\n' && i && bytes[i - 2] == '\r' && !bytes[i - 1]) continue;
            wide += unit == u'\r' ? u'\n' : unit;
        }
        const auto text = frondStorage::fat::utf8(wide);
        return frondStorage::fat::utf16(text) == wide && host.copy(text, 3 * maxUnits);
    }

    static std::optional<std::vector<uint8_t>> paste(const HostClipboard& host) {
        const auto text = host.paste(3 * maxUnits);
        if (!text) return {};
        const auto wide = frondStorage::fat::utf16(*text);
        const size_t units = wide.size() + std::count(wide.begin(), wide.end(), u'\n') + 1;
        if (units > maxUnits || frondStorage::fat::utf8(wide) != *text) return {};
        std::vector<uint8_t> bytes;
        bytes.reserve(2 * units);
        auto put = [&](char16_t unit) {
            bytes.push_back(uint8_t(unit));
            bytes.push_back(uint8_t(unit >> 8));
        };
        for (auto unit : wide) {
            if (unit == u'\n') put(u'\r');
            put(unit);
        }
        put(0);
        if (!host.active()) return {};
        return bytes;
    }
};

}  // namespace frondDevice
