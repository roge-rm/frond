#ifndef FROND_I2CDEV_TPS65010_H
#define FROND_I2CDEV_TPS65010_H

#include <array>
#include <cstdint>
#include <functional>

#include "cputil.h"
#include "pxa_GPIO.h"
#include "pxa_I2C.h"
#include "savestate/savestateAll.h"

// TI TPS65010 charger and regulator chip on I2C address 0x48. Its active-low interrupt drives irqPin.
class Tps65010 {
   public:
    // GPIO1 to GPIO4 are bits 0 to 3 of the pin register.
    static constexpr uint8_t gpio1 = 1, gpio3 = 4, gpio4 = 8;

    bool Attach(PxaI2c* newBus, PxaGpio* gpioPins, uint8_t interruptPin) {
        bus = newBus;
        gpio = gpioPins;
        irqPin = interruptPin;
        Reset();
        return pxaI2cDeviceAdd(bus, [](void* context, ActionI2C action, uint_fast8_t value) -> uint_fast8_t {
            return static_cast<Tps65010*>(context)->Transfer(action, value);
        }, this);
    }

    void Detach() {
        if (bus) pxaI2cDeviceRemove(bus, this);
        bus = nullptr;
    }

    void Reset() {
        registers = {};
        registers[chargerMask] = registers[regulatorMask] = 0xff;
        registers[chargerConfig] = 0x1b;
        registers[mainConverter] = 0x72;
        registers[coreConverter] = 0x79;
        registers[regulators] = 0x88;
        pointer = 0;
        phase = idle;
        RefreshPins();
    }

    void RefreshPins() {
        const bool pending = (registers[chargerEvents] & ~registers[chargerMask]) ||
                             (registers[regulatorEvents] & ~registers[regulatorMask]);
        if (gpio) pxaGpioSetState(gpio, irqPin, !pending);
    }

    void SetPowerKey(bool down) {
        if (down && !powerKey) registers[regulatorEvents] |= powerKeyPressed;
        powerKey = down;
        RefreshPins();
    }

    void SetExternalPower(bool on) {
        if (on == externalPower) return;
        externalPower = on;
        registers[chargerEvents] |= acPresent;
        RefreshPins();
    }

    bool PinDrivenLow(uint8_t pin) const {
        return (registers[pins] & (pin << 4)) && !(registers[pins] & pin);
    }

    // Bit 7 of each LED register: both set is on. The blink timer isn't modelled, as Palm's DAL blinks it itself.
    bool LedOn() const { return registers[led1On] & registers[led1Period] & 0x80; }
    bool Vibrating() const { return registers[coreConverter] & 2; }

    // Called after each write to the pins.
    void SetPinObserver(std::function<void()> observer) { pinsChanged = std::move(observer); }

    template <typename T> void Save(T& savestate) {
        auto chunk = savestate.GetChunk(ChunkType::tps65010, 0);
        if (!chunk) ERR("cannot allocate TPS65010 state");
        SaveChunkHelper helper(*chunk);
        Serialize(helper);
    }

    template <typename T> void Load(T& loader, bool preserveInput) {
        auto chunk = loader.GetChunkOrFail(ChunkType::tps65010, 0, "TPS65010");
        if (!chunk) return;
        LoadChunkHelper helper(*chunk);
        Serialize(helper);
        if (chunk->HasError() || phase > data) {
            loader.NotifyError();
            return;
        }
        if (!preserveInput) powerKey = false;
        RefreshPins();
    }

   private:
    enum Register : uint8_t {
        chargerStatus = 1, regulatorStatus, chargerMask, regulatorMask, chargerEvents, regulatorEvents,
        chargerConfig, led1On, led1Period, led2On, led2Period, mainConverter, coreConverter, regulators,
        pinMask, pins, registerCount,
    };
    enum Phase : uint8_t { idle, address, pointerByte, data };
    static constexpr uint8_t i2cAddress = 0x48;
    static constexpr uint8_t acPresent = 0x40, powerKeyPressed = 0x80;

    uint8_t Transfer(ActionI2C action, uint8_t value) {
        switch (action) {
            case i2cStart:
            case i2cRestart: phase = address; return 0;
            case i2cStop: phase = idle; return 0;
            case i2cTx: return WriteByte(value);
            case i2cRx: return phase == data ? Read(Next()) : 0;
        }
        return 0;
    }

    uint8_t Next() { return pointer < registerCount ? pointer++ : pointer; }

    bool WriteByte(uint8_t value) {
        switch (phase) {
            case address:
                phase = (value >> 1) != i2cAddress ? idle : value & 1 ? data : pointerByte;
                return phase != idle;
            case pointerByte:
                pointer = value;
                phase = data;
                return true;
            case data: Write(Next(), value); return true;
            default: return false;
        }
    }

    // Reading a status register or its acknowledge register clears the events behind it.
    uint8_t Read(uint8_t index) {
        uint8_t value = 0;
        switch (index) {
            case chargerStatus: value = externalPower ? acPresent : 0; break;
            case regulatorStatus:
            case regulatorEvents: value = registers[regulatorEvents]; break;
            case pins: return (registers[pins] & ~gpio1) | (powerKey ? gpio1 : 0);
            default: return index < registerCount ? registers[index] : 0;
        }
        registers[index == chargerStatus ? chargerEvents : regulatorEvents] = 0;
        RefreshPins();
        return value;
    }

    void Write(uint8_t index, uint8_t value) {
        if (index < chargerMask || index == chargerEvents || index == regulatorEvents || index >= registerCount) return;
        registers[index] = value;
        RefreshPins();
        if (index == pins && pinsChanged) pinsChanged();
    }

    template <typename H> void Serialize(H& helper) {
        helper.DoBuffer(registers.data(), registers.size());
        helper.Do(typename H::Pack8() << pointer << phase);
    }

    PxaI2c* bus{};
    PxaGpio* gpio{};
    uint8_t irqPin{};
    std::array<uint8_t, registerCount> registers{};
    uint8_t pointer{}, phase{idle};

    std::function<void()> pinsChanged;

    // Host inputs, not saved.
    bool powerKey{}, externalPower{};
};

#endif
