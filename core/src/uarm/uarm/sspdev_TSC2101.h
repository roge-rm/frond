#ifndef FROND_SSPDEV_TSC2101_H
#define FROND_SSPDEV_TSC2101_H

#include <array>
#include <cstdint>
#include <functional>

#include "audio_input.h"
#include "i2s_resampler.h"
#include "pxa_GPIO.h"
#include "pxa_I2S.h"
#include "pxa_SSP.h"

struct AudioQueue;

// TI TSC2101: resistive touch controller, 12-bit ADC and I2S stereo codec with an SPI register port.
class Tsc2101 {
   public:
    // chipSelect, reset and penIrq are active low. headsetIrq rises when the jack changes.
    struct Pins { uint8_t chipSelect, reset, penIrq, headsetIrq; };

    bool Attach(PxaSsp* ssp, PxaI2s* i2s, PxaGpio* gpio, Pins pins);
    void Detach();
    void Reset();
    // Drives the interrupt lines again after a load.
    void RefreshPins();

    // ADC counts, 0 to 4095. The pen is up when either position is negative.
    void SetPen(int x, int y);
    void SetBattery(uint16_t count) { battery = count; }
    void SetAux1(uint16_t count) { aux1 = count; }
    void SetHeadset(bool in);
    void SetQueue(AudioQueue* queue);
    // The microphone. Its source isn't saved.
    void SetInputSource(const AudioInputSource* source);
    void FenceInput(bool fence);
    AudioInputDemand InputDemand() const;

    std::function<void()> CaptureInput();

    template <typename T> void Save(T& savestate);
    template <typename T> void Load(T& loader, bool preserveInput);

   private:
    enum Register : uint8_t {
        // Page 0, conversion results.
        dataX = 0, dataY = 1, dataBattery = 5, dataAux1 = 7,
        // Page 1, touch and ADC control.
        adcControl = 64, adcStatus, bufferMode, reference, resetControl, configuration,
        // Page 2, audio.
        audioControl1 = 128, headsetGain, dacGain, mixerGain, audioControl2, codecPower, audioControl3,
        audioControl4 = 128 + 0x1d, handsetGain, buzzerGain, audioControl5, audioControl6, audioControl7,
        gpioControl, agcControl, powerStatus, micAgc, cellAgc,
        registerCount,
    };

    static uint_fast16_t Transfer(void* context, uint_fast8_t bits, uint_fast16_t value);
    static uint32_t Frame(void* context, uint32_t frame, bool playing, bool msbJustified,
                          uint32_t numerator, uint32_t denominator);
    void Boundary();
    uint16_t Read(uint8_t address);
    void Write(uint8_t address, uint16_t value);
    void Convert(uint16_t control);
    uint16_t PowerStatus() const;
    bool Recording() const;
    uint32_t RecordFrame(uint32_t numerator, uint32_t denominator);

    template <typename T> void Serialize(T& helper) {
        // The jack comes first in its word, where states from before it was saved have a 0.
        helper.DoBuffer16(registers.data(), registers.size())
            .Do(typename T::Pack8() << page << address)
            .Do(typename T::BoolPack() << headset << selected << commandSeen << reading << headsetPending);
        resampler.Serialize(helper);
    }

    PxaSsp* ssp{};
    PxaI2s* i2s{};
    PxaGpio* gpio{};
    Pins pins{};
    AudioQueue* queue{};

    std::array<uint16_t, registerCount> registers{};
    uint8_t page{}, address{};
    bool selected{}, commandSeen{}, reading{}, headsetPending{};
    I2sResampler resampler{};

    // Host inputs. Only the jack is saved, to tell if it changed since.
    int penX{-1}, penY{-1};
    uint16_t battery{}, aux1{0xfff};
    bool headset{};
    AudioInputSource input{};
    unsigned inputFences{};
};

#endif
