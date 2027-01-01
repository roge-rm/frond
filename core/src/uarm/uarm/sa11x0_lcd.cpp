#include "soc_SA11x0.h"

#include <array>
#include <utility>

namespace {
constexpr uint64_t billion = 1'000'000'000;
uint16_t word(const uint8_t* data) {
    return uint16_t(data[0] | (uint16_t(data[1]) << 8));
}

uint16_t rgb444(uint16_t pixel) {
    const unsigned r = (pixel >> 8) & 15, g = (pixel >> 4) & 15, b = pixel & 15;
    return uint16_t(((r << 1 | r >> 3) << 11) | ((g << 2 | g >> 2) << 5) | (b << 1 | b >> 3));
}
}

uint64_t Sa11x0::Lcd::frameNs(uint32_t hz) const {
    const uint32_t horizontal = control[1];
    const bool active = control[0] & 0x80, mono = control[0] & 2;
    const unsigned pixelsPerClock = active ? 1 : mono ? (!dual() && (control[0] & (1 << 9)) ? 8 : 4) : 8;
    const unsigned subpixels = mono || active ? 1 : 3;
    const unsigned line = width() * subpixels / pixelsPerClock + ((horizontal >> 10) & 63) + 1 +
                          ((horizontal >> 16) & 255) + 1 + (horizontal >> 24) + 1;
    const uint64_t cycles = uint64_t(line) * linesPerFrame() * 2 * ((control[3] & 255) + 2);
    return (cycles * billion + hz - 1) / hz;
}

uint64_t Sa11x0::nsToLcdLine() const {
    if (!lcdEnabled() || !lcd.frameLeft) return UINT64_MAX;
    const auto frame = lcd.frameNs(cpuHz());
    const auto elapsed = frame - std::min(lcd.frameLeft, frame);
    const auto lines = lcd.linesPerFrame();
    const auto line = elapsed * lines / frame;
    return ((line + 1) * frame + lines - 1) / lines - elapsed;
}

uint64_t Sa11x0::nsSinceLcdLine() const {
    if (!lcdEnabled() || !lcd.frameLeft) return UINT64_MAX;
    const auto frame = lcd.frameNs(cpuHz());
    const auto elapsed = frame - std::min(lcd.frameLeft, frame);
    const auto lines = lcd.linesPerFrame();
    const auto line = elapsed * lines / frame;
    return elapsed - (line * frame + lines - 1) / lines;
}

void Sa11x0::Lcd::advance(uint64_t ns, uint32_t hz) {
    if (ns < frameLeft) {
        frameLeft -= ns;
        return;
    }
    if (!on()) {
        status |= 1;
        frameLeft = 0;
        return;
    }
    const uint64_t period = frameNs(hz);
    frameLeft = period - (ns - frameLeft) % period;
    current[0] = dbar[0];
    if (dual()) current[1] = dbar[1];
    status |= 2;
}

bool Sa11x0::Lcd::interrupt() const {
    return (status & 3 & ~(control[0] >> 3)) || ((status & ~3u) && !(control[0] & 32));
}

bool Sa11x0::Lcd::access(unsigned offset, bool write, uint32_t& value, uint32_t hz) {
    switch (offset) {
        case 0:
            if (!write) value = control[0];
            else {
                const bool wasOn = on();
                control[0] = value & 0x000fffff;
                if (!wasOn && on()) {
                    current[0] = dbar[0];
                    if (dual()) current[1] = dbar[1];
                    frameLeft = frameNs(hz);
                    status |= 2;
                }
            }
            return true;
        case 4:
            if (write) status &= ~(value & ~2u);
            else value = status;
            return true;
        case 0x10: case 0x18: {
            auto& base = dbar[(offset - 0x10) / 8];
            if (write) {
                base = value & ~3u;
                if (dual() == (offset == 0x18)) status &= ~2u;
            } else value = base;
            return true;
        }
        case 0x14: case 0x1c:
            if (write) return false;
            value = current[(offset - 0x14) / 8];
            return true;
        case 0x20: case 0x24: case 0x28: {
            auto& config = control[1 + (offset - 0x20) / 4];
            if (write) config = value;
            else value = config;
            return true;
        }
        default: return false;
    }
}

bool Sa11x0::frame(const WinLcdRead& read, Frame& out) const {
    if (sleep || !lcd.on()) return false;
    const unsigned width = lcd.width(), panelHeight = lcd.panelHeight();
    const unsigned panels = lcd.dual() ? 2 : 1;
    std::array<uint8_t, 512> palette{};
    const uint32_t upper = lcd.current[0];
    if (!read(upper, palette.data(), 32)) return false;
    const bool bigEndian = lcd.control[0] & 0x100, monochrome = lcd.control[0] & 2;
    const unsigned endian = bigEndian ? 1 : 0;
    const unsigned mode = (word(palette.data() + 2 * endian) >> 12) & 3;
    if (mode == 3) return false;
    const unsigned paletteBytes = mode == 1 ? 512 : 32;
    if (mode == 1 && !read(upper, palette.data(), paletteBytes)) return false;
    const bool active = lcd.control[0] & 0x80;
    const unsigned storedDepth = 4u << mode, pixels = width * panelHeight;
    std::vector<uint8_t> image(pixels * storedDepth / 8);

    Frame frame{width, panelHeight * panels, mode == 2 && !active ? 12u : storedDepth, {}};
    frame.rgb565.resize(pixels * panels);
    std::array<uint16_t, 256> colours;
    if (mode < 2) {
        for (unsigned i = 0; i < paletteBytes / 2; ++i) {
            const uint16_t entry = word(palette.data() + 2 * (i ^ endian));
            colours[i] = rgb444(monochrome ? uint16_t((entry & 15) * 0x111) : entry);
        }
    }
    for (unsigned panel = 0; panel < panels; ++panel) {
        const uint32_t address = panel ? lcd.current[1] : upper + paletteBytes;
        if (!read(address, image.data(), image.size())) return false;
        uint16_t* output = frame.rgb565.data() + panel * pixels;
        if (mode == 1) {
            for (unsigned i = 0; i < pixels; ++i) output[i] = colours[image[i ^ (3 * endian)]];
        } else if (mode == 0) {
            for (unsigned i = 0; i < pixels / 2; ++i) {
                const uint8_t packed = image[i ^ (3 * endian)];
                output[2 * i + endian] = colours[packed & 15];
                output[2 * i + (1 - endian)] = colours[packed >> 4];
            }
        } else {
            for (unsigned i = 0; i < pixels; ++i) {
                const uint16_t colour = word(image.data() + 2 * (i ^ endian));
                output[i] = active ? colour : rgb444(colour);
            }
        }
    }
    out = std::move(frame);
    return true;
}
