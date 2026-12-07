#ifndef FROND_IPAQ210_BOOT_H
#define FROND_IPAQ210_BOOT_H

#include <array>
#include <cstddef>
#include <cstdint>

#include "pxa_I2C.h"
#include "audio_input.h"
#include "BatteryPower.h"
#include "ipaq210_cf.h"

struct AudioQueue;

class SocPxa3xx;
struct NAND;

namespace ipaq210Boot {
constexpr uint32_t entry = 0x5c014000;
constexpr uint32_t ddrBase = 0x80000000;
constexpr uint32_t ddrBootAlias = 0xa0000000;
constexpr uint32_t ddrAlias = 0xbc000000;
constexpr uint32_t ddrSize = 128 * 1024 * 1024;

class QuickLogic {
public:
    bool Attach(ArmMem* memory, Pxa3xxRegisters& registers);
    CfSocket cf;
    // The OAL demultiplexes the chip's interrupt line (GPIO113, active low) through the enable register at
    // +8 and the status at +0xc. Status bit 28 is the CF card's IREQ (SYSINTR 0x28, IRQ 0xdb).
    template <typename T> void SaveLoadInterrupts(T& state) { state.Do32(interruptEnable); }
    void ResetInterrupts() { interruptEnable = 0; UpdateIrq(); }
    void UpdateIrq();
    void SetUsbPower(bool present) { usbVbus = present; }
    template <typename T> void SaveLoadUsb(T& state) { state.Do32(usbAhb).Do32(usbDeviceControl); }
    void ResetUsbIdleState() { usbAhb = 0; usbDeviceControl = 2; }
    template <typename T> void SaveLoad(T& state) {
        state.Do32(control).Do32(usbPower).Do32(usbControl).Do32(usbEndpointControl).Do32(peripheralClocks);
    }

private:
    static bool Access(void*, uint32_t, uint_fast8_t, bool, void*);

    uint32_t control = 0;
    uint32_t usbPower = 0;
    uint32_t usbControl = 0;
    uint32_t usbEndpointControl = 0;
    uint32_t peripheralClocks = 0;
    uint32_t usbAhb = 0;
    uint32_t usbDeviceControl = 2;
    uint32_t interruptEnable = 0;
    bool usbVbus = false;
    Pxa3xxRegisters* registers = nullptr;
};

bool MapBoard(ArmMem* memory, SocPxa3xx& soc, QuickLogic& quickLogic);
bool LoadBootImages(ArmMem* memory, NAND* nand);
bool Prepare(ArmMem* memory, SocPxa3xx& soc, QuickLogic& quickLogic, const uint8_t* nand, size_t bytes);

class Wm9713 {
public:
    void Attach(SocPxa3xx& soc);
    Wm9713();
    void SetPen(unsigned x, unsigned y, bool down);
    void SetHeadphones(bool in);
    void Advance(uint32_t timerTicks, uint32_t timerHz, AudioQueue* queue);
    AudioInputDemand InputDemand() const;
    void SetInput(const AudioInputSource* source);
    void FenceInput(bool fence);
    bool AudioTimingValid(uint32_t timerHz) const {
        return playPhase < timerHz && recordPhase < timerHz && outputPhase < timerHz;
    }
    void ClearAudioTiming() { playPhase = recordPhase = outputPhase = playSample = 0; }
    template <typename T> void SaveLoadAudio(T& state) {
        state.Do32(playPhase).Do32(recordPhase).Do32(outputPhase).Do32(playSample);
    }
    template <typename T> void SaveLoad(T& state) {
        for (auto& value : registers) state.Do16(value);
        state.Do16(x).Do16(y).Do16(sample).DoBool(down);
    }

private:
    static bool Read(void* context, uint32_t address, uint16_t* value);
    static bool Write(void* context, uint32_t address, uint16_t value);

    void ResetRegisters();
    unsigned PlaybackRate() const;
    unsigned RecordRate() const;
    uint32_t MixOutput(uint32_t sample) const;

    SocPxa3xx* soc = nullptr;
    AudioInputSource input{};
    bool inputFenced = false;
    bool headphones = false;
    uint32_t playPhase = 0, recordPhase = 0, outputPhase = 0, playSample = 0;
    std::array<uint16_t, 64> registers{};
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t sample = 0;
    bool down = false;
};

class BatteryGauge {
public:
    BatteryGauge();
    void SetPower(const BatteryPower& power, bool usb);
    void Attach(SocPxa3xx& soc);
    template <typename T> void SaveLoad(T& state) {
        uint8_t savedPhase = uint8_t(phase);
        state.DoBuffer(memory.data(), memory.size()).Do8(address).Do8(savedPhase);
        phase = savedPhase <= uint8_t(Phase::write) ? static_cast<Phase>(savedPhase) : Phase::rom;
    }
    template <typename T> void SaveLoadLevel(T& state) { state.Do32(configuredPercent); }
    void SetLegacyLevel() { configuredPercent = 100; }

private:
    enum class Phase : uint8_t { rom, function, readAddress, writeAddress, read, write };

    static uint8_t Transfer(void* context, bool reset, uint8_t value);

    void Store(unsigned address, uint16_t value);
    std::array<uint8_t, 256> memory{};
    uint32_t configuredPercent = 100;
    bool powerSet = false;
    uint8_t address = 0;
    Phase phase = Phase::rom;
};

class Da9034 {
public:
    Da9034();
    bool Attach(PxaI2c* bus);
    void SetInputs(bool ac, bool usb, bool key, bool reportEdges);
    template <typename T> void SaveLoad(T& state) {
        state.DoBuffer(registers.data(), registers.size()).Do8(address)
            .DoBool(expectSlave).DoBool(expectRegister).DoBool(selected);
    }

private:
    static uint_fast8_t Transfer(void* context, ActionI2C action, uint_fast8_t value);

    std::array<uint8_t, 256> registers{};
    uint8_t address = 0;
    bool expectSlave = true;
    bool expectRegister = false;
    bool selected = false;
};
}

#endif
