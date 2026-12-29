#ifndef _OMAP1510_CAMERA_H_
#define _OMAP1510_CAMERA_H_

#include <array>
#include <cstdint>
#include <vector>

#include "camera_input.h"

// The OMAP's camera interface with the Zire 71's sensor or the Treo 600's Micron. Each line of a frame is one event.
struct Omap1510Camera {
    static constexpr unsigned request = 20, framesPerSecond = 15;
    static constexpr unsigned sizeRegister = 1, runRegister = 2, lightRegister = 0x7d;
    static constexpr uint32_t clockOn = 0x90, frameUp = 1, frameDown = 2, overrun = 0x10, ready = 0x20;

    std::array<uint8_t, 256> sensor{};
    uint8_t pointer = 0;
    // The Treo 600's sensor has 16-bit registers, high byte first, in two pages: the image processor and the core.
    static constexpr unsigned micronSizeRegister = 0x46, micronFormat = 8, micronRgb = 0x1000, micronRun = 7;
    static constexpr std::array<std::array<uint16_t, 2>, 8> micronSizes{
        {{640, 480}, {320, 240}, {352, 288}, {176, 144}, {160, 120}, {640, 480}, {640, 480}, {640, 480}}};
    bool micron = false, highByte = true;
    uint8_t page = 0, half = 0;
    std::array<std::array<uint16_t, 256>, 2> pages{};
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

    unsigned slave() const { return micron ? 0x48 : 0x11; }

    // Bit 0 of the interface's GPIO register lets the Treo 600's sensor out of reset.
    void setMicronReset(bool running) {
        if (powered == running) return;
        setPower(running);
        pages = {};
        page = 0;
        pages[1][0x36] = 0x823a;
    }

    // One byte of a register, the high one first. Register 1 picks the page.
    uint8_t transferHalf(uint8_t data, bool write) {
        const bool high = highByte;
        highByte = !high;
        auto& reg = pages[page][pointer];
        if (!write) {
            const uint16_t value = pointer == 1 ? (page ? 4 : 1) : reg;
            return high ? value >> 8 : value;
        }
        if (high) half = data;
        else if (pointer == 1) page = data == 4;
        else reg = uint16_t(half << 8 | data);
        return 0;
    }

    uint8_t readSensor() const {
        // A brightness the driver's own exposure loop is happy with.
        return pointer == lightRegister ? 0x28 : sensor[pointer];
    }

    bool valid() const { return page < pages.size() && line < height() + porch(); }
    unsigned width() const {
        if (micron) return micronSizes[pages[0][micronSizeRegister] & 7][0];
        return std::array{160u, 160u, 320u, 640u}[sensor[sizeRegister] & 3];
    }
    unsigned height() const { return micron ? micronSizes[pages[0][micronSizeRegister] & 7][1] : width() * 3 / 4; }
    unsigned porch() const { return height() / 8; }
    bool running() const {
        return powered && (micron ? bool(pages[1][micronRun] & 2) : !(sensor[runRegister] & 0x10)) && (clock & clockOn) == clockOn;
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
                // Bit 0 is the frame valid line, which the Treo 600's driver waits on.
                if (!write) value = micron && running() && line < height();
                return true;
            case 0x10:
                if (!write) value = 0;
                return true;
            case 0x14:
                plain(gpio);
                if (write && micron) setMicronReset(gpio & 1);
                return true;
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

    // Two pixels as Y0, Cb, Y1, Cr from the top byte down. The Micron can send RGB565 too, high byte first, and
    // mode bit 3 swaps the bytes in each half.
    uint32_t word(unsigned y, unsigned pair) {
        if (rgb.size() != size_t(width()) * height() * 3) takePicture();
        const bool flipX = sensor[sizeRegister] & 8, flipY = sensor[sizeRegister] & 4;
        const auto pixel = [&](unsigned x) {
            return rgb.data() + (size_t(flipY ? height() - 1 - y : y) * width() + (flipX ? width() - 1 - x : x)) * 3;
        };
        const auto ordered = [&](uint32_t value) {
            return micron && (mode & 8) ? (value & 0x00ff00ff) << 8 | (value >> 8 & 0x00ff00ff) : value;
        };
        if (micron && (pages[0][micronFormat] & micronRgb)) {
            const auto rgb565 = [&](unsigned x) {
                const auto* p = pixel(x);
                return uint32_t((p[0] & 0xf8) << 8 | (p[1] & 0xfc) << 3 | p[2] >> 3);
            };
            return ordered(rgb565(2 * pair) << 16 | rgb565(2 * pair + 1));
        }
        int y0, cb0, cr0, y1, cb1, cr1;
        cameraRgbToYcc(pixel(2 * pair), y0, cb0, cr0);
        cameraRgbToYcc(pixel(2 * pair + 1), y1, cb1, cr1);
        return ordered(uint32_t(y0) << 24 | uint32_t((cb0 + cb1 + 1) / 2) << 16 | uint32_t(y1) << 8 | uint32_t((cr0 + cr1 + 1) / 2));
    }

    template <class Helper>
    void state(Helper& h) {
        for (auto& reg : sensor) h.Do8(reg);
        h.Do8(pointer).DoBool(powered).Do32(clock).Do32(status).Do32(mode).Do32(gpio).Do32(peak);
        h.Do64(nextLine).Do64(frameNumber).Do32(line).DoBool(taken);
        for (auto& bank : pages)
            for (auto& reg : bank) h.Do16(reg);
        h.Do8(page).Do8(half).DoBool(highByte);
    }
};

#endif
