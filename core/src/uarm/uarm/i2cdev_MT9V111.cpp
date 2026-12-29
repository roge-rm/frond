#include "i2cdev_MT9V111.h"

#include <algorithm>
#include <array>

#include "cputil.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint8_t address = 0x48;
constexpr uint8_t regBank = 0x01;
constexpr uint8_t regReset = 0x0d;
constexpr uint16_t chipVersion = 0x823a;
}

struct Mt9v111 {
    PxaI2c *i2c;
    PxaGpio *gpio;
    uint8_t resetPin, standbyPin;
    MicronSensor model;
    bool Megapixel() const { return model != MicronSensor::mt9v111; }
    std::array<uint16_t, 256> camera{};
    std::array<uint16_t, 256> ifp{}, core{};
    uint16_t bank = 1;
    uint8_t reg = 0, high = 0;
    bool addressed = false, ours = false, read = false, gotReg = false, lowByte = false;

    void Defaults() {
        ifp.fill(0);
        core.fill(0);
        if (Megapixel()) {
            // MT9M111 maps the sensor, colour processor and camera controls to pages 0, 1 and 2.
            bank = 0;
            camera.fill(0);
            core[0] = core[0xff] = uint16_t(model);
            core[3] = 1024;
            core[4] = 1280;
            const bool later = model == MicronSensor::mt9m112;
            core[5] = later ? 280 : 202;
            core[6] = later ? 13 : 42;
            core[7] = later ? 192 : 190;
            core[8] = later ? 9 : 42;
            core[regReset] = 8;
            ifp[0x3a] = ifp[0x9b] = 0x200;
            return;
        }
        ifp[0x06] = 0x700e;
        ifp[0x08] = 0xc800;
        ifp[0x35] = 0xf010;
        core[0x02] = 0x0012;
        core[0x03] = 0x01e7;
        core[0x04] = 0x0287;
        core[0x05] = 0x0026;
        core[0x06] = 0x0004;
        core[0x07] = 0x3012;
        core[0x08] = 0x0006;
        core[0x09] = 0x00f8;
        core[0x20] = 0x1000;
        core[0x36] = core[0xff] = chipVersion;
    }

    bool Available() const {
        return pxaGpioGetState(gpio, resetPin) == PxaGpioStateHigh &&
               pxaGpioGetState(gpio, standbyPin) != PxaGpioStateHigh;
    }

    uint16_t Read() const {
        if (Megapixel()) {
            if (reg == 0xf0) return bank;
            return (bank == 0 ? core : bank == 1 ? ifp : camera)[reg];
        }
        if (reg == regBank) return bank;
        return (bank == 4 ? core : ifp)[reg];
    }

    void Write(uint16_t value) {
        if (Megapixel()) {
            if (reg == 0xf0) {
                if (value <= 2) bank = value;
            } else if (bank == 0 && reg == regReset) {
                if (value & 1) Defaults();
                core[regReset] = value & ~2u;  // Restart clears itself.
            } else if (bank != 0 || (reg != 0 && reg != 0xff)) {
                (bank == 0 ? core : bank == 1 ? ifp : camera)[reg] = value;
            }
            return;
        }
        if (reg == regBank) {
            if (value == 1 || value == 4) bank = value;
        } else if (bank == 4 && reg == regReset) {
            if (value & 1) Defaults();
            core[regReset] = value & 1;
        } else if (bank == 4 && (reg == 0x36 || reg == 0xff)) {
            return;
        } else {
            (bank == 4 ? core : ifp)[reg] = value;
        }
    }

    uint_fast8_t Bus(ActionI2C event, uint8_t value) {
        switch (event) {
            case i2cStart:
            case i2cRestart:
            case i2cStop:
                addressed = ours = gotReg = lowByte = false;
                return 0;
            case i2cTx:
                if (!addressed) {
                    addressed = true;
                    ours = (value >> 1) == address && Available();
                    read = (value & 1) != 0;
                    return ours;
                }
                if (!ours || read) return 0;
                if (!gotReg) {
                    reg = value;
                    gotReg = true;
                } else if (!lowByte) {
                    high = value;
                    lowByte = true;
                } else {
                    Write((uint16_t(high) << 8) | value);
                    ++reg;
                    lowByte = false;
                }
                return 1;
            case i2cRx:
                if (!ours || !read) return 0;
                if (lowByte) {
                    const uint8_t result = uint8_t(Read());
                    ++reg;
                    lowByte = false;
                    return result;
                }
                lowByte = true;
                return uint8_t(Read() >> 8);
        }
        return 0;
    }
};

Mt9v111 *mt9v111Init(PxaI2c *i2c, PxaGpio *gpio, uint8_t reset, uint8_t standby, MicronSensor model) {
    auto *sensor = new Mt9v111{i2c, gpio, reset, standby, model};
    sensor->Defaults();
    if (!pxaI2cDeviceAdd(i2c, [](void *ctx, ActionI2C event, uint_fast8_t value) {
            return static_cast<Mt9v111 *>(ctx)->Bus(event, uint8_t(value));
        }, sensor))
        ERR("cannot attach MT9V111");
    pxaGpioSetNotif(gpio, reset, [](void *ctx, uint32_t, bool, bool high) {
        if (high) return;
        auto *sensor = static_cast<Mt9v111 *>(ctx);
        sensor->Defaults();
        sensor->bank = sensor->Megapixel() ? 0 : 1;
        sensor->addressed = sensor->ours = sensor->read = sensor->gotReg = sensor->lowByte = false;
        sensor->reg = sensor->high = 0;
    }, sensor);
    return sensor;
}

void mt9v111Destroy(Mt9v111 *sensor) {
    pxaGpioSetNotif(sensor->gpio, sensor->resetPin, nullptr, nullptr);
    pxaI2cDeviceRemove(sensor->i2c, sensor);
    delete sensor;
}

bool mt9v111Running(const Mt9v111 *sensor) {
    if (sensor->Megapixel()) return sensor->Available() && (sensor->core[regReset] & 0x3d) == 8;
    return sensor->Available() && !(sensor->core[regReset] & 1);
}

CameraSensorOutput mt9v111Output(const Mt9v111 *sensor, uint32_t mclkHz) {
    const auto &ifp = sensor->ifp;
    const auto &core = sensor->core;
    if (sensor->Megapixel()) {
        const uint16_t ctrl = ifp[(core[0xc8] & 0x200) ? 0x9b : 0x3a];
        auto format = CameraBusFormat::yuv422;
        if (ctrl & 0x400) format = CameraBusFormat::rawBayer;
        else if (ctrl & 0x100) format = (ctrl & 0xc0) == 0x40 ? CameraBusFormat::rgb555 : CameraBusFormat::rgb565;
        // Context A normally previews at half resolution. QCI sets the actual capture window.
        const bool full = core[0xc8] & 8;
        const uint16_t w = (core[4] & 0x7ff) >> !full;
        const uint16_t h = (core[3] & 0x7ff) >> !full;
        const uint32_t clocks = 2u * (w + (core[full ? 5 : 7] & 0xfff)) * (h + (core[full ? 6 : 8] & 0x7fff));
        const uint64_t ns = mclkHz ? uint64_t(clocks) * 1000000000 / mclkHz : 1000000000;
        return {format, uint8_t((ctrl & 3) ^ 2), w, h,
                uint32_t(std::clamp<uint64_t>(ns, 1000000000 / 30, 1000000000))};
    }
    const uint16_t width = (core[0x04] & 0x3ff) + 1;
    const uint16_t height = (core[0x03] & 0x1ff) + 1;
    const uint32_t clocksPerLine = 2u * (width + 113 + (core[0x05] & 0x3ff));
    const uint32_t lines = std::max<uint32_t>(height + 1 + (core[0x06] & 0xfff), core[0x09] & 0xfff);
    const uint64_t ns = mclkHz ? uint64_t(clocksPerLine) * lines * 1000000000 / mclkHz : 1000000000;
    const uint32_t period = uint32_t(std::clamp<uint64_t>(ns, 1000000000 / 60, 1000000000));
    const uint16_t ctrl = ifp[0x08], order = ifp[0x3a];
    auto format = CameraBusFormat::yuv422;
    if (ctrl & 0x80) format = CameraBusFormat::rawBayer;
    else if (ctrl & 0x1000) format = (order & 0xc0) == 0x40 ? CameraBusFormat::rgb555 : CameraBusFormat::rgb565;
    // This sensor's unswapped YCbCr stream starts with chroma (UYVY).
    return {format, uint8_t((order & 3) ^ 2), width, height, period};
}

template <typename H> static void mt9v111State(Mt9v111 &sensor, H &h) {
    h.Do(typename H::BoolPack() << sensor.addressed << sensor.ours << sensor.read << sensor.gotReg
                                << sensor.lowByte)
        .Do16(sensor.bank)
        .Do8(sensor.reg)
        .Do8(sensor.high);
    for (auto &value : sensor.ifp) h.Do16(value);
    for (auto &value : sensor.core) h.Do16(value);
    if (sensor.Megapixel())
        for (auto &value : sensor.camera) h.Do16(value);
}

template <typename T> void mt9v111Save(Mt9v111 *sensor, T &savestate) {
    auto *chunk = savestate.GetChunk(ChunkType::mt9v111, sensor->Megapixel() ? 1 : 0);
    if (!chunk) ERR("cannot allocate MT9V111 state");
    SaveChunkHelper h(*chunk);
    mt9v111State(*sensor, h);
}

template <typename T> bool mt9v111Load(Mt9v111 *sensor, T &loader) {
    Mt9v111 next{sensor->i2c, sensor->gpio, sensor->resetPin, sensor->standbyPin, sensor->model};
    next.Defaults();
    if (loader.HasChunk(ChunkType::mt9v111)) {
        uint32_t version;
        auto *chunk = loader.GetChunkOrFail(ChunkType::mt9v111, sensor->Megapixel() ? 1 : 0, "Micron camera", version);
        if (!chunk) return false;
        LoadChunkHelper h(*chunk);
        if (!version) next.model = MicronSensor::mt9v111;
        mt9v111State(next, h);
        const bool valid = next.Megapixel()
            ? next.bank <= 2 && next.core[0] == uint16_t(next.model) && next.core[0xff] == uint16_t(next.model)
            : (next.bank == 1 || next.bank == 4) && next.core[0x36] == chipVersion && next.core[0xff] == chipVersion;
        if (chunk->HasError() || !valid) {
            loader.NotifyError();
            return false;
        }
    }
    // Early Treo sessions saved the VGA sensor even on the megapixel boards.
    if (next.Megapixel() != sensor->Megapixel()) {
        next = Mt9v111{sensor->i2c, sensor->gpio, sensor->resetPin, sensor->standbyPin, sensor->model};
        next.Defaults();
    }
    *sensor = next;
    return true;
}

template void mt9v111Save<Savestate<ChunkType>>(Mt9v111 *, Savestate<ChunkType> &);
template void mt9v111Save<SavestateProbe<ChunkType>>(Mt9v111 *, SavestateProbe<ChunkType> &);
template bool mt9v111Load<SavestateLoader<ChunkType>>(Mt9v111 *, SavestateLoader<ChunkType> &);
