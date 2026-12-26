#include "mbx2700g_2d.h"

#include <algorithm>
#include <cstdio>
#include <utility>

#include "mbx2700g_gpu.h"

namespace {
constexpr uint32_t coordinateMask = 0x1fff;
constexpr uint32_t addressMask = 0x03fffffc;
constexpr uint32_t noBrush = 0x00010000;
constexpr uint32_t sourceKey = 0x00100000;
constexpr uint32_t reverseX = 0x00800000, reverseY = 0x01000000;
constexpr uint32_t clipEnable = 0x00040000;
constexpr unsigned rotationShift = 25;

int Coordinate(uint32_t value) {
    const unsigned coordinate = value & coordinateMask;
    return int(coordinate ^ 0x1000) - 0x1000;
}

unsigned PixelBytes(unsigned format) {
    switch (format) {
        case 6: case 10: return 2;
        case 11: return 3;
        case 12: return 4;
        default: return 0;
    }
}

uint32_t LoadPixel(const uint8_t* pixel, unsigned bytes) {
    const uint32_t low = pixel[0] | (uint32_t(pixel[1]) << 8);
    if (bytes == 2) return low;
    const auto rgb = low | (uint32_t(pixel[2]) << 16);
    return bytes == 3 ? rgb : rgb | (uint32_t(pixel[3]) << 24);
}

uint32_t ConvertPixel(uint32_t rgb, unsigned sourceFormat, unsigned destinationFormat) {
    if (destinationFormat == 10 && (sourceFormat == 11 || sourceFormat == 12))
        return ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 0x1f);
    if (sourceFormat == 10 && (destinationFormat == 11 || destinationFormat == 12)) {
        const auto red = (rgb >> 11) & 31, green = (rgb >> 5) & 63, blue = rgb & 31;
        return 0xff000000 | ((red << 3 | red >> 2) << 16) |
               ((green << 2 | green >> 4) << 8) | (blue << 3 | blue >> 2);
    }
    return rgb;
}

uint32_t RasterOp(uint8_t rop, uint32_t pattern, uint32_t source, uint32_t dest) {
    switch (rop) {
        case 0: return 0;
        case 0xff: return UINT32_MAX;
        case 0xcc: return source;
        case 0xf0: return pattern;
        case 0xaa: return dest;
        default: break;
    }
    const uint32_t select[]{dest, source, pattern};
    uint32_t result = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (!(rop & (1u << i))) continue;
        uint32_t term = UINT32_MAX;
        for (unsigned input = 0; input < 3; ++input)
            term &= i & (1u << input) ? select[input] : ~select[input];
        result |= term;
    }
    return result;
}

unsigned PacketWords(uint32_t command) {
    switch (command >> 28) {
        case 0: return command >= 1 && command <= 4 ? 1 + 2 * command : 0;
        case 2: return command == 0x20000001 ? 3 : 0;
        case 1: case 3: case 4: case 5: case 6: case 7: return 1;
        case 8: return command & noBrush ? 3 : 4;
        case 9: case 10: case 11: case 12: case 13: case 14: return 2;
        default: return 0;
    }
}
}  // namespace

bool Mbx2700g2d::Submit(uint32_t word, uint8_t* memory, size_t size, bool& dirty, Mbx2700gGpu* gpu) {
    if (used == 0) {
        length = PacketWords(word);
        if (length == 0) return false;
    }
    packet[used++] = word;
    if (used != length) return true;
    used = 0;
    if (Execute(memory, size, dirty, gpu)) return true;
    std::fprintf(stderr, "2700G unsupported 2D packet 0x%08x (source 0x%08x, dest 0x%08x)\n",
                 packet[0], source.header, destination.header);
    return false;
}

bool Mbx2700g2d::Execute(uint8_t* memory, size_t size, bool& dirty, Mbx2700gGpu* gpu) {
    const auto command = packet[0];
    switch (command >> 28) {
        case 0:
            clipStart = packet[1];
            clipEnd = packet[2];
            clipEnabled = true;
            extraClipCount = command - 1;
            for (unsigned i = 0; i < extraClipCount; ++i) extraClips[i] = {packet[3 + 2 * i], packet[4 + 2 * i]};
            return true;
        case 1:
            patternControl = command;
            return true;
        case 2:
            keyColour = packet[1];
            keyMask = packet[2];
            return true;
        case 3:
            sourcePosition = command;
            return true;
        case 4:
            maskOffset = (command >> 14) & 7;
            return true;
        case 5:
        case 7:
            return true;
        case 6:
            sourceStep = command;
            return true;
        case 8:
            return Blit(memory, size, dirty, gpu);
        case 9:
            source = {command, packet[1] & addressMask};
            return true;
        case 10:
            destination = {command, packet[1] & addressMask};
            return true;
        case 11:
            pattern = {command, packet[1] & addressMask};
            return true;
        case 12:
            sourcePalette = packet[1] & (addressMask & ~7u);
            return true;
        case 13:
            patternPalette = packet[1] & (addressMask & ~7u);
            return true;
        case 14:
            mask = {command, packet[1] & addressMask};
            return true;
        default:
            return false;
    }
}

void Mbx2700g2d::RestoreLegacyState() {
    patternControl = 0;
    sourceStep = unitStep;
    sourcePalette = patternPalette = UINT32_MAX;
    if (pattern.header >> 28 == 12) {
        sourcePalette = pattern.address & ~7u;
        pattern = {};
    } else if (pattern.header >> 28 == 13) {
        patternPalette = pattern.address & ~7u;
        pattern = {};
    }
}

uint32_t Mbx2700g2d::ReadColour(const Surface& surface, int x, int y, uint32_t palette,
                                const uint8_t* memory, size_t size) const {
    if (x < 0 || y < 0) return 0;
    const size_t row = surface.address + size_t(y) * surface.Pitch();
    const unsigned format = surface.Format();
    if (format <= 3) {
        const unsigned bits = 1u << format;
        const unsigned bit = unsigned(x) * bits;
        const unsigned byte = bit / 8;
        if (byte >= surface.Pitch() || row + byte >= size) return 0;
        const unsigned index = (memory[row + byte] >> (8 - bits - (bit & 7))) & ((1u << bits) - 1);
        if (palette == UINT32_MAX) return format == 0 && index ? UINT32_MAX : 0;
        const uint64_t offset = uint64_t(palette) + index * 4;
        if (offset + 4 > size) return 0;
        return ConvertPixel(LoadPixel(memory + offset, 4), 12, destination.Format());
    }
    const auto bytes = PixelBytes(format);
    if (!bytes || (x + 1) * bytes > surface.Pitch()) return 0;
    const size_t offset = row + x * bytes;
    if (offset + bytes > size) return 0;
    return ConvertPixel(LoadPixel(memory + offset, bytes), format, destination.Format());
}

bool Mbx2700g2d::Blit(uint8_t* memory, size_t size, bool& dirty, Mbx2700gGpu* gpu) const {
    const auto command = packet[0];
    const auto bytes = PixelBytes(destination.Format());
    // A zero-pitch surface is used by the driver's one-pixel sync write.
    if (!bytes || destination.address >= size) return false;
    const auto pitch = std::max(destination.Pitch(), bytes);
    const auto colour = command & noBrush ? 0 : packet[1];
    const auto first = packet[length - 2], last = packet[length - 1];
    const int startX = Coordinate(first >> 16), startY = Coordinate(first);
    const int endX = Coordinate(last >> 16), endY = Coordinate(last);
    int left = std::max(0, startX), top = std::max(0, startY);
    int right = endX, bottom = endY;
    // A quarter turn swaps X and Y in the destination and clip coordinates. The source, mask and brush are never turned.
    const unsigned rotation = (command >> rotationShift) & 3;
    const bool swapped = rotation & 1;
    const bool mirrorX = rotation >= 2, mirrorY = rotation == 1 || rotation == 2;
    const size_t stepAcross = swapped ? pitch : bytes, stepDown = swapped ? bytes : pitch;
    auto& rowEnd = swapped ? bottom : right;
    rowEnd = std::min(rowEnd, int(pitch / bytes));
    struct Bounds { int left, top, right, bottom; };
    // A clip is right and left in one word, then bottom and top. Right and bottom are not drawn.
    const auto rectangle = [](uint32_t across, uint32_t down) {
        return Bounds{Coordinate(across), Coordinate(down), Coordinate(across >> 16), Coordinate(down >> 16)};
    };
    std::array<Bounds, clipRectLimit> clips;
    const bool applyClip = clipEnabled && (command & clipEnable);
    const unsigned clipCount = applyClip ? 1 + extraClipCount : 0;
    if (applyClip) {
        clips[0] = rectangle(clipStart, clipEnd);
        auto combined = clips[0];
        for (unsigned i = 1; i < clipCount; ++i) {
            const auto& clip = extraClips[i - 1];
            clips[i] = rectangle(clip.start, clip.end);
            combined.left = std::min(combined.left, clips[i].left);
            combined.top = std::min(combined.top, clips[i].top);
            combined.right = std::max(combined.right, clips[i].right);
            combined.bottom = std::max(combined.bottom, clips[i].bottom);
        }
        left = std::max(left, combined.left);
        top = std::max(top, combined.top);
        right = std::min(right, combined.right);
        bottom = std::min(bottom, combined.bottom);
    }
    if (left >= right || top >= bottom) return true;

    const int srcX = Coordinate(sourcePosition >> 14), srcY = Coordinate(sourcePosition);
    // Stretch advances the source in 9-bit fractional pixel steps.
    const int stepX = (sourceStep >> 14) & 0x3fff, stepY = sourceStep & 0x3fff;
    const int patternWidth = std::max(1u, (patternControl >> 6) & 63);
    const int patternHeight = std::max(1u, patternControl & 63);
    const int patternStartX = (patternControl >> 18) & 31;
    const int patternStartY = (patternControl >> 12) & 31;
    // The low ROP draws where the mask is set and the high one where it's clear. The mask is unused when they match.
    const bool masked = uint8_t(command) != uint8_t(command >> 8);
    const bool backwardsX = command & reverseX, backwardsY = command & reverseY;
    // Column and row in the unturned rectangle for a destination pixel.
    const auto column = [&](int x) { return mirrorX ? endX - 1 - x : x - startX; };
    const auto line = [&](int y) { return mirrorY ? endY - 1 - y : y - startY; };
    const auto drawSoftware = [&](uint8_t* memory) {
        bool wrote = false;
        for (int row = 0; row < bottom - top; ++row) {
            const int y = backwardsY ? bottom - 1 - row : top + row;
            const int j = line(y), sampleY = srcY + (j * stepY >> 9);
            for (int col = 0; col < right - left; ++col) {
                const int x = backwardsX ? right - 1 - col : left + col;
                if (clipCount > 1 && std::none_of(clips.begin(), clips.begin() + clipCount, [&](const Bounds& clip) {
                        return x >= clip.left && x < clip.right && y >= clip.top && y < clip.bottom;
                    })) continue;
                const size_t offset = destination.address + y * stepDown + x * stepAcross;
                if (offset + bytes > size) continue;
                const int i = column(x);
                auto rop = uint8_t(command);
                if (masked) {
                    const auto bit = unsigned(i) + maskOffset;
                    const size_t at = mask.address + size_t(j) * mask.Pitch() + bit / 8;
                    if (at >= size || !(memory[at] & (0x80u >> (bit & 7)))) rop = command >> 8;
                }

                const int sampleX = srcX + (i * stepX >> 9);
                const auto src = ReadColour(source, sampleX, sampleY, sourcePalette, memory, size);
                if ((command & sourceKey) && keyMask && ((src ^ keyColour) & keyMask) == 0) continue;
                auto pat = colour;
                if (command & noBrush) {
                    const int px = patternControl ? (patternStartX + i) % patternWidth : x & 7;
                    const int py = patternControl ? (patternStartY + j) % patternHeight : y & 7;
                    pat = ReadColour(pattern, px, py, patternPalette, memory, size);
                }
                const auto result = RasterOp(rop, pat, src, LoadPixel(memory + offset, bytes));
                for (unsigned byte = 0; byte < bytes; ++byte) memory[offset + byte] = result >> (8 * byte);
                wrote = true;
            }
        }
        return wrote;
    };
    if (!gpu) {
        dirty |= drawSoftware(memory);
        return true;
    }

    const uint32_t firstByte = destination.address + top * stepDown + left * stepAcross;
    const uint32_t endByte = destination.address + (bottom - 1) * stepDown + (right - 1) * stepAcross + bytes;
    if (clipCount <= 1 && bytes == 2 && (pitch & 1) == 0 && endByte <= size && !masked && !(command & sourceKey)) {
        Imx1GpuFill draw{};
        draw.base = firstByte;
        draw.pitch = pitch;
        draw.width = swapped ? bottom - top : right - left;
        draw.height = swapped ? right - left : bottom - top;
        const auto rop = uint8_t(command);
        bool supported = false;
        if (rop == 0 || rop == 0xff || ((rop == 0xf0 || rop == 0x5a) && !(command & noBrush))) {
            draw.colour = rop == 0 ? 0 : rop == 0xff ? 0xffff : colour & 0xffff;
            draw.invert = rop == 0x5a;
            supported = true;
        } else if ((rop == 0xcc || rop == 0x66) && !rotation && source.Format() == destination.Format() &&
                   sourceStep == unitStep && (source.Pitch() & 1) == 0) {
            const int x = srcX + left - startX, y = srcY + top - startY;
            if (x >= 0 && y >= 0 && 2 * (x + draw.width) <= source.Pitch()) {
                draw.sourceBase = source.address + y * source.Pitch() + 2 * x;
                draw.sourcePitch = source.Pitch();
                draw.sourceLength = (draw.height - 1) * draw.sourcePitch + 2 * draw.width;
                const auto sourceEnd = draw.sourceBase + draw.sourceLength;
                // The shader samples the source before any write. Use the ordered software loop for aliases.
                supported = sourceEnd <= size && (sourceEnd <= firstByte || endByte <= draw.sourceBase);
                draw.copy = true;
                draw.invert = rop == 0x66;
            }
        }
        if (supported && gpu->Draw(draw, drawSoftware)) {
            dirty = true;
            return true;
        }
    }

    const auto loadRows = [&](const Surface& surface, int firstRow, int lastRow, uint32_t palette) {
        if (firstRow > lastRow) std::swap(firstRow, lastRow);
        if (lastRow >= 0)
            gpu->Read(surface.address + size_t(std::max(0, firstRow)) * surface.Pitch(),
                      surface.address + size_t(lastRow + 1) * surface.Pitch());
        if (surface.Format() <= 3 && palette != UINT32_MAX)
            gpu->Read(palette, size_t(palette) + (4u << (1u << surface.Format())));
    };

    gpu->Read(firstByte, endByte);
    const unsigned rops = command & 0xffff;
    if ((command & sourceKey) || ((rops ^ (rops >> 2)) & 0x3333))
        loadRows(source, srcY + (line(top) * stepY >> 9), srcY + (line(bottom - 1) * stepY >> 9), sourcePalette);
    if ((command & noBrush) && ((rops ^ (rops >> 4)) & 0x0f0f))
        loadRows(pattern, 0, patternControl ? patternHeight - 1 : 7, patternPalette);
    if (masked) {
        const auto columns = std::minmax({column(left), column(right - 1)});
        const auto lines = std::minmax({line(top), line(bottom - 1)});
        const size_t first = mask.address + size_t(lines.first) * mask.Pitch() + (columns.first + maskOffset) / 8;
        const size_t end = mask.address + size_t(lines.second) * mask.Pitch() + (columns.second + maskOffset) / 8 + 1;
        gpu->Read(first, end);
    }
    if (drawSoftware(memory)) {
        gpu->Write(firstByte, endByte);
        dirty = true;
    }
    return true;
}
