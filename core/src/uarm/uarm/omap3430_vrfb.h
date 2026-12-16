#ifndef FROND_OMAP3430_VRFB_H
#define FROND_OMAP3430_VRFB_H

#include <array>
#include <cstdint>

struct Omap3430SnapshotCodec;

namespace omap3430 {

class Vrfb {
public:
    static constexpr uint32_t lowBase = 0x70000000, lowSize = 0x10000000;
    static constexpr uint32_t highBase = 0xe0000000, highSize = 0x20000000;

    struct View {
        uint32_t aperture = 0, physical = 0;
        unsigned rotation = 0, pixelShift = 0;
        unsigned width = 0, height = 0, pageWidthShift = 0, pageHeightShift = 0;
        unsigned pagesPerRow = 0;

        unsigned contiguousBytes(uint32_t addr) const {
            const unsigned span = 1u << (rotation ? pixelShift : pageWidthShift);
            return span - (addr & (span - 1));
        }

        bool address(uint32_t addr, uint32_t& result) const {
            constexpr unsigned strideShift = 11;
            const unsigned offset = addr - aperture;
            if (!pagesPerRow || offset >= (1u << (2 * strideShift + pixelShift))) return false;

            const unsigned pixel = offset >> pixelShift;
            const unsigned x = pixel & 2047, y = pixel >> strideShift;
            unsigned column = x, row = y;
            switch (rotation) {
                case 0: if (y >= height) return false; break;
                case 1:
                    if (x >= height || y >= width) return false;
                    column = y;
                    row = height - 1 - x;
                    break;
                case 2:
                    if (x >= width || y >= height) return false;
                    column = width - 1 - x;
                    row = height - 1 - y;
                    break;
                case 3:
                    if (x >= height || y >= width) return false;
                    column = width - 1 - y;
                    row = x;
                    break;
            }
            const unsigned byte = (column << pixelShift) | (offset & ((1u << pixelShift) - 1));
            // SDRAM pages contain a tile of adjacent pixel rows.
            const unsigned page = (row >> pageHeightShift) * pagesPerRow + (byte >> pageWidthShift);
            const unsigned rowInPage = row & ((1u << pageHeightShift) - 1);
            const unsigned byteInRow = byte & ((1u << pageWidthShift) - 1);
            result = physical + (page << (pageWidthShift + pageHeightShift)) +
                     (rowInPage << pageWidthShift) + byteInRow;
            return result >= physical;
        }
    };

    View view(uint32_t addr) const {
        const unsigned region = addr - lowBase < lowSize ? 0 :
                                addr - highBase < highSize ? 4 : contexts.size();
        if (region == contexts.size()) return {};
        const uint32_t local = addr - (region ? highBase : lowBase);
        const auto& cfg = contexts[region + (local >> 26)];
        const unsigned pixelShift = cfg.control & 3;
        const unsigned pw = cfg.control >> 4 & 7, ph = cfg.control >> 8 & 7;
        const unsigned width = cfg.size & 2047, height = cfg.size >> 16 & 2047;
        if (pixelShift > 2 || pw < pixelShift || !width || !height) return {};
        const unsigned rowBytes = width << pixelShift;
        return {addr & 0xff000000, 0x80000000u | cfg.physical,
                (addr >> 24) & 3, pixelShift, width, height, pw, ph,
                (rowBytes + (1u << pw) - 1) >> pw};
    }

    bool access(unsigned offset, bool write, uint32_t& value) {
        if (offset - 0x180 >= contexts.size() * 16) return false;
        const unsigned reg = (offset - 0x180) & 15;
        auto& cfg = contexts[(offset - 0x180) / 16];
        switch (reg) {
            case 0: if (write) cfg.control = value & 0x773; else value = cfg.control; return true;
            case 4: if (write) cfg.size = value & 0x07ff07ff; else value = cfg.size; return true;
            case 8: if (write) cfg.physical = value & 0x7fffffff; else value = cfg.physical; return true;
            default: return false;
        }
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    struct Context { uint32_t control = 0, size = 0, physical = 0; };
    std::array<Context, 12> contexts{};
};

} // namespace omap3430

#endif
