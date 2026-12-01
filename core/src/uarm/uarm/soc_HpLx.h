#pragma once

#include "SoC.h"
#include "hplx_machine.h"

class SocHpLx final : public SoC {
   public:
    explicit SocHpLx(std::vector<uint8_t> rom, bool emulatedTime, bool fastEngine);
    bool FastEngine() const { return machine.fastEngine(); }

    void Reset() override;
    void HardReset() override;
    bool Save() override;
    bool Load(size_t size, void* data) override;
    Buffer GetRomData() override;
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }

    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    uint64_t CoreHz() const override { return machine.clockHz(); }
    uint64_t GetTime() override;
    uint32_t Pc() { return machine.soc().cpu().registers().pc; }
    bool Halted() const { return machine.soc().busFault().has_value(); }
    std::string StopText() const;

    DeviceType5 GetDeviceType() override { return deviceTypeHp360lx; }
    DisplayMode GetDisplayMode() override { return deviceConfigurationDefaultDisplayMode(deviceTypeHp360lx); }
    bool LcdEnabled() override { return machine.displayActive(); }
    bool PowerSleeping() const override { return machine.soc().power() == Sh7707::Cpg::Power::standby; }
    bool PowerButtonSupported() const override { return false; }
    uint32_t* GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) override;
    void ResetPendingFrame() override;
    void JamKey(KeyId key, uint32_t durationMsec) override;

    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}

   protected:
    void OnSetFramebufferDirty() override {}
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override {}
    void OnSetPcmOutputEnabled() override {}
    void OnSetPcmSuspended() override {}
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}

   private:
    HpLx::Machine machine;
    const bool emulatedTime;
    std::vector<uint8_t> saved, grey;
    std::vector<uint32_t> pixels;
    uint32_t dirtyFirst{UINT32_MAX}, dirtyLast{};
    uint64_t enterRelease{}, enterRepeat{}, penRelease{}, jamRelease{};
    bool enterDown{}, penHeld{};

    void ClearInputAndFrame();
    void PumpInput();
    void SetEnter(bool down);
};
