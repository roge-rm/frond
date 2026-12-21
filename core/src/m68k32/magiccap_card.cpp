#include "magiccap_card.h"

#include <array>
#include <utility>

namespace MagicCap {

bool MemoryCard::validSize(uint64_t bytes) {
    return bytes >= 64 * 1024 && bytes <= maxBytes && !(bytes & (bytes - 1));
}

bool MemoryCard::attach(std::shared_ptr<CardBacking> media, Kind kind, bool protect) {
    if (!media || !validSize(media->Size())) return false;
    backing = std::move(media);
    type = kind;
    locked = protect;
    return true;
}

uint8_t MemoryCard::cisByte(uint32_t offset) const {
    // Attribute bytes occupy the even byte lane of the card bus.
    if (offset & 1) return 0xff;
    unsigned unit = 0;
    uint32_t capacity = backing->Size() / 512;
    while (capacity > 32) {
        capacity /= 4;
        ++unit;
    }
    const std::array<uint8_t, 6> cis{
        0x01, 3, static_cast<uint8_t>(type == Kind::sram ? 0x61 : 0x51),
        static_cast<uint8_t>(((capacity - 1) << 3) | unit), 0xff, 0xff};
    const auto index = offset / 2;
    return index < cis.size() ? cis[index] : 0xff;
}

M68k32::BusResult MemoryCard::access(const M68k32::Access& request, uint32_t offset, bool attribute,
                                    unsigned waitCycles) {
    const auto width = static_cast<unsigned>(request.size);
    if (attribute) {
        uint32_t value = 0;
        if (!request.write)
            for (unsigned i = 0; i < width; ++i) value = (value << 8) | cisByte(offset + i);
        return {value, waitCycles};
    }

    if (request.write && writeProtected()) return {0, waitCycles};
    const auto mask = uint32_t(backing->Size() - 1);
    uint8_t bytes[4]{};
    const bool wrap = (offset & mask) + width > backing->Size();
    if (request.write)
        for (unsigned i = 0; i < width; ++i) bytes[i] = request.value >> (8 * (width - i - 1));
    const auto transfer = [&](uint32_t at, uint8_t* data, unsigned size) {
        return request.write ? backing->Write(at & mask, size, data)
                             : backing->Read(at & mask, size, data);
    };
    if (wrap) {
        for (unsigned i = 0; i < width; ++i)
            if (!transfer(offset + i, bytes + i, 1)) return {0, waitCycles, M68k32::BusStatus::error};
    } else if (!transfer(offset, bytes, width)) {
        return {0, waitCycles, M68k32::BusStatus::error};
    }

    uint32_t value = 0;
    if (!request.write)
        for (unsigned i = 0; i < width; ++i) value = (value << 8) | bytes[i];
    return {value, waitCycles};
}

}  // namespace MagicCap
