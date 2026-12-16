// Windermere LCD: the frame buffer and its palette.

#include <cstring>

#include "soc_Windermere.h"

// Each byte's 8 / bpp levels come from a table of all 256 bytes.
template <unsigned bpp>
static void unpackLevels(const std::vector<uint8_t>& data, const uint16_t (&palette)[16], uint8_t* out) {
    constexpr unsigned levels = 1u << bpp, perByte = 8 / bpp;
    uint8_t level[levels];
    for (unsigned i = 0; i < levels; ++i) level[i] = uint8_t(palette[i] & 0xf);
    uint8_t table[256][perByte];
    for (unsigned packed = 0; packed < 256; ++packed)
        for (unsigned k = 0; k < perByte; ++k) table[packed][k] = level[(packed >> (k * bpp)) & (levels - 1)];
    for (const uint8_t packed : data) {
        std::memcpy(out, table[packed], perByte);
        out += perByte;
    }
}

bool winLcdDecode(const WinLcd& lcd, const std::function<bool(uint32_t, void*, size_t)>& read, WinFrame& out) {
    out.width = lcd.width();
    out.height = lcd.height();
    const size_t pixels = size_t(out.width) * out.height;
    out.level.assign(pixels, 0);
    uint8_t head[32];
    if (!read(lcd.frame(), head, sizeof head)) return false;
    for (unsigned i = 0; i < 16; ++i) out.palette[i] = uint16_t(head[2 * i] | head[2 * i + 1] << 8);
    const unsigned depth = (out.palette[0] >> 12) & 3;
    if (depth == 3) return false;
    out.bpp = 1u << depth;
    if (!lcd.on()) return true;
    return winLcdReadPixels(read, lcd.frame() + sizeof head, out);
}

bool winLcdReadPixels(const WinLcdRead& read, uint32_t address, WinFrame& out) {
    const size_t bytes = out.level.size() * out.bpp / 8;
    std::vector<uint8_t> data(bytes);
    if (!read(address, data.data(), bytes)) return false;
    switch (out.bpp) {
        case 1: unpackLevels<1>(data, out.palette, out.level.data()); break;
        case 2: unpackLevels<2>(data, out.palette, out.level.data()); break;
        case 4: unpackLevels<4>(data, out.palette, out.level.data()); break;
    }
    return true;
}
