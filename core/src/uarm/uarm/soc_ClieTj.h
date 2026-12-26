#ifndef FROND_SOC_CLIETJ_H
#define FROND_SOC_CLIETJ_H

#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "SoC.h"
#include "UsbDevicePort.h"
#include "UsbHostHooks.h"
#include "imx1_boot_probe.h"
#include "device_type5.h"
#include "imx1_clie_frame.h"
#include "imx1_clie_i2c.h"
#include "mmiodev_MemoryStickController.h"
#include "clie_tj_audio.h"
#include "clie_tj_camera.h"
#include "clie_tj_wifi.h"
#include "syscall_dispatch.h"
#include "zodiac_input.h"

// The machine's options, with nothing pressed, no stick in and no cable. A saved state only loads into a machine
// made with these.
Imx1ProbeOptions clieTjMachineOptions(DeviceType5 device, Imx1I2cBus* bus, uint32_t ramBytes);

// How a model is wired: the port C pin of the HotSync key, the jog wheel's clock and direction pins, the pins that
// are low on external power, and whether it has the codec and the companion chip.
struct ClieTjWiring {
    uint32_t hotSyncPin;
    unsigned jogPort;
    uint32_t jogClock, jogDirection;
    unsigned powerPort;
    uint32_t powerPins;
    bool codec, asic, wifi;
    // The port B pin of the Hold slider, low with Hold on, or 0 where it isn't known.
    uint32_t holdPinB;
};
const ClieTjWiring& clieTjWiring(DeviceType5 device);

// The inputs of a CLIÉ TJ: matrix keys by their Imx1ClieBoard bit, then the HotSync key.
constexpr unsigned clieTjHotSyncControl = 9;
constexpr int clieTjControlFor(KeyId key) {
    switch (key) {
        case keyIdHard1: return 0;
        case keyIdHard2: return 1;
        // ASSUMPTION "CLIÉ TJ arrow keys": the ROM names the two keys between the application keys up and down.
        case keyIdUp:
        case keyIdLeft: return 2;
        case keyIdHard3: return 3;
        case keyIdJogPress: return 5;
        case keyIdPower: return 6;
        case keyIdHard4: return 7;
        case keyIdDown:
        case keyIdRight: return 8;
        case keyIdHotSync: return clieTjHotSyncControl;
        default: return -1;
    }
}

// What the converter answers for the pen at screen pixel x, y, and for a battery level (DAL 0xece8 and 0xf324).
Imx1ClieBoard::Samples clieTjSamples(int x, int y, unsigned batteryPercent);

// The Sony CLIÉ TJ25, TJ27, TJ35 and TJ37 on the guarded i.MX1 machine the Zodiac runs on, with Imx1ClieBoard's parts. The flash image
// is built from the split ROM archive (clie_hhe_import.h); a session keeps the archive.
class SocClieTj : public SoC, public RomPace, private MemoryStickSlot {
   public:
    static constexpr uint32_t romBase = 0x20000000;
    // nullptr with the reason in error when the ROM can't run.
    static SocClieTj* Create(DeviceType5 device, const uint8_t* archive, size_t archiveSize, std::vector<uint8_t> image,
                             std::string& error);
    ~SocClieTj();

    void Reset() override;
    // Turns Hold off and holds the power key through the reset, which the ROM answers with its Erase all data screen.
    void HardReset() override;
    bool HardResetSupported() const override { return true; }
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    void SetClockMultiplier(uint32_t num, uint32_t den) override;

    // Guest calls through the ROM's PACE, as on the Zodiac (soc_IMX1.h).
    bool RunToPaceSyscall(uint16_t trap, uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    bool ExecuteInjected(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    void SetTrap0Hook(std::function<bool()> hook) override { trap0Hook = std::move(hook); }
    bool SkipTrap0Callout() override { return SetGuestRegister(15, paceSites.trap0Site + 4); }
    bool WakeIdle() override { return false; }
    const ZodiacPaceSites& PaceSites() const override { return paceSites; }
    bool GuestCallPending() const override { return guestCall; }
    bool GuestRegisters(uint32_t (&registers)[16], uint32_t* cpsr = nullptr) const override {
        return imx1MachineRegisters(machine, registers, cpsr);
    }
    bool SetGuestRegister(unsigned reg, uint32_t value) override { return imx1MachineSetRegister(machine, reg, value); }
    bool ReadGuest(uint32_t address, void* data, uint32_t size) override {
        return imx1MachineAccessMemory(machine, address, data, size, false);
    }
    bool WriteGuest(uint32_t address, const void* data, uint32_t size) override {
        return imx1MachineAccessMemory(machine, address, const_cast<void*>(data), size, true);
    }
    bool PrepareM68kSupport() override { return GuestServicesSupported(); }
    bool GuestServicesSupported() const override { return paceSites.syscallSite && paceSites.trap0Site; }

    bool Save() override;
    bool Load(size_t savestateSize, void* savestateData) override;
    Buffer GetRomData() override { return {.size = archive.size(), .data = archive.data()}; }
    Buffer GetSavestate() override { return {.size = saved.size(), .data = saved.data()}; }
    void DumpMMU() override {}
    void JamKey(enum KeyId key, uint32_t durationMsec) override;
    uint64_t GetTime() override;
    uint32_t* GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) override;
    void ResetPendingFrame() override { framePending = false; }
    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_320x320; }
    void SuspendTimerInterrupts(bool) override {}
    bool LcdEnabled() override;
    void ForwardClock(uint64_t seconds) override;
    bool BatterySupported() const override { return true; }
    // The pin itself holds the slider's place, so a saved state keeps it.
    bool HoldSwitchSupported() const override { return wiring.holdPinB; }
    bool HoldSwitchOn() const override;
    bool SetHoldSwitch(bool on) override;
    // The jack's switch, on the models with the codec.
    bool HeadphonesSupported() const override { return wiring.codec; }
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool in) override;
    Attention GuestAttention() override;
    MemoryStickController* GetMemoryStick() override { return stickSlot; }
    bool SetBattery(const BatteryPower& value) override;
    // The i.MX1's USB device controller, for UsbHostBridge. The host ticks between run slices on GetTime's clock.
    UsbDevicePort GetUsbPort();
    void SetUsbCable(bool attached) { usbCable = attached; ApplyUsbCable(); ApplyBattery(); }
    bool UsbCableAttached() const { return usbCable; }
    void SetUsbHostHooks(const UsbHostHooks* hooks) { usbHostHooks = hooks ? *hooks : UsbHostHooks{}; }
    bool UsbHostIoPaused() const { return halted || PowerSleeping(); }
    bool PowerSleeping() const override { return imx1MachineSystemStopped(machine); }
    uint64_t PowerWakes() const override { return wakes; }

    // UART2 with the transceiver.
    HostInfraredPort* InfraredHostPort() override;
    void BeginSerialCheckpoint() override { ++serialCheckpoints; }
    void EndSerialCheckpoint() override { if (serialCheckpoints) --serialCheckpoints; }

    // The host picture source of the TJ27's and TJ37's camera, nullptr for the test pattern.
    void SetCameraSource(const CameraSource* source) { camera.setSource(source); }
    // Pictures the camera has sent (tools).
    uint64_t CameraPictures() const { return camera.pictures(); }

    // The wireless LAN card of a TJ37, null on the others (tools).
    const ClieTjWifi* Wifi() const { return wifi.get(); }

    // Exact or Fast, between Run calls only. False on a stopped machine.
    bool SetFastEngine(bool fast) { return imx1MachineSetFastEngine(machine, fast); }
    bool FastEngine() const { return imx1MachineFastEngine(machine); }
    // Pictures drawn so far (tools).
    uint64_t PictureDraws() const { return scan.draws(); }
    Imx1MachineCheapStatus Status() const { return imx1MachineGetStatus(machine); }
    uint64_t JitRetired() const { return imx1MachineJitRetired(machine); }
    uint64_t MemoryHash() const { return imx1MachineMemoryHash(machine); }
    bool Halted() const { return halted; }
    // Why a halted machine stopped, in one line. Empty while it runs.
    std::string StopText() const;
    // Off, a run always reaches its guest time however busy the host is (tools).
    void SetHostTimeLimit(bool on) { hostTimeLimit = on; }

   protected:
    void OnSetFramebufferDirty() override { redraw = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(struct AudioQueue* queue) override { pcm.queue = queue; }
    void OnSetPcmOutputEnabled() override { pcm.enabled = pcmEnabled; }
    void OnSetPcmSuspended() override { pcm.suspended = pcmSuspended; }
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}
    std::function<void()> CapturePeripheralInput() override;

   private:
    explicit SocClieTj(DeviceType5 type);
    struct InputPort;
    struct InfraredPort;
    void ApplyUartLines();
    void PumpInput();
    void PumpJog();
    void StateChanged();
    void ApplyBattery();
    // The dock connector's ID on the converter's AUX input. The DAL's dock call takes 0x5e to 0x74 in the top 8 bits as
    // a USB cradle and 0xf3 up as no dock.
    uint16_t DockId() const { return usbCable ? 0x690 : 0xfff; }
    void ApplyUsbCable() { if (!halted) imx1MachineSetClieUsbCable(machine, usbCable); }
    void TickUsbHost();
    uint64_t UsbHostDue(uint64_t ticks);
    bool UsbHostEventPending();
    // The stick's switch on PB8, low with one in.
    void ApplyStick();
    void ServiceWifi();

    MemoryStickCard* classicMemoryStick() override;
    MemoryStickProCard* memoryStickProCard() override;
    bool memoryStickInserted() const override;
    bool attachMemoryStick(std::unique_ptr<MemoryStickCard>&& card, bool inserted) override;
    bool attachMemoryStickPro(MsProStore&& store, bool inserted, bool writeProtected) override;
    bool setMemoryStickInserted(bool inserted) override;
    void detachMemoryStick() override;
    void swapMemoryStickOnLoad(bool swap) override;
    void finishMemoryStickSwap() override { ApplyStick(); }
    bool LightOn() const;
    bool RunToStop(uint64_t ticks);
    void EndGuestCall();
    bool SetPins(unsigned port, uint32_t values, uint32_t mask);

    const DeviceType5 device;
    const ClieTjWiring& wiring;
    std::vector<uint8_t> archive, rom, saved, powerOn;
    Imx1ClieI2c i2c;
    ClieTjCamera camera{i2c};
    std::unique_ptr<ClieTjWifi> wifi;
    std::unique_ptr<Imx1MemoryStick> stick;
    MemoryStickController* stickSlot = msCtrlrInitForSlot(*this);
    Imx1Machine* machine{nullptr};
    bool halted{false}, hostTimeLimit{true}, wasStopped{false};
    uint64_t wakes{0}, creditRemainder{0};
    ZodiacPaceSites paceSites{};
    bool guestCall{false};
    std::function<bool()> trap0Hook;

    // The picture as last drawn. It is brought up to date when asked for and handed over when it differs.
    Imx1ClieScan scan;
    bool framePending{false}, redraw{true};

    ClieTjPcmSink pcm;
    std::unique_ptr<InfraredPort> infraredPort;
    unsigned serialCheckpoints{0};
    bool usbCable{false}, headphones{false};
    UsbHostHooks usbHostHooks{};

    // Expires with the machine, for a checkpoint that outlives it.
    std::shared_ptr<int> checkpointLifetime = std::make_shared<int>(0);
    ZodiacInput input;
    int penX{0}, penY{0};
    // Jog notches still to turn (true is up), and where the wheel is in the one being turned.
    std::deque<bool> jogNotches;
    unsigned jogPhase{0};
    uint64_t jogNext{0};
};

#endif
