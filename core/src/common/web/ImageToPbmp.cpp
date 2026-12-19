#include "ImageToPbmp.h"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <memory>
#include <vector>

#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "../stb/stb_image.h"

namespace frondWeb {

namespace {

// As Blazer's screen shows it (calibrated on the Treo 300, M5): the 6x6x6 cube without black in
// two halves, blue FF to 99 then 66 to 00, each with red slowest and green fastest, all from FF
// down; then ten greys, six named colours and black for the rest.
struct Palette {
    uint32_t colours[256]{};
    Palette() {
        for (int i = 0; i < 215; ++i) {
            const int j = i % 108;
            const uint32_t r = 0xff - 0x33 * uint32_t(j / 18), g = 0xff - 0x33 * uint32_t(j % 6),
                           b = (i < 108 ? 0xff : 0x66) - 0x33 * uint32_t(j / 6 % 3);
            colours[i] = r << 16 | g << 8 | b;
        }
        const uint32_t extra[] = {0x111111, 0x222222, 0x444444, 0x555555, 0x777777, 0x888888, 0xaaaaaa, 0xbbbbbb,
                                  0xdddddd, 0xeeeeee, 0xc0c0c0, 0x800000, 0x800080, 0x008000, 0x008080};
        for (int i = 0; i < 15; ++i) colours[215 + i] = extra[i];
    }
};
const Palette palette;
// Entries 230 on are all black; dithering picks from 0-229 and 255.
constexpr int paletteUsed = 230, black = 255;

void Put16(std::string& out, unsigned value) {
    out.push_back(char(value >> 8));
    out.push_back(char(value));
}

// A BitmapType header: version 1 for 1, 2 and 4 bits, version 2 for 8 and 16.
std::string Header(int width, int height, int rowBytes, int depth) {
    std::string out;
    Put16(out, unsigned(width));
    Put16(out, unsigned(height));
    Put16(out, unsigned(rowBytes));
    Put16(out, depth == 16 ? 0x0400 : 0);  // flags: directColor
    out.push_back(char(depth));
    out.push_back(char(depth >= 8 ? 2 : 1));
    Put16(out, 0);  // nextDepthOffset
    if (depth >= 8) {
        out.push_back(0);  // transparentIndex
        out.push_back(char(0xff));  // compressionType: none
        Put16(out, 0);
    } else {
        Put16(out, 0);
        Put16(out, 0);
    }
    if (depth == 16) {
        // BitmapDirectInfoType: 5, 6 and 5 bits, then an unused transparent colour.
        const char info[8] = {5, 6, 5, 0, 0, 0, 0, 0};
        out.append(info, 8);
    }
    return out;
}

int Clamp(int value) { return value < 0 ? 0 : value > 255 ? 255 : value; }

// Floyd-Steinberg over rgb (3 bytes a pixel), picking each pixel's output with pick(r, g, b),
// which returns the value to store and sets the colour it stands for.
template <typename Pick>
std::vector<uint8_t> Dither(const std::vector<uint8_t>& rgb, int width, int height, Pick pick) {
    std::vector<uint8_t> out(size_t(width) * size_t(height));
    // Errors in 1/16ths for this row and the next, with a pixel of room each side.
    std::vector<int> current(size_t(width + 2) * 3), next(size_t(width + 2) * 3);
    for (int y = 0; y < height; ++y) {
        std::fill(next.begin(), next.end(), 0);
        for (int x = 0; x < width; ++x) {
            const size_t at = (size_t(y) * size_t(width) + size_t(x)) * 3;
            int want[3], got[3];
            for (int c = 0; c < 3; ++c) want[c] = Clamp(rgb[at + size_t(c)] + current[size_t(x + 1) * 3 + size_t(c)] / 16);
            out[size_t(y) * size_t(width) + size_t(x)] = pick(want, got);
            for (int c = 0; c < 3; ++c) {
                const int error = want[c] - got[c];
                current[size_t(x + 2) * 3 + size_t(c)] += error * 7;
                next[size_t(x) * 3 + size_t(c)] += error * 3;
                next[size_t(x + 1) * 3 + size_t(c)] += error * 5;
                next[size_t(x + 2) * 3 + size_t(c)] += error;
            }
        }
        std::swap(current, next);
    }
    return out;
}

int Luma(const int rgb[3]) { return (rgb[0] * 299 + rgb[1] * 587 + rgb[2] * 114 + 500) / 1000; }

std::string Encode(const std::vector<uint8_t>& rgb, int width, int height, bool colour, int depth) {
    if (depth == 16 && colour) {
        const int rowBytes = width * 2;
        std::string out = Header(width, height, rowBytes, 16);
        out.reserve(out.size() + size_t(rowBytes) * size_t(height));
        for (size_t i = 0; i < size_t(width) * size_t(height); ++i) {
            const unsigned r = rgb[i * 3], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
            Put16(out, (r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
        }
        return out;
    }
    if (depth == 8 && colour) {
        const int rowBytes = (width + 1) & ~1;
        const auto pixels = Dither(rgb, width, height, [](const int want[3], int got[3]) {
            int best = 0, bestDistance = INT_MAX;
            for (int n = 0; n <= paletteUsed; ++n) {
                const int i = n < paletteUsed ? n : black;
                const uint32_t c = palette.colours[i];
                const int dr = want[0] - int(c >> 16), dg = want[1] - int(c >> 8 & 0xff), db = want[2] - int(c & 0xff);
                // Weighted towards green, as the eye is.
                const int distance = dr * dr * 3 + dg * dg * 4 + db * db * 2;
                if (distance < bestDistance) {
                    bestDistance = distance;
                    best = i;
                }
            }
            const uint32_t c = palette.colours[best];
            got[0] = int(c >> 16);
            got[1] = int(c >> 8 & 0xff);
            got[2] = int(c & 0xff);
            return uint8_t(best);
        });
        std::string out = Header(width, height, rowBytes, 8);
        for (int y = 0; y < height; ++y) {
            out.append(reinterpret_cast<const char*>(pixels.data()) + size_t(y) * size_t(width), size_t(width));
            out.append(size_t(rowBytes - width), '\0');
        }
        return out;
    }
    // Greys: 1, 2 or 4 bits, 0 white.
    const int bits = depth == 1 || depth == 2 ? depth : 4;
    const int top = (1 << bits) - 1;
    const auto pixels = Dither(rgb, width, height, [top](const int want[3], int got[3]) {
        const int luma = Luma(want);
        const int level = (luma * top + 127) / 255;  // 0 black .. top white
        const int grey = level * 255 / top;
        // Error in luma goes to all three channels alike.
        for (int c = 0; c < 3; ++c) got[c] = want[c] - (luma - grey);
        return uint8_t(top - level);
    });
    const int rowBytes = (width * bits + 15) / 16 * 2;
    std::string out = Header(width, height, rowBytes, bits);
    std::string row(size_t(rowBytes), '\0');
    for (int y = 0; y < height; ++y) {
        std::fill(row.begin(), row.end(), '\0');
        for (int x = 0; x < width; ++x) {
            const int bit = x * bits;
            row[size_t(bit / 8)] = char(uint8_t(row[size_t(bit / 8)]) |
                                        pixels[size_t(y) * size_t(width) + size_t(x)] << (8 - bits - bit % 8));
        }
        out += row;
    }
    return out;
}

}  // namespace

bool LooksLikeImage(std::string_view data) {
    return data.substr(0, 8) == std::string_view("\x89PNG\r\n\x1a\n", 8) || data.substr(0, 3) == "\xff\xd8\xff" ||
           data.substr(0, 6) == "GIF87a" || data.substr(0, 6) == "GIF89a";
}

std::string ImageToPbmp(std::string_view data, bool colour, int depth, const PbmpLimits& limits) {
    if (data.empty() || data.size() > size_t(INT_MAX) || !LooksLikeImage(data)) return {};
    const auto* bytes = reinterpret_cast<const stbi_uc*>(data.data());
    int width = 0, height = 0, channels = 0;
    if (!stbi_info_from_memory(bytes, int(data.size()), &width, &height, &channels)) return {};
    if (width <= 0 || height <= 0 || width > limits.maxSide || height > limits.maxSide ||
        uint64_t(width) * uint64_t(height) > limits.maxPixels)
        return {};
    int w = 0, h = 0;
    std::unique_ptr<stbi_uc, void (*)(void*)> image(stbi_load_from_memory(bytes, int(data.size()), &w, &h, &channels, 4),
                                                    stbi_image_free);
    // The decoder reads the size again; anything other than what was checked is refused.
    if (!image || w != width || h != height) return {};

    // Shrunk to fit, never enlarged.
    const int maxWidth = std::max(1, limits.maxWidth), maxHeight = std::max(1, limits.maxHeight);
    int outWidth = width, outHeight = height;
    if (outWidth > maxWidth || outHeight > maxHeight) {
        if (uint64_t(width) * uint64_t(maxHeight) > uint64_t(height) * uint64_t(maxWidth)) {
            outWidth = maxWidth;
            outHeight = int(std::max<uint64_t>(1, (uint64_t(height) * uint64_t(maxWidth) + uint64_t(width) / 2) / uint64_t(width)));
        } else {
            outHeight = maxHeight;
            outWidth = int(std::max<uint64_t>(1, (uint64_t(width) * uint64_t(maxHeight) + uint64_t(height) / 2) / uint64_t(height)));
        }
    }

    // Box average of each output pixel's source area, on white.
    std::vector<uint8_t> rgb(size_t(outWidth) * size_t(outHeight) * 3);
    const stbi_uc* source = image.get();
    for (int y = 0; y < outHeight; ++y) {
        const int y0 = int(uint64_t(y) * uint64_t(height) / uint64_t(outHeight));
        const int y1 = std::max(y0 + 1, int(uint64_t(y + 1) * uint64_t(height) / uint64_t(outHeight)));
        for (int x = 0; x < outWidth; ++x) {
            const int x0 = int(uint64_t(x) * uint64_t(width) / uint64_t(outWidth));
            const int x1 = std::max(x0 + 1, int(uint64_t(x + 1) * uint64_t(width) / uint64_t(outWidth)));
            uint64_t sum[3] = {0, 0, 0};
            for (int sy = y0; sy < y1; ++sy) {
                const stbi_uc* p = source + (size_t(sy) * size_t(width) + size_t(x0)) * 4;
                for (int sx = x0; sx < x1; ++sx, p += 4) {
                    const unsigned alpha = p[3];
                    for (int c = 0; c < 3; ++c) sum[c] += (p[c] * alpha + 255 * (255 - alpha) + 127) / 255;
                }
            }
            const uint64_t count = uint64_t(y1 - y0) * uint64_t(x1 - x0);
            for (int c = 0; c < 3; ++c)
                rgb[(size_t(y) * size_t(outWidth) + size_t(x)) * 3 + size_t(c)] = uint8_t((sum[c] + count / 2) / count);
        }
    }
    image.reset();
    return Encode(rgb, outWidth, outHeight, colour, depth);
}

std::string BrokenImagePbmp(bool colour, int depth) {
    // 12 x 12: a grey box with a cross in it.
    constexpr int size = 12;
    std::vector<uint8_t> rgb(size * size * 3, 0xff);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const bool edge = x == 0 || y == 0 || x == size - 1 || y == size - 1;
            const bool cross = (x == y || x == size - 1 - y) && x > 2 && x < size - 3;
            if (edge || cross) std::fill_n(rgb.begin() + (y * size + x) * 3, 3, uint8_t(cross ? 0x99 : 0x66));
        }
    return Encode(rgb, size, size, colour, depth);
}

uint32_t PalmPaletteColour(int index) { return index >= 0 && index < 256 ? palette.colours[index] : 0; }

}  // namespace frondWeb
