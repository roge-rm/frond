#ifndef FROND_TUNGSTEN_T3_BOARD_H
#define FROND_TUNGSTEN_T3_BOARD_H

#include <functional>

#include "AttentionState.h"
#include "BatteryPower.h"
#include "i2cdev_TPS65010.h"
#include "keys.h"
#include "sspdev_TSC2101.h"
#include "w86l488.h"

struct SocPeriphs;

// Palm Tungsten T3: the parts around its PXA263. GPIO3 holds the slider, high when it's open.
class TungstenT3Board {
   public:
    static constexpr unsigned backlightPin = 80;

    void Attach(SocPeriphs& sp, Keypad* keypad);
    void Detach();

    void Touch(int x, int y);
    void Key(uint32_t key, bool down);
    void SetBattery(const BatteryPower& battery);
    void SetHeadphones(bool in) { codec.SetHeadset(in); }
    void SetAudioQueue(AudioQueue* queue) { codec.SetQueue(queue); }
    // The ID the DAL's accessory table gives the USB cradle, and an open connector.
    void SetCradle(bool attached) { codec.SetAux1(attached ? 0x1a1 : 0xfff); }
    void SetInputSource(const AudioInputSource* source) { codec.SetInputSource(source); }
    void FenceInput(bool fence) { codec.FenceInput(fence); }
    AudioInputDemand InputDemand() const { return codec.InputDemand(); }
    // The power chip's fourth pin turns the Bluetooth radio on while it is low.
    bool BluetoothOn() const { return power.PinDrivenLow(Tps65010::gpio4); }
    AttentionState Attention() const {
        return {power.LedOn() ? AttentionState::green : uint8_t{0}, power.Vibrating()};
    }
    void SetPowerObserver(std::function<void()> observer) { power.SetPinObserver(std::move(observer)); }
    void SetSdCard(VSD* card, bool writeProtected);
    bool SliderOpen() const { return pxaGpioInputLevel(gpio, sliderPin); }
    void SetSliderOpen(bool open) { pxaGpioSetState(gpio, sliderPin, open); }

    std::function<void()> CaptureInput() { return codec.CaptureInput(); }
    template <typename T> void Save(T& savestate) {
        codec.Save(savestate);
        power.Save(savestate);
        sd.Save(savestate);
    }
    template <typename T> void Load(T& loader, bool preserveInput) {
        codec.Load(loader, preserveInput);
        power.Load(loader, preserveInput);
        sd.Load(loader);
    }

   private:
    static constexpr unsigned sliderPin = 3, cardDetectPin = 2;

    PxaGpio* gpio{};
    Tsc2101 codec;
    Tps65010 power;
    W86l488 sd;
};

#endif
