#ifndef FROND_NEWTON_CARD_H
#define FROND_NEWTON_CARD_H

#include <cstdint>
#include <string_view>

#include "device_type5.h"

namespace newtonCard {

// Media IDs are stored in sessions.
enum class Media : uint8_t { none, sram, flash, modem, flash5v, ethernet };
inline constexpr unsigned maxBytes = 4u << 20;

constexpr unsigned slotCount(DeviceType5 device) {
    if (!deviceTypeIsNewton5(device)) return 0;
    return device == deviceTypeNewtonMp2000 || device == deviceTypeNewtonMp2100 ? 2 : 1;
}

constexpr bool supported(DeviceType5 device, unsigned slot, Media media) {
    if (slot != 1) return false;
    switch (media) {
        case Media::sram:
            return device == deviceTypeNewtonOmp || device == deviceTypeNewtonMp110 ||
                   device == deviceTypeNewtonMp130 || device == deviceTypeEmate300;
        case Media::flash:
            return device == deviceTypeNewtonOmp || device == deviceTypeNewtonMp130;
        case Media::modem:
            return device == deviceTypeNewtonOmp || device == deviceTypeEmate300;
        case Media::flash5v:
            return device == deviceTypeEmate300;
        case Media::ethernet:
            return device == deviceTypeNewtonMp2000;
        case Media::none:
            return false;
    }
    return false;
}

constexpr std::string_view key(Media media) {
    switch (media) {
        case Media::sram: return "sram";
        case Media::flash: return "flash";
        case Media::modem: return "modem";
        case Media::flash5v: return "flash5v";
        case Media::ethernet: return "ethernet";
        case Media::none: return "none";
    }
    return "none";
}

inline constexpr Media types[] = {Media::sram, Media::flash, Media::flash5v, Media::modem, Media::ethernet};

constexpr Media fromKey(std::string_view keyText) {
    for (const auto media : types)
        if (key(media) == keyText) return media;
    return Media::none;
}

constexpr bool storage(Media media) {
    return media == Media::sram || media == Media::flash || media == Media::flash5v;
}

} // namespace newtonCard

#endif
