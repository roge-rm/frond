#include "w100_display.h"

#include <algorithm>
#include <cstdlib>

namespace {
constexpr unsigned guiStatus = 0x140, ringControl = 0x210, ringBase = 0x214;
constexpr unsigned ringRead = 0x21c, ringWrite = 0x220;
constexpr uint32_t guiBusy = 1u << 31;

uint32_t readPixel(const uint8_t* data, unsigned bytes) {
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= uint32_t(data[i]) << (i * 8);
    return value;
}

uint32_t rasterOp(unsigned rop, uint32_t pattern, uint32_t source, uint32_t dest) {
    if (rop == 0xcc) return source;
    if (rop == 0xf0) return pattern;
    uint32_t value = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
        if (rop & (1u << bit))
            value |= (bit & 4 ? pattern : ~pattern) & (bit & 2 ? source : ~source) &
                     (bit & 1 ? dest : ~dest);
    }
    return value;
}

int highCoord(uint32_t word) { return int16_t(word >> 16); }
int lowCoord(uint32_t word) { return int16_t(word); }

int clipCoord(uint32_t word, unsigned shift) {
    const int value = (word >> shift) & 0x3fff;
    return value < 0x2000 ? value : value - 0x4000;
}

struct Surface {
    uint32_t base;
    unsigned stride;
    unsigned bytes;

    uint64_t Address(int x, int y) const {
        return uint64_t(base) + uint64_t(y) * stride + uint64_t(x) * bytes;
    }
};
}

void W100Display::RunRing() {
    const unsigned order = registers[ringControl / 4] & 0x3f;
    if (order > 13 || !(registers[ringControl / 4] & (1u << 27))) return;
    const unsigned mask = (2u << order) - 1;
    unsigned read = registers[ringRead / 4] & mask;
    const unsigned write = registers[ringWrite / 4] & mask;
    const uint32_t base = registers[ringBase / 4] & 0x00fffffc;
    const auto* ring = VideoMemory(base, (mask + 1) * 4);
    if (!ring) return;

    registers[guiStatus / 4] |= guiBusy;
    std::vector<uint32_t> words;
    while (read != write) {
        const uint32_t header = readPixel(ring + read * 4, 4);
        const unsigned type = header >> 30;
        const unsigned count = type == 1 ? 2 : type == 2 ? 0 : ((header >> 16) & 0x3fff) + 1;
        if (count + 1 > ((write - read) & mask)) break;
        const auto word = [&](unsigned i) { return readPixel(ring + ((read + 1 + i) & mask) * 4, 4); };
        // Only graphics and CRTC registers are issued by the ring.
        const auto writeReg = [&](unsigned reg, uint32_t value) {
            if (reg >= 0x410 && reg < registers.size() * 4) WriteRegister(reg, value, UINT32_MAX);
        };
        if (type == 0) {
            const unsigned offset = (header & 0x7fff) * 4;
            for (unsigned i = 0; i < count; ++i) writeReg(offset + i * 4, word(i));
        } else if (type == 1) {
            writeReg((header & 0x7ff) * 4, word(0));
            writeReg(((header >> 11) & 0x7ff) * 4, word(1));
        } else if (type == 3) {
            words.resize(count);
            for (unsigned i = 0; i < count; ++i) words[i] = word(i);
            DrawPacket((header >> 8) & 0xff, words);
        }
        read = (read + count + 1) & mask;
    }
    registers[ringRead / 4] = read;
    registers[guiStatus / 4] &= ~guiBusy;
}

void W100Display::DrawPacket(unsigned opcode, const std::vector<uint32_t>& words) {
    const auto reg = [&](unsigned offset) { return registers[offset / 4]; };
    const uint32_t control = reg(0x106c);
    const unsigned dstFormat = (control >> 8) & 15;
    const unsigned srcFormat = (control >> 12) & 7;
    const unsigned dstBytes = dstFormat == 2 ? 1 : (dstFormat == 3 || dstFormat == 5) ? 2 : 0;
    if (!dstBytes) return;
    const bool srcMono = srcFormat == 0 || srcFormat == 1 || srcFormat == 4;
    const unsigned srcBytes = srcMono ? 1 : srcFormat == 6 ? 2 : dstBytes;
    const Surface dst{reg(0x1004) & 0xfffff0, (reg(0x1008) & 0x3fff) * dstBytes, dstBytes};
    const Surface src{reg(0x11ac) & 0xfffff0, (reg(0x11b0) & 0x3fff) * srcBytes / (srcMono ? 8 : 1), srcBytes};
    if (!dst.stride) return;

    const unsigned rop = (control >> 17) & 0xff;
    const unsigned brush = (control >> 4) & 15;
    const bool lsbFirst = control & (1u << 15);
    uint32_t foreground = reg(0x107c), background = reg(0x1078);
    const uint32_t clipStart = control & 8 ? reg(0x11bc) : 0;
    const uint32_t clipEnd = control & 8 ? reg(0x11c0) : reg(0x10a8);
    const int left = std::max(0, clipCoord(clipStart, 0));
    const int top = std::max(0, clipCoord(clipStart, 16));
    const int right = clipCoord(clipEnd, 0);
    const int bottom = clipCoord(clipEnd, 16);

    const auto readSurface = [&](const Surface& surface, int x, int y, uint32_t& value) {
        if (x < 0 || y < 0 || unsigned(x) >= surface.stride / surface.bytes) return false;
        const uint64_t address = surface.Address(x, y);
        if (address >= 0x1000000) return false;
        const auto* data = VideoMemory(address, surface.bytes);
        if (!data) return false;
        value = readPixel(data, surface.bytes);
        return true;
    };
    const auto put = [&](int x, int y, uint32_t source) {
        if (x < left || x >= right || y < top || y >= bottom ||
            unsigned(x) >= dst.stride / dst.bytes) return;
        const uint64_t address = dst.Address(x, y);
        if (address >= 0x1000000) return;
        auto* data = VideoMemory(address, dst.bytes);
        if (!data) return;

        uint32_t pattern = reg(0x1240);
        if ((rop & 15) != rop >> 4 && (brush <= 1 || brush == 6 || brush == 7 || brush == 10)) {
            const uint32_t brushOffset = reg(0x108c) & 0xfffff0;
            const unsigned column = unsigned(x) & 7;
            const unsigned row = unsigned(y) & 7;
            if (brush <= 1) {
                const auto* bits = VideoMemory(brushOffset + row, 1);
                const bool set = bits && (*bits & (0x80 >> column));
                if (!set && brush == 1) return;
                pattern = set ? reg(0x1240) : reg(0x1244);
            } else {
                const unsigned index = brush == 10 ? row * 8 + column : column & 1;
                if (const auto* pixel = VideoMemory(brushOffset + index * dst.bytes, dst.bytes))
                    pattern = readPixel(pixel, dst.bytes);
            }
        }
        const uint32_t old = readPixel(data, dst.bytes);
        const uint32_t result = rasterOp(rop, pattern, source, old);
        if (!((old ^ result) & (UINT32_MAX >> (32 - dst.bytes * 8)))) return;
        for (unsigned i = 0; i < dst.bytes; ++i) data[i] = result >> (i * 8);
        MarkVideoDirty(address, dst.bytes);
    };

    if (opcode == 0x15) {
        for (unsigned i = 1; i < words.size(); ++i) {
            int x = lowCoord(words[i - 1]), y = highCoord(words[i - 1]);
            const int endX = lowCoord(words[i]), endY = highCoord(words[i]);
            const int dx = std::abs(endX - x), dy = -std::abs(endY - y);
            const int stepX = x < endX ? 1 : -1, stepY = y < endY ? 1 : -1;
            // The stock driver appends a short segment to include the requested end pixel.
            for (int error = dx + dy; x != endX || y != endY;) {
                put(x, y, foreground);
                const int doubled = 2 * error;
                if (doubled >= dy) { error += dy; x += stepX; }
                if (doubled <= dx) { error += dx; y += stepY; }
            }
        }
        return;
    }

    const auto rect = [&](uint32_t origin, uint32_t extent, uint32_t sourceOrigin, bool blit,
                          unsigned startWord, unsigned pixelWords, unsigned pixelBits, bool mono) {
        const int x = highCoord(origin), y = lowCoord(origin);
        const int w = extent >> 16, h = extent & 0xffff;
        const int sourceX = highCoord(sourceOrigin), sourceY = lowCoord(sourceOrigin);
        const int x0 = std::max(0, left - x), x1 = std::min(w, right - x);
        const int y0 = std::max(0, top - y), y1 = std::min(h, bottom - y);
        if (x0 >= x1 || y0 >= y1 || uint64_t(x1 - x0) * (y1 - y0) > 4194304) return;
        const bool reverse = blit && !srcMono && dst.stride == src.stride && dst.bytes == src.bytes &&
                             x >= 0 && y >= 0 && sourceX >= 0 && sourceY >= 0 &&
                             dst.Address(x, y) > src.Address(sourceX, sourceY);
        for (int row = y0; row < y1; ++row) {
            const int yy = reverse ? y1 - 1 - (row - y0) : row;
            for (int col = x0; col < x1; ++col) {
                const int xx = reverse ? x1 - 1 - (col - x0) : col;
                uint32_t source = foreground;
                if (blit) {
                    const int sx = sourceX + xx, sy = sourceY + yy;
                    if (control & 4 && (sx >= clipCoord(reg(0x11c4), 0) ||
                                        sy >= clipCoord(reg(0x11c4), 16))) continue;
                    if (!readSurface(src, srcMono ? sx / 8 : sx, sy, source) || sx < 0) continue;
                    if (srcMono) {
                        const unsigned shift = lsbFirst ? sx & 7 : 7 - (sx & 7);
                        if (!(source & (1u << shift)) && srcFormat == 1) continue;
                        source = source & (1u << shift) ? foreground : background;
                    }
                }
                if (pixelBits) {
                    const uint64_t bit = (uint64_t(yy) * w + xx) * pixelBits;
                    if (bit / 32 >= pixelWords) continue;
                    unsigned shift = bit % 32;
                    if (!lsbFirst && pixelBits < 8) shift ^= 8 - pixelBits;
                    source = (words[startWord + bit / 32] >> shift) & (UINT32_MAX >> (32 - pixelBits));
                    if (mono) {
                        if (!source && srcFormat == 1) continue;
                        source = source ? foreground : background;
                    }
                }
                put(x + xx, y + yy, source);
            }
        }
    };

    const auto swapHalves = [](uint32_t value) { return (value << 16) | (value >> 16); };
    switch (opcode) {
        case 0x1a:
            for (unsigned i = 0; i + 1 < words.size(); i += 2) rect(words[i], words[i + 1], 0, false, 0, 0, 0, false);
            break;
        case 0x1b:
            for (unsigned i = 0; i + 2 < words.size(); i += 3)
                rect(words[i + 1], words[i + 2], words[i], true, 0, 0, 0, false);
            break;
        case 0x19:
            if (words.size() >= 2) rect(swapHalves(words[0]), swapHalves(words[1]), 0, false, 2, words.size() - 2, 1, true);
            break;
        case 0x14:
            if (words.size() >= 5) {
                foreground = words[0];
                background = words[1];
                const unsigned bits = srcFormat == 3 ? dstBytes * 8 : srcFormat == 5 ? 4 : srcFormat == 6 ? 16 : 1;
                rect(swapHalves(words[2]), swapHalves(words[3]), 0, false, 5,
                     std::min<size_t>(words[4], words.size() - 5), bits, bits == 1);
            }
            break;
    }
}

void W100Display::Transform() {
    const auto reg = [&](unsigned offset) { return registers[offset / 4]; };
    const bool rotate = (reg(0x13e8) & 0x30) == 0x30;
    const unsigned format = rotate ? (reg(0x106c) >> 8) & 15 : reg(0x12c4) & 15;
    const unsigned bytes = format == 2 ? 1 : (format == 3 || format == 5) ? 2 : 0;
    if (!bytes) return;
    const unsigned srcStride = (reg(rotate ? 0x11b0 : 0x1064) & 0x3fff) * bytes;
    const unsigned dstStride = (reg(0x1008) & 0x3fff) * bytes;
    if (!srcStride || !dstStride) return;
    const Surface src{reg(rotate ? 0x11ac : 0x1060) & 0xfffff0, srcStride, bytes};
    const Surface dst{reg(0x1004) & 0xfffff0, dstStride, bytes};
    const uint32_t extent = reg(0x1198);
    const unsigned w = extent >> 16 & 0x3fff, h = extent & 0x3fff;
    if (!w || !h || uint64_t(w) * h > 4194304) return;

    const uint32_t srcOrigin = reg(0x1190), dstOrigin = reg(0x1194);
    const int sx = clipCoord(srcOrigin, 16), sy = clipCoord(srcOrigin, 0);
    const int dx = clipCoord(dstOrigin, 16), dy = clipCoord(dstOrigin, 0);
    const unsigned stepX = rotate ? 16 : reg(0x1048) & 0x3f;
    const unsigned stepY = rotate ? 16 : (reg(0x1048) >> 8) & 0x3f;
    if (!stepX || !stepY) return;
    const unsigned direction = reg(0x11c8);
    const bool transpose = rotate && !(direction & 0x10);
    const int xSign = !rotate || (direction & 1) ? 1 : -1;
    const int ySign = !rotate || (direction & 2) ? 1 : -1;

    // The two surfaces can alias. Sample the input before touching the destination.
    const uint32_t missing = UINT32_MAX;
    std::vector<uint32_t> input(size_t(w) * h, missing);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            const int col = rotate ? sx + int(x) : (4 * sx + int(x * stepX)) >> 4;
            const int row = rotate ? sy + int(y) : (4 * sy + int(y * stepY)) >> 4;
            if (col < 0 || row < 0 || unsigned(col) >= src.stride / bytes) continue;
            const uint64_t addr = src.Address(col, row);
            if (addr >= 0x1000000) continue;
            if (const auto* data = VideoMemory(addr, bytes)) input[size_t(y) * w + x] = readPixel(data, bytes);
        }
    }

    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            const uint32_t pixel = input[size_t(y) * w + x];
            if (pixel == missing) continue;
            const int col = dx + int(transpose ? y : x) * xSign;
            const int row = dy + int(transpose ? x : y) * ySign;
            if (col < 0 || row < 0 || unsigned(col) >= dst.stride / bytes) continue;
            const uint64_t addr = dst.Address(col, row);
            if (addr >= 0x1000000) continue;
            if (auto* data = VideoMemory(addr, bytes)) {
                for (unsigned b = 0; b < bytes; ++b) data[b] = pixel >> (8 * b);
                MarkVideoDirty(addr, bytes);
            }
        }
    }
}
