#ifndef FROND_SA1101_VGA_H
#define FROND_SA1101_VGA_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "soc_SA11x0.h"

class Sa1101Vga {
   public:
    static constexpr unsigned companionOffset = 0x200000;
    static constexpr unsigned paletteOffset = 0x40000;
    static constexpr unsigned paletteEnd = 0x80000;
    static constexpr unsigned interrupt = 50;

    static uint32_t pixelClock(uint32_t skpcr, uint32_t skcdr) {
        if (!(skpcr & (1u << 3))) return 0;
        const uint32_t pll = 3'686'400u * (skcdr & 0x7f);
        switch ((skcdr >> 7) & 3) {
            case 0: return pll * 2u / 9u;
            case 1: return pll / 3u;
            case 2: return pll / 2u;
            default: return 0;
        }
    }

    bool access(uint32_t offset, unsigned bytes, bool write, uint32_t& value) {
        if (bytes != 4 || (offset & 0x3ff)) return false;
        if (offset >= paletteOffset && offset < paletteEnd) {
            auto& colour = palette[(offset - paletteOffset) >> 10];
            if (write) colour = value & colourMask;
            else value = control & paletteRead ? colour : 0;
            return true;
        }
        switch (offset) {
            case 0x0000: {
                const bool wasEnabled = control & enable;
                reg(write, value, control, 0x3fff);
                if (write && wasEnabled != bool(control & enable)) {
                    phase = 0;
                    if (control & enable) {
                        beginFrame();
                        if (!comparePhase(timing())) status |= verticalCompare;
                    }
                }
                return true;
            }
            case 0x0400:
            case 0x0800:
                reg(write, value, geometry[(offset >> 10) - 1], offset == 0x0400 ? ~3u : ~0u);
                if (write) phase %= framePeriod(timing());
                return true;
            case 0x0c00: return reg(write, value, sync, 0xf);
            case 0x1000: return reg(write, value, borderTiming, ~0u);
            case 0x1400: return reg(write, value, border, colourMask);
            case 0x1800:
                if (write) status &= ~nextFrame;
                return reg(write, value, base, baseMask);
            case 0x1c00:
                if (!write) value = currentAddress();
                return true;
            case 0x2000:
                if (write) status &= ~(value & (fifoUnderflow | verticalCompare));
                else value = status;
                return true;
            case 0x2400: return reg(write, value, interruptMask, statusMask);
            case 0x2800:
                if (!write) value = status & interruptMask;
                return true;
            case 0x2c00: return reg(write, value, test, 0x1f);
            case 0x3000: return reg(write, value, dac, 0x7ffff);
            default: return false;
        }
    }

    bool irq(uint32_t clock) const { return clock && (control & enable) && (status & interruptMask); }

    uint64_t nsToEvent(uint32_t clock) const {
        if (!clock || !(control & enable) || (status & (nextFrame | verticalCompare)) == (nextFrame | verticalCompare))
            return UINT64_MAX;
        const Timing raster = timing();
        const uint64_t period = framePeriod(raster);
        uint64_t distance = period - phase;
        if (status & nextFrame) distance = distanceTo(comparePhase(raster), period);
        else if (!(status & verticalCompare)) distance = std::min(distance, distanceTo(comparePhase(raster), period));
        return (distance + clock - 1) / clock;
    }

    void advance(uint64_t ns, uint32_t clock) {
        if (!clock || !(control & enable) || !ns) return;
        const Timing raster = timing();
        const uint64_t period = framePeriod(raster);
        const __uint128_t elapsed = __uint128_t(ns) * clock;
        if (elapsed >= distanceTo(comparePhase(raster), period)) status |= verticalCompare;
        const __uint128_t next = phase + elapsed;
        if (next >= period) beginFrame();
        phase = uint64_t(next % period);
    }

    // The board supplies a checked reader for each mode. Offsets are relative to that mode's memory.
    bool frame(uint32_t clock, const WinLcdRead& unified, const WinLcdRead& dedicated, Sa11x0::Frame& out) const {
        if (!clock || !(control & enable) || (control & paletteRead) || !(dac & 1)) return false;
        const Timing raster = timing();
        const size_t bytes = raster.width * raster.height;
        const auto& read = control & dedicatedMode ? dedicated : unified;
        if (!read || uint64_t(latchedBase) + bytes > baseMask + 4) return false;

        std::vector<uint8_t> indices(bytes);
        if (!read(latchedBase, indices.data(), bytes)) return false;
        std::array<uint16_t, 256> rgb565;
        for (size_t i = 0; i < palette.size(); ++i) {
            const uint32_t colour = palette[i];
            const uint32_t green = (colour >> 8) & 0xff;
            uint32_t red = colour & 0xff, blue = (colour >> 16) & 0xff;
            if (control & swapRedBlue) std::swap(red, blue);
            rgb565[i] = uint16_t((red >> 3) << 11 | (green >> 2) << 5 | (blue >> 3));
        }
        out = {raster.width, raster.height, 8, std::vector<uint16_t>(bytes)};
        std::transform(indices.begin(), indices.end(), out.rgb565.begin(),
                       [&rgb565](uint8_t index) { return rgb565[index]; });
        return true;
    }

    template <class A> void state(A& a) {
        a.Do32(control).DoBuffer32(geometry.data(), geometry.size()).Do32(sync).Do32(borderTiming)
         .Do32(border).Do32(base).Do32(latchedBase).Do32(status).Do32(interruptMask).Do32(test).Do32(dac)
         .DoBuffer32(palette.data(), palette.size()).Do64(phase);
        a.Require(!(control & ~0x3fffu) && !(geometry[0] & 3) && !(sync & ~0xfu) &&
                  !(border & ~colourMask) && !(base & ~baseMask) && !(latchedBase & ~baseMask) &&
                  !((status | interruptMask) & ~statusMask) && !(test & ~0x1fu) && !(dac & ~0x7ffffu) &&
                  phase < framePeriod(timing()) &&
                  std::all_of(palette.begin(), palette.end(), [](uint32_t colour) { return colour <= colourMask; }),
                  "SA-1101 VGA state");
    }

   private:
    static constexpr uint32_t enable = 1, swapRedBlue = 2, dedicatedMode = 1 << 12, paletteRead = 1 << 13;
    static constexpr uint32_t fifoUnderflow = 1, nextFrame = 2, verticalCompare = 4, statusMask = 7;
    static constexpr uint32_t baseMask = 0x1ffffc, colourMask = 0xffffff;
    static constexpr uint64_t billion = 1'000'000'000;

    struct Timing {
        unsigned width, height, pixelsPerLine, linesPerFrame, syncLines, backPorchLines;
    };

    static bool reg(bool write, uint32_t& value, uint32_t& stored, uint32_t mask) {
        if (write) stored = value & mask;
        else value = stored;
        return true;
    }

    Timing timing() const {
        const uint32_t h = geometry[0], v = geometry[1];
        const unsigned width = (((h >> 2) & 0x3f) + 1) * 16, height = (v & 0x3ff) + 1;
        const unsigned horizontalBlank = ((h >> 8) & 0xff) + 1 + ((h >> 16) & 0xff) + (h >> 24) + 2;
        const unsigned syncLines = ((v >> 10) & 0x3f) + 1, frontPorch = ((v >> 16) & 0xff) + 1;
        const unsigned backPorch = (v >> 24) + 1;
        return {width, height, width + horizontalBlank, height + syncLines + frontPorch + backPorch,
                syncLines, backPorch};
    }

    static uint64_t framePeriod(const Timing& raster) {
        return uint64_t(raster.pixelsPerLine) * raster.linesPerFrame * billion;
    }

    uint64_t comparePhase(const Timing& raster) const {
        unsigned line = 0;
        switch ((control >> 2) & 3) {
            case 1: line = raster.syncLines; break;
            case 2: line = raster.syncLines + raster.backPorchLines; break;
            case 3: line = raster.syncLines + raster.backPorchLines + raster.height; break;
        }
        return uint64_t(raster.pixelsPerLine) * line * billion;
    }

    uint64_t distanceTo(uint64_t target, uint64_t period) const {
        return target > phase ? target - phase : period - phase + target;
    }

    uint32_t currentAddress() const {
        const Timing raster = timing();
        const unsigned line = phase / (uint64_t(raster.pixelsPerLine) * billion);
        const unsigned start = raster.syncLines + raster.backPorchLines;
        const unsigned activeLines = line < start ? 0 : std::min(line - start, raster.height);
        return (latchedBase + activeLines * raster.width) & baseMask;
    }

    void beginFrame() {
        latchedBase = base;
        status |= nextFrame;
    }

    std::array<uint32_t, 2> geometry{};
    std::array<uint32_t, 256> palette{};
    uint32_t control = 0, sync = 0, borderTiming = 0, border = 0;
    uint32_t base = 0, latchedBase = 0, status = 0, interruptMask = 0, test = 0, dac = 0;
    uint64_t phase = 0; // Pixel clocks in billionths.
};

#endif
