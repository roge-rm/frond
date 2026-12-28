#ifndef FROND_SOC_TUNGSTEN_T_H
#define FROND_SOC_TUNGSTEN_T_H

#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "IrKeyboard.h"
#include "SoC.h"
#include "UsbHostHooks.h"
#include "pace_patch.h"
#include "soc_OMAP1510.h"
#include "syscall_dispatch.h"

class SocTungstenT final : public SoC, public RomPace {
   public:
    explicit SocTungstenT(const uint8_t* nor, DeviceType5 device = deviceTypeTungstenT);
    ~SocTungstenT();

    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override { return deviceProfile5(device)->defaultDisplay; }
    uint64_t CoreHz() const override { return board.cpuHz; }
    uint64_t GetTime() override;
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    void Reset() override;
    void HardReset() override;
    // The Palm Universal Wireless Keyboard on the infrared port, refused while a host infrared link has it.
    bool KeyboardAttached() const override { return irKeyboard.Attached(); }
    void AttachKeyboard(bool value) override;
    bool KeyboardKey(uint8_t code, bool down) override;
    void ReleaseKeyboard() override { irKeyboard.ReleaseAll(); }
    bool HeadphonesSupported() const override { return board.jack; }
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool in) override;
    bool SetTreoMessaging(std::shared_ptr<frondRadio::MessagingRouter> router,
                          std::shared_ptr<frondRadio::MmsService> mms, std::string_view number,
                          frondRadio::MessagingCapabilities capabilities);
    std::string PhoneState() const;
    bool SetPhonePower(bool on);
    bool SetPhoneSim(bool in);
    bool SetPhoneSignal(unsigned signal);

    // The Treo 600's ringer switch, on at silent.
    bool HoldSwitchSupported() const override { return board.treo600; }
    bool HoldSwitchOn() const override { return machine->silent(); }
    bool SetHoldSwitch(bool on) override;
    bool TreoKeyboardLight() const { return lcdOn && machine->keyboardLight(); }
    bool BatterySupported() const override { return board.battery; }
    bool SetBattery(const BatteryPower& value) override;
    bool SliderOpen() const;
    void SetSliderOpen(bool open);
    bool Save() override;
    bool Load(size_t size, void* data) override;
    Buffer GetRomData() override { return {norBytes, firmware.data()}; }
    Buffer GetMemoryData() override { return {ramSize, machine->sdram()}; }
    // Guest calls go through the ROM's own PACE (paceDiscoverZodiac), which isn't patched.
    bool GuestServicesSupported() const override { return paceSites.entry != 0; }
    bool PrepareM68kSupport() override;
    bool RunToPaceSyscall(uint16_t trap, uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    bool ExecuteInjected(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    const ZodiacPaceSites& PaceSites() const override { return paceSites; }
    bool GuestCallPending() const override { return guestCall; }
    bool GuestRegisters(uint32_t (&registers)[16], uint32_t* cpsr = nullptr) const override;
    bool SetGuestRegister(unsigned reg, uint32_t value) override;
    bool ReadGuest(uint32_t address, void* data, uint32_t size) override;
    bool WriteGuest(uint32_t address, const void* data, uint32_t size) override;
    void SetTrap0Hook(std::function<bool()> hook) override { trap0Hook = std::move(hook); }
    bool SkipTrap0Callout() override { return SetGuestRegister(15, paceSites.trap0Site + 4); }
    bool WakeIdle() override;
    void DumpMMU() override;
    void JamKey(KeyId key, uint32_t durationMsec) override;
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override;
    void ResetPendingFrame() override {}
    void SuspendTimerInterrupts(bool) override {}
    bool LcdEnabled() override { return lcdOn; }
    HostUartPort* SerialHostPort() override;
    HostInfraredPort* InfraredHostPort() override;
    bool SetBluetooth(const std::string& path, std::string& error) override;
    std::string BluetoothState() override { return machine->bluetoothState(); }
    UsbDevicePort GetUsbPort() { return machine->usbPort(); }
    void SetUsbCable(bool attached);
    bool UsbCableAttached() const { return usbCable; }
    bool UsbHostIoPaused() const { return serialCheckpoints || Halted() || PowerSleeping(); }
    void SetUsbHostHooks(const UsbHostHooks* hooks) { usbHost = hooks ? *hooks : UsbHostHooks{}; }
    void SetSdWriteProtect(bool on) override;
    bool PowerSleeping() const override { return machine->powerSleeping(); }
    AudioInputDemand MicrophoneDemand() override { return machine->microphoneDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override;
    void SetCameraSource(const CameraSource* source);
    void SetAudioOutputFenced(bool fenced) override {
        outputFenced = fenced;
        OnSetAudioQueue(audioQueue);
    }
    // A capture takes the sound in the host's place.
    bool SetPcmCapture(const std::string& path) override;
    std::string PcmCaptureSummary() const override;
    bool EnableFast();
    bool Halted() const { return machine->stopped(); }
    std::string StopText() const;

   protected:
    std::function<void()> CapturePeripheralInput() override;
    void BeginSerialCheckpoint() override;
    void EndSerialCheckpoint() override;
    void OnSetFramebufferDirty() override { redraw = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override;
    void OnSetPcmOutputEnabled() override { OnSetAudioQueue(audioQueue); }
    void OnSetPcmSuspended() override { OnSetAudioQueue(audioQueue); }
    void OnSdInsert() override;
    void OnSdRemount() override;
    void OnSdEject() override;

   private:
    struct SerialPort;
    struct InfraredPort;
    void AttachMachine(bool checkpoint = false);
    void RestorePeripheralLinks(bool checkpoint);
    std::unique_ptr<Omap1510> NewMachine();
    uint64_t ServiceUsb(uint64_t cycle);
    void ServiceKeyboard();
    void DisarmMicrophone();
    void FenceMicrophone(bool on);
    void PumpInput(uint64_t now);
    void DrainCapture();
    void ReleaseInput();
    void SetKey(KeyId key, bool down);
    bool RunToStop(const uint32_t* stops, unsigned count, bool leave, uint64_t end);
    bool AccessGuest(uint32_t address, void* data, uint32_t size, bool write);

    static constexpr unsigned width = Omap1510::screenWidth, height = Omap1510::screenHeight;  // the largest screen
    const DeviceType5 device;
    const Omap1510Board& board;
    const uint32_t flashVirtualBase;
    const size_t norBytes;
    std::vector<uint8_t> firmware;
    // The ROM the Treo 600's boot code unpacks from its flash and runs at flashVirtualBase. The others run the flash.
    std::vector<uint8_t> unpackedRom;
    const std::vector<uint8_t>& Rom() const { return board.treo600 ? unpackedRom : firmware; }
    std::unique_ptr<Omap1510> machine;
    std::unique_ptr<SerialPort> serialPort;
    std::unique_ptr<InfraredPort> infraredPort;
    UsbHostHooks usbHost{};
    unsigned serialCheckpoints = 0;
    IrKeyboard irKeyboard;
    bool usbCable = false, sdProtected = false, headphones = false;
    std::array<uint16_t, width * height> rgb565{};
    std::array<uint32_t, width * height> pixels{};
    Omap1510::LcdFrame lastFrame;
    std::array<uint64_t, keyIdCount> keyNextEdge{};
    uint64_t optionSettled{};
    Omap1510::Access fault{};
    AudioInputSource microphone{};
    unsigned microphoneFences = 0;
    CameraSource camera{};
    AudioQueue* captureQueue = nullptr;
    std::FILE* capture = nullptr;
    uint64_t captureFrames = 0, captureLoud = 0;
    unsigned capturePeak = 0;
    bool microphoneDisarmPending = false;
    uint64_t nextPen{}, nextInput{}, nextFrame{}, cycleRemainder{};
    bool redraw{true}, lcdOn{}, fast{}, outputFenced{};
    // The ROM PACE's sites at their running (MMU) addresses, found in the image at construction.
    ZodiacPaceSites paceSites{};
    std::function<bool()> trap0Hook;
    bool paceMapped{}, guestCall{};
};

#endif
