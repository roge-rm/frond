#ifndef FROND_UPSTREAM_68K_ROM_H
#define FROND_UPSTREAM_68K_ROM_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

struct Upstream68kRom {
    std::string_view model;
    std::string_view alternate;
    bool chooseDevice = false;
    bool unsupported = false;

    constexpr bool takes(std::string_view device) const {
        return !unsupported && (device == model || (!alternate.empty() && device == alternate));
    }
};

inline uint32_t upstreamRomWord(const uint8_t* bytes) {
    return uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3];
}

inline bool upstreamRomCard(const uint8_t* header) {
    return upstreamRomWord(header + 8) == 0xfeedbeef &&
           std::memcmp(header + 0x10, "PalmCard", sizeof("PalmCard")) == 0;
}

// The known T650C flash dump stores each 16-bit word in reverse byte order.
inline Upstream68kRom inspectSwappedUpstream68kRom(uint64_t size, const uint8_t (&header)[256]) {
    if (size == 0x800000 && upstreamRomWord(header + 8) == 0xedfeefbe &&
        upstreamRomWord(header + 0x7e) == 0x6f73796e &&
        upstreamRomWord(header + 0x82) == 0x706e736c &&
        upstreamRomWord(header + 0x52) == 0x07b92120)
        return {"sony-clie-t650c", {}, true};
    return {};
}

// The caller has read the first 256 bytes. Look at the second card when the dump includes it.
template <typename Reader>
Upstream68kRom inspectUpstream68kRom(uint64_t size, const uint8_t (&first)[256], Reader read) {
    if (!upstreamRomCard(first)) return {};
    const uint16_t version = uint16_t(first[12] << 8 | first[13]);
    const uint16_t flags = uint16_t(first[14] << 8 | first[15]);
    if (version < 3 || version > 5 || (flags & 1)) return {};

    const uint32_t next = upstreamRomWord(first + 0x68) & 0xfffff;
    uint8_t second[256];
    const bool split = next >= sizeof(second) && next <= size && size - next >= sizeof(second) &&
                       read(next, second, sizeof(second)) && upstreamRomCard(second);
    const uint8_t* card = split ? second : first;

    if (card[12] == 0 && card[13] == 5) {
        const uint32_t company = upstreamRomWord(card + 0x7e);
        const uint32_t hal = upstreamRomWord(card + 0x82);
        if (company == 0x736f6e79) {  // sony
            switch (hal) {
                case 0x6e617363: return {"sony-clie-s320", {}}; // nasc
                case 0x6e617332: return {"sony-clie-s360", {}}; // nas2
                case 0x7973746e: return {"sony-clie-n600c", "sony-clie-n610c", true}; // ystn
                case 0x66727461: return {"sony-clie-sl10", {}}; // frta
                case 0x676c7073: return {"sony-clie-sj22", {}}; // glps
                case 0x6d636e64: return {"sony-clie-sj33", {}, true}; // mcnd
                case 0x72647764: return {"sony-clie-nr70v", "sony-clie-nr70", true}; // rdwd
                case 0x6d646e61: // mdna
                    switch (upstreamRomWord(first + 0x52)) {
                        case 0xb81727bf: return {"sony-clie-t600c", {}};
                        case 0xb82c9c91: return {"sony-clie-t615c", {}};
                        case 0xb83cef11: return {"sony-clie-t625c", {}};
                        default: return {"sony-clie-t6xx", {}, true};
                    }
                case 0x79736d74: // ysmt
                    if (!split) return {"sony-clie-n770c", {}};
                    if (version == 4 && flags == 0x20 && next == 0x8000 &&
                        std::memcmp(first + 0x30, "Sony Corporation US00", sizeof("Sony Corporation US00")) == 0 &&
                        upstreamRomWord(first + 4) == 0x100002b6)
                        return {"sony-clie-n710c", {}, true};
                    return {};
                case 0x6e706c73: // npls
                    return {upstreamRomWord(first + 0x52) == 0xb9072021 ?
                                "sony-clie-t650c" : "sony-clie-t675c", {}, true};
            }
        }
        if (company == 0x70616c6d && hal == 0x736b7977) return {"palm-i705", {}}; // palm/skyw
        if (company == 0x70616c6d && hal == 0x61746c63) return {"palm-tungsten-w", {}}; // palm/atlc
        if (company == 0x74726770 && hal == 0x74726732) return {"handera-330", {}}; // trgp/trg2
        if (company == 0x74726770 && hal == 0x74726733) return {"handera-330c", {}, false, true};
        if (company == 0x61636572 && hal == 0x6d6f6d6f) return {"acer-s11", {}}; // acer/momo
        if (company == 0x6c676e64 && hal == 0x70313638) return {"legend-p168", {}, true}; // lgnd/p168
    }

    if (version != 4) return {};
    const uint8_t* manufacturer = card + 0x30;
    if (std::memcmp(manufacturer, "TRG Products", sizeof("TRG Products")) == 0) {
        if (flags == 0x20 && split) return {"trgpro", {}};
        if (flags == 0x40) return {"handera-330", {}};
    }

    if (flags == 0x20 && std::memcmp(manufacturer, "SONY Corporation0101", sizeof("SONY Corporation0101")) == 0)
        return {"sony-clie-s300", {}};
    const uint32_t reset = upstreamRomWord(first + 4);
    if (flags == 0x20 && !split && next == 0x8000 &&
        ((reset == 0x100091d0 &&
          std::memcmp(manufacturer, "Sony Corporation US00", sizeof("Sony Corporation US00")) == 0) ||
         (reset == 0x10009218 &&
          std::memcmp(manufacturer, "Sony Corporation 0000", sizeof("Sony Corporation 0000")) == 0)))
        return {"sony-clie-n700c", {}, true};

    if (std::memcmp(manufacturer, "Palm Computing", sizeof("Palm Computing")) == 0 && next == 0x10000) {
        if (flags == 0x10 && !split && reset == 0x10c1111c)
            return {"palm-vii-dev", {}, false, true};
        if (split && reset == 0x10c002a2 && size == 0x200000 &&
            upstreamRomWord(first + 0x6c) == 0x4000 && upstreamRomWord(card + 0x6c) == 0x1f0000) {
            if (flags == 0x10 && card[13] == 3 && card[15] == 0x10) return {"palm-vii", {}};
            if (flags == 0x20 && card[13] == 3 && card[15] == 0x20) return {"palm-vii-ez", {}};
            if (flags == 0x20 && card[13] == 4 && card[15] == 0x20) return {"palm-viix", {}};
        }
    }
    return {};
}

#endif
