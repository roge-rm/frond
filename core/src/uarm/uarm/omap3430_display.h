#ifndef FROND_OMAP3430_DISPLAY_H
#define FROND_OMAP3430_DISPLAY_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "omap3430_vrfb.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {

class Acx565akm {
public:
    void setReset(bool asserted) {
        if (asserted && !reset) {
            awake = enabled = false;
            level = control = cabc = 0;
        }
        reset = asserted;
    }

    void select(bool active) {
        if (active) {
            command = 0;
            index = 0;
        }
    }

    uint32_t exchange(uint32_t word, unsigned bits, bool read) {
        if (reset) return 0;
        if (read && bits == 8) {
            const unsigned byte = index++;
            switch (command) {
                case 0x04: return byte == 0 ? 0x10 : 0;
                case 0x09: return byte == 1 && awake ? 2 : byte == 2 && enabled ? 4 : 0;
                case 0x52: return level;
                case 0x54: return control;
                case 0x56: return cabc;
            }
        } else if (bits == 9 && (word & 0x100)) {
            switch (command) {
                case 0x51: level = word; break;
                case 0x53: control = word; break;
                case 0x55: cabc = word; break;
            }
        } else if (bits == 9 || bits == 10) {
            command = bits == 10 ? word >> 1 : word;
            switch (command) {
                case 0x10: awake = false; break;
                case 0x11: awake = true; break;
                case 0x28: enabled = false; break;
                case 0x29: enabled = true; break;
            }
        }
        return 0;
    }

    unsigned brightness() const {
        return !reset && awake && enabled && (control & 0x24) == 0x24 ? level : 0;
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    uint8_t command = 0, level = 255, control = 0x24, cabc = 0;
    unsigned index = 0;
    bool reset = false, awake = false, enabled = false;
};

class Dss {
public:
    static constexpr unsigned width = 800, height = 480;
    explicit Dss(uint32_t hz) : hz(hz), pixels(width * height, black) {}

    bool dssAccess(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        auto& reg = top[offset / 4];
        switch (offset) {
            case 0x00: if (!write) value = 0x20; return true;
            case 0x14: if (!write) value = 1; return true;
            case 0x18: if (!write) value = irq() ? 1 : 0; return true;
            case 0x5c:
                if (!write) value = ((pllDeadline != never ? 1u : 0u) << 6) |
                                    (pllLocked ? 1u << 5 : 0u) |
                                    (sdiActive() ? 1u << 2 : 0u);
                return true;
            case 0x10:
                if (write && (value & 2)) {
                    top = {};
                    pllLocked = false;
                    pllDeadline = never;
                    value &= ~2u;
                }
                break;
            case 0x48:
                if (write && !(value & pllEnable)) {
                    pllLocked = false;
                    pllDeadline = never;
                } else if (write && (value & ~reg & (1u << 28)) && (control() & freePixelClock)) {
                    pllLocked = false;
                    pllDeadline = now + hz / 100000;
                }
                break;
        }
        if (write) reg = value;
        else value = reg;
        return true;
    }

    bool dispcAccess(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        auto& reg = registers[offset / 4];
        switch (offset) {
            case 0x00: if (!write) value = 0x30; return true;
            case 0x14: if (!write) value = 1; return true;
            case 0xa8: case 0xd4: case 0x164: if (!write) value = 0x400; return true;
            case 0x10:
                if (write && (value & 2)) {
                    registers = active = {};
                    lcdDeadline = digitDeadline = never;
                    value &= ~2u;
                }
                break;
            case 0x18:
                if (write) reg &= ~value;
                else value = reg;
                return true;
            case 0x40:
                if (write) {
                    if ((value & lcdEnable) && !(reg & lcdEnable)) {
                        latchLcd();
                        lcdDeadline = now + frameClocks();
                    }
                    if ((value & digitEnable) && !(reg & digitEnable)) {
                        evenField = true;
                        digitDeadline = now + hz / 60;
                    }
                    reg = value;
                    return true;
                }
                break;
        }
        if (write) reg = value;
        else value = reg;
        return true;
    }

    void advance(uint64_t now, const uint8_t* ram, uint32_t base, uint32_t size, const Vrfb& vrfb) {
        if (now >= pllDeadline) {
            pllDeadline = never;
            pllLocked = true;
        }
        if (now >= lcdDeadline) {
            if (control() & lcdEnable) {
                if (control() & lcdGo) latchLcd();
                if (sdiActive()) {
                    scan(ram, base, size, vrfb);
                    ++frames;
                }
                lcdDeadline += frameClocks();
                registers[0x18 / 4] |= vsync;
            } else {
                lcdDeadline = never;
                registers[0x40 / 4] &= ~lcdGo;
            }
            registers[0x18 / 4] |= frameDone;
        }
        if (now >= digitDeadline) {
            registers[0x18 / 4] |= evenField ? 4 : 8;
            evenField = !evenField;
            registers[0x40 / 4] &= ~digitGo;
            // Give the digital manager its current and final field interrupts.
            digitDeadline = (control() & digitEnable) || !evenField ? digitDeadline + hz / 60 : never;
        }
    }

    void setFunctionalClock(uint64_t frequency) { functionalClock = frequency; }

    uint64_t deadline() const { return std::min({pllDeadline, lcdDeadline, digitDeadline}); }
    bool irq() const { return registers[0x18 / 4] & registers[0x1c / 4]; }
    bool lcdActive() const { return (control() & lcdEnable) && sdiActive(); }
    uint64_t frameNumber() const { return frames; }
    const std::vector<uint32_t>& frame() const { return pixels; }

private:
    friend struct ::Omap3430SnapshotCodec;
    static constexpr uint32_t black = 0xff000000, lcdEnable = 1, digitEnable = 2;
    static constexpr uint32_t lcdGo = 1u << 5, digitGo = 1u << 6;
    static constexpr uint32_t lcdSignal = 1u << 28, freePixelClock = 1u << 27, pllEnable = 1u << 18;
    static constexpr uint32_t frameDone = 1, vsync = 2;
    static constexpr uint64_t never = UINT64_MAX;

    uint32_t control() const { return registers[0x40 / 4]; }
    bool sdiActive() const {
        const bool twoPairs = ((top[0x44 / 4] >> 2) & 3) == 1;
        return pllLocked && twoPairs && (control() & lcdSignal);
    }

    void latchLcd() {
        active = registers;
        registers[0x40 / 4] &= ~lcdGo;
    }

    uint64_t frameClocks() const {
        const auto h = active[0x64 / 4], v = active[0x68 / 4], area = active[0x7c / 4];
        const unsigned columns = (area & 0x7ff) + (h & 0xff) + ((h >> 8) & 0xfff) + (h >> 20) + 4;
        const unsigned rows = (area >> 16 & 0x7ff) + (v & 0xff) + ((v >> 8) & 0xfff) + (v >> 20) + 2;
        const auto div = active[0x70 / 4];
        const unsigned divisor = ((div >> 16) & 255) * (div & 255);
        const uint64_t pixelClock = functionalClock && divisor ? functionalClock / divisor : 24000000;
        return area && pixelClock ? std::max<uint64_t>(1, columns * uint64_t(rows) * hz / pixelClock) : hz / 60;
    }

    void scan(const uint8_t* ram, uint32_t base, uint32_t size, const Vrfb& vrfb) {
        std::fill(pixels.begin(), pixels.end(), black | (active[0x4c / 4] & 0xffffff));
        const auto area = active[0x7c / 4];
        const unsigned columns = std::min(width, (area & 0x7ff) + 1);
        const unsigned rows = std::min(height, ((area >> 16) & 0x7ff) + 1);
        scanPlane(ram, base, size, vrfb, columns, rows, 0x80, 0x8c, 0xa0, 0xac);
        scanPlane(ram, base, size, vrfb, columns, rows, 0xbc, 0xe4, 0xcc, 0xd8);
        scanPlane(ram, base, size, vrfb, columns, rows, 0x14c, 0x174, 0x15c, 0x168);
    }

    void scanPlane(const uint8_t* ram, uint32_t base, uint32_t size, const Vrfb& vrfb, unsigned columns,
                   unsigned rows, unsigned ba, unsigned dimensions, unsigned attributes, unsigned inc) {
        const auto attr = active[attributes / 4];
        const bool video = ba != 0x80;
        if (!(attr & 1) || (attr & (video ? 1u << 16 : 1u << 8))) return;
        const unsigned format = (attr >> 1) & 15;
        const unsigned bytes = format >= 4 && format <= 6 ? 2 :
                               format == 9 ? 3 : format == 8 || (format >= 12 && format <= 14) ? 4 : 0;
        if (!bytes) return;

        const auto position = active[(ba + 8) / 4], extent = active[dimensions / 4];
        const unsigned x = position & 0x7ff, y = (position >> 16) & 0x7ff;
        if (x >= columns || y >= rows) return;
        const unsigned planeWidth = (extent & 0x7ff) + 1, planeHeight = ((extent >> 16) & 0x7ff) + 1;
        const unsigned w = std::min(planeWidth, columns - x), h = std::min(planeHeight, rows - y);
        const int64_t pixelStep = int32_t(active[(inc + 4) / 4]) + int64_t(bytes) - 1;
        const int64_t rowStep = (planeWidth - 1) * pixelStep + bytes + int32_t(active[inc / 4]) - 1;
        const uint32_t address = active[ba / 4];
        const bool direct = address - base < size;
        const Vrfb::View view = direct ? Vrfb::View{} : vrfb.view(address);
        int64_t row = address;
        for (unsigned line = 0; line < h; ++line, row += rowStep) {
            auto* out = pixels.data() + (y + line) * width + x;
            int64_t pos = row;
            for (unsigned col = 0; col < w; ++col, pos += pixelStep) {
                if (pos < 0 || pos > UINT32_MAX) continue;
                uint32_t physical = pos;
                if (!direct && !view.address(physical, physical)) continue;
                const uint32_t offset = physical - base;
                if (offset > size || bytes > size - offset) continue;
                const uint8_t* src = ram + offset;
                if (format == 6) {
                    const unsigned r = src[1] >> 3, g = ((src[1] & 7) << 3) | (src[0] >> 5), b = src[0] & 31;
                    out[col] = black | ((r << 3 | r >> 2) << 16) |
                               ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
                } else if (bytes == 2) {
                    out[col] = black | ((src[1] & 15) * 17u << 16) |
                               ((src[0] >> 4) * 17u << 8) | ((src[0] & 15) * 17u);
                } else if (format >= 13) {
                    out[col] = black | (uint32_t(src[3]) << 16) | (uint32_t(src[2]) << 8) | src[1];
                } else {
                    out[col] = black | (uint32_t(src[2]) << 16) | (uint32_t(src[1]) << 8) | src[0];
                }
            }
        }
    }

    const uint32_t hz;
    uint64_t functionalClock = 0;
    std::array<uint32_t, 0x400 / 4> top{}, registers{}, active{};
    std::vector<uint32_t> pixels;
    uint64_t pllDeadline = never, lcdDeadline = never, digitDeadline = never, frames = 0;
    bool pllLocked = false, evenField = true;
};

}  // namespace omap3430

#endif
