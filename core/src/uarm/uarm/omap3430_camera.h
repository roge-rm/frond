#ifndef FROND_OMAP3430_CAMERA_H
#define FROND_OMAP3430_CAMERA_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "camera_input.h"
#include "omap3430_i2c.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {

class Rx51Sensor final : public I2cTarget {
public:
    explicit Rx51Sensor(bool front) : front(front) {}
    void power(bool on) {
        if (on == powered) return;
        powered = on;
        registers.fill(0);
        if (front) {
            registers[0] = 0x02;
            registers[1] = 0x2b;
            registers[2] = 4;
            registers[3] = 1;
            registers[4] = 10;
            registers[0x381d] = registers[0x381f] = 1;
        } else {
            registers[0x1200] = 2;
        }
    }
    bool select(unsigned address, bool write) override {
        if (!powered || address != (front ? 0x10 : 0x3e)) return false;
        if (write) cursorBytes = 2;
        return true;
    }
    bool send(uint8_t value, uint64_t) override {
        if (cursorBytes) {
            cursor = uint16_t(cursor << 8) | value;
            --cursorBytes;
        } else registers[cursor++] = value;
        return true;
    }
    uint8_t receive(uint64_t) override { return registers[cursor++]; }
    bool streaming() const {
        return powered && (front ? (registers[0x0100] & 1) : (registers[0x1252] & 0x80));
    }
    unsigned frameRateHundredths(unsigned height) const {
        if (front) return registers[0x0303] == 4 ? 1502 : 3003;
        // The stock ET8EK8 mode lists select these rates with the pixel divider and line length.
        switch (registers[0x123a]) {
            case 0x05: return registers[0x1239] == 0x5a ? 3000 : 2500;
            case 0x06: return 1292;
            case 0x17: return 501;
            case 0x57: return 499;
            default: return height > 1000 ? 399 : height > 500 ? 2988 : 2993;
        }
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    const bool front;
    bool powered = false;
    unsigned cursorBytes = 0;
    uint16_t cursor = 0;
    std::array<uint8_t, 65536> registers{};
};

class Rx51Lens final : public I2cTarget {
public:
    void power(bool on) { if (!on) position = 0; powered = on; }
    bool select(unsigned address, bool write) override {
        if (!powered || address != 0x0c) return false;
        cursor = 0;
        if (write) position = 0;
        return true;
    }
    bool send(uint8_t value, uint64_t) override {
        if (cursor == 2) return false;
        position = (position << 8) | value;
        ++cursor;
        return true;
    }
    uint8_t receive(uint64_t) override {
        return cursor++ == 0 ? position >> 8 : position & 255;
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    bool powered = false;
    unsigned cursor = 0;
    uint16_t position = 0;
};

class Rx51Flash final : public I2cTarget {
public:
    void power(bool on) { if (!on) registers.fill(0); powered = on; }
    bool select(unsigned address, bool write) override {
        if (!powered || address != 0x30) return false;
        if (write) first = true;
        return true;
    }
    bool send(uint8_t value, uint64_t) override {
        if (first) { cursor = value; first = false; }
        else if (cursor < 3) registers[cursor++] = value;
        return true;
    }
    uint8_t receive(uint64_t) override {
        return cursor < registers.size() ? registers[cursor++] : 0;
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    bool powered = false, first = false;
    unsigned cursor = 0;
    std::array<uint8_t, 4> registers{};
};

class Rx51Isp {
public:
    static constexpr uint32_t base = 0x480bc000, size = 0x1978;
    static constexpr unsigned irq = 24;
    static constexpr uint64_t never = UINT64_MAX;

    struct DmaMemory {
        uint8_t* data;
        uint32_t base, size;
        void* context = nullptr;
        void (*markDirty)(void*, uint32_t, uint32_t) = nullptr;
    };

    explicit Rx51Isp(uint32_t hz) : hz(hz) {}
    ~Rx51Isp() { for (auto& source : sources) if (source.disarm) source.disarm(source.context); }

    Rx51Sensor rear{false}, front{true};
    Rx51Lens lens;
    Rx51Flash flash;

    bool setSource(unsigned index, CameraSource source) {
        if (index >= sources.size()) return false;
        auto& old = sources[index];
        if (old.disarm) old.disarm(old.context);
        old = source;
        if (old.fence && fenced) old.fence(old.context, true);
        return true;
    }

    void fenceSource(bool fence) {
        if (fenced == fence) return;
        fenced = fence;
        for (auto& source : sources) if (source.fence) source.fence(source.context, fence);
    }

    bool pending() const {
        return (r(0x010) & r(0x00c)) || (mmu[0x18 / 4] & mmu[0x1c / 4]);
    }

    uint64_t deadline() const { return std::min(nextFrame, resizerDone); }

    void sync(uint64_t now) {
        if (!running()) {
            nextFrame = resizerDone = never;
            previewReady = false;
        } else if (nextFrame == never) {
            nextFrame = now + framePeriod();
        }
    }

    bool access(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if ((offset & 3) || offset >= size) return false;
        if (offset >= 0x1400 && offset < 0x1500) return accessMmu(offset - 0x1400, write, value);
        if (!write) {
            switch (offset) {
                case 0x000: value = 0x50; return true;
                case 0x008: case 0x408: case 0x1814: value = 1; return true;
                case 0x400: case 0x600: case 0xa00: case 0xc00: case 0xe00: case 0x1000:
                    value = 0x10; return true;
                default: value = r(offset); return true;
            }
        }
        switch (offset) {
            case 0x000: case 0x008: case 0x408: case 0x1814:
                return true;
            case 0x004:
                if (value & 2) {
                    regs.fill(0);
                    nextFrame = resizerDone = never;
                    previewReady = false;
                }
                r(offset) = value & ~2u;
                break;
            case 0x010: case 0x018: case 0x410: case 0x418: case 0x430:
                r(offset) &= ~value;
                break;
            case 0x404: case 0x1810:
                r(offset) = value & ~2u;
                break;
            case 0x604: case 0xe04: case 0x1004:
                r(offset) = value & ~2u;
                if (offset == 0x1004) {
                    if (!(value & 1)) resizerDone = never;
                    else if (running() && previewReady && resizerDone == never)
                        resizerDone = now + transferCycles();
                }
                break;
            default:
                r(offset) = value;
                break;
        }
        sync(now);
        return true;
    }

    void advance(uint64_t now, const DmaMemory& memory) {
        sync(now);
        if (resizerDone <= now) {
            resizerDone = never;
            if (previewReady) {
                const unsigned width = r(0x100c) & 0x7ff, height = (r(0x100c) >> 16) & 0x7ff;
                const auto format = r(0x1008) & (1u << 26) ? PixelFormat::yuyv : PixelFormat::uyvy;
                if (emit(previewSensor, width, height, r(0x1020), r(0x1024) & 0xffff, format, memory))
                    r(0x010) |= 1u << 24;
            }
            previewReady = false;
            r(0x1004) &= ~1u;
        }
        if (nextFrame > now) return;
        nextFrame = now + framePeriod();
        r(0x010) |= 1u << 31;
        const unsigned sensor = front.streaming() ? 1 : 0;
        bool ccdcDone = true;
        if ((r(0x608) & (1u << 17)) && r(0x62c)) {
            const unsigned width = (r(0x614) & 0x7fff) + 1;
            const unsigned height = (r(0x61c) & 0x7fff) + 1;
            ccdcDone = emit(sensor, width, height, r(0x62c), r(0x624) & 0xffff, PixelFormat::bayer10, memory);
        }
        if (ccdcDone) r(0x010) |= 1u << 8;
        if (r(0xe04) & 1) {
            if (r(0xe04) & (1u << 3)) r(0xe04) &= ~1u;
            previewReady = true;
            previewSensor = sensor;
            r(0x010) |= 1u << 20;
            if ((r(0x1004) & 1) && resizerDone == never) resizerDone = now + transferCycles();
        }
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    enum class PixelFormat { yuyv, uyvy, bayer10 };
    const uint32_t hz;
    std::array<uint32_t, size / 4> regs{};
    std::array<uint32_t, 0x100 / 4> mmu{};
    std::array<CameraSource, 2> sources{};
    std::array<uint64_t, 2> frames{};
    std::vector<uint8_t> rgb, row;
    uint64_t nextFrame = never, resizerDone = never;
    bool fenced = false, previewReady = false;
    unsigned previewSensor = 0;

    uint32_t& r(unsigned offset) { return regs[offset / 4]; }
    uint32_t r(unsigned offset) const { return regs[offset / 4]; }

    bool running() const {
        return (r(0x440) & 1) && (r(0x604) & 1) && (rear.streaming() || front.streaming());
    }
    uint64_t framePeriod() const {
        const unsigned height = (r(0x46c) >> 16) & 0xfff;
        const unsigned rate = front.streaming() ? front.frameRateHundredths(height) : rear.frameRateHundredths(height);
        return (uint64_t(hz) * 100 + rate - 1) / rate;
    }
    uint64_t transferCycles() const { return hz / 10000; }

    bool accessMmu(unsigned offset, bool write, uint32_t& value) {
        if (!write) {
            if (offset == 0) value = 0x11;
            else if (offset == 0x14) value = 1;
            else if (offset == 0x54 || offset == 0x60 || offset == 0x64) value = 0;
            else value = mmu[offset / 4];
            return true;
        }
        if (offset == 0x00 || offset == 0x14 || offset == 0x48) return true;
        if (offset == 0x10 && (value & 2)) {
            mmu.fill(0);
            value &= ~2u;
        }
        if (offset == 0x18) mmu[offset / 4] &= ~value;
        else mmu[offset / 4] = value;
        return true;
    }

    static bool word(uint32_t physical, const DmaMemory& memory, uint32_t& result) {
        if (memory.size < 4 || physical - memory.base > memory.size - 4) return false;
        std::memcpy(&result, memory.data + (physical - memory.base), 4);
        return true;
    }

    bool map(uint32_t address, uint32_t& physical, const DmaMemory& memory) const {
        if (!(mmu[0x44 / 4] & 2)) { physical = address; return true; }
        if (!(mmu[0x44 / 4] & 4)) return false;
        const uint32_t table = mmu[0x4c / 4] & 0xffffc000;
        uint32_t page, mask;
        if (!word(table + (address >> 20) * 4, memory, page)) return false;
        if ((page & 3) == 2) mask = (page & (1u << 18)) ? 0xff000000 : 0xfff00000;
        else {
            if ((page & 3) != 1 ||
                !word((page & 0xfffffc00) + ((address >> 12) & 255) * 4, memory, page))
                return false;
            switch (page & 3) {
                case 1: mask = 0xffff0000; break;
                case 2: mask = 0xfffff000; break;
                default: return false;
            }
        }
        physical = (page & mask) | (address & ~mask);
        return true;
    }

    bool writeRow(uint32_t address, unsigned length, const DmaMemory& memory) {
        unsigned offset = 0;
        while (offset < length) {
            uint32_t physical;
            const unsigned span = std::min(length - offset, 4096 - (address & 4095));
            if (!map(address, physical, memory) || memory.size < span ||
                physical - memory.base > memory.size - span) {
                mmu[0x48 / 4] = address;
                mmu[0x18 / 4] |= 2;
                r(0x010) |= 1u << 28;
                return false;
            }
            std::memcpy(memory.data + (physical - memory.base), row.data() + offset, span);
            if (memory.markDirty) memory.markDirty(memory.context, physical, span);
            address += span;
            offset += span;
        }
        return true;
    }

    bool emit(unsigned sensor, unsigned width, unsigned height, uint32_t address, unsigned stride,
              PixelFormat format, const DmaMemory& memory) {
        if (!address || !width || width > 2688 || !height || height > 2048 ||
            stride < 2 * width || uint64_t(address) + uint64_t(stride) * height > (uint64_t{1} << 32) ||
            (format != PixelFormat::bayer10 && (width & 1))) return false;
        rgb.resize(size_t(width) * height * 3);
        row.resize(width * 2);
        auto& source = sources[sensor];
        const uint64_t frame = frames[sensor]++;
        if (fenced || !source.pull || !source.pull(source.context, width, height, frame, rgb.data()))
            cameraTestPattern(width, height, frame, rgb.data());
        for (unsigned y = 0; y < height; ++y) {
            const auto* pixels = rgb.data() + size_t(y) * width * 3;
            if (format == PixelFormat::bayer10) {
                for (unsigned x = 0; x < width; ++x) {
                    const unsigned channel = (x ^ y) & 1 ? (y & 1 ? 2 : 0) : 1;
                    const unsigned sample = pixels[x * 3 + channel] * 1023 / 255;
                    row[x * 2] = sample;
                    row[x * 2 + 1] = sample >> 8;
                }
            } else {
                for (unsigned x = 0; x < width; x += 2) {
                    int y0, cb0, cr0, y1, cb1, cr1;
                    cameraRgbToYcc(pixels + x * 3, y0, cb0, cr0);
                    cameraRgbToYcc(pixels + (x + 1) * 3, y1, cb1, cr1);
                    const uint8_t cb = (cb0 + cb1 + 1) / 2, cr = (cr0 + cr1 + 1) / 2;
                    auto* out = row.data() + x * 2;
                    const unsigned luma = format == PixelFormat::uyvy;
                    out[luma] = y0;
                    out[2 + luma] = y1;
                    out[1 - luma] = cb;
                    out[3 - luma] = cr;
                }
            }
            if (!writeRow(address + y * stride, 2 * width, memory)) return false;
        }
        return true;
    }
};

}  // namespace omap3430

#endif
