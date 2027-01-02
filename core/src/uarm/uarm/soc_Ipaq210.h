#ifndef FROND_SOC_IPAQ210_H
#define FROND_SOC_IPAQ210_H

#include "SoC.h"
#include "UsbHostHooks.h"
#include "ipaq210_boot.h"
#include "sdcard.h"
#include "soc_PXA3xx.h"

#include <memory>
#include <string>
#include <array>

struct VSD;
class LibertasSdio;
class Bcm2045;
namespace frondNet { class DesktopLink; class WifiRouter; }
namespace frondSync { class ActiveSyncSession; }

class SocIpaq210 final : public SoC {
public:
    static SocIpaq210* Create(uint8_t* flash, size_t size, std::string& error);
    ~SocIpaq210();

    DeviceType5 GetDeviceType() override { return deviceTypeIpaq210; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_480x640; }
    bool GuestServicesSupported() const override { return false; }
    bool GuestToolsStopForGdb() const override;
    bool InstallsToCard() const override { return true; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override;
    bool HeadphonesSupported() const override { return true; }
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool in) override;
    void SetUsbCable(bool attached);
    void ReplugUsbCable(bool attached);  // the same with a waiting sync left running
    bool UsbCableAttached() const { return usb; }
    // The earliest time the cable can go back in after coming out.
    uint64_t UsbPlugReadyAt() const { return usbPlugReadyAt; }
    uint64_t MinimumHz() override;
    bool SetUsbDock(const std::string& device);
    Pxa270Ohci& UsbDock() const { return *board->UsbHost(); }
    std::string UsbDockState() const;
    PxaUart* DebugUart(bool standard) const;
    bool UsbHostIoPaused() const { return usbCheckpoints || PowerSleeping(); }
    UsbDevicePort GetUsbPort() { return quickLogic.usb.Port(); }
    void SetUsbHostHooks(const UsbHostHooks* hooks);
    void KickUsbHost() { usbHostAt = 0; }
    void BeginSerialCheckpoint() override;
    void EndSerialCheckpoint() override;
    bool SetBluetooth(const std::string& path, std::string& error) override;
    std::string BluetoothState() override;
    std::shared_ptr<frondSync::ActiveSyncSession> StartActiveSync(bool listApplications = false);
    bool ActiveSyncRunning() const;
    void StopActiveSync();
    frondSync::ActiveSyncSession* ActiveSync() const { return activeSync.get(); }
    void UsbEthernetOut(const uint8_t* frame, size_t size, uint64_t now);
    void UsbEthernetPoll(uint64_t now, const uint8_t* mac, uint32_t link);
    bool UsbEthernetIn(std::vector<uint8_t>& frame);
    bool PowerSleeping() const override;
    uint8_t BacklightLevel() const;
    uint64_t PowerWakes() const override { return powerWakes; }
    Attention GuestAttention() override;
    AudioInputDemand MicrophoneDemand() override;
    void SetMicrophoneSource(const AudioInputSource* source) override;
    void SetAudioOutputFenced(bool fence) override;
    bool CardSwappedOnLoad() const { return cardSwapped; }
    Buffer GetRomData() override { return {}; }
    bool Save() override;
    bool Load(size_t size, void* data) override;
    template <typename T> void Save(T& state);
    void Load(SavestateLoader<ChunkType>& loader);
    void Reset() override;
    void HardReset() override;
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    uint64_t CoreHz() const override;
    uint64_t GetTime() override;
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override;
    void JamKey(KeyId, uint32_t) override {}
    void SuspendTimerInterrupts(bool) override {}
    bool LcdEnabled() override;
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override;
    void ResetPendingFrame() override;
    void SetSdWriteProtect(bool on) override;
    std::optional<bool> SdRemovalHandled() override;
    bool HasCompactFlashSlot() const override { return true; }
    bool InsertCompactFlash(bool writeProtected) override;
    void EjectCompactFlash() override;
    bool CompactFlashInserted() const override;
    void SetCompactFlashWriteProtect(bool locked) override;
    void SetCompactFlashSwapOnLoad(bool allow) override { cfSwapOnLoad = allow; }
    // A network card in the CF socket: the Socket LP-E NE2000 or the Zaurus CF Ethernet card.
    enum class CfNetwork { off, ne2000, ethernet };
    bool SetCfNetwork(CfNetwork mode);
    CfNetwork GetCfNetwork() const;
    std::string CfNetworkState() const;

protected:
    ArmTools* MakeArmTools() override;
    void OnSetFramebufferDirty() override;
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override;
    void OnSetPcmOutputEnabled() override;
    void OnSetPcmSuspended() override;
    void OnSdInsert() override;
    void OnSdRemount() override {}
    void OnSdEject() override;

private:
    SocIpaq210() = default;
    void PumpInput();
    void ApplyInputs(bool reportEdges);
    static void Alarm(void* context);
    static void Resume(void* context, bool deep);
    // clocks: how much NAND, DMA and graphics work to do, one step a clock. wasAsleep: at the start of these cycles.
    void Advance(uint64_t cycles, uint64_t phasePerCycle, uint32_t clocks, bool wasAsleep);
    uint32_t TicksToEvent(bool asleep, bool spinning);
    void RestoreCard(bool wasInserted, const char* id);
    CfAta::Bus CompactFlashBus();
    bool RestoreCompactFlash();
    void PollCfNetwork();
    void PollWifi();
    bool BluetoothPowered() const;
    void TickUsbHost();
    void ServiceUsbDock(bool asleep);
    void ReplaceUsbHost();
    template <typename T> void SaveLoadBoard(T& helper, bool legacyUsb);
    static void Schedule(void* context, uint32_t task);
    static uint32_t GuestSeconds(void* context);
    static uint32_t GpioLevels(void* context, unsigned bank, uint32_t levels, uint32_t outputs);

    std::unique_ptr<SocPxa3xx> board;
    std::unique_ptr<LibertasSdio> wifi;
    std::unique_ptr<Bcm2045> bluetooth;
    std::array<uint8_t, 6> bluetoothAddress{};
    ipaq210Boot::Da9034 pmic;
    ipaq210Boot::QuickLogic quickLogic;
    ipaq210Boot::Wm9713 touch;
    ipaq210Boot::BatteryGauge gauge;
    MemoryBuffer palette{};
    ArmRam* bootAlias = nullptr;
    ArmRam* executionAlias = nullptr;
    VSD* card = nullptr;
    bool sdProtected = false;
    bool cardSwapped = false;
    bool skipIdle = true;
    bool headphones = false, usb = false, powerKey = false;
    bool externalAudioFence = false, sleepingAudio = false;
    uint64_t powerWakes = 0, powerReleaseAt = 0;
    std::array<uint64_t, 12> matrixReleaseAt{};
    bool dmaPending = false, sspPending = false;
    // In the batch under way, so they take one step at its end. Not saved.
    bool nandStarted = false, graphicsStarted = false;
    uint64_t ticks = 0, timerPhase = 0;
    uint64_t clocks = 0;  // CPU clocks of every Advance so far. Not saved
    // Fast runs the CPU to the next board event; Exact stops at every OS timer tick. batchPhase is timerPhase's
    // step for each clock of the run under way, for timer accesses inside it. NAND, DMA and graphics work takes a step every
    // clocksPerStep clocks in both engines, whatever the memory charges are; stepPhase is the clocks into the next one.
    // SSP work takes one step an Advance.
    // None of these are saved.
    static constexpr uint32_t clocksPerStep = 2;
    bool batching = false;
    uint64_t batchPhase = 0;
    uint64_t runningHz = 0;  // For the guest tools
    uint32_t stepPhase = 0;
    uint32_t uartPhase = 0, framePhase = 0;
    uint64_t nextInput = 0;
    uint64_t wifiPollAt = 0;
    uint64_t bluetoothPollAt = 0;
    bool wifiPowered = false;
    uint64_t penReleaseAt = 0;
    uint64_t cleanBootKeysUntil = 0;
    bool cfProtected = false, cfSwapOnLoad = false;
    uint64_t cfEpoch = 0;
    char cfCardId[SD_CARD_ID_MAX_LEN + 1]{};
    std::unique_ptr<frondNet::WifiRouter> cfRouter;
    uint64_t cfPollAt = 0, cfTx = 0, cfRx = 0;
    // Host-side only, for the card state: the address in the last DHCP ACK the card received.
    uint32_t cfLeased = 0;
    UsbHostHooks usbHostHooks{};
    unsigned usbCheckpoints = 0;
    uint64_t usbHostAt = UINT64_MAX;
    uint64_t usbDockPollAt = 0;
    uint64_t usbPlugReadyAt = 0;
    uint32_t usbDesktopLink = 0;
    std::shared_ptr<frondSync::ActiveSyncSession> activeSync;
    std::unique_ptr<frondNet::DesktopLink> usbDesktop;
};

#endif
