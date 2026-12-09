#ifndef FROND_SOC_TUNGSTEN_T_H
#define FROND_SOC_TUNGSTEN_T_H

#include <array>
#include <memory>
#include <vector>

#include "SoC.h"
#include "UsbHostHooks.h"
#include "soc_OMAP1510.h"

class SocTungstenT final : public SoC {
   public:
    explicit SocTungstenT(const uint8_t* nor, DeviceType5 device = deviceTypeTungstenT);
    ~SocTungstenT();

    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_320x320; }
    uint64_t CoreHz() const override { return Omap1510::cpuHz; }
    uint64_t GetTime() override;
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    void Reset() override;
    void HardReset() override;
    bool SliderOpen() const;
    void SetSliderOpen(bool open);
    bool Save() override;
    bool Load(size_t size, void* data) override;
    Buffer GetRomData() override { return {firmware.size(), firmware.data()}; }
    Buffer GetMemoryData() override { return {ramSize, machine->sdram()}; }
    bool GuestServicesSupported() const override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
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
    void SetAudioOutputFenced(bool fenced) override {
        outputFenced = fenced;
        OnSetAudioQueue(audioQueue);
    }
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
    void AttachMachine();
    void RestorePeripheralLinks(bool checkpoint);
    uint64_t ServiceUsb(uint64_t cycle);
    void DisarmMicrophone();
    void FenceMicrophone(bool on);
    void PumpInput(uint64_t now);
    void ReleaseInput();
    void SetKey(KeyId key, bool down);

    static constexpr unsigned width = Omap1510::screenWidth, height = Omap1510::screenHeight;
    const DeviceType5 device;
    std::vector<uint8_t> firmware;
    std::unique_ptr<Omap1510> machine;
    std::unique_ptr<SerialPort> serialPort;
    std::unique_ptr<InfraredPort> infraredPort;
    UsbHostHooks usbHost{};
    unsigned serialCheckpoints = 0;
    bool usbCable = false, sdProtected = false;
    std::array<uint16_t, width * height> rgb565{};
    std::array<uint32_t, width * height> pixels{};
    std::array<uint64_t, keyIdCount> keyNextEdge{};
    Omap1510::Access fault{};
    AudioInputSource microphone{};
    unsigned microphoneFences = 0;
    bool microphoneDisarmPending = false;
    uint64_t nextPen{}, nextInput{}, nextFrame{}, cycleRemainder{};
    bool redraw{true}, lcdOn{}, fast{}, outputFenced{};
};

#endif
