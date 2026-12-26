#ifndef FROND_IMX1_CLIE_FRAME_H
#define FROND_IMX1_CLIE_FRAME_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "imx1_clie_board.h"

// The bytes from the start address that a picture reads: a pitch for every row but the last, then one whole row.
inline uint32_t imx1ClieFrameBytes(const Imx1ClieBoard& board) {
    const uint32_t height = board.lcdHeight();
    return height ? board.lcdPitchBytes() * (height - 1) + (board.lcdWidth() * board.lcdDepth() + 7) / 8 : 0;
}

// Draws what the CLIÉ's LCD controller shows into width x height ABGR pixels, from the SDRAM at its start address
// (imx1ClieFrameBytes of it). False, with nothing drawn, for a depth it doesn't have.
// Below 16 bits the pixels come in byte order from the high bits down, as the ROM's SWAP_SEL gives them.
inline bool imx1ClieRender(const Imx1ClieBoard& board, const uint8_t* ram, uint32_t* out) {
    const unsigned depth = board.lcdDepth();
    const uint32_t width = board.lcdWidth(), height = board.lcdHeight(), pitch = board.lcdPitchBytes();
    if (!depth || !ram) return false;
    if (depth == 16) {
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t* p = ram + y * pitch + x * 2;
                const uint32_t v = p[0] | (p[1] << 8);
                const uint32_t r = v >> 11, g = (v >> 5) & 63, b = v & 31;
                *out++ = 0xff000000 | ((b << 3 | b >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (r << 3 | r >> 2);
            }
        return true;
    }
    uint32_t colours[256];
    for (unsigned n = 0; n < (1u << depth); ++n) {
        const uint32_t v = board.lcdPalette()[n];
        colours[n] = 0xff000000 | ((v & 15) * 17 << 16) | (((v >> 4) & 15) * 17 << 8) | (v >> 8) * 17;
    }
    const uint32_t mask = (1u << depth) - 1;
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t bit = x * depth;
            *out++ = colours[(ram[y * pitch + bit / 8] >> (8 - depth - bit % 8)) & mask];
        }
    return true;
}

// The picture as last drawn, with everything it was drawn from: the bytes, the palette and the layout. It is drawn again
// only when one of those differs, so it is always what a new drawing would give, whatever a reset, a restored state or
// the LCD going off and on did in between.
class Imx1ClieScan {
   public:
    // Brings the picture up to date with ram, imx1ClieFrameBytes of it. False, with the last picture kept, when there is
    // nothing to draw. changed is whether any pixel differs from the last picture.
    bool update(const Imx1ClieBoard& board, const uint8_t* ram, bool& changed) {
        changed = false;
        const Layout now{board.lcdWidth(), board.lcdHeight(), board.lcdDepth(), board.lcdPitchBytes()};
        const uint32_t size = imx1ClieFrameBytes(board);
        if (!ram || !now.depth) return false;
        if (!frame.empty() && now == layout && bytes.size() == size && !std::memcmp(bytes.data(), ram, size) &&
            std::equal(palette, palette + 256, board.lcdPalette()))
            return true;
        drawn.resize(size_t(now.width) * now.height);
        if (!imx1ClieRender(board, ram, drawn.data())) return false;
        ++drawings;
        layout = now;
        bytes.assign(ram, ram + size);
        std::copy_n(board.lcdPalette(), 256, palette);
        changed = drawn != frame;
        if (changed) frame.swap(drawn);
        return true;
    }
    uint32_t* pixels() { return frame.data(); }
    // Pictures drawn so far (tests).
    uint64_t draws() const { return drawings; }

   private:
    struct Layout {
        uint32_t width = 0, height = 0, depth = 0, pitch = 0;
        bool operator==(const Layout& o) const {
            return width == o.width && height == o.height && depth == o.depth && pitch == o.pitch;
        }
    };
    Layout layout;
    std::vector<uint8_t> bytes;
    uint16_t palette[256] = {};
    std::vector<uint32_t> frame, drawn;
    uint64_t drawings = 0;
};

#endif
