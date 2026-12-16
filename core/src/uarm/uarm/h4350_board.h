#pragma once

#include <array>
#include <cstdint>
#include <deque>

#include "AttentionState.h"
#include "BatteryPower.h"
#include "audio_input.h"
#include "h4350_doc.h"
#include "h4350_sd.h"
#include "h4350_wifi.h"
#include "keys.h"
#include "savestate/ChunkTypeUarm.h"
#include "uda1380.h"

template <typename T> class SavestateLoader;

struct Ad7873;
struct ArmMem;
struct AudioQueue;
struct PxaGpio;
class TiH4Bluetooth;
struct PxaI2c;
struct PxaI2s;
struct PxaSsp;
class SoC;

class H4350Board {
   public:
    static constexpr uint32_t asicBase = 0x0c000000;
    static constexpr uint32_t latchBase = 0x14000000;

    H4350Board(NAND* nand, unsigned kernelPage) : flash(nand), kernelFirstPage(kernelPage) {}
    ~H4350Board();
    bool Attach(ArmMem* mem, PxaGpio* gpio, PxaSsp* ssp, SoC& soc, Reschedule);
    bool AttachAudio(PxaI2c*, PxaI2s*);
    void SetAudioQueue(AudioQueue* queue);
    void SetHeadphones(bool in);
    void SetMicrophoneSource(const AudioInputSource*);
    void FenceMicrophone(bool);
    void DisarmMicrophone();
    AudioInputDemand MicrophoneDemand() const;
    bool LegacyAudioState() const { return legacyAudioState; }
    void SetSdCard(VSD* card, bool signalChange);
    void SetSdWriteProtected(bool locked);
    bool SdRemovalHandled() const { return !sd.Present() && !sd.Powered(); }
    void AttachBluetooth(TiH4Bluetooth& radio);
    void RefreshBluetoothPower();
    PcmciaAcxWifi& Wifi() { return wifi; }
    void Reset();
    void ResetDiskOnChip() { flash.Reset(); }
    void Key(KeyId key, bool down);
    void Touch(int x, int y);
    void ReleaseInput();
    void SetAsicGpioInput(unsigned bank, unsigned pin, bool high);
    void SetBattery(const BatteryPower& value);
    void SetBatteryDoorOpen(bool open);
    bool BatteryDoorOpen() const;
    bool BacklightEnabled() const;
    AttentionState Attention(uint64_t now) const;
    unsigned KernelFirstPage() const { return kernelFirstPage; }
    template <typename T> void Save(T& savestate);
    void Load(SavestateLoader<ChunkType>& loader);

   private:
    struct Bank {
        std::array<uint16_t, 12> registers{};
        uint16_t inputs{}, connected{}, edges{};

        uint16_t Pending() const;
    };

    static bool AccessAsic(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool AccessSd(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool AccessLatch(void*, uint32_t, uint_fast8_t, bool, void*);
    uint16_t ReadAsic(unsigned offset) const;
    void WriteAsic(unsigned offset, uint16_t value, uint16_t mask);
    uint16_t InterruptStatus() const;
    void RefreshIrq();
    void RefreshSdPins();
    void RefreshBatteryAdc();
    bool LedLit(unsigned index, uint64_t now) const;
    bool AsicOutputHigh(unsigned bank, unsigned pin) const;
    void AudioBoundary();
    uint32_t AudioFrame(uint32_t, bool playing, bool msbJustified, uint32_t numerator, uint32_t denominator);
    void ResampleAudio(int16_t left, int16_t right, uint32_t numerator, uint32_t denominator);
    void TransferKeyboard();
    template <typename H> void State(H& helper);
    template <typename H> void AudioState(H& helper);

    H4350Doc::Controller flash;
    H4350Sd sd;
    PcmciaAcxWifi wifi;
    TiH4Bluetooth* bluetooth{};
    const unsigned kernelFirstPage;
    PxaGpio* gpio{};
    PxaSsp* touchBus{};
    Ad7873* touchscreen{};
    SoC* soc{};
    BatteryPower battery{};
    std::array<Bank, 4> banks{};
    std::array<std::array<uint16_t, 5>, 2> leds{};
    std::array<uint64_t, 2> ledStartedAt{};
    uint16_t spiControl{}, spiTx{}, spiRx{}, spiInterrupt{};
    bool spiPending{}, keyboardPolling{};
    std::deque<uint8_t> scancodes;
    std::array<uint8_t, 16> keysDown{};
    uint16_t clockEnable{}, clockSelect{}, interruptMask{}, interruptPrescale{}, interruptTimebase{};
    uint16_t sdControl{}, extSelect{}, extReset{};
    uint8_t latch{};
    Uda1380 codec;
    PxaI2c* audioControl{};
    PxaI2s* audioLink{};
    AudioQueue* audioQueue{};
    AudioInputSource microphone{};
    unsigned microphoneFences{};
    bool codecAddressPending{}, codecSelected{}, headphones{}, legacyAudioState{};
    uint32_t outputPhase{};
    int64_t outputSum[2]{};
};
