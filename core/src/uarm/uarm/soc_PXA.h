#ifndef _SOC_PXA_H_
#define _SOC_PXA_H_

#include <cstdint>
#include <vector>

#include "CardBacking.h"
#include "CPU.h"
#include "ClieGamepad.h"
#include "IrKeyboard.h"
#include <string>
#include "fast_audio.h"
#include "device_type5.h"
#include "device_profile5.h"
#include "memory_buffer.h"
#include "SoC.h"
#include "soc_generic.h"
#include "pxa_RTC.h"

struct AudioInputSource;
struct CameraSource;
struct AudioInputDemand;
struct PxaUart;
#include "SerialHostRoute.h"
using IrHostHooks = SerialHostHooks;

struct PxaSsp;
struct PxaGpio;
class LifeDriveBoard;
class PalmDocBoard;
struct MicrodriveDisk;
class Treo650BootBoard;
class A300Board;
class H4350Board;
class TosaBoard;
class TosaWifi;
class SdCardStore;
class X51vBoard;
class W100Display;
struct PxaAC97;
struct PxaDma;
struct MemoryStickController;
struct PxaI2s;
struct PxaI2c;
struct PxaIc;
struct PxaMemCtrlr;
struct PxaPwrClk;
struct PxaI2c;
struct PxaPwm;
struct PxaTimr;
struct PxaMmc;
class PalmSdioWifi;
class Pxa270Ohci;
namespace frondNet { class SlirpIp; class WifiRouter; }
namespace frondRadio { class MessagingRouter; class MmsService; struct MessagingCapabilities; }
struct PxaRtc;
enum class SpitzCfNetwork { off, ethernet, wifi };
struct SpitzPowerState {
    unsigned batteryPercent;
    bool acConnected, batteryDoorLocked, chargeEnabled, chargeLed, diskLed;
};
struct PxaLcd;
struct Pxa270wmmx;
struct Pxa270Udc;
#include "UsbDevicePort.h"

#include "UsbHostHooks.h"
struct PxaImc;
struct PxaKpc;
struct Pxa255dsp;
struct Pxa255Udc;
struct Device;
UsbDevicePort deviceTg50UsbPort(Device*);
struct Keypad;
struct VSD;

class SocPXA : public SocGeneric<SocPXA> {
    friend SocGeneric<SocPXA>;
    std::unique_ptr<TosaBoard> tosaBoard;
    std::unique_ptr<TosaWifi> tosaWifi;
    bool disableSleep{false};
    bool spitzDirectBoot{false};
    bool corgiFactoryResetPending{false};
    bool corgiMainte{false};
    bool corgiWatchdogReset{false};
    bool spitzUsbCableAttached{false};
    std::unique_ptr<class Bcm2045Usb> treoUsbBluetooth;
    std::unique_ptr<Pxa270Ohci> usbHost;
    void RefreshUsbHost();
    std::unique_ptr<frondNet::WifiRouter> spitzCfRouter;
    uint64_t spitzCfPollAt{}, spitzCfTx{}, spitzCfRx{};
    uint8_t spitzRegulatorPhase{0};
    uint8_t spitzRegulatorVoltage{0};
    void ConfigureSpitzMemoryAndClocks();
    void BootSpitzKernel(bool rtcReset, bool factoryReset = false, bool coldNand = false);
    void BootH4350Kernel();
    void BootX51vKernel();
    bool ResumeH4350Kernel();
    // Starts Sharp's NAND loader the way the PROM does, for update mode. False without one.
    bool BootSpitzLoader();
    void SetCorgiMainte(bool active);
    // Update mode: the next power-on or reset holds OK, and on direct boot starts the NAND loader.
    bool spitzUpdateModePending{false};
    // Update mode's Power press, held back until this time; 0 without one.
    uint64_t spitzUpdatePowerAt{0};
    uint32_t resetCount{0};
    static constexpr uint32_t spitzUpdatePowerDelayMsec = 1000, spitzUpdateOkHoldMsec = 3000;
    bool TakeSpitzUpdateMode();
    std::vector<uint8_t> e3WifiRom;
    bool e3WifiCompatible = false;

   public:
    ~SocPXA();
    void SetAudioOutputFenced(bool) override;
    bool GuestToolsStopForGdb() const override;
    MemoryStickController* GetMemoryStick() override;
    void RestoreFastAudioRoute();
    FastAudio::EarlyDiagnostics AudioDiagnostics() const { return fastAudio?fastAudio->EarlyStatus():FastAudio::EarlyDiagnostics{}; }
    bool AudioOutputFenced() const { return fastAudio && fastAudio->OutputFenced(); }
    FastAudio::HostState AudioHostState() const { return fastAudio?fastAudio->CaptureHostState():FastAudio::HostState{}; }
    static constexpr int MEMORY_SYSTEM_KIND = ARM_MEMORY_SYSTEM_MMU;

   public:
    SocPXA(enum DeviceType5 deviceType, uint32_t ramSize, void *romData, const uint32_t romSize,
           uint8_t *nandContent, size_t nandSize, int gdbPort, uint_fast8_t socRev,
           bool resumeSession = false, bool spitzFactoryReset = false, bool spitzUpdateMode = false,
           std::unique_ptr<CardBacking> h4350Backing = {});

    void HardReset() override;
    Buffer GetRomData() override;

    // A Zaurus whose NAND has Sharp's loader, maintenance zImage and INITRD.GZ: the next reset
    // starts in update mode (Sharp's Maintenance Menu). False, with nothing asked, for anything else.
    bool RequestSpitzUpdateMode();
    // Whether this NAND has update mode (spitzHasUpdateMode). A NAND built from an updater gets it
    // from a DBK with spitzCopyMaintenance.
    uint32_t ResetCount() const { return resetCount; }
    bool SpitzUpdateModeAvailable();

    bool GuestServicesSupported() const override { return !h4350Board && !x51vBoard && !a300Board && !tosaBoard; }
    // The Treo 650 runs guest calls through its own PACE in RAM (TreoPace); the others through SocGeneric.
    bool RunToPaceSyscall(uint16_t syscall, uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    bool ExecuteInjected(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    Treo650BootBoard* TreoBoard() { return treoBoard.get(); }
    PalmDocBoard* DocBoard() { return palmDocBoard.get(); }
    LifeDriveBoard* DriveBoard() { return lifeDriveBoard.get(); }
    H4350Board* IpaqH4350Board() { return h4350Board.get(); }
    X51vBoard* AximX51vBoard() { return x51vBoard.get(); }
    const X51vBoard* AximX51vBoard() const { return x51vBoard.get(); }
    PxaUart* IpaqH4350DebugUart() { return h4350Board ? ffUart : nullptr; }
    bool SetTreoMessaging(std::shared_ptr<frondRadio::MessagingRouter> router,
                          std::shared_ptr<frondRadio::MmsService> mms, std::string_view number,
                          frondRadio::MessagingCapabilities capabilities);

    bool MountMicrodrive(const char* path, bool writable, const char* mediaId = nullptr);
    bool FlushMicrodrive() const;
    // The guest is paused while the machine save journals and applies these pages.
    bool ForEachMicrodriveChange(const CardBacking::OverlayFn& fn) const;
    bool WriteMicrodriveBase(uint64_t offset, const void* data, size_t count);
    bool RebaseMicrodrive(uint64_t offset, const void* data, size_t count);
    bool ResetMicrodriveOverlay();
    const MicrodriveDisk* Microdrive() const;
    // The external CF socket uses the card in sdCardStore(1).
    bool HasCompactFlashSlot() const override;
    // The CF slot of the CLIE NX73V and NX80V, or null.
    class ClieNxCf* ClieCf() const;
    bool InsertCompactFlash(bool writeProtected) override;
    void EjectCompactFlash() override;
    bool CompactFlashInserted() const override;
    void SetCompactFlashWriteProtect(bool locked) override;
    void SetCompactFlashSwapOnLoad(bool allow) override;
    bool SetSpitzCfNetwork(SpitzCfNetwork mode);
    bool SetSpitzUsbDrive(const std::string& path);
    bool SpitzUsbDriveAttached() const;
    std::string SpitzUsbHostState() const;
    SpitzCfNetwork GetSpitzCfNetwork() const;
    std::string SpitzCfNetworkState() const;
    // Select the protocol of the next card in the SD/MMC slot.
    bool SetSpitzMmcCard(bool legacyMmc);
    void AttachA300Backpack();
    bool SpitzMmcCard() const;
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    uint64_t CoreHz() const override;
    uint64_t MinimumHz() override;
    std::optional<bool> SdRemovalHandled() override;
    bool InsertPalmWifi();
    void EjectPalmWifi();
    bool PalmWifiInserted() const { return bool(palmSdioWifi); }
    using SocGeneric<SocPXA>::Save;
    bool Save() override;
    bool SupportsPalmWifi();
    uint32_t *GetPendingFrame(uint32_t &firstDirtyLine, uint32_t &lastDirtyLine) override;
    void ResetPendingFrame() override;
    DeviceType5 GetDeviceType() override;
    PatchDispatch* PalmPatches() { return patchDispatch; }
    bool InstallsToCard() const override { return h4350Board != nullptr; }
    DisplayMode GetDisplayMode() override;
    void SuspendTimerInterrupts(bool suspendInterrupts) override;
    bool LcdEnabled() override;
    bool HoldSwitchSupported() const override;
    Attention GuestAttention() override;
    bool TreoKeyboardLight();
    // How bright PWM0 makes the backlight.
    uint8_t TreoBacklightLevel();
    // The Treo's RTC: host time plus the guest's offset, or guest seconds (the default) where runs must repeat.
    void SetRtcHostTimed(bool hostTimed);
    void ForwardClock(uint64_t seconds) override;
    std::string PhoneState() const;
    bool SetPhonePower(bool on);
    bool SetPhoneSim(bool in);
    bool SetPhoneSignal(unsigned signal);
    bool BatterySupported() const override;
    bool SetBattery(const BatteryPower&) override;
    uint8_t H4350BacklightLevel() const;
    uint8_t X51vBacklightLevel() const;
    bool SetH4350BatteryDoor(bool open);
    bool H4350BatteryDoorOpen() const;
    bool SetSpitzPower(unsigned batteryPercent, bool acConnected, bool batteryDoorLocked);
    bool SetSpitzBatteryDoorLocked(bool locked);
    bool GetSpitzPower(SpitzPowerState&) const;
    bool HeadphonesSupported() const override;
    bool HeadphonesIn() const override { return headphones || SpitzRemoteInserted(); }
    bool SetHeadphones(bool in) override;
    bool SpitzRemoteInserted() const;
    void SetSpitzRemote(bool inserted);
    bool SetSpitzRemoteKey(SpitzRemoteKey key, bool down);
    void SetSdWriteProtect(bool on) override;
    bool HoldSwitchOn() const override;
    bool SetHoldSwitch(bool on) override;
    bool HasSwivelLid() const;
    bool SetTosaJacketAttached(bool attached);
    bool TosaJacketAttached() const;
    SdCardStore* TosaJacketCfStore();
    bool InsertTosaJacketCf(bool writeProtected);
    void EjectTosaJacketCf();
    bool TosaJacketCfInserted() const;
    bool SetSpitzLid(bool closed, bool swivelled) override;
    bool SpitzLidClosed() const override;
    bool SpitzSwivelled() const override;
    bool SliderOpen() const override;
    void SetSliderOpen(bool open) override;
    bool PowerButtonSupported() const override { return !disableSleep; }
    bool PowerSleeping() const override;
    // Wakes from PXA sleep since the process started, for tests. Not saved.
    uint64_t PowerWakes() const override { return powerWakes; }
    void Wakeup(uint8_t wakeupSource) override;
    bool PrepareM68kSupport() override;
    bool PaceHooksInRam() override;

   private:
    // The Treo 650's PACE: the amdc resource of Emul68K.prc, which Palm OS copies to RAM at boot. Read in place
    // and never patched, so runs stay as they are; found again after a reset or load.
    class TreoPace;
    std::unique_ptr<TreoPace> treoPace;

   public:

    // Current-session host source, never armed by loading portable state.
    AudioInputDemand MicrophoneDemand() override;
    void SetMicrophoneSource(const AudioInputSource *source) override;
    // The camera's host picture source (Zire 72), same lifetime as the microphone's.
    void SetCameraSource(const CameraSource *source);
    uint32_t DispatchTicks(uint32_t clientType, uint32_t batchedTicks);
    // Off runs the codec's periods one at a time on the T5 and LifeDrive, as on the other machines, for comparing.
    void SetPcmBatching(bool on) { pcmBatching = on && LatePalmBoard(); }
    uint64_t PcmBatches() const { return pcmBatches; }  // PCM tasks run so far, not saved

    bool KeyboardAttached() const override { return irKeyboard.Attached(); }
    void AttachKeyboard(bool value) override;
    bool KeyboardKey(uint8_t code, bool down) override;
    void ReleaseKeyboard() override;

    // PEGA-GC10 on the TG50 connector: owns the FFUART hooks, AUX and GPIO3 while attached.
    bool GamepadSupported() const override;
    bool GamepadAttached() const override { return gamepad.Attached(); }
    bool AttachGamepad(bool attach, bool identify = true) override;
    std::string GamepadState() const override;
    bool GamepadHold() const override { return gamepad.Attached() && gamepad.HoldOn(); }
    const ClieGamepad& Gamepad() const { return gamepad; }

    // One infrared accessory at a time. Hook ownership is host-only and is not
    // serialized. Reset/accepted load invalidate the peer; checkpoints do not.
    bool SetIrHostHooks(const IrHostHooks* hooks);
    bool IrHostAttached() const { return irHostHooks.context != nullptr; }
    bool IrPowerEnabled();
    bool SetBluetooth(const std::string& path,std::string& error) override;
    std::string BluetoothState() override;
    bool HostIoPaused() const { return usbHostPaused != 0; }
    PxaUart* GetIrUart() { return irUart; }

    // Model access for development probes; creates no host connection.
    PxaUart* GetSerialUart() {
        const auto type = GetDeviceType();
        if (type == deviceTypeTosa) return ffUart;
        if (deviceTypeIsPxaTreo5(type)) return stUart;
        // The T3 wires its connector to the HWUART.
        if (type == deviceTypePalmTungstenT3) return hwUart;
        return deviceTypeIsPalmTxBoard5(type) || deviceProfileIsE2Board5(type) ||
               deviceTypeIsClieTg5(type) || type == deviceTypeH4350 || type == deviceTypePalmTungstenC ||
               deviceTypeIsCorgi5(type) || deviceTypeIsPoodle5(type) || x51vBoard ? ffUart : nullptr;
    }
    // Pulls the connector's HotSync line low for a moment; false where there is none or a key is already being held.
    bool PressHotSync() override;

    SerialHostRoute GetSerialRoute();
    void SetH4350SerialCableAttached(bool attached);
    bool SetSerialHostHooks(const SerialHostHooks* hooks);
    bool SerialEnabled();

    // Non-owning development-probe access; use only on this SoC's execution
    // thread. The cable method drives the board's detector input.
    Pxa270Udc* GetUsbController() {
        const auto type = GetDeviceType();
        return deviceTypeIsPalmTxBoard5(type) || type == deviceTypeZire72 || deviceTypeIsPxaTreo5(type) ||
               x51vBoard || deviceTypeIsSpitz5(type) ? udc2 : nullptr;
    }
    UsbDevicePort GetUsbProbePort() {
        const auto type = GetDeviceType();
        if (deviceTypeIsCorgi5(type) || deviceTypeIsPoodle5(type) ||
            type == deviceTypeTosa || type == deviceTypeA300) return GetUsbPort();
        return UsbDevicePort(GetUsbController());
    }
    UsbDevicePort LifeDriveUsbPort();
    UsbDevicePort GetUsbPort() {
        if (GetDeviceType() == deviceTypeTosa)
            return UsbDevicePort(udc1, [](void* context) {
                return static_cast<SocPXA*>(context)->UsbBoardListening();
            }, this, true);
        if (lifeDriveBoard) return LifeDriveUsbPort();
        if (deviceTypeIsPalmTxBoard5(GetDeviceType()) || GetDeviceType() == deviceTypeZire72 ||
            deviceTypeIsPxaTreo5(GetDeviceType())) return UsbDevicePort(udc2);
        if (x51vBoard) return UsbDevicePort(udc2,
            [](void* context) { return static_cast<SocPXA*>(context)->UsbBoardListening(); }, this);
        if (deviceTypeIsCorgi5(GetDeviceType()) || deviceTypeIsPoodle5(GetDeviceType())) return UsbDevicePort(udc1,
            [](void* context) { return static_cast<SocPXA*>(context)->UsbBoardListening(); }, this, true);
        if (GetDeviceType() == deviceTypeH4350) return UsbDevicePort(udc1,
            [](void* context) { return static_cast<SocPXA*>(context)->UsbTestCableAttached(); }, this);
        // Stock masks the reset interrupt after reset, while GPIO50 keeps the pull-up connected.
        if (GetDeviceType() == deviceTypeA300) return UsbDevicePort(udc1,
            [](void* context) { return static_cast<SocPXA*>(context)->UsbBoardListening(); }, this, true);
        if(GetDeviceType()==deviceTypeZire31 || deviceProfileIsE2Board5(GetDeviceType()))return UsbDevicePort(udc1);
        if (GetDeviceType() == deviceTypeClieNZ90) return deviceTg50UsbPort(dev);
        if(deviceTypeIsClieTg5(GetDeviceType()) || deviceTypeIsPxaTungsten5(GetDeviceType()))return UsbDevicePort(udc1,
            [](void* context) { return static_cast<SocPXA*>(context)->UsbBoardListening(); }, this);
        return {};
    }
    bool UsbDefaultCableAttached() { return false; }
    bool SetUsbTestCable(bool connected);
    bool UsbBoardListening();
    void ObserveTosaTransports();
    bool UsbTestCableAttached();
    // TG50: the connector's AUX conversion result (12 bits), the accessory's ID.
    uint16_t Tg50ConnectorAux();
    // A USB host on emulated time (UsbHostBridge). `tick` runs in the peripheral batch
    // (about every 10 us) once the time `wake` asks for has come, except during a serial
    // checkpoint; `replaced` runs on a reset or after a load succeeds, but not for a
    // checkpoint restore. KickUsbHost runs the batch soon, for an earlier wake.
    // nullptr removes the hooks.
    void SetUsbHostHooks(const UsbHostHooks* hooks) { usbHostHooks = hooks ? *hooks : UsbHostHooks{}; }
    void KickUsbHost();
    bool UsbHostIoPaused() const { return usbHostPaused || irReplacementDepth || PowerSleeping(); }

    bool EnableFastAudio();
    bool FastAudioActive() const { return fastAudio && fastAudio->Active(); }
    void NotifyFastAudioUnderrun();
    void SetFastAudioPeriod(uint32_t frames);

   protected:
    std::function<void()> CapturePeripheralInput() override;
    void BeforeStateReplacement() override;
    void DiscardMemoryStickSaveImage() override;
    void StateReplaced(StateReplacement) override;
    void StateReplacementRefused(const std::function<void()>& restore) override;
    void BeginSerialCheckpoint() override;
    void EndSerialCheckpoint() override;
    void OnSetFramebufferDirty() override;
    bool OnSleep() override;
    void OnWakeup() override;
    void OnSetAudioQueue(struct AudioQueue *audioQueue) override;
    void OnSetPcmOutputEnabled() override;
    void OnSetPcmSuspended() override;
    std::unique_ptr<PalmSdioWifi> palmSdioWifi;
    std::unique_ptr<PalmSdioWifi> displacedPalmSdioWifi;
    bool reinsertPalmWifi = false;
    bool LoadPalmWifi(SavestateLoader<ChunkType>& loader);

    void OnSdInsert() override;
    void OnSdRemount() override;
    void OnSdEject() override;

    void OnTouch(int x, int y);
    void OnEngageKey(KeyId key, bool down);
    bool HoldKeyEvent(const KeyEvent& event) override;
    void OnBeforeReset();
    void OnReset();
    friend class SocGeneric<SocPXA>;

    void OnLoad(SavestateLoader<ChunkType> &loader);

    template <typename T>
    void OnSave(T &savestate);

    // When the power key last went down; time of the first held-back power press, or 0 (Zire only).
    std::vector<uint32_t> turnedFrame;
    bool resetSliderOpen{true};
    bool resetTosaJacketAttached{};
    // The I2S task sleeps while its clock is off.
    bool I2sTaskFollowsClock() const;
    bool resetSpitzLidClosed{false}, resetSpitzSwivelled{false};
    std::optional<bool> resetSpitzMmcCard;
    uint64_t powerKeyDownAt{0};
    bool powerDownAsleep{false};  // the held power key was pressed while asleep, only read while it's down
    uint64_t powerPressHeldSince{0};

   private:
    PxaRtcRetained resetRtc{};
    bool resetHold{false};
    bool resetH4350BatteryDoorOpen{false};
    void ResumePowerSleep();
    void LoadSleepReset(SavestateLoader<ChunkType>& loader);
    void ResumePowerSleep25x();
    bool ResumeSpitzKernel();
    void LoadSleepReset25x(SavestateLoader<ChunkType>& loader);
    bool restoringPowerState{false};
    uint64_t powerWakes{0};
    void UpdateFastAudioRoute();
    std::unique_ptr<FastAudio> fastAudio;
    bool fastAudioRouted{false};
    uint32_t ramBackingSize{0};
    void AllocateBuffers();
    void SetupScheduler();
    void SchedulePcmTask();

    void CycleBatch0();
    bool Batch0Required();
    uint32_t Batch0Ticks();

    void UpdateSchedulePcm();
    // Codec periods the next PCM task can run together: up to the one that asks for more to play.
    uint32_t PcmBatch();
    // Runs the periods of a PCM batch due by guest time now, so the codec, DMA and host queue are as with single
    // periods, and leaves the task a batch of one. Everything that reads or changes the codec comes here first, and
    // so does the end of a run, so host calls and saves never meet a batch.
    void SyncPcm(uint64_t now);
    static void SyncPcmCB(void* ctx);
    void SyncI2s(uint64_t now);
    static void SyncI2sCB(void* ctx);
    ArmTools* MakeArmTools() override;
    void OnRunEnd() {
        SyncPcm(GetTime());
        if (i2sBatching) SyncI2s(GetTime());
    }

    static void RescheduleCB(void *ctx, uint32_t task);
    static uint64_t GetTimeCB(void *ctx);
    static uint32_t TimerElapsedCB(void* ctx);
    static void TimerRescheduleCB(void* ctx);
    static bool OscrPeekCB(void* ctx, uint32_t cycles, uint32_t* oscr);
    static bool GpioPeekCB(void* ctx, uint32_t pa, uint32_t* value);
    static uint32_t SpitzVsyncWaitCB(void* ctx, uint32_t cycles, bool high, uint32_t mask, uint32_t limit);
    uint32_t TimerElapsedAt(uint32_t cycles) const;

   private:
    int HeadphoneDetectPin() const;
    void ApplyHeadphones();
    void DisarmInput();
    void FenceInput(bool on);
    std::unique_ptr<Treo650BootBoard> treoBoard;
    std::unique_ptr<PalmDocBoard> palmDocBoard;
    std::unique_ptr<LifeDriveBoard> lifeDriveBoard;
    // Most OS timer ticks between scheduler updates. Register accesses and matches keep their exact time.
    bool i2sBatching = false;  // X51v Fast
    bool pcmBatching = false;  // Tungsten T5 and LifeDrive
    uint64_t pcmBatches = 0;
    uint64_t dispatchTime = 0;  // deadline during a batched audio DMA or input task, 0 outside one
    uint32_t timerBatch = 32;
    // An OS timer match left pending doesn't end the batch (pxaTimrNextBatch).
    bool timerPassPending{false};
    // The Tungsten T5 and LifeDrive.
    bool LatePalmBoard() const { return palmDocBoard || lifeDriveBoard; }
    class PxaSocketWifi* PcmciaWifi();
    std::unique_ptr<A300Board> a300Board;
    std::unique_ptr<H4350Board> h4350Board;
    std::unique_ptr<X51vBoard> x51vBoard;
    std::unique_ptr<W100Display> w100Display;
    std::vector<uint8_t> x51vFirmware;
    bool h4350DirectBoot{};
    frondNet::SlirpIp* treoNetwork = nullptr;
    void ApplySdWriteProtect(bool inserted);
    bool ZaurusSdPowered() const;
    void OnSpitzSdPowerChanged();
    void OnTosaSdPowerChanged();
    bool headphones{false};
    bool sdProtected{false};

    IrKeyboard irKeyboard;
    ClieGamepad gamepad;
    bool gamepadLineLow{};  // GPIO3 as the pad last drove it; wiring, follows the loaded pad
    void SyncGamepadLine();
    bool GamepadPortReady();
    void InstallGamepadHooks();
    bool GamepadConnectorBusy() const;
    SerialHostHooks serialHostHooks{};
    bool tosaUsbCableAttached{};
    IrHostHooks irHostHooks{};
    unsigned irReplacementDepth{};
    static void RefreshIrMode(void* context);
    static void RefreshIrConfiguration(void* context);
    static void RefreshTransportPins(void* context);
    uint8_t socRev{0};
    UsbHostHooks usbHostHooks{};
    unsigned usbHostPaused{0};
    // From the device profile: checkpointFence (the microphone capability) fences the microphone
    // and audio output during checkpointed guest work; backgroundPanel allows SetAudioOutputFenced.
    bool checkpointFence{}, backgroundPanel{};
    bool audioOutputFenced{};
    unsigned checkpointFenceDepth{0};
    bool microphoneInvalidatePending{};
    bool serialResumePending{false};

    PxaUart *ffUart{nullptr}, *hwUart{nullptr}, *stUart{nullptr}, *btUart{nullptr};
    PxaUart *irUart{nullptr};  // Board wiring; not session state.
    bool h4350UsbCableAttached{};
    bool a300UsbCableAttached{};
    PxaSsp *ssp[3]{nullptr, nullptr, nullptr};
    PxaGpio *gpio{nullptr};
    PxaAC97 *ac97{nullptr};
    PxaDma *dma{nullptr};
    struct UartDmaLine { PxaDma *dma; uint8_t rxRequest; };  // PXA27x UART DMA wiring
    UartDmaLine uartDma[3]{};
    PxaI2s *i2s{nullptr};
    PxaI2c *i2c{nullptr};
    PxaIc *ic{nullptr};

    PxaMemCtrlr *memCtrl{nullptr};
    PxaPwrClk *pwrClk{nullptr};
    PxaI2c *pwrI2c{nullptr};
    PxaPwm *pwm[4]{nullptr, nullptr, nullptr, nullptr};
    PxaTimr *tmr{nullptr};
    PxaMmc *mmc{nullptr};
    PxaRtc *rtc{nullptr};
    PxaLcd *lcd{nullptr};
    ArmRam *sram{nullptr};
    ArmRam *ramMirror{nullptr};  // mirror for ram termination
    Device *dev{nullptr};
    Keypad *kp{nullptr};

    VSD *vSD{nullptr};

    MemoryBuffer bufferNand{};
    MemoryBuffer bufferLcd{};
    MemoryBuffer bufferSram{};

    union {
        // 25x/26x
        struct {
            Pxa255dsp *dsp;
            Pxa255Udc *udc1;
        };
        // PXA27x
        struct {
            Pxa270wmmx *wmmx;
            Pxa270Udc *udc2;
            PxaImc *imc;
            PxaKpc *kpc;
        };
        void *__zeroInit[4]{nullptr};
    };
};

#endif  // _SOC_PXA_H_
