#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <functional>
#include <vector>

#include "cf_ata.h"
#include "get_emu_time.h"
#include "h4350_wifi.h"
#include "i2cdev_WM8750.h"
#include "keys.h"
#include "mbx2700g.h"
#include "BatteryPower.h"
#include "AttentionState.h"
#include "mmiodev_DiskOnChip.h"
#include "reschedule.h"

struct Ad7873;
struct ArmMem;
struct MemoryBuffer;
struct NAND;
struct PxaGpio;
struct PxaKpc;
struct PxaMmc;
struct VSD;
struct PxaI2s;
struct PxaSsp;
struct PxaUart;
namespace frondNet { class DesktopLink; }
namespace frondSync { class ActiveSyncSession; }

class TiH4Bluetooth;

class X51vBoard {
public:
    X51vBoard(const uint8_t* disk, size_t size, const MemoryBuffer& pageBuffer, Reschedule reschedule,
              bool resumeSession);
    ~X51vBoard();

    bool Attach(ArmMem* memory, PxaGpio* gpio, PxaSsp* ssp, PxaKpc* keypad, PxaUart* ffUart, PxaMmc* mmc,
                GetEmuTime time, SoC& soc, Reschedule reschedule,
                std::function<void()> usbPinsChanged);
    bool AttachAudio(PxaI2c* control, PxaI2s* link);
    void SetSdCard(VSD* card, bool restore);
    void SetSdWriteProtected(bool locked);
    bool InsertCompactFlash(bool writeProtected);
    void EjectCompactFlash();
    bool CompactFlashInserted() const;
    void SetCompactFlashWriteProtect(bool locked);
    void SetCompactFlashSwapOnLoad(bool allow) { cfSwapOnLoad = allow; }
    void BeginReset() { resettingCards = true; }
    void SetHeadphones(bool inserted);
    void SetAudioQueue(AudioQueue* queue) { codec.SetQueue(queue); }
    void SetBeforeCodecWrite(void* context, void (*sync)(void*)) { codec.SetBeforeWrite(context, sync); }
    void SetMicrophoneSource(const AudioInputSource* source) { codec.SetInputSource(source); }
    void FenceMicrophone(bool fence) { codec.FenceInput(fence); }
    AudioInputDemand MicrophoneDemand() const;
    void Touch(int x, int y);
    void SetBattery(const BatteryPower& value);
    bool Hold() const;
    void SetHold(bool held);
    AttentionState Attention() const;
    bool Pwm2BacklightEnabled() const;
    bool Pwm0BacklightSelected() const;
    void Key(KeyId key, bool down);
    PcmciaAcxWifi& Wifi() { return wifi; }
    Mbx2700g& Graphics() { return graphics; }
    void TickGraphics(uint64_t now);
    void AttachBluetooth(TiH4Bluetooth& radio);
    void RefreshBluetoothPower();
    void SetUsbCable(bool attached);
    void ReplugUsbCable(bool attached);  // the same with a waiting sync left running
    bool UsbCableAttached() const;
    uint64_t UsbPlugReadyAt() const { return usbPlugReadyAt; }
    // While a USB sync runs or the guest still has to see the cable go (SoC::MinimumHz).
    bool NeedsFullRate() const;
    void ReleaseDockInputs();
    bool UsbPullupEnabled() const;
    void SetSerialCradle(bool attached);
    bool StartSerialActiveSync();
    void StopSerialActiveSync();
    bool SerialActiveSyncAttached() const;
    std::shared_ptr<frondSync::ActiveSyncSession> StartActiveSync(bool listApplications = false);
    bool ActiveSyncRunning() const;
    void StopActiveSync();
    frondSync::ActiveSyncSession* ActiveSync() const { return activeSync.get(); }
    void UsbEthernetOut(const uint8_t* frame, size_t size, uint64_t now);
    void UsbEthernetPoll(uint64_t now, const uint8_t* mac, uint32_t link);
    bool UsbEthernetIn(std::vector<uint8_t>& frame);
    template <typename T> void Save(T& savestate);
    void Load(SavestateLoader<ChunkType>& loader);
    NAND* Nand() const { return nand; }
    void Reset();
    bool RestoreFactoryFlash(const uint8_t* disk, size_t size);
    uint32_t FailedAddress() const { return failedAddress; }

private:
    static bool Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data);
    bool Access(uint32_t address, uint_fast8_t size, bool write, void* data);

    NAND* nand;
    DiskOnChip flash;
    PxaGpio* gpio{};
    PxaKpc* keypad{};
    PxaMmc* mmc{};
    VSD* sdCard{};
    CfAta cfAta;
    CfConfig cfConfig;
    using CfId = std::array<uint8_t, 32>;
    CfId CompactFlashId() const;
    uint64_t cfEpoch{};
    uint32_t cfSectors{};
    bool cfWritable{}, cfSwapOnLoad{}, resettingCards{};
    bool CompactFlashPowered() const;
    bool CompactFlashReady() const;
    void UpdateSlotPins();
    void SignalCompactFlashChange();
    void ResetCompactFlash();
    bool AccessCompactFlash(uint32_t offset, uint_fast8_t size, bool write, uint8_t* data);
    CfAta::Bus CompactFlashBus();
    PxaI2s* audioLink{};
    Wm8750 codec{0x1a};
    Ad7873* touchscreen{};
    uint32_t latch{};
    std::array<uint16_t, 16> controlRegisters{};
    Mbx2700g graphics;
    PcmciaAcxWifi wifi{PcmciaAcxWifi::Board::x51v};
    TiH4Bluetooth* bluetooth{};
    bool WifiPowered() const;
    bool WifiResetHeld() const;
    void UpdateWifiPower();
    GetEmuTime clock{};
    void UpdateGraphicsInterrupt(bool wasAsserted);
    void RefreshBatteryAdc();
    BatteryPower battery;
    uint32_t failedAddress{UINT32_MAX};
    bool trace{};
    bool tracePackets{};
    unsigned traceFlash{}, traceFifo{};
    struct SerialSync;
    PxaUart* ffUart{};
    std::unique_ptr<SerialSync> serialSync;
    std::function<void()> usbPinsChanged;
    uint64_t usbPlugReadyAt{};
    uint32_t usbDesktopLink{};
    std::shared_ptr<frondSync::ActiveSyncSession> activeSync;
    std::unique_ptr<frondNet::DesktopLink> usbDesktop;
};
