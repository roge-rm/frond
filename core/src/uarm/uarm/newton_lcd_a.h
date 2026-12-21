#ifndef FROND_NEWTON_LCD_A_H
#define FROND_NEWTON_LCD_A_H

#include <array>
#include <cstdint>
#include <cstddef>

class NewtonLcdA {
  public:
    static constexpr unsigned width = 240, height = 336;
    static constexpr unsigned digitiserHeight = height + 50;
    using Frame = std::array<uint8_t, width / 8 * height>;

    NewtonLcdA(bool squirt = false) : squirt(squirt) {}

    bool isSquirt() const { return squirt; }
    unsigned screenHeight() const { return squirt ? 320 : height; }
    unsigned touchHeight() const { return screenHeight() + 50; }
    size_t frameBytes() const { return width / 8 * screenHeight(); }
    bool access(uint32_t offset, bool write, uint8_t& value);
    const Frame& frame() const { return pixels; }
    bool pixel(unsigned x, unsigned y) const {
        if (squirt) {
            const unsigned bit = (width - 1 - x) * screenHeight() + y;
            return (pixels[bit / 8] >> (7 - bit % 8)) & 1;
        }
        return (pixels[y * (width / 8) + x / 8] >> (7 - x % 8)) & 1;
    }
    uint8_t contrast() const { return squirt ? 0x8a : registers[0xac / 4]; }

    template <class A> void state(A& a) {
        uint32_t offset = rowOffset;
        a.DoBuffer(registers.data(), registers.size()).DoBuffer(pixels.data(), frameBytes()).Do32(offset);
        rowOffset = offset;
    }

  private:
    bool accessSquirt(uint32_t offset, bool write, uint8_t& value);
    void writePixels(uint8_t value, unsigned x, unsigned y);

    bool squirt;
    std::array<uint8_t, 64> registers{};
    Frame pixels{};
    unsigned rowOffset = 0;
};

#endif
