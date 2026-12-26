#ifndef _OMAP1510_CAMERA_H_
#define _OMAP1510_CAMERA_H_

#include <array>
#include <cstdint>
#include <vector>

#include "camera_input.h"

// The OMAP's camera interface with the Zire 71's sensor. Each line of a frame is one event.
struct Omap1510Camera {
    static constexpr unsigned slave = 0x11, request = 20, framesPerSecond = 15;
    static constexpr unsigned sizeRegister = 1, runRegister = 2, lightRegister = 0x7d;
    static constexpr uint32_t clockOn = 0x90, frameUp = 1, frameDown = 2, overrun = 0x10, ready = 0x20;

    std::array<uint8_t, 256> sensor{};
    uint8_t pointer = 0;
    bool powered = false;
    // Clock control, status, mode, GPIO and peak counter.
    uint32_t clock = 0, status = 0, mode = 0, gpio = 0, peak = 0;
    uint64_t nextLine = UINT64_MAX, frameNumber = 0;
    uint32_t line = 0;
    // Whether the DMA channel was ready when this frame began.
    bool taken = false;
    CameraSource source{};
    bool fenced = false;
    std::vector<uint8_t> rgb;

    void setPower(bool on) {
        if (powered == on) return;
        powered = on;
        pointer = 0;
        sensor.fill(0);
        sensor[runRegister] = 0x10;
    }

    uint8_t readSensor() const {
        // A brightness the driver's own exposure loop is happy with.
        return pointer == lightRegister ? 0x28 : sensor[pointer];
    }

    bool valid() const { return line < height() + porch(); }
    unsigned width() const { return std::array{160u, 160u, 320u, 640u}[sensor[sizeRegister] & 3]; }
    unsigned height() const { return width() * 3 / 4; }
    unsigned porch() const { return height() / 8; }
    bool running() const {
        return powered && !(sensor[runRegister] & 0x10) && (clock & clockOn) == clockOn;
    }
    // Bit 16 of the mode is the data interrupt, for a driver that empties the FIFO by hand.
    bool irq() const {
        return ((mode & 0x10) && (status & frameUp)) || ((mode & 0x20) && (status & frameDown));
    }

    void schedule(uint64_t now, uint32_t cpuHz) {
        if (!running()) {
            nextLine = UINT64_MAX;
            line = 0;
        } else if (nextLine == UINT64_MAX || line >= height() + porch()) {
            line = 0;
            nextLine = now + lineClocks(cpuHz);
        }
    }

    uint64_t lineClocks(uint32_t cpuHz) const { return cpuHz / (framesPerSecond * (height() + porch())); }

    bool access(unsigned offset, bool write, uint32_t& value) {
        const auto plain = [&](uint32_t& reg) {
            if (write) reg = value;
            else value = reg;
            return true;
        };
        switch (offset) {
            case 0x00: return plain(clock);
            case 0x04:
                if (!write) {
                    value = status;
                    status = 0;
                }
                return true;
            case 0x08:
                // Bit 18 empties the FIFO.
                if (write && (value & (1u << 18))) taken = false;
                return plain(mode);
            case 0x0c:
            case 0x10:
                if (!write) value = 0;
                return true;
            case 0x14: return plain(gpio);
            case 0x18: return plain(peak);
            default: return false;
        }
    }

    void takePicture() {
        const unsigned w = width(), h = height();
        rgb.resize(size_t(w) * h * 3);
        if (fenced || !source.pull || !source.pull(source.context, w, h, frameNumber, rgb.data()))
            cameraTestPattern(w, h, frameNumber, rgb.data());
    }

    // Two pixels as Y0, Cb, Y1, Cr from the top byte down.
    uint32_t word(unsigned y, unsigned pair) {
        if (rgb.size() != size_t(width()) * height() * 3) takePicture();
        const bool flipX = sensor[sizeRegister] & 8, flipY = sensor[sizeRegister] & 4;
        const auto pixel = [&](unsigned x) {
            return rgb.data() + (size_t(flipY ? height() - 1 - y : y) * width() + (flipX ? width() - 1 - x : x)) * 3;
        };
        int y0, cb0, cr0, y1, cb1, cr1;
        cameraRgbToYcc(pixel(2 * pair), y0, cb0, cr0);
        cameraRgbToYcc(pixel(2 * pair + 1), y1, cb1, cr1);
        return uint32_t(y0) << 24 | uint32_t((cb0 + cb1 + 1) / 2) << 16 | uint32_t(y1) << 8 | uint32_t((cr0 + cr1 + 1) / 2);
    }

    template <class Helper>
    void state(Helper& h) {
        for (auto& reg : sensor) h.Do8(reg);
        h.Do8(pointer).DoBool(powered).Do32(clock).Do32(status).Do32(mode).Do32(gpio).Do32(peak);
        h.Do64(nextLine).Do64(frameNumber).Do32(line).DoBool(taken);
    }
};

#endif
