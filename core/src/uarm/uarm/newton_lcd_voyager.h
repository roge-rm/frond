#ifndef FROND_NEWTON_LCD_VOYAGER_H
#define FROND_NEWTON_LCD_VOYAGER_H

#include <algorithm>
#include <array>
#include <cstdint>

class NewtonLcdVoyager {
  public:
    static constexpr int width = 480;
    static constexpr int height = 320;
    static constexpr unsigned framebufferBytes = width * height / 2;

    uint32_t& reg(uint32_t offset) { return registers[offset / 0x400]; }
    bool active() const { return (registers[5] & 0xc) == 0xc && (registers[8] & 2) != 0; }
    uint32_t framebuffer() const { return registers[11]; }

    static void render(const uint8_t* physical, uint32_t* pixels, bool backlight, int contrast, bool landscape = true) {
        const int black = std::clamp(contrast, 0, 255);
        const int white = 255 + std::clamp(contrast, -255, 0);
        const int outputWidth = landscape ? width : height;
        const int outputHeight = landscape ? height : width;
        for (int y = 0; y < outputHeight; ++y) {
            for (int x = 0; x < outputWidth; ++x) {
                // Voyager scans the eMate and MessagePad panels in opposite raster orientations.
                const unsigned pixel = landscape ? x * height + height - 1 - y : (height - 1 - x) * width + y;
                const unsigned index = pixel / 2;
                const unsigned nibble = pixel & 1 ? physical[index ^ 3] & 15 : physical[index ^ 3] >> 4;
                const auto grey = unsigned(black + (15 - int(nibble)) * (white - black) / 15);
                const unsigned red = backlight ? grey * 195 / 255 : grey;
                const unsigned green = backlight ? grey * 231 / 255 : grey;
                const unsigned blue = backlight ? grey * 211 / 255 : grey;
                pixels[y * outputWidth + x] = 0xff000000u | red << 16 | green << 8 | blue;
            }
        }
    }

    template <class A> void state(A& a) { a.DoBuffer32(registers.data(), registers.size()); }

  private:
    std::array<uint32_t, 13> registers{};
};

#endif
