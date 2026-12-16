#ifndef FROND_OMAP2420_CAMERA_H
#define FROND_OMAP2420_CAMERA_H

#include "camera_input.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

class NokiaN8x0Tcm825x {
public:
    static constexpr unsigned address = 0x3d;

    explicit NokiaN8x0Tcm825x(bool inverted) : inverted(inverted) { reset(); }

    void setPowered(bool value) {
        if (powered && !value) reset();
        powered = value;
    }
    bool present() const { return powered; }
    void startWrite() { selecting = true; }
    void send(uint8_t value) {
        if (selecting) {
            index = value;
            selecting = false;
        } else {
            registers[index++] = value;
        }
    }
    uint8_t receive() { return registers[index++]; }

    CameraSensorOutput output(unsigned xclkDivisor) const {
        constexpr unsigned referenceHz = 24570000, cameraClockHz = 96000000;
        const unsigned xclk = xclkDivisor == 31 ? cameraClockHz : cameraClockHz / xclkDivisor;
        const unsigned fps = (registers[2] & 0x80) ? 15 : 30;
        const auto period = uint32_t(uint64_t(referenceHz) * 1000000000 / (uint64_t(xclk) * fps));
        const auto format = (registers[3] & 2) ? CameraBusFormat::rgb565 : CameraBusFormat::yuv422;
        switch (registers[3] & 0x3c) {
            case 0x20: return {format, 2, 128, 96, period};
            case 0x0c: return {format, 2, 160, 120, period};
            case 0x18: return {format, 2, 176, 144, period};
            case 0x04: return {format, 2, 320, 240, period};
            case 0x14: return {format, 2, 352, 288, period};
            default: return {format, 2, 640, 480, period};
        }
    }
    bool horizontalFlip() const { return bool(registers[4] & 0x40) != inverted; }
    bool verticalFlip() const { return bool(registers[4] & 0x80) != inverted; }

private:
    friend struct Omap2420SnapshotCodec;
    void reset() {
        registers = {};
        registers[1] = 0x30;
        registers[4] = inverted ? 0xcf : 0x0f;
        index = 0;
        selecting = false;
    }
    const bool inverted;
    bool powered = false, selecting = false;
    std::array<uint8_t, 256> registers{};
    uint8_t index = 0;
};

class Omap2420Camera {
public:
    static constexpr uint32_t base = 0x48052000, window = 0x1000;
    using WriteMemory = bool (*)(void*, uint32_t, size_t, uint8_t*);

    Omap2420Camera(NokiaN8x0Tcm825x& sensor, unsigned cpuHz)
        : sensor(sensor), cpuHz(cpuHz) {}
    ~Omap2420Camera() { setSource(nullptr); }
    Omap2420Camera(const Omap2420Camera&) = delete;
    Omap2420Camera& operator=(const Omap2420Camera&) = delete;

    void setSource(const CameraSource* newSource) {
        if (source.disarm) source.disarm(source.context);
        source = newSource ? *newSource : CameraSource{};
        if (source.fence && fenced) source.fence(source.context, true);
    }
    void fence(bool value) {
        if (value == fenced) return;
        fenced = value;
        if (source.fence) source.fence(source.context, value);
    }
    uint64_t deadline() const { return dmaAt; }
    bool irq() const { return irqStatus() != 0; }

    void setPowered(bool powered, uint64_t now) {
        if (sensor.present() == powered) return;
        sensor.setPowered(powered);
        if (!powered) abandonFrame();
        schedule(now);
    }

    bool access(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if (offset >= window || (offset & 3)) return false;
        switch (offset) {
            case 0x000:
            case 0x400:
            case 0x800:
            case 0xc00:
                if (!write) value = 0x10;
                break;
            case 0x014:
            case 0x414:
            case 0x828:
            case 0xc14:
                if (!write) value = 1;
                break;
            case 0x010:
                if (write && (value & 2)) reset();
                readWrite(config, write, value);
                if (write) config &= 1;
                break;
            case 0x018:
                if (!write) value = irqStatus();
                break;
            case 0x040: readWrite(gpo, write, value); break;
            case 0x410: readWrite(coreConfig, write, value); break;
            case 0x418:
                if (write) coreIrq &= ~value;
                else value = coreIrq;
                break;
            case 0x41c: readWrite(coreIrqEnable, write, value); break;
            case 0x440:
                if (write) {
                    coreControl = value & ~(1u << 18);
                    if ((value & (1u << 18)) || !(value & captureEnable)) abandonFrame();
                } else value = coreControl;
                break;
            case 0x444: readWrite(dmaControl, write, value); break;
            case 0x448: readWrite(xclk, write, value); break;
            case 0x82c: readWrite(dmaConfig, write, value); break;
            case 0x878: readWrite(dmaFifo, write, value); break;
            case 0xc10: readWrite(mmuConfig, write, value); break;
            default:
                if (!dmaAccess(offset, write, value)) return false;
                break;
        }
        if (write) schedule(now);
        return true;
    }

    void tick(uint64_t now, WriteMemory writeMemory, void* context) {
        if (now < dmaAt || dmaAt == inactive) return;
        const unsigned current = unsigned(active);
        auto& channel = channels[current];
        const uint32_t size = channel[5] & 0xffffff;
        const uint32_t address = channel[8];
        if (frameOffset == 0) makeFrame();
        const bool valid = channel[6] == 1 && (channel[4] & 3) == 0 && size && size <= frame.size() - frameOffset;
        const bool ok = valid && writeMemory(context, address, size, frame.data() + frameOffset);
        channel[14] = ok ? address + size : address;
        channel[15] = ok ? size : 0;
        channel[16] = ok ? 1 : 0;
        channel[0] &= ~dmaEnable;
        channel[3] |= ok ? blockComplete : transferError;
        for (unsigned level = 0; level < irqStatuses.size(); ++level) {
            if ((channel[3] & channel[2]) && (irqEnables[level] & (1u << current)))
                irqStatuses[level] |= 1u << current;
        }
        if (ok) {
            frameOffset += size;
            if (frameOffset == frame.size()) {
                frameOffset = 0;
                frameStart += frameClocks;
            }
            if (channel[1] & (1u << 15)) channels[channel[1] & 3][0] |= dmaEnable;
        } else {
            frameOffset = 0;
            frameStart = now;
        }
        active = -1;
        dmaAt = inactive;
        schedule(now);
    }

private:
    friend struct Omap2420SnapshotCodec;
    static constexpr uint64_t inactive = UINT64_MAX;
    static constexpr uint32_t captureEnable = 1u << 16, dmaSourceEnable = 1u << 8;
    static constexpr uint32_t dmaEnable = 1u << 7, blockComplete = 1u << 5, transferError = 1u << 8;

    static void readWrite(uint32_t& reg, bool write, uint32_t& value) {
        if (write) reg = value;
        else value = reg;
    }
    void reset() {
        config = gpo = coreConfig = coreControl = coreIrq = coreIrqEnable = dmaControl = xclk = 0;
        dmaConfig = dmaFifo = mmuConfig = 0;
        channels = {};
        irqStatuses = irqEnables = {};
        abandonFrame();
    }
    void abandonFrame() {
        active = -1;
        dmaAt = inactive;
        frameOffset = 0;
        frameStart = 0;
    }

    uint32_t irqStatus() const {
        uint32_t value = (coreIrq & coreIrqEnable) ? 1u << 4 : 0;
        for (unsigned level = 0; level < 3; ++level)
            if (irqStatuses[level] & irqEnables[level]) value |= 1u << level;
        return value;
    }

    bool dmaAccess(unsigned offset, bool write, uint32_t& value) {
        if (offset >= 0x808 && offset <= 0x814) {
            auto& status = irqStatuses[(offset - 0x808) / 4];
            if (write) status &= ~value;
            else value = status;
            return true;
        }
        if (offset >= 0x818 && offset <= 0x824) {
            readWrite(irqEnables[(offset - 0x818) / 4], write, value);
            return true;
        }
        if (offset < 0x880 || offset >= 0xa00) return false;
        const unsigned index = (offset - 0x880) / 0x60;
        const unsigned reg = ((offset - 0x880) % 0x60) / 4;
        auto& channel = channels[index];
        if (reg >= channel.size()) return false;
        if (reg == 3 && write) channel[3] &= ~value;
        else readWrite(channel[reg], write, value);
        return true;
    }

    void schedule(uint64_t now) {
        const unsigned divisor = xclk & 31;
        if (!sensor.present() || divisor < 2 || !(coreControl & captureEnable) || !(dmaControl & dmaSourceEnable)) {
            abandonFrame();
            return;
        }
        if (active >= 0 && (channels[active][0] & dmaEnable)) return;
        active = -1;
        dmaAt = inactive;
        for (unsigned i = 0; i < channels.size(); ++i) {
            if (!(channels[i][0] & dmaEnable)) continue;
            if (!frameOffset) {
                format = sensor.output(divisor);
                frameClocks = (uint64_t(format.frameNs) * cpuHz + 999999999) / 1000000000;
                if (frameStart < now) frameStart = now;
            }
            const auto total = unsigned(format.width) * format.height * 2;
            const auto endByte = std::min<unsigned>(frameOffset + (channels[i][5] & 0xffffff), total);
            dmaAt = std::max(now + 1, frameStart + (frameClocks * endByte + total - 1) / total);
            active = int(i);
            return;
        }
        frameOffset = 0;
        frameStart = 0;
    }

    void makeFrame() {
        const unsigned width = format.width, height = format.height;
        rgb.resize(width * height * 3);
        frame.resize(width * height * 2);
        if (fenced || !source.pull || !source.pull(source.context, width, height, frameNumber, rgb.data()))
            cameraTestPattern(width, height, frameNumber, rgb.data());
        ++frameNumber;
        const bool flipX = sensor.horizontalFlip(), flipY = sensor.verticalFlip();
        auto* out = frame.data();
        for (unsigned y = 0; y < height; ++y) {
            const auto* row = rgb.data() + (flipY ? height - 1 - y : y) * width * 3;
            const auto pixel = [&](unsigned x) { return row + (flipX ? width - 1 - x : x) * 3; };
            for (unsigned x = 0; x < width; x += 2) {
                const auto* first = pixel(x);
                const auto* second = pixel(x + 1);
                if (format.format == CameraBusFormat::rgb565) {
                    for (const auto* sample : {first, second}) {
                        const unsigned packed = ((sample[0] & 0xf8) << 8) |
                                                ((sample[1] & 0xfc) << 3) | (sample[2] >> 3);
                        *out++ = packed;
                        *out++ = packed >> 8;
                    }
                } else {
                    int y0, cb0, cr0, y1, cb1, cr1;
                    cameraRgbToYcc(first, y0, cb0, cr0);
                    cameraRgbToYcc(second, y1, cb1, cr1);
                    *out++ = (cb0 + cb1 + 1) / 2;
                    *out++ = y0;
                    *out++ = (cr0 + cr1 + 1) / 2;
                    *out++ = y1;
                }
            }
        }
    }

    NokiaN8x0Tcm825x& sensor;
    const unsigned cpuHz;
    CameraSource source;
    bool fenced = false;
    CameraSensorOutput format{};
    std::vector<uint8_t> rgb, frame;
    uint64_t dmaAt = inactive, frameStart = 0, frameClocks = 0, frameNumber = 0;
    unsigned frameOffset = 0;
    int active = -1;
    uint32_t config = 0, gpo = 0, coreConfig = 0, coreControl = 0, coreIrq = 0, coreIrqEnable = 0;
    uint32_t dmaControl = 0, xclk = 0, dmaConfig = 0, dmaFifo = 0, mmuConfig = 0;
    std::array<uint32_t, 4> irqStatuses{}, irqEnables{};
    std::array<std::array<uint32_t, 18>, 4> channels{};
};

#endif
