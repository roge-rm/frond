#ifndef FROND_SOC_S3C2442_H
#define FROND_SOC_S3C2442_H

#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "SoC.h"
#include "UsbDevicePort.h"
#include "UsbHostHooks.h"
#include "net/WifiRouter.h"
#include "net/ActiveSyncSerial.h"
#include "net/DesktopLink.h"
#include "s3c2442_machine.h"
#include "s3c2442_pen.h"
#include "s3c_nand_store.h"
#include "zodiac_audio.h"

class Rx5915Board;
struct Rx5915Loader;

// The HP iPAQ rx1950 in the normal runtime: the S3C2442 machine (s3c2442_machine.h) with the rx1950's
// board (rx1950_board.h, rx1950_power.h). Windows Mobile, so no PACE or guest calls. The bootloader
// (CEBL.nbf) is the session's NOR; the 64 MB NAND, which the loader and OS run from, is a uARM NAND, so
// sessions keep it as their NAND file. One per process, as the CPU is.

// HP's firmware (rx1950Cebl5 and rx1950Ceos5) by size and CRC-32, as the core has no SHA-256. CEBL.nbf is required, CEOS.nbf only recognised;
// the desktop checks the SHA-256 at import.
bool rx1950IsCebl(const uint8_t* data, size_t size);
bool rx1950IsCeos(const uint8_t* data, size_t size);

class SocS3C2442 : public SoC {
   public:
    // cebl is CEBL.nbf. flash is the whole NAND, data then spare per page (rx1950NandImage), taken over
    // and given back with delete[]; null when a session's NAND file is attached after (frondNand::attachFile).
    // battery sets the AC and charge pins before the machine starts, so a start on the charger raises no EINT2.
    // anyFirmware accepts any CEBL that fits the reserved blocks, not only HP's.
    // nullptr with the reason in error when it can't run.
    static SocS3C2442* Create(const uint8_t* cebl, size_t size, uint8_t* flash, size_t flashSize, std::string& error,
                              const BatteryPower& battery = {}, bool anyFirmware = false);
    // The HP iPAQ rx5915 (rx5915_board.h) on the same machine. dump is its OS disk, for a new machine's flash; id is
    // the flash's 16-byte unique ID, a new random one when null. With no dump the machine has an empty flash and waits
    // for a session's flash and state. ROM data is the kernel region, which the loader stand-in starts.
    // Its battery, sound and UART host ports aren't connected yet.
    static SocS3C2442* CreateRx5915(Rx5915Loader loader, const uint8_t* dump, size_t size,
                                    const std::array<uint8_t, 16>* id, std::string& error);
    // The rx5915's board, null on the rx1950.
    Rx5915Board* Rx5915() const { return rx5915.get(); }
    bool AnyFirmware() const override { return anyFirmware; }

    void Reset() override;
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    void SetClockMultiplier(uint32_t num, uint32_t den) override;
    uint64_t CoreHz() const override;
    // The rx5915's full clock while a USB sync runs or the guest still has to see the cable go.
    uint64_t MinimumHz() override;
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    bool Save() override;
    bool Load(size_t savestateSize, void* savestateData) override;
    Buffer GetRomData() override { return {.size = rom.size(), .data = rom.data()}; }
    Buffer GetSavestate() override { return {.size = saved.size(), .data = saved.data()}; }
    void DumpMMU() override {}
    void JamKey(enum KeyId key, uint32_t durationMsec) override;
    bool PrepareM68kSupport() override { return false; }
    bool GuestServicesSupported() const override { return false; }
    // A clean boot: the user store's NAND blocks erased (from the first block rx1950UserStoreBlockFromMbr finds), then a power-on reset with
    // SDRAM cleared. WM5 formats the empty store and starts as from a new import (welcome, alignment, setup).
    void HardReset() override;
    bool HardResetSupported() const override { return true; }
    bool InstallsToCard() const override { return true; }
    uint16_t LoaderLanguage() const override;
    bool EnglishLanguage() const override;
    uint64_t GetTime() override { return machine->nanoseconds(); }
    uint32_t* GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) override;
    void ResetPendingFrame() override { lcdView.reset(); }
    Attention GuestAttention() override;
    DeviceType5 GetDeviceType() override { return rx5915 ? deviceTypeRx5915 : deviceTypeRx1950; }
    DisplayMode GetDisplayMode() override { return rx5915 ? DisplayMode::mode_320x240 : DisplayMode::mode_240x320; }
    unsigned GuestOrientation() override;
    void SuspendTimerInterrupts(bool) override {}
    bool LcdEnabled() override;
    // The battery reaches the guest through AIN0 and the AC and charge pins, set again after every load and reset.
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override;
    // The RTC on by the time a session was closed (rx1950RtcForward).
    void ForwardClock(uint64_t seconds) override;
    // The headphone jack (GPG12 on the rx1950, GPG6 on the rx5915), put back after every load and reset like the
    // battery.
    bool HeadphonesSupported() const override { return true; }
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool in) override;
    bool SetPcmCapture(const std::string& path) override;
    std::string PcmCaptureSummary() const override;
    bool PowerSleeping() const override { return machine->asleep(); }
    // The microphone feeds the UDA1380's ADC. A sleep, reset or load disarms the source (a fresh load stays
    // disarmed) and the host re-arms capture from MicrophoneDemand. An InputCheckpoint fences it meanwhile.
    AudioInputDemand MicrophoneDemand() override { return machine->microphoneDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override;
    std::function<void()> CapturePeripheralInput() override;
    void SetSdWriteProtect(bool on) override;
    // A load found another card (or none) in the store than the one the state had in: the slot is empty and the
    // card in the store goes in later as a new one.
    bool CardSwappedOnLoad() const { return cardSwapped; }

    // Exact (the interpreter with the cache models) or Fast (the JIT and lean path). Between Run calls only.
    bool SetFastEngine(bool fast) { return machine->setFastEngine(fast); }
    bool FastEngine() const { return machine->fastEngine(); }
    // Run stops after about 12 ms of host time even short of the time asked for, so the app keeps up.
    void SetHostTimeLimit(bool on) { hostTimeLimit = on; }
    // How long the host held the pen or a key is taken from the guest's clock (emulated time, where replays
    // run in guest time) instead of the host's.
    void SetInputGuestTime(bool on) { inputGuestTime = on; }
    bool Halted() const { return halted; }
    std::string StopText() const { return halted ? machine->stopText() : std::string(); }
    S3c2442Machine& Machine() { return *machine; }

    // The sync connector's serial port (UART0, rx1950SerialUart) and the infrared port (UART2 in IrDA mode)
    // for HostSerial and HostInfrared. A host on the serial port is a serial cable in: the cable sense (GPF6)
    // goes high while one is attached. Bytes from the host reach the UART at its bit rate, on guest time.
    HostUartPort* SerialHostPort() override;
    HostInfraredPort* InfraredHostPort() override;
    void BeginSerialCheckpoint() override;
    void EndSerialCheckpoint() override;
    // The rx5915's Bluetooth.
    bool SetBluetooth(const std::string& path, std::string& error) override;
    std::string BluetoothState() override;
    // The USB device controller as a UsbDevicePort, for UsbHostBridge. The bridge's cable is VBUS on GPG5, GPJ6 on the rx5915.
    // Hooks tick on GetTime's clock at their wake times, in the run loop (HostService).
    UsbDevicePort GetUsbPort();
    void SetUsbHostHooks(const UsbHostHooks* hooks) { usbHostHooks = hooks ? *hooks : UsbHostHooks{}; }
    bool SetUsbCable(bool attached);
    void ReplugUsbCable(bool attached);  // the same with a waiting sync left running
    std::shared_ptr<frondSync::ActiveSyncSession> StartActiveSync(bool listApplications = false);
    // A sync here has sent a password. From then on raw traces leave out what the guest gets, as it can still be
    // in a queue after the sync has gone.
    bool PasswordGiven();
    bool ActiveSyncRunning() const;
    void StopActiveSync();
    frondSync::ActiveSyncSession* ActiveSync() const { return activeSync.get(); }
    bool StartSerialActiveSync();
    bool StopSerialActiveSync();
    bool UsbCableAttached() const { return machine->usbVbus(); }
    // The earliest guest time the cable may go in again after it went out (0: any time).
    uint64_t UsbPlugReadyAt() const;
    bool UsbHostIoPaused() const { return halted || serialCheckpoints || PowerSleeping(); }
    // The desktop behind the USB cable's RNDIS link (UsbHostBridge's ethernet hooks, a DesktopLink): made at the
    // first poll, dropped at a reset or load, left alone while the network is frozen for a checkpoint.
    void UsbEthernetOut(const uint8_t* frame, size_t size, uint64_t now);
    void UsbEthernetPoll(uint64_t now, const uint8_t* mac, uint32_t link);
    bool UsbEthernetIn(std::vector<uint8_t>& frame);
    // The desktop behind the cable when the guest's USB is a serial port, nullptr with no ActiveSync started.
    frondNet::ActiveSyncSerial* UsbSerialDesktop();
    // For a new link: the next UsbSerialDesktop is a new one. A sync that was connected over the old link ends.
    void DropUsbSerialDesktop() { usbSerialDesktop.reset(); }

   protected:
    void OnSetFramebufferDirty() override { redraw = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(struct AudioQueue*) override {}
    void OnSetPcmOutputEnabled() override {}
    void OnSetPcmSuspended() override {}
    void OnSdInsert() override;
    void OnSdRemount() override {}
    void OnSdEject() override;

   private:
    SocS3C2442() = default;
    // The loader's work at power on and at a wake: eboot into SDRAM, the clocks and the pins it sets.
    void BootLoader();
    // Sound, serial, USB and Wi-Fi between the machine and the host.
    void ConnectMachine();
    const char* Name() const { return rx5915 ? "rx5915" : "rx1950"; }
    void PumpInput();
    // Host input on the board's own pins and touch panel. HoldKey is false for a key the board doesn't have.
    bool HoldKey(KeyId key, bool on);
    void SetKeyPin(S3cGpio::Port port, uint8_t bit, bool up);
    // The key on the case that gives a host key as it goes down or up.
    KeyId CaseKey(KeyId key, bool down);
    void SetPen(bool down, unsigned x, unsigned y);
    // After a load or reset (a watchdog reset too, from its hook): host input up, sound and frames again, and the
    // host side (RestartHost).
    void StateChanged();

    std::vector<uint8_t> rom, saved;
    bool anyFirmware = false;
    std::unique_ptr<S3c2442Machine> machine;
    std::unique_ptr<Rx5915Board> rx5915;
    std::unique_ptr<S3cNandFileStore> pages;
    MemoryBuffer nandPageBuffer{};
    // Disarms now, or when the last checkpoint fence ends.
    void DisarmMicrophone();
    unsigned checkpointFenceDepth{0};
    bool microphoneInvalidatePending{false}, wasAsleep{false};
    bool halted{false}, hostTimeLimit{true}, inputGuestTime{false};
    // Keys held through JamKey, released when the guest's time reaches untilNs.
    // The quarter turns each direction, in CaseKey's order, went down with.
    uint8_t padTurns[4]{};
    struct Jam { KeyId key; uint64_t untilNs; };
    std::vector<Jam> jams;
    S3cPenPacer pen;
    S3cKeyPacer keys;
    // The frame handed out, and its dirty rows since the last ResetPendingFrame.
    S3cLcdView lcdView;
    bool redraw{true};
    uint64_t scannedNs{0};  // guest time of the last LCD scan, and whether the LCD was on then
    bool scannedOn{false};
    unsigned scannedLight{255};  // the rx5915's backlight at that scan
    uint64_t frameCallNs{~uint64_t(0)};  // guest time of the last GetPendingFrame call
    // Guest ns Run still owes the main loop, as cycles.
    uint64_t creditRemainder{0};
    bool headphones{false};
    // The IIS frames as the speaker or headphones play them, to the host's 44100 Hz. Frames are made while
    // PCM output is off or suspended too, and only the push to the queue is skipped, so the stream is the same
    // either way.
    ZodiacAudioOutput sound;
    static void PushFrame(void* context, uint32_t frame);
    // pcm-capture: host frames as they're made, with counts for the summary.
    FILE* capture{nullptr};
    uint64_t captureFrames{0}, captureLoud{0};
    unsigned capturePeak{0}, captureRawPeak{0};
    uint32_t captureGainPeak{0};
    // The battery, headphones and SD slot on the board's pins, after a start, load or reset.
    void ApplyHostInputs();
    void ApplyCardPins();
    // After a load: the saved card carries on when the store has it, or the slot is left empty.
    void LoadCard();
    struct VSD* vsd{nullptr};
    bool sdProtect{false}, cardSwapped{false};
    // Frond's host network behind the emulated access point (machine->accessPoint): made on the first frame out,
    // polled on guest time in HostService, dropped at a reset or load. Left alone while the network is frozen for a
    // checkpoint.
    std::unique_ptr<frondNet::WifiRouter> router;
    std::unique_ptr<frondNet::DesktopLink> usbDesktop;
    std::unique_ptr<frondNet::ActiveSyncSerial> usbSerialDesktop;
    std::shared_ptr<frondSync::ActiveSyncSession> activeSync;
    bool passwordGiven{false};
    uint32_t usbDesktopLink{0};  // the RNDIS link number usbDesktop was made for
    void PollNetwork();

    struct SerialPort;
    struct SerialSync;
    struct InfraredPort;
    std::unique_ptr<SerialPort> serialPort;
    std::unique_ptr<SerialSync> serialSync;
    std::unique_ptr<InfraredPort> infraredPort;
    unsigned serialCheckpoints{0};
    // Host bytes into UART0 and UART2 at their bit rates, the USB host's ticks and Wi-Fi frames from the router, on
    // guest time: the machine calls HostService at machine->hostNextNs, which ScheduleHost sets, asleep too. Each
    // UART's next look is machine->hostUartNextNs (UINT64_MAX with no host), the router's machine->hostNetNextNs. RestartHost starts the host side again after a
    // load or reset.
    void HostService();
    void ScheduleHost(uint64_t late);
    void RestartHost();
    bool UartHasHost(unsigned channel) const;
    void PumpUart(unsigned channel, uint64_t t);
    // A load or reset made a new board: the host peers start again; the cable sense follows the serial host.
    void ApplyUartLines();
    void UartSent(unsigned channel, uint8_t byte);
    UsbHostHooks usbHostHooks{};
    void TickUsbHost(uint64_t t);
};

#endif
