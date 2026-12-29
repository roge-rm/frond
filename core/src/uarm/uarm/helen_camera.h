#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "camera_input.h"

// Mirage sensor and its OMAP1510 camera interface (TI SPRU684).
class HelenCamera {
   public:
    static constexpr uint32_t base = 0xfffb6800, data = base + 0x10;
    static constexpr unsigned slave = 0x3c, request = 20, irqLine = 1;

    HelenCamera() = default;
    HelenCamera(const HelenCamera&) = delete;
    HelenCamera& operator=(const HelenCamera&) = delete;
    ~HelenCamera() { setSource(nullptr); }

    void setSource(const CameraSource* input) {
        if (source.disarm) source.disarm(source.context);
        source = input ? *input : CameraSource{};
    }

    void fence(bool fenced) {
        if (source.fence) source.fence(source.context, fenced);
    }

    bool powered() const { return resetReleased; }
    uint64_t deadline() const { return next; }

    uint8_t sensorAccess(uint8_t value, bool write, bool addressByte) {
        if (!write) return sensor[index++ & 0x7f];
        if (addressByte) index = value;
        else sensor[index++ & 0x7f] = value;
        return 0;
    }

    bool irq() const {
        const uint32_t enabled = (mode >> 4 & 0x0f) | (mode & fifoIrq ? fifoFull : 0);
        return (interrupts & enabled) || ((mode & dataIrq) && !(mode & dma) && available() >= thresholdBytes());
    }

    bool dmaReady() const { return (mode & dma) && available() != 0; }

    uint32_t readData(unsigned size) {
        uint32_t word = 0;
        for (unsigned n = 0; n < size && cursor < produced; ++n) word |= uint32_t(pixels[cursor++]) << (8 * n);
        return word;
    }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now, uint32_t cpuHz) {
        if (size != 4 || offset % 4 || offset > 0x18) return false;
        if (!write) {
            switch (offset) {
                case 0x00: value = clock; break;
                case 0x04:
                    value = std::exchange(interrupts, 0u);
                    if (available() >= thresholdBytes()) value |= 0x20;
                    break;
                case 0x08: value = mode; break;
                case 0x0c: value = syncHigh; break;
                case 0x10: value = readData(4); break;
                case 0x14: value = resetReleased; break;
                case 0x18: value = peak; break;
            }
            return true;
        }
        switch (offset) {
            case 0x00: clock = value & 0xff; break;
            case 0x08:
                if (value & clearFifo) {
                    cursor = produced;
                    interrupts &= ~fifoFull;
                    peak = 0;
                }
                mode = value & 0x3fff8;
                break;
            case 0x14:
                if (resetReleased && !(value & 1)) resetSensor();
                resetReleased = value & 1;
                break;
            case 0x18: peak = 0; break;
            default: return false;
        }
        if (!streaming()) {
            next = UINT64_MAX;
            syncHigh = true;
            interrupts = 0;
            clearImage();
        } else if (next == UINT64_MAX) {
            next = now + cpuHz / 60;
        }
        return true;
    }

    void advance(uint64_t now, uint32_t cpuHz) {
        if (now < next || !streaming()) return;
        // ASSUMPTION "Mirage timing": 15 fps with a short vertical blank between images.
        const auto frameCycles = cpuHz / 15;
        if (syncHigh) {
            syncHigh = false;
            if (mode & 0x20) interrupts |= 2;
            clearImage();
            next = now + frameCycles / 64;
            return;
        }
        if (!(clock & 0x80) || !(mode & (dma | dataIrq | fifoIrq))) {
            endFrame(now, frameCycles);
            return;
        }
        if (pixels.empty()) makeImage();
        if (produced >= pixels.size()) {
            endFrame(now, frameCycles);
            return;
        }

        // The synchronised DMA is serviced after each batch. Limit pending data to the 128-word
        // hardware FIFO when the receiver has stopped draining it.
        constexpr unsigned fifoBytes = 512;
        if (available()) {
            interrupts |= fifoFull;
            cursor = produced;
        }
        produced = std::min<uint32_t>(pixels.size(), produced + fifoBytes);
        peak = std::max(peak, uint32_t((available() + 3) / 4));
        next = now + std::max<uint64_t>(1, uint64_t(frameCycles - frameCycles / 32) * fifoBytes / pixels.size());
    }

    template <typename Archive> void state(Archive& a) {
        a.Do32(clock).Do32(mode).Do32(interrupts).Do32(peak).Do8(index).DoBool(resetReleased).DoBool(syncHigh);
        a.DoBuffer(sensor.data(), sensor.size());
        a.Do64(next).Do64(frameNumber).Do32(cursor).Do32(produced);
        a.DoVector(pixels, maxBytes);
        a.Require(cursor <= produced && produced <= pixels.size() && pixels.size() % 4 == 0, "Mirage frame");
        a.Require(peak <= 128 && (next != UINT64_MAX) == streaming(), "Camera interface");
    }

   private:
    static constexpr uint32_t dma = 0x100, dataIrq = 0x10000, fifoIrq = 0x20000, clearFifo = 0x40000;
    static constexpr uint32_t fifoFull = 0x10, maxBytes = 640 * 480 * 2;
    CameraSource source{};
    std::array<uint8_t, 128> sensor{0, 2};
    std::vector<uint8_t> rgb, pixels;
    uint32_t clock{}, mode{0x200}, interrupts{}, peak{}, cursor{}, produced{};
    uint8_t index{};
    bool resetReleased{}, syncHigh{true};
    uint64_t next{UINT64_MAX}, frameNumber{};

    // The sensor keeps its cadence while the host gates incoming LCLK to clear the FIFO.
    bool streaming() const { return resetReleased && (clock & 0x30) == 0x30; }
    uint32_t available() const { return produced - cursor; }
    uint32_t thresholdBytes() const { return 4u * std::max(1u, (mode >> 9) & 0x7f); }

    void resetSensor() {
        sensor.fill(0);
        sensor[1] = 2;
        index = 0;
    }

    void clearImage() {
        cursor = produced = 0;
        pixels.clear();
    }

    void endFrame(uint64_t now, uint32_t frameCycles) {
        syncHigh = true;
        if (mode & 0x10) interrupts |= 1;
        next = now + frameCycles / 64;
    }

    void makeImage() {
        const auto [width, height] = dimensions();
        const uint32_t count = width * height;
        pixels.resize(count * 2);
        if ((sensor[0x1c] & 7) == 7) {
            for (unsigned n = 0; n < count * 2; n += 2) {
                pixels[n] = sensor[0x1d];
                pixels[n + 1] = sensor[0x1e];
            }
            return;
        }

        rgb.resize(count * 3);
        if (!source.pull || !source.pull(source.context, width, height, frameNumber, rgb.data()))
            cameraTestPattern(width, height, frameNumber, rgb.data());
        ++frameNumber;
        if (sensor[3] & 2) {
            for (unsigned n = 0; n < count; n += 2) {
                const auto first = rgb565(&rgb[n * 3]);
                const auto second = rgb565(&rgb[n * 3 + 3]);
                // The first pixel is in the high half of the FIFO word. CamPdd swaps the halves.
                pixels[n * 2] = second >> 8;
                pixels[n * 2 + 1] = second;
                pixels[n * 2 + 2] = first >> 8;
                pixels[n * 2 + 3] = first;
            }
        } else {
            for (unsigned n = 0; n < count; n += 2) {
                int y0, cb0, cr0, y1, cb1, cr1;
                cameraRgbToYcc(&rgb[n * 3], y0, cb0, cr0);
                cameraRgbToYcc(&rgb[n * 3 + 3], y1, cb1, cr1);
                pixels[n * 2] = y0;
                // Mirage delivers YVYU as seen by the DMA client.
                pixels[n * 2 + 1] = (cr0 + cr1 + 1) / 2;
                pixels[n * 2 + 2] = y1;
                pixels[n * 2 + 3] = (cb0 + cb1 + 1) / 2;
            }
        }
        if (mode & 8)
            for (unsigned n = 0; n < pixels.size(); n += 2) std::swap(pixels[n], pixels[n + 1]);
    }

    std::pair<uint32_t, uint32_t> dimensions() const {
        switch ((sensor[3] >> 2) & 15) {
            case 1: return {320, 240};
            case 3: return {160, 120};
            case 6: return {176, 144};
            case 7: return {352, 288};
            case 8: return {128, 96};
            default: return {640, 480};
        }
    }

    static uint16_t rgb565(const uint8_t* p) {
        return uint16_t((p[0] >> 3) << 11 | (p[1] >> 2) << 5 | (p[2] >> 3));
    }
};
