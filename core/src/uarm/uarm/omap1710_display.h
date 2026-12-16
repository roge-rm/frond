#ifndef FROND_OMAP1710_DISPLAY_H
#define FROND_OMAP1710_DISPLAY_H

#include <array>
#include <cstdint>

#include "omap1_peripherals.h"

// OMAP16xx LCD DMA feeds the external Epson controller through SoSSI.
struct Omap1710Display {
    static constexpr unsigned width = 800;
    static constexpr unsigned height = 480;

    std::array<uint16_t, width * height> pixels{};
    std::array<uint32_t, 9> sossi{};
    std::array<uint16_t, 27> dma{};
    std::array<uint8_t, 128> hwa{};
    uint64_t deadline = UINT64_MAX;
    unsigned frames = 0;
    unsigned idIndex = 0;
    unsigned command = 0;
    unsigned dataIndex = 0;

    Omap1710Display() {
        // NOLO leaves the HWA742 clock and LS041Y3 timings set up.
        hwa[0x00 / 2] = 0x81;
        hwa[0x04 / 2] = 0x0b;
        hwa[0x06 / 2] = 0xfd;
        hwa[0x08 / 2] = 0x80;
        hwa[0x0a / 2] = 0x18;
        hwa[0x0e / 2] = 0x41;
        hwa[0x12 / 2] = 0x11;
        hwa[0x16 / 2] = width / 8;
        hwa[0x18 / 2] = 0x1e;
        hwa[0x1a / 2] = height & 0xff;
        hwa[0x1c / 2] = height >> 8;
        hwa[0x1e / 2] = 6;
        hwa[0x20 / 2] = 0x14;
        hwa[0x22 / 2] = 2;
        hwa[0x24 / 2] = 2;
        hwa[0x26 / 2] = 2;
        hwa[0x28 / 2] = 0x80;
        hwa[0x2a / 2] = 1;
    }

    bool accessSossi(unsigned offset, unsigned size, bool write, uint32_t& value) {
        switch (offset) {
            case 0x00: {
                constexpr uint32_t id[]{0x55555555, 0xaaaaaaaa, 0x00000000, 0x00010000};
                if (write) idIndex = 0;
                else value = id[idIndex++ % 4];
                return true;
            }
            case 0x08:
                if (write) sossi[2] = value & ~(1u << 3);
                else value = sossi[2] | (1u << 3);  // FIFO drained.
                return true;
            case 0x10:
            case 0x20:
                if (write && !(sossi[1] & (1u << 18))) {
                    command = (value & 0xff) / 2;
                    dataIndex = 0;
                    return true;
                }
                if (!write) value = 0;
                for (unsigned byte = 0; byte < size; ++byte) {
                    const unsigned reg = (command + dataIndex++) & 0x7f;
                    if (write) hwa[reg] = value >> (byte * 8);
                    else {
                        const unsigned pllLocked = reg == 2 && !(hwa[0x56 / 2] & 2) ? 0x80 : 0;
                        value |= (hwa[reg] | pllLocked) << (byte * 8);
                    }
                }
                return true;
            default: return omap1::readWrite(sossi[offset / 4], write, value);
        }
    }

    bool accessDma(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        auto& reg = dma[offset / 2];
        if (!write) { value = reg; return true; }
        if (offset == 4) {
            const uint16_t status = reg & (1u << 3);
            reg = (value & ~(1u << 3)) | (status & ~value);
        } else {
            const bool start = offset == 2 && (value & 0x80) && !(reg & 0x80);
            reg = value;
            if (offset == 2 && !(value & 0x80)) deadline = UINT64_MAX;
            if (start && (dma[2] & (1u << 8))) {
                const uint32_t transfers = (sossi[1] & 0x3ffff) + 1;
                deadline = now + transfers * 16;  // 16 ARM clocks per external bus beat.
            }
        }
        return true;
    }

    bool irq() const { return (dma[2] & 0x0a) == 0x0a; }

    void finishDma(const uint8_t* ram, uint32_t base, uint32_t bytes) {
        deadline = UINT64_MAX;
        dma[1] &= ~0x80;
        dma[2] |= 1u << 3;
        const unsigned x = window(0x38), y = window(0x3c);
        const unsigned right = window(0x40), bottom = window(0x44);
        if (x >= width || y >= height || right >= width || bottom >= height ||
            right < x || bottom < y || hwa[0x2a / 2] != 1) return;

        const unsigned elementMode = dma[0] & 3;
        if (elementMode > 2) return;
        const unsigned elementSize = 1u << elementMode;
        const unsigned elements = dma[0x20 / 2], rows = dma[0x24 / 2];
        const unsigned rowBytes = (right + 1 - x) * 2;
        if (elements * elementSize != rowBytes || rows != bottom + 1 - y) return;

        const bool indexed = (dma[1] & 0x3000) == 0x3000;
        const int elementStep = indexed ? int16_t(dma[0x18 / 2]) - 1 + int(elementSize) : elementSize;
        const uint32_t frameIndex = uint32_t(dma[0x34 / 2]) << 16 | dma[0x1a / 2];
        const int64_t frameStep = indexed ? int32_t(frameIndex) - int64_t{1} + elementSize : elementSize;
        int64_t src = (uint32_t(dma[0x0a / 2]) << 16 | dma[0x08 / 2]) - int64_t(base);
        for (unsigned row = y; row <= bottom; ++row) {
            if (elementStep == int(elementSize)) {
                if (src < 0 || src + rowBytes > bytes) return;
                for (unsigned col = x; col <= right; ++col) {
                    const auto* pixel = ram + src + (col - x) * 2;
                    pixels[row * width + col] = pixel[0] | (pixel[1] << 8);
                }
                src += rowBytes - elementSize;
            } else {
                auto* dest = reinterpret_cast<uint8_t*>(pixels.data() + row * width + x);
                for (unsigned element = 0; element < elements; ++element) {
                    if (src < 0 || src + elementSize > bytes) return;
                    for (unsigned byte = 0; byte < elementSize; ++byte)
                        dest[element * elementSize + byte] = ram[src + byte];
                    if (element + 1 < elements) src += elementStep;
                }
            }
            src += frameStep;
        }
        ++frames;
    }

   private:
    unsigned window(unsigned address) const {
        return hwa[address / 2] | (unsigned(hwa[address / 2 + 1]) << 8);
    }
};

#endif
