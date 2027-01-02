#pragma once

#include "SoC.h"
#include "hplx_debugger.h"
#include "hplx_machine.h"

class SocHpLx final : public SoC {
   public:
    explicit SocHpLx(std::vector<uint8_t> rom, bool emulatedTime, bool fastEngine);
    ~SocHpLx();
    HostUartPort* SerialHostPort() override;
    HostInfraredPort* InfraredHostPort() override;
    bool HasCompactFlashSlot() const override { return true; }
    bool InsertCompactFlash(bool writeProtected) override;
    void EjectCompactFlash() override;
    bool CompactFlashInserted() const override;
    void SetCompactFlashWriteProtect(bool locked) override;
    bool SetPcCard(const std::string& type);
    bool SetCfInPcCard(bool value);
    bool CfInPcCard() const { return cfInPcCard; }
    std::string PcCardState() const;
    // A GDB server and fault history, for the machine's lifetime.
    bool StartDebugger(const Debug::Options& options, std::string& error);
    bool FastEngine() const { return machine.fastEngine(); }
    uint64_t BoardTicks() const { return machine.ticks(); }
    uint64_t RetiredInstructions() const { return machine.retiredInstructions(); }
    uint64_t JitInstructions() const { return machine.compiledInstructions(); }

    frondTools::Profiler* GuestProfiler() override { return &machine.profiler(); }
    bool EnableGuestChannel() override {
        machine.enableGuestChannel();
        return true;
    }

    frondTools::GuestJobs* GuestJobs() override { return machine.guestJobs(); }

    frondTools::TimedInput* TimedInput() override;
    bool TimedKey(KeyId key) const override;
    bool HostMarker(uint32_t id, uint32_t value) override;
    bool CheckpointsSupported() const override { return true; }
    std::shared_ptr<const void> TakeCheckpoint(std::string& why) override;
    bool RestoreCheckpoint(const void* saved, bool keepCard, std::string& why) override;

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
    bool PowerSleeping() const override { return machine.powerSleeping(); }
    uint64_t PowerWakes() const override { return wakes; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override;
    bool PenPanel(int& left, int& top, int& right, int& bottom) const override;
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
    void OnSetAudioQueue(AudioQueue*) override { UpdateAudioSink(); }
    void OnSetPcmOutputEnabled() override { UpdateAudioSink(); }
    void OnSetPcmSuspended() override { UpdateAudioSink(); }
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}

   private:
    struct SerialPort;
    struct InfraredPort;
    struct PcCard;
    HpLx::Machine machine;
    std::unique_ptr<HpLx::MachineDebugger> debugger;
    std::unique_ptr<SerialPort> serial;
    std::unique_ptr<InfraredPort> infrared;
    std::unique_ptr<PcCard> pcCard;
    const bool emulatedTime;
    std::vector<uint8_t> saved, grey;
    std::vector<uint32_t> pixels;
    uint32_t dirtyFirst{UINT32_MAX}, dirtyLast{};
    struct KeyHold {
        uint64_t nextChange{}, jamRelease{};
        bool down{};
    };
    std::array<KeyHold, hp360lxKeyCount + 1> keys{};
    uint64_t cfEpoch{};
    bool cfInPcCard{};
    unsigned CfSocket() const {
        return cfInPcCard ? HpLx::Machine::pcCardSocket : HpLx::Machine::compactFlashSocket;
    }
    uint64_t wakes{};
    uint64_t penRelease{};
    bool penHeld{};
    frondTools::TimedInput* timed{};  // Once the host asked for it
    uint64_t runStop{};  // Run steps up to this tick. A marker that starts timed input brings it closer.
    struct Checkpoint;

    void DeliverTimedInput();
    bool HostAttached() const;
    void SetKey(unsigned index, bool down);
    void ClearInputAndFrame();
    void PumpInput();
    void UpdateAudioSink();
};
