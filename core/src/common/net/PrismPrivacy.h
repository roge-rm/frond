#pragma once

#include <algorithm>
#include "WifiLab.h"

namespace prismPrivacy {
inline auto& lab() { return frondNet::WifiLab::Current(); }
inline bool available() { return lab().online; }
inline bool wep() { return lab().mode == "wep"; }
inline unsigned channel() { return lab().channel; }
inline uint16_t signal(int normal) { return std::clamp(normal + lab().signal + 40, 0, 255); }
inline uint16_t capabilities() { return lab().mode == "open" ? 1 : 17; }

// Hermes stores four length-prefixed keys together. Prism has a record for each slot.
// Palm SDIO includes the four-byte BAP header in its record map.
template<class Map>
bool matches(const Map& records, bool hermes = false, unsigned header = 0) {
    if (!available() || !wep()) return false;
    auto word = [&](unsigned id) -> unsigned {
        auto i = records.find(id);
        if (i == records.end()) return 0;
        const auto& bytes = i->second;
        if (bytes.size() < header + 2) return 0;
        return bytes[header] | (bytes[header + 1] << 8);
    };
    const auto slot = word(hermes ? 0xfcb1 : 0xfc23);
    if (slot >= 4 || !(word(hermes ? 0xfc20 : 0xfc28) & 1)) return false;
    auto i = records.find(hermes ? 0xfcb0 : 0xfc24 + slot);
    if (i == records.end()) return false;
    const auto& bytes = i->second;
    size_t offset = header;
    if (hermes) {
        offset += 16 * slot;
        if (bytes.size() < offset + 2 || bytes[offset] != 5 || bytes[offset + 1]) return false;
        offset += 2;
    }
    // Prism may pad a short key to its 14-byte RID. Reject long keys sharing its prefix.
    if (!hermes && bytes.size() > header + 6 &&
        std::any_of(bytes.begin() + header + 5, bytes.end(), [](uint8_t b) { return b != 0; })) return false;
    const auto& key = lab().wepKey;
    return bytes.size() >= offset + key.size() &&
           std::equal(key.begin(), key.end(), bytes.begin() + offset);
}
}  // namespace prismPrivacy
