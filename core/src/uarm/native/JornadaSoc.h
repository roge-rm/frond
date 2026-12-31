#ifndef FROND_JORNADA_SOC_H
#define FROND_JORNADA_SOC_H

#include <bitset>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "SoC.h"
#include "sa1110_wince_machine.h"

class Jornada720Board;
class Jornada820Board;
namespace zaurus { class CollieBoard; }

class JornadaSoc final : public SoC {
   public:
    static std::unique_ptr<JornadaSoc> Create(DeviceType5 device, std::vector<uint8_t> firmware,
                                              uint32_t rtcStart, bool allowOther, std::string& error, bool fast = false);
    ~JornadaSoc();

    void Reset() override;
    void HardReset() override;
    void ForwardClock(uint64_t seconds) override;
    bool PowerSleeping() const override;
    uint64_t PowerWakes() const override { return wakes; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override;
    Attention GuestAttention() override;
    bool SetAlarmButton(bool down);
    bool HeadphonesSupported() const override;
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool inserted) override;
    bool HasCompactFlashSlot() const override { return true; }
    void SetSdWriteProtect(bool locked) override;
    bool InsertCompactFlash(bool writeProtected) override;
    void EjectCompactFlash() override;
    bool CompactFlashInserted() const override;
    void SetCompactFlashSwapOnLoad(bool allow) override;
    bool SetPcCard(const std::string& mode);
    std::string PcCardState();
    bool SetUsbMouse(bool attached);
    std::string UsbMouseState();

    bool Save() override;
    bool Load(size_t size, void* bytes) override;
    Buffer GetRomData() override { return {firmware.size(), firmware.data()}; }
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }
    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override;
    HostUartPort* SerialHostPort() override { return machine->serialPort(); }
    HostInfraredPort* InfraredHostPort() override { return machine->infraredPort(); }
    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}

    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    uint64_t CoreHz() const override { return machine->clockHz(); }
    uint64_t GetTime() override { return machine->nanoseconds(); }
    void SetHostTimeLimit(bool on) { hostTimeLimit = on; }
    bool Halted() const { return halted; }
    std::string StopText() const { return machine->stopText(); }
    bool IsCollie() const { return device == deviceTypeZaurusCollie; }
    const char* PcLinkFirmwareError() const;
    Sa1110WinCeMachine& Machine() { return *machine; }

    void JamKey(KeyId key, uint32_t durationMsec) override;
    bool LcdEnabled() override;
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override;
    void ResetPendingFrame() override;

    void SetAudioOutputFenced(bool fenced) override { audioFenced = fenced; }
    AudioInputDemand MicrophoneDemand() override;
    void SetMicrophoneSource(const AudioInputSource* source) override;
    bool SetPcmCapture(const std::string& path) override;
    std::string PcmCaptureSummary() const override;

   protected:
    std::function<void()> CapturePeripheralInput() override;
    void OnSetFramebufferDirty() override { redraw = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override {}
    void OnSetPcmOutputEnabled() override {}
    void OnSetPcmSuspended() override {}
    void OnSdInsert() override;
    void OnSdRemount() override {}
    void OnSdEject() override;

   private:
    JornadaSoc(DeviceType5 device, std::vector<uint8_t> firmware, std::unique_ptr<Sa1110WinCeMachine> machine);
    bool Is820() const { return device == deviceTypeHpJornada820; }
    Jornada720Board& Board720();
    Jornada820Board& Board820();
    zaurus::CollieBoard& BoardCollie();
    unsigned ScanForKey(KeyId key) const;
    bool SetPen(unsigned x, unsigned y, bool down);
    void StateChanged(bool loaded);
    void PumpInput();
    void PumpPen();
    void PumpPointer();
    bool SetScan(unsigned scan, bool down);
    void PushAudio(uint32_t frame);

    DeviceType5 device;
    std::vector<uint8_t> firmware, saved;
    std::unique_ptr<Sa1110WinCeMachine> machine;
    uint64_t wakes = 0;
    bool halted = false, hostTimeLimit = true, headphones = false, usbMouse = false;

    struct Jam { unsigned scan; uint64_t until; };
    struct Input {
        std::bitset<128> keys;
        std::bitset<2> collieOnKeys;
        std::vector<Jam> jams;
        unsigned releaseFrom = 128;
        bool left = false, right = false, releasePointer = false;
        bool penDown = false;
        unsigned x = 0, y = 0;
        uint64_t penDownAt = 0;
    } input;

    std::vector<uint16_t> scan, screen;
    std::vector<uint32_t> pixels;
    uint64_t nextFrame = 0;
    unsigned lastBacklight = 0;
    int lastContrast = 0;
    uint32_t dirtyFirst = UINT32_MAX, dirtyLast = 0;
    bool redraw = true, panelWasOn = false;

    const AudioInputSource* microphone = nullptr;
    bool audioFenced = false;
    std::FILE* capture = nullptr;
    uint64_t captureFrames = 0, captureLoud = 0;
    unsigned capturePeak = 0;
};

#endif
