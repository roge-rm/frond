#ifndef FROND_SOC_CLIE_HHE_H
#define FROND_SOC_CLIE_HHE_H

#include "SoC.h"
#include "UsbHostHooks.h"
#include "clie_hhe_import.h"
#include "ClieHheWait.h"

struct MemoryStickController;
namespace frondNet { class WifiRouter; }

class SocHhe final : public SoC {
   public:
    static SocHhe* Create(DeviceType5 device, const uint8_t* archive, size_t size,
                          clieHheFirmware::RomImage&& image, bool existing, bool repeatable,
                          std::string& error);
    static size_t NandBytes(DeviceType5 device);
    static uint32_t RamBytes(DeviceType5 device);
    ~SocHhe();

    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override;
    Buffer GetRomData() override;
    bool UpgradeNand();
    bool SetFastEngine(bool fast);
    bool GuestServicesSupported() const override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    uint64_t GetTime() override { return clock.elapsed; }
    uint64_t CoreHz() const override { return board->cpuHz(); }
    void DumpMMU() override;
    void JamKey(KeyId key, uint32_t durationMsec) override;
    void SuspendTimerInterrupts(bool) override {}
    void Reset() override;
    void HardReset() override;
    bool Save() override;
    bool Load(size_t size, void* data) override;
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override;
    void ResetPendingFrame() override;
    bool LcdEnabled() override;
    Attention GuestAttention() override { return board->attention(); }
    bool PowerSleeping() const override { return board->sleeping(); }
    uint64_t PowerWakes() const override { return powerWakes; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override;
    bool HoldSwitchSupported() const override { return true; }
    bool HoldSwitchOn() const override { return hold; }
    bool SetHoldSwitch(bool on) override;
    bool HeadphonesSupported() const override { return true; }
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool in) override;
    void ForwardClock(uint64_t seconds) override;
    void SetAudioOutputFenced(bool fence) override;
    AudioInputDemand MicrophoneDemand() override;
    void SetMicrophoneSource(const AudioInputSource* source) override;
    void SetCameraSource(const CameraSource* source);
    HostUartPort* SerialHostPort() override;
    HostInfraredPort* InfraredHostPort() override;
    bool SetBluetooth(const std::string& path, std::string& error) override;
    std::string BluetoothState() override;
    bool HasWifi() const;
    bool SetRemoteSample(bool connected, unsigned sample) { return board->setRemoteSample(connected, sample); }
    UsbDevicePort GetUsbPort() { return board->usbDevicePort(); }
    bool UsbCableAttached() const { return board->usbCableAttached(); }
    void SetUsbCable(bool attached) { board->setUsbCable(attached); }
    void SetUsbHostHooks(const UsbHostHooks* hooks) { usb = hooks ? *hooks : UsbHostHooks{}; }
    bool HasBluetooth() const { return bluetooth; }
    bool HasCompactFlashSlot() const override { return board->hasCompactFlash(); }
    bool CompactFlashInserted() const override;
    bool InsertCompactFlash(bool writeProtected) override;
    void EjectCompactFlash() override;
    void SetCompactFlashWriteProtect(bool locked) override;
    void SetCompactFlashSwapOnLoad(bool allow) override;
    MemoryStickController* GetMemoryStick() override { return stick; }

    template <typename T> void Save(T& state);
    void Load(SavestateLoader<ChunkType>& loader);

   protected:
    void OnSetFramebufferDirty() override { redraw = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override;
    void OnSetPcmOutputEnabled() override;
    void OnSetPcmSuspended() override;
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}

   private:
    SocHhe(DeviceType5 device, std::unique_ptr<HheSoc> board, bool bluetooth);
    bool InitMemory(clieHheFirmware::RomImage&& image, std::string& error);
    bool InitNand(bool existing, bool repeatable, std::string& error);
    void PumpInput();
    void ReleaseInput();
    void ResetBoard(bool waking, bool hard);
    void ServiceWifi();
    void RefreshAudio();
    static bool CheckExactWord(void*, uint32_t word, uint8_t* note, uint8_t bit);

    const DeviceType5 device;
    const bool th55, vz90, bluetooth;
    const unsigned width, height;
    std::unique_ptr<HheSoc> board;
    clieHheWait::BoardClock clock;
    clieHheFirmware::Model model{};
    std::string archiveHash;
    std::vector<uint8_t> archiveBytes, romBytes, flashBytes;
    std::array<uint8_t, 2112> nandPage{};
    uint32_t nandPageDirty = 0;
    uint32_t resetEntry = 0, oldTarget = 0, mappedTarget = 0, aliasHandoff = 0;
    std::vector<uint32_t> pixels;
    MemoryStickController* stick = nullptr;
    bool fast = false, irq = false, redraw = true, framePending = false;
    bool hold = false, headphones = false, audioFence = false, wasAsleep = false;
    uint64_t powerWakes = 0, nextInput = 0, penReleaseAt = 0, jamUntil = 0;
    std::array<uint64_t, keyIdGeofoxKeyboard + 50> keyReleaseAt{};
    uint64_t uxKeysDown = 0;
    unsigned frameFirst = 0, frameLast = 0, busErrors = 0;
    std::unique_ptr<frondNet::WifiRouter> router;
    UsbHostHooks usb{};
    uint64_t cfEpoch = 0;
    bool cfProtected = false, cfSwapOnLoad = false;
    bool wifiLinked = false;
    uint64_t nextWifi = 0;
};

#endif
