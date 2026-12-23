#include "clie_nx_camera.h"

#include <algorithm>
#include <cstring>

#include "Tg50Trace.h"
#include "cputil.h"
#include "mmiodev_TG50uc.h"

ClieNxCamera::ClieNxCamera(PxaI2c* i2c, PxaDma* dma, TG50uc* uc, uint32_t base, GetEmuTime time,
                           Reschedule reschedule, Kind kind)
    : i2c(i2c), dma(dma), uc(uc), time(time), reschedule(reschedule), kind(kind) {
    if (kind != Kind::usb && !pxaI2cDeviceAdd(i2c, I2c, this)) ERR("cannot add the CLIE NX camera to I2C");
    PxaDmaPeripheral port{};
    port.validBytes = ValidBytes;
    port.ctx = this;
    port.externalBusAddress = base + 0x1d8;
    port.drain = true;
    pxaDmaSetPeripheral(dma, DMA_CMR_DREQ_1, &port);
}

ClieNxCamera::~ClieNxCamera() {
    DisarmSource();
    pxaDmaSetPeripheral(dma, DMA_CMR_DREQ_1, nullptr);
    if (kind != Kind::usb && !pxaI2cDeviceRemove(i2c, this)) ERR("cannot remove the CLIE NX camera from I2C");
}

// uc A9 switches the module's supply.
bool ClieNxCamera::Powered() const { return tg50ucGpioIsOutput(uc, 0, 9) && tg50ucGpioState(uc, 0, 9); }

uint_fast8_t ClieNxCamera::I2c(void* context, ActionI2C action, uint_fast8_t value) {
    auto& c = *static_cast<ClieNxCamera*>(context);
    switch (action) {
        case i2cStart:
        case i2cRestart:
        case i2cStop:
            if (c.addressed && !c.reading && !c.module.finish())
                TG50_TRACE("camera: unknown command\n");
            c.addressed = c.reading = c.replyIndex = 0;
            c.addressSeen = action == i2cStop;
            return 0;
        case i2cTx:
            if (!c.addressSeen) {
                c.addressSeen = 1;
                if ((value & 0xfe) != Module::writeAddress || !c.Powered()) return 0;
                c.addressed = 1;
                c.reading = value & 1;
                if (!c.reading) c.module.begin();
                return 1;
            }
            if (!c.addressed || c.reading) return 0;
            c.module.write(value);
            return 1;
        case i2cRx:
            return c.addressed && c.reading ? c.module.read(c.replyIndex++) : 0;
    }
    return 0;
}

void ClieNxCamera::SensorSize(uint32_t& w, uint32_t& h) const {
    if (kind == Kind::usb) {
        w = 320;
        h = 240;
        return;
    }
    if (kind == Kind::megapixel) {
        switch (module.value(14, 13)) {
            case 1: w = 640; h = 480; break;
            case 2: w = 320; h = 240; break;
            default: w = 1280; h = 960; break;
        }
        return;
    }
    switch (module.value(1, 4) & 0x3c) {
        case 0x04: w = 320; h = 240; break;
        case 0x08: w = 160; h = 120; break;
        case 0x20: w = 352; h = 288; break;
        case 0x24: w = 176; h = 144; break;
        default: w = 640; h = 480; break;
    }
}

void ClieNxCamera::Picture(uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
    out.resize(size_t(w) * h * 3);
    if (fences || !source.pull || !source.pull(source.context, w, h, frameNumber, out.data()))
        cameraTestPattern(w, h, frameNumber, out.data());
}

// Fills the frame's pixels, YUV 4:2:2 in UYVY order.
void ClieNxCamera::Render() {
    Picture(width, height, rgb);
    // Turned away from the user, the NX80V's sensor sends the bottom line first.
    if (kind == Kind::megapixel && (module.value(2, 7) & 0x40)) {
        const size_t line = size_t(width) * 3;
        for (size_t y = 0; y < height / 2; ++y)
            std::swap_ranges(&rgb[y * line], &rgb[y * line] + line, &rgb[(height - 1 - y) * line]);
    }
    if (mirrored && mirrored()) {
        for (size_t y = 0; y < height; ++y)
            for (size_t a = y * width, b = a + width - 1; a < b; ++a, --b)
                std::swap_ranges(&rgb[a * 3], &rgb[a * 3] + 3, &rgb[b * 3]);
    }
    pixels.resize(size_t(width) * height * 2);
    for (size_t i = 0; i < size_t(width) * height; i += 2) {
        int y0, cb0, cr0, y1, cb1, cr1;
        cameraRgbToYcc(&rgb[i * 3], y0, cb0, cr0);
        cameraRgbToYcc(&rgb[i * 3 + 3], y1, cb1, cr1);
        uint8_t* out = &pixels[i * 2];
        out[0] = uint8_t((cb0 + cb1 + 1) / 2);
        out[1] = uint8_t(y0);
        out[2] = uint8_t((cr0 + cr1 + 1) / 2);
        out[3] = uint8_t(y1);
    }
}

// Leaves the rest of the frame; capture goes on at the next frame start.
void ClieNxCamera::Drop() {
    head = count = 0;
    if (!frameActive) return;
    frameActive = 0;
    ++frameNumber;
}

void ClieNxCamera::Deliver(uint64_t now) {
    if (pixels.size() != size_t(width) * height * 2) Render();
    const uint32_t total = uint32_t(pixels.size());
    const uint64_t elapsed = std::min(now - frameStart, activeNs);
    const uint32_t due = uint32_t(uint64_t(total) * elapsed / activeNs) & ~1u;
    // The sensor waits for room in the FIFO and only overruns when the next frame is due.
    const uint32_t take = std::min<uint32_t>(due - std::min(due, pushed), uint32_t(fifo.size()) - count);
    for (uint32_t i = 0; i < take; ++i) fifo[(head + count + i) % fifo.size()] = pixels[pushed + i];
    count += take;
    pushed += take;
    if (pushed == total) {
        frameActive = 0;
        ++frameNumber;
    } else if (now >= nextFrame) {
        Drop();
        status |= overrun;
    }
}

void ClieNxCamera::Periodic() {
    if (!(control & captureOn)) return;
    const uint64_t now = Now();
    if (!Powered() || (sending && !sending())) {
        Drop();
        nextFrame = now + frameNs / 8;
    } else {
        if (!frameActive && now >= nextFrame) {
            if (count) {
                // The last frame's end was never read.
                head = count = 0;
                status |= overrun;
            }
            SensorSize(width, height);
            frameStart = now;
            nextFrame = now + frameNs;
            pushed = 0;
            frameActive = 1;
            status |= frameEvent;
            Render();
        }
        if (frameActive) Deliver(now);
    }
    Update();
}

void ClieNxCamera::Update() {
    // Asks for a burst of 32 bytes, or for the last bytes of a frame.
    const bool request = (interfaceControl & dmaOn) && count && (count >= 32 || !frameActive);
    pxaDmaExternalReq(dma, DMA_CMR_DREQ_1, request);
}

uint_fast8_t ClieNxCamera::ValidBytes(void* context) {
    return uint_fast8_t(std::min<uint32_t>(static_cast<ClieNxCamera*>(context)->count, 0xfc));
}

bool ClieNxCamera::Access(uint32_t offset, unsigned size, bool write, void* buffer) {
    if (offset >= 0x1d8) {
        if (write) return true;
        uint32_t value = 0;
        for (unsigned i = 0; i < size && count; ++i) {
            value |= uint32_t(fifo[head]) << (8 * i);
            head = (head + 1) % fifo.size();
            --count;
        }
        std::memcpy(buffer, &value, size);
        Update();
        return true;
    }
    if (size != 2) return false;
    uint16_t value = 0;
    if (write) std::memcpy(&value, buffer, 2);
    switch (offset) {
        case 0x58:
            if (write) interfaceControl = value;
            else value = interfaceControl;
            break;
        case 0x190:
            if (write) mode = value;
            else value = mode;
            break;
        case 0x1c0:
            if (write) status &= ~(value & 0xf);
            else value = status | (count ? 0 : frameComplete);
            break;
        case 0x1c8:
            if (!write) {
                value = control;
                break;
            }
            if (value & blockReset) {
                Drop();
                status = control = 0;
                break;
            }
            if (value & flushFifo) Drop();
            if ((value & captureOn) && !(control & captureOn)) {
                nextFrame = Now() + frameNs / 8;
                reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
            } else if (!(value & captureOn) && frameActive) {
                Drop();
            }
            control = value & ~(flushFifo | blockReset);
            break;
        case 0x1d0:
            if (write) format = value;
            else value = format;
            break;
        default:
            return false;
    }
    TG50_TRACE("camera: %c %03x %04x\n", write ? 'W' : 'R', unsigned(offset), value);
    if (!write) std::memcpy(buffer, &value, 2);
    Update();
    return true;
}

void ClieNxCamera::Reset() {
    interfaceControl = mode = status = control = format = 0;
    head = count = frameActive = width = height = pushed = 0;
    nextFrame = frameStart = frameNumber = 0;
    addressed = reading = addressSeen = replyIndex = 0;
    module = {};
    Update();
}

void ClieNxCamera::SleepReset() {
    Drop();
    Update();
}

bool ClieNxCamera::Valid() const {
    const bool sized = (width == 1280 && height == 960) || (width == 640 && height == 480) || (width == 320 && height == 240) ||
                       (width == 160 && height == 120) || (width == 352 && height == 288) ||
                       (width == 176 && height == 144);
    return module.valid() && head < fifo.size() && count <= fifo.size() &&
           (!frameActive || (sized && pushed <= width * height * 2));
}

void ClieNxCamera::Resume() {
    pixels.clear();
    if (TaskRequired()) reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
    Update();
}

void ClieNxCamera::SetSource(const CameraSource* next) {
    DisarmSource();
    if (next) source = *next;
    if (fences && source.fence) source.fence(source.context, true);
}

void ClieNxCamera::FenceSource(bool fence) {
    const bool before = fences != 0;
    if (fence) ++fences;
    else if (fences) --fences;
    if (before != (fences != 0) && source.fence) source.fence(source.context, fences != 0);
}

void ClieNxCamera::DisarmSource() {
    if (source.disarm) source.disarm(source.context);
    source = {};
}
