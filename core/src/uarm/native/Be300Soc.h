#pragma once

#include "SoC.h"
#include "camera_input.h"
#include <memory>
#include <vector>

namespace frondDevice { class SerialLink; }
struct Be300Board;
class MipsCpu;

class Be300Soc final : public SoC {
   public:
    using Bytes = std::vector<uint8_t>;
    static std::unique_ptr<Be300Soc> Create(const Bytes& rom, const Bytes& nand, bool fast);
    static std::unique_ptr<Be300Soc> ForRestore(const Bytes& rom, bool fast);
    ~Be300Soc();
    Be300Board& Board();
    // Plug on the machine thread. The host owns the returned byte stream.
    std::shared_ptr<frondDevice::SerialLink> OpenDock(bool usb);
    void UnplugDock();
    MipsCpu& Cpu();
    void SetCompactFlashSwapOnLoad(bool allow) override { cfSwapOnLoad = allow; }
    bool HasCompactFlashSlot() const override { return true; }
    bool InsertCompactFlash(bool protect) override;
    void EjectCompactFlash() override;
    bool CompactFlashInserted() const override;
    bool AccessoryInserted() const;
    bool CardCommand(const std::string& command, const std::string& arg, std::string& result);
    bool CameraInput(const CameraSource* source);
    void Reset() override;
    void HardReset() override;
    void ForwardClock(uint64_t seconds) override;
    bool PowerSleeping() const override;
    uint64_t PowerWakes() const override { return wakes; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override;
    bool Save() override;
    bool Load(size_t size, void* bytes) override;
    Buffer GetRomData() override;
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }
    DeviceType5 GetDeviceType() override { return deviceTypeCasioBe300; }
    DisplayMode GetDisplayMode() override;
    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    uint64_t CoreHz() const override;
    uint64_t GetTime() override { return ns; }

    void JamKey(KeyId, uint32_t) override;
    bool LcdEnabled() override;
    uint32_t* GetPendingFrame(uint32_t&, uint32_t&) override;
    void ResetPendingFrame() override { dirtyFirst = 320; dirtyLast = 0; }

   protected:
    void OnSetFramebufferDirty() override { redraw = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override;
    void OnSetAudioQueue(AudioQueue*) override { SyncAudio(); }
    void OnSetPcmOutputEnabled() override { SyncAudio(); }
    void OnSetPcmSuspended() override { SyncAudio(); }
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}

   private:
    void PumpInput();
    void SetKey(KeyId, bool);
    void SyncAudio();
    uint64_t keyUntil[keyIdKeyboard + 7]{}, penUntil{}, nextFrame{};
    uint32_t pixels[240 * 320]{}, dirtyFirst{320}, dirtyLast{};
    bool redraw{true}, panel{};
    explicit Be300Soc(bool fast);
    struct Machine;
    std::unique_ptr<Machine> machine;
    Bytes saved;
    bool fast;
    bool cfSwapOnLoad{};
    uint64_t ns{}, fraction{}, wakes{}, releasePower{}, rtcFraction{};
};
