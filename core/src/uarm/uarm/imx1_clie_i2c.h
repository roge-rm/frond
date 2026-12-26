#ifndef FROND_IMX1_CLIE_I2C_H
#define FROND_IMX1_CLIE_I2C_H

#include <algorithm>
#include <iterator>

#include "imx1_i2c_eeprom.h"

// The I2C bus of a CLIÉ TJ: the EEPROM and, on the TJ35 and TJ37, a sound codec at 0x10 with registers 0 to 0x0d,
// and on the TJ27 and TJ37 the camera's sensor at 0x11.
// The codec's register use is that of an AK4534, whose reset values and unused bits these are.
class Imx1ClieI2c : public Imx1I2cEeprom {
   public:
    explicit Imx1ClieI2c(bool codecFitted, bool cameraFitted = false) : codecFitted(codecFitted), cameraFitted(cameraFitted) { resetCodec(); }
    bool hasCodec() const { return codecFitted; }
    uint8_t codecRegister(unsigned index) const { return index < codecRegisters ? codec[index] : 0; }
    bool hasCamera() const { return cameraFitted; }
    bool cameraPowered() const { return sensorOn; }
    void setCameraPower(bool on) {
        if (!on || !sensorOn) sensor = {};
        sensorOn = on && cameraFitted;
    }
    // What the sensor sends: a window of its 640x480 picture, with every pixel or every second one each way.
    // The rows and columns start at 2. ASSUMPTION "CLIÉ TJ camera sensor": worked out from what CamLib writes.
    struct CameraWindow { unsigned column, row, width, height, step; };
    CameraWindow cameraWindow() const {
        const auto word = [&](unsigned index) { return unsigned(sensor[index] << 8 | sensor[index + 1]); };
        const auto from = [](unsigned value) { return value > 2 ? value - 2 : 0; };
        CameraWindow w{std::min(from(word(10)), 638u), std::min(from(word(8)), 478u), word(14), word(12),
                       (sensor[1] & 3) == 3 ? 1u : 2u};
        w.width = std::min(w.width, 640 - w.column);
        w.height = std::min(w.height, 480 - w.row);
        return w;
    }
    uint8_t cameraRegister(unsigned index) const { return sensor[index & 0xff]; }
    // Register 5's top three bits pick the rate. Register 1 bit 7 clear and bit 5 set run its PLL.
    uint32_t codecRate() const override {
        static constexpr uint16_t rates[8] = {44100, 22050, 11025, 48000, 32000, 24000, 16000, 8000};
        return codecFitted && (codec[1] & 0xa0) == 0x20 ? rates[codec[5] >> 5] : 0;
    }
    // The codec's reset pin.
    void resetCodec() {
        static constexpr uint8_t values[codecRegisters] = {0, 0x80, 0, 3, 2, 0, 0x11, 1, 0, 0x40, 0x36, 0x10, 0, 0};
        std::copy(std::begin(values), std::end(values), codec.begin());
        phase = Phase::idle;
    }

    void signal(const Imx1I2cTransfer& transfer) override {
        Imx1I2cEeprom::signal(transfer);
        if (transfer.phase == Imx1I2cPhase::stop || transfer.phase == Imx1I2cPhase::start ||
            transfer.phase == Imx1I2cPhase::repeatedStart)
            phase = Phase::idle;
    }
    Imx1I2cReply transfer(const Imx1I2cTransfer& transfer) override {
        if (transfer.phase == Imx1I2cPhase::address && transfer.address == 0x10 && codecFitted) {
            Imx1I2cEeprom::transfer(transfer);  // leaves the EEPROM unselected
            phase = transfer.read ? Phase::reading : Phase::index;
            return {Imx1I2cResponse::ack, 0};
        }
        if (transfer.phase == Imx1I2cPhase::address && transfer.address == 0x11 && sensorOn) {
            Imx1I2cEeprom::transfer(transfer);
            phase = transfer.read ? Phase::sensorReading : Phase::sensorIndex;
            return {Imx1I2cResponse::ack, 0};
        }
        if (phase == Phase::idle || transfer.phase == Imx1I2cPhase::address) {
            phase = Phase::idle;
            return Imx1I2cEeprom::transfer(transfer);
        }
        if (transfer.phase == Imx1I2cPhase::transmit) {
            if (phase == Phase::index) {
                cursor = transfer.byte;
                phase = Phase::writing;
            } else if (phase == Phase::writing) {
                static constexpr uint8_t masks[codecRegisters] = {0xeb, 0xef, 0x6f, 0x8f, 0xff, 0xfb, 0xff,
                                                                  0x1f, 0x7f, 0x7f, 0x7f, 0x7f, 0xff, 0xff};
                if (cursor < codecRegisters) codec[cursor] = transfer.byte & masks[cursor];
                ++cursor;
            } else if (phase == Phase::sensorIndex) {
                cursor = transfer.byte;
                phase = Phase::sensorWriting;
            } else if (phase == Phase::sensorWriting) sensor[cursor++] = transfer.byte;
            else return {Imx1I2cResponse::nack, 0};
            return {Imx1I2cResponse::ack, 0};
        }
        if (transfer.phase == Imx1I2cPhase::receive && phase == Phase::reading)
            return {Imx1I2cResponse::ack, codecRegister(cursor++)};
        if (transfer.phase == Imx1I2cPhase::receive && phase == Phase::sensorReading)
            return {Imx1I2cResponse::ack, sensor[cursor++]};
        return {Imx1I2cResponse::nack, 0};
    }

    uint32_t stateIdentity() const override { return Imx1I2cEeprom::stateIdentity() + (codecFitted ? 0x45340000 : 0) + (cameraFitted ? 0x00ca0000 : 0); }
    void saveState(StateWriter& a) const override {
        Imx1I2cEeprom::saveState(a);
        auto copy = *this;
        if (codecFitted || cameraFitted) copy.codecFields(a);
    }
    bool loadState(StateReader& a, bool commit) override {
        if (!codecFitted && !cameraFitted) return Imx1I2cEeprom::loadState(a, commit);
        auto next = *this;
        next.fields(a);
        next.codecFields(a);
        if (!a.complete()) return false;
        if (commit) *this = next;
        return true;
    }

   private:
    static constexpr unsigned codecRegisters = 14;
    enum class Phase { idle, index, writing, reading, sensorIndex, sensorWriting, sensorReading };
    bool codecFitted, cameraFitted, sensorOn = false;
    std::array<uint8_t, 256> sensor{};
    std::array<uint8_t, codecRegisters> codec{};
    uint8_t cursor = 0;
    Phase phase = Phase::idle;
    template <class A> void codecFields(A& a) {
        a.DoBuffer(codec.data(), codec.size()).Do8(cursor).DoEnum(phase, 7);
        if (cameraFitted) a.DoBool(sensorOn).DoBuffer(sensor.data(), sensor.size());
    }
};

#endif
