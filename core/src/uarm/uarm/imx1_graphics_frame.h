#ifndef FROND_IMX1_GRAPHICS_FRAME_H
#define FROND_IMX1_GRAPHICS_FRAME_H

#include "input_trace.h"
#include <algorithm>
#include <vector>
#if defined(__aarch64__) && defined(__AARCH64EL__)
#include <arm_neon.h>
#endif
#include "imx1_graphics_memory.h"

// Host pixels and frame acknowledgements are separate from guest control state.
class Imx1GraphicsFrame {
   public:
    Imx1GraphicsFrame() = default;
    Imx1GraphicsFrame(const Imx1GraphicsFrame&) = delete;
    Imx1GraphicsFrame& operator=(const Imx1GraphicsFrame&) = delete;
    void reset() {
        enabled = valid = pending = acquired = false;
        lastFrame = lastRevision = 0;
        ++generation;
    }
    bool lcdEnabled() const { return enabled; }
    // A frame handed out by getPendingFrame and not acknowledged yet.
    bool frameAcquired() const { return acquired; }
    // row is scratch for one advance.
    static constexpr uint32_t stateVersion = 1;
    template <class A> void state(A& a) {
        a.DoVector(pixels, 1024 * 1024);
        Imx1GraphicsDisplay::stateSurface(a, surface);
        a.Do64(lastRevision).Do64(lastFrame).Do64(generation).Do64(acquiredGeneration);
        a.Do32(firstRow).Do32(lastRow).DoBool(enabled).DoBool(valid).DoBool(pending).DoBool(acquired);
        a.Require(!acquired, "frame acquired");
        a.Require(!valid || pixels.size() == size_t(surface.width) * surface.height, "frame size");
        a.Require(!pending || (firstRow <= lastRow && lastRow < surface.height), "frame rows");
    }
    // Takes everything from a frame a load has decoded. Borrowed pixels end here.
    void replace(Imx1GraphicsFrame& other) {
        pixels.swap(other.pixels);
        surface = other.surface;
        lastRevision = other.lastRevision; lastFrame = other.lastFrame;
        generation = other.generation; acquiredGeneration = other.acquiredGeneration;
        firstRow = other.firstRow; lastRow = other.lastRow;
        enabled = other.enabled; valid = other.valid; pending = other.pending; acquired = other.acquired;
    }
    uint32_t width() const { return valid ? surface.width : 0; }
    uint32_t height() const { return valid ? surface.height : 0; }
    const uint32_t* peekFrame() const { return valid && enabled ? pixels.data() : nullptr; }
    const uint32_t* getPendingFrame(uint32_t& first, uint32_t& last) {
        if (!pending || !enabled) return nullptr;
        first = firstRow;
        last = lastRow;
        acquiredGeneration = generation;
        acquired = true;
        return pixels.data();
    }
    void acknowledgeFrame() {
        if (acquired && acquiredGeneration == generation) pending = false;
        acquired = false;
    }
    // Tests: directRows off makes advance read every row through copyGpuRange; directRowCount counts the rows
    // read straight from the bank storage.
    static inline bool directRows = true;
    static inline uint64_t directRowCount = 0;
    // advance would read graphics memory now, so a write before it shows in the frame it scans.
    bool scanDue(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim) const {
        const auto& display = configuration.displayState();
        if (!display.lcdEnabled() || !configuration.memoryReady(eim)) return false;
        return !valid || !enabled || display.revision() != (lastRevision & ~overlaidBit) || display.frameNumber() != lastFrame;
    }
    bool advance(const Imx1Cs5Configuration& configuration, Imx1GraphicsMemory& memory, const Imx1Eim& eim) {
        const auto& display = configuration.displayState();
        if (!display.lcdEnabled() || !configuration.memoryReady(eim)) {
            enabled = valid = pending = acquired = false;
            return true;
        }
        // Nothing to read and nothing to change: the same frame and revision without the overlay shown last time.
        // The rest returns true here too: display.surface fails only with the display off, which returned above.
        // Not with a host GPU, where the overlay planes' gpuSpan below marks their pages read.
        if (valid && enabled && !(lastRevision & overlaidBit) && display.revision() == lastRevision &&
            display.frameNumber() == lastFrame && !memory.gpuResidency()) return true;
        Imx1GraphicsDisplay::Surface candidate;
        if (!display.surface(candidate)) return false;
        Imx1GraphicsDisplay::Overlay overlay;
        bool overlaid = display.overlay(configuration.memoryWindows(), overlay);
        const uint8_t* planes[3] = {};
        // An overlay that doesn't fit the graphic plane or whose planes can't be read is left out, and the
        // graphic plane still shows.
        if (overlaid && (overlay.x + overlay.width > candidate.width || overlay.y + overlay.height > candidate.height))
            overlaid = false;
        for (unsigned plane = 0; overlaid && plane < 3; ++plane) {
            unsigned bank = 0;
            uint32_t offset = 0;
            planes[plane] = memory.gpuSpan(configuration, eim, overlay.planes[plane].rangeBase,
                                           overlay.planes[plane].rangeBytes, bank, offset);
            if (!planes[plane]) overlaid = false;
        }
        // The overlay's planes aren't dirty tracked, so each new frame with it shown is read whole, and so is the
        // first one after it goes, which may leave rows the graphic plane never dirties.
        const bool wasOverlaid = lastRevision & overlaidBit;
        const bool full = !valid || !enabled || display.revision() != (lastRevision & ~overlaidBit) ||
                          (overlaid && display.frameNumber() != lastFrame) || (wasOverlaid && !overlaid);
        if (!full && display.frameNumber() == lastFrame) return true;
        unsigned rangeBank = 0;
        uint32_t rangeOffset = 0;
        const uint8_t* range = memory.gpuSpan(configuration, eim, candidate.rangeBase, candidate.rangeBytes, rangeBank,
                                              rangeOffset);
        if (!range) return false;
        // A row inside the checked range passes copyGpuRange's own check when the range lies in one bank's mapped
        // addresses, so it is read straight from the bank storage.
        const uint64_t rangeEnd = uint64_t(candidate.rangeBase) + candidate.rangeBytes;
        const bool inBank = directRows && candidate.width &&
            ((candidate.rangeBase >= 0x100000 && rangeEnd <= 0x160000) ||
             (candidate.rangeBase >= 0x800000 && rangeEnd <= 0x1000000));
        const bool direct = inBank && candidate.xStride == 2;
        enabled = true;
        const auto dirty = memory.dirty(candidate.bank, Imx1GraphicsMemory::Consumer::scanout);
        uint32_t first = candidate.height, last = 0;
        if (full) { first = 0; last = candidate.height - 1; }
        else if (dirty.pending) {
            for (uint32_t y = 0; y < candidate.height; ++y) {
                const uint64_t begin = uint64_t(int64_t(candidate.bankOffset) + candidate.base - candidate.rangeBase +
                                                int64_t(y) * candidate.yStride);
                if (begin < dirty.end && begin + uint64_t(candidate.width - 1) * candidate.xStride + 2 > dirty.first) {
                    first = std::min(first, y);
                    last = y;
                }
            }
        }
        if (first < candidate.height) {
            if (surface.width != candidate.width || surface.height != candidate.height) pending = false;
            if (pixels.size() != candidate.width * candidate.height) pixels.resize(candidate.width * candidate.height);
            row.resize(candidate.width * 2);
            // A rotated scan with no overlay whose corners lie in the checked range: every pixel is read straight
            // from the bank storage, in blocks of 16 rows so each read walks along memory.
            const auto inside = [&](uint32_t x, uint32_t y) {
                const int64_t at = int64_t(candidate.base) + int64_t(y) * candidate.yStride + int64_t(x) * candidate.xStride;
                return at >= int64_t(candidate.rangeBase) && at + 2 <= int64_t(rangeEnd);
            };
            const bool rotatedDirect = inBank && !overlaid && candidate.xStride != 2 &&
                inside(0, first) && inside(0, last) && inside(candidate.width - 1, first) && inside(candidate.width - 1, last);
            uint32_t block = first;
#if defined(__aarch64__) && defined(__AARCH64EL__)
            if (rotatedDirect && candidate.yStride == -2 && !(candidate.width & 7)) {
                for (; block + 7 <= last; block += 8) {
                    const auto* bottom = range + (int64_t(candidate.base) - candidate.rangeBase - 2 * int64_t(block + 7));
                    for (uint32_t x = 0; x < candidate.width; x += 8)
                        rotateTile(bottom + int64_t(x) * candidate.xStride, candidate.xStride,
                                   pixels.data() + size_t(block) * candidate.width + x, candidate.width);
                    directRowCount += 8;
                }
            }
#endif
            for (; rotatedDirect && block <= last; block += 16) {
                const uint32_t blockEnd = std::min(last, block + 15);
                for (uint32_t x = 0; x < candidate.width; ++x) {
                    const uint8_t* column = range + (int64_t(candidate.base) + int64_t(x) * candidate.xStride -
                                                     int64_t(candidate.rangeBase));
                    for (uint32_t y = block; y <= blockEnd; ++y) {
                        const uint8_t* at = column + int64_t(y) * candidate.yStride;
                        pixels[size_t(y) * candidate.width + x] = panelPixel(uint32_t(at[0]) | (uint32_t(at[1]) << 8));
                    }
                }
                directRowCount += blockEnd - block + 1;
                if (blockEnd == last) break;
            }
            for (uint32_t y = first; !rotatedDirect && y <= last; ++y) {
                const uint32_t start = uint32_t(int64_t(candidate.base) + int64_t(y) * candidate.yStride);
                const uint8_t* source = row.data();
                if (direct && start >= candidate.rangeBase && uint64_t(start) + candidate.width * 2 <= rangeEnd) {
                    source = range + (start - candidate.rangeBase);
                    ++directRowCount;
                } else if (candidate.xStride == 2) {
                    if (!memory.copyGpuRange(configuration, eim, start, candidate.width * 2, row.data())) return false;
                } else {
                    // A rotated scan reads a pixel a row apart; each one inside the checked range is read straight
                    // from the bank storage as for a direct row.
                    for (uint32_t x = 0; x < candidate.width; ++x) {
                        const uint32_t at = start + x * candidate.xStride;
                        if (inBank && at >= candidate.rangeBase && uint64_t(at) + 2 <= rangeEnd) {
                            std::memcpy(row.data() + x * 2, range + (at - candidate.rangeBase), 2);
                            ++directRowCount;
                        } else if (!memory.copyGpuRange(configuration, eim, at, 2, row.data() + x * 2)) return false;
                    }
                }
                uint32_t* out = pixels.data() + size_t(y) * candidate.width;
                for (uint32_t x = 0; x < candidate.width; ++x)
                    out[x] = panelPixel(uint32_t(source[x * 2]) | (uint32_t(source[x * 2 + 1]) << 8));
                if (overlaid && y >= overlay.y && y < overlay.y + overlay.height)
                    composite(overlay, planes, y - overlay.y, source + overlay.x * 2, out + overlay.x);
            }
            if (pending) { firstRow = std::min(firstRow, first); lastRow = std::max(lastRow, last); }
            else { firstRow = first; lastRow = last; }
            pending = true;
            ++generation;
            if (inputTrace::on) inputTrace::guestFrame(pixels.data(), pixels.size());
        }
        memory.acknowledgeDirty(candidate.bank, Imx1GraphicsMemory::Consumer::scanout, dirty.generation);
        surface = candidate;
        lastRevision = display.revision() | (overlaid ? overlaidBit : 0);
        lastFrame = display.frameNumber();
        valid = true;
        return true;
    }
#if defined(__aarch64__) && defined(__AARCH64EL__)
    // Eight columns, bottom first. Transpose each 8 by 8 tile and expand RGB565 as in panelPixel.
    static void rotateTile(const uint8_t* bottom, int32_t pitch, uint32_t* out, uint32_t width) {
        uint16x8x2_t pairs[4];
        for (unsigned i = 0; i < 4; ++i) {
            const auto* p = bottom + (2 * i) * pitch;
            pairs[i] = vtrnq_u16(vreinterpretq_u16_u8(vld1q_u8(p)), vreinterpretq_u16_u8(vld1q_u8(p + pitch)));
        }
        for (unsigned i = 0; i < 2; ++i) {
            const auto left = vtrnq_u32(vreinterpretq_u32_u16(pairs[0].val[i]), vreinterpretq_u32_u16(pairs[1].val[i]));
            const auto right = vtrnq_u32(vreinterpretq_u32_u16(pairs[2].val[i]), vreinterpretq_u32_u16(pairs[3].val[i]));
            for (unsigned j = 0; j < 2; ++j) {
                const auto a = vreinterpretq_u64_u32(left.val[j]), b = vreinterpretq_u64_u32(right.val[j]);
                for (unsigned k = 0; k < 2; ++k) {
                    const auto v = vreinterpretq_u16_u64(k ? vtrn2q_u64(a, b) : vtrn1q_u64(a, b));
                    const auto red = vand_u8(vshrn_n_u16(v, 8), vdup_n_u8(0xf8));
                    const auto green = vand_u8(vshrn_n_u16(v, 3), vdup_n_u8(0xfc));
                    const auto blue = vshl_n_u8(vmovn_u16(v), 3);
                    const uint8x8x4_t rgba = {{vorr_u8(red, vshr_n_u8(red, 5)), vorr_u8(green, vshr_n_u8(green, 6)),
                                              vorr_u8(blue, vshr_n_u8(blue, 5)), vdup_n_u8(255)}};
                    vst4_u8(reinterpret_cast<uint8_t*>(out + (7 - i - 2 * j - 4 * k) * width), rgba);
                }
            }
        }
    }
#endif
    // An RGB565 pixel as the frame holds it.
    static uint32_t panelPixel(uint32_t rgb) {
        const uint32_t red = (rgb >> 11) & 31, green = (rgb >> 5) & 63, blue = rgb & 31;
        return 0xff000000u | ((blue << 3 | blue >> 2) << 16) | ((green << 2 | green >> 4) << 8) | (red << 3 | red >> 2);
    }
    // YUV to the panel's RGB565 and on to the frame's pixel format.
    // ASSUMPTION "overlay colour": the chip converts BT.601 studio range (Y 16-235), as TCPMP hands it the
    // decoder's planes unchanged, and the result reaches the panel at the graphic plane's 565 depth.
    static uint32_t overlayPixel(int y, int u, int v) {
        const int c = 298 * (y - 16) + 128, d = u - 128, e = v - 128;
        const auto clamp = [](int value) { return uint32_t(std::min(255, std::max(0, value >> 8))); };
        const uint32_t red = clamp(c + 409 * e) >> 3, green = clamp(c - 100 * d - 208 * e) >> 2, blue = clamp(c + 516 * d) >> 3;
        return 0xff000000u |
            ((blue << 3 | blue >> 2) << 16) | ((green << 2 | green >> 4) << 8) | (red << 3 | red >> 2);
    }
    // One row of the overlay over the graphic row it covers. graphic holds that row's 565 pixels for the keyer.
    static void composite(const Imx1GraphicsDisplay::Overlay& overlay, const uint8_t* const planes[3], uint32_t row,
                          const uint8_t* graphic, uint32_t* out) {
        const uint8_t* lines[3];
        for (unsigned plane = 0; plane < 3; ++plane) {
            const auto& p = overlay.planes[plane];
            const int64_t step = int64_t(plane ? row / 2 : row) * p.pitch;
            lines[plane] = planes[plane] + (p.base - p.rangeBase) + (overlay.mirrorY ? -step : step);
        }
        for (uint32_t x = 0; x < overlay.width; ++x) {
            if (overlay.keyed && (uint32_t(graphic[x * 2]) | uint32_t(graphic[x * 2 + 1]) << 8) != overlay.key) continue;
            const int64_t luma = overlay.mirrorX ? -int64_t(x) : int64_t(x);
            const int64_t chroma = overlay.mirrorX ? -int64_t(x / 2) : int64_t(x / 2);
            out[x] = overlayPixel(lines[0][luma], lines[1][chroma], lines[2][chroma]);
        }
    }
   private:
    // The top bit of lastRevision says the last frame read had the overlay shown, so the saved layout stays as it
    // was. The display's revision count never reaches it.
    static constexpr uint64_t overlaidBit = 1ull << 63;
    std::vector<uint32_t> pixels;
    std::vector<uint8_t> row;
    Imx1GraphicsDisplay::Surface surface{};
    uint64_t lastRevision = 0, lastFrame = 0, generation = 0, acquiredGeneration = 0;
    uint32_t firstRow = 0, lastRow = 0;
    bool enabled = false, valid = false, pending = false, acquired = false;
};
#if defined(__GLIBCXX__) && defined(__x86_64__)
static_assert(sizeof(Imx1GraphicsFrame) == 136, "update state() and stateVersion");
#endif
#endif
