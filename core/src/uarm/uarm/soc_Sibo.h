#pragma once

#include <array>
#include <deque>
#include <fstream>
#include <optional>

#include "SoC.h"
#include "Microwire64x16.h"
#include "revo_sound.h"
#include "sibo_scanner.h"
#include "sibo_asic5.h"
#include "sibo_3fax.h"
#include "sibo_charger.h"
#include "sibo_condor.h"
#include "sibo_machine.h"
#include "sibo_ssd.h"

class SocSibo final : public SoC, private sibo::Asic9::Pins {
public:
    enum class SerialConnector { automatic, dock, expansionA, expansionB, laser };
    SocSibo(DeviceType5 type, std::vector<uint8_t> rom, uint32_t ramBytes, bool fromSession, bool fast,
            SerialConnector connector = SerialConnector::automatic, bool nicd = false,
            unsigned sienaLocale = 0);

    void Reset() override;
    void HardReset() override;
    bool Save() override;
    bool Load(size_t size, void*) override { return size == 0; }
    Buffer GetRomData() override;
    Buffer GetMemoryData() override { return {ramSize, machine.memory()}; }
    Buffer GetSavestate() override { return {}; }

    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    uint64_t CoreHz() const override { return isMx() ? sibo::Asic9::mxHz : sibo::Asic9::oscillatorHz; }
    uint64_t GetTime() override;
    const sibo::Machine& Machine() const { return machine; }

    DeviceType5 GetDeviceType() override { return type; }
    DisplayMode GetDisplayMode() override { return deviceConfigurationDefaultDisplayMode(type); }
    bool LcdEnabled() override { return machine.hardware().lcdEnabled(); }
    uint32_t* GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) override;
    void ResetPendingFrame() override;

    AudioInputDemand MicrophoneDemand() override;
    void SetMicrophoneSource(const AudioInputSource* source) override;
    void SetAudioOutputFenced(bool fenced) override { audioFenced = fenced; }
    bool SetPcmCapture(const std::string& path) override;
    std::string PcmCaptureSummary() const override;

    HostUartPort* SerialHostPort() override {
        if (isMx() && serialConnector != SerialConnector::dock)
            return mxUarts.serialPort(serialConnector == SerialConnector::expansionA ||
                                      (isWorkabout() && serialConnector == SerialConnector::automatic));
        return hasCondor() ? static_cast<HostUartPort*>(&condor) : static_cast<HostUartPort*>(&link);
    }
    HostInfraredPort* InfraredHostPort() override {
        if (isMx()) return mxUarts.irPort();
        return hasCondor() ? condor.irPort() : nullptr;
    }
    unsigned SsdSlots() const { return isSiena() ? 1 : 2; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override;
    bool PowerSleeping() const override { return machine.sleeping(); }
    uint64_t PowerWakes() const override { return machine.wakes(); }
    bool ScanBarcode(const std::string& text, std::string& error);
    bool IntegratedLaser() const { return serialConnector == SerialConnector::laser; }
    void SetSsdDoor(bool open);
    bool SsdDoorOpen() const { return ssdDoorOpen; }
    bool HasFactorySpell() const { return factorySpell; }
    bool HasThreeFax() const { return fax.inserted(); }
    const sibo::Ssd* GetSsd(unsigned slot) const;
    void SetThreeLinkRom(std::vector<uint8_t> image) { link.setRom(std::move(image)); }
    void SetThreeFaxRom(std::vector<uint8_t> image, std::filesystem::path folder) {
        fax.load(std::move(image), std::move(folder));
        link.reserveConnector();
        fax.connect(machine.hardware(), FaxChannel());
    }
    bool MountAcornSpell(const std::filesystem::path& file, std::string& error);
    bool RestoreSsdSlots(const std::filesystem::path& folder, std::string& error);
    void AdoptEepromFolder(const std::filesystem::path& folder);
    bool InsertSsd(unsigned slot, const std::filesystem::path& file, std::string& error);
    bool EjectSsd(unsigned slot, std::string& error);
    bool CopySsdCards(const std::filesystem::path& folder, std::filesystem::path& copied, std::string& error) const;
    bool PowerButtonSupported() const override { return true; }
    void JamKey(KeyId key, uint32_t durationMs) override;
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

    const DeviceType5 type;
    const SerialConnector serialConnector;
    const bool nicd;
    // Index the Siena kernel reads from three port C straps; picks one of the ROM's four locales.
    const unsigned sienaLocale;
    sibo::Machine machine;
    unsigned FaxChannel() const { return isAsic1() ? 7 : 4; }
    sibo::ThreeFax fax;
    sibo::ThreeLink link;
    sibo::ThreeLink scannerLink;
    HostUartPort* scannerPort = nullptr;
    uint32_t scannerDisableCount = 0;
    sibo::WorkaboutScanner scanner;
    std::string triggeredScan;
    uint64_t triggeredScanDeadline = 0;
    void ConnectScanner();
    void SyncScannerPort();
    sibo::Condor condor;
    sibo::MxUarts mxUarts;
    std::array<std::optional<sibo::Ssd>, 2> cards;
    std::filesystem::path ssdFolder;
    uint64_t nextCardFlush = 0;
    sibo::WorkaboutCharger charger;
    void ApplyBatteryPins();
    std::array<uint16_t, 11> keys{};
    std::array<uint64_t, 8 * 11> keyChangeAfter{};
    uint16_t portCDOutputs = 0;
    uint8_t expansionLatch = 0;
    Microwire64x16 eeprom;
    std::array<uint16_t, 64> savedEeprom{};
    uint64_t eepromNs = 0;
    bool hasEeprom() const { return type == deviceTypePsionWorkaboutMx; }
    void AdvanceEeprom();
    bool SaveEeprom();
    bool WriteEeprom(const std::filesystem::path& folder) const;
    bool LoadEeprom(std::string& error);
    const AudioInputSource* microphone = nullptr;
    bool audioFenced = false;
    bool ssdDoorOpen = false, factorySpell = false;
    RevoSound speaker;
    const RevoSound::Push audioOut = [this](uint32_t frame) { PushAudio(frame); };
    std::ofstream pcmCapture;
    uint64_t captured = 0, audible = 0;
    int peak = 0;
    std::vector<uint32_t> pixels;
    uint64_t runRemainder = 0;
    uint32_t dirtyFirst = lcdHeight(), dirtyLast = 0;

    bool isAsic1() const { return deviceTypeIsAsic1Sibo5(type); }
    unsigned keyRows() const { return isAsic1() ? 8 : 11; }
    bool isSiena() const { return type == deviceTypePsionSiena; }
    bool hasCondor() const { return isSiena() || type == deviceTypePsion3c; }
    bool isWorkabout() const { return deviceTypeIsWorkabout5(type); }
    bool isMx() const { return deviceTypeIsAsic9Mx5(type); }
    unsigned lcdWidth() const { return isAsic1() || isSiena() || isWorkabout() ? 240 : 480; }
    unsigned lcdHeight() const { return isAsic1() ? 80 : isWorkabout() ? 100 : 160; }
    unsigned workaboutOnRow() const { return isMx() ? 7 : 8; }
    int keyIndex(KeyId key) const;
    void ConnectBoard();
    void ResetBoard(bool cold);
    void UpdateSsdDoor();
    std::filesystem::path SsdSlotFile(unsigned slot) const;
    bool LoadSsd(unsigned slot, const std::filesystem::path& file, std::string& error);
    void PumpKeys();
    void SetKey(unsigned index, bool down);
    uint8_t keyboardColumn(unsigned column) override { return keys[column]; }
    uint16_t portAB(uint8_t columns) override;
    void driveAB(uint16_t data, uint16_t outputs) override;
    bool writeExpansionLatch(uint8_t value) override;
    uint8_t powerInputs() const override;
    uint16_t portCD() override;
    void driveCD(uint16_t data, uint16_t outputs) override;
    void tone(int16_t sample, uint64_t clocks) override;
    void buzzer(bool high, uint64_t clocks) override;
    uint8_t record() override;
    void play(uint8_t sample, uint64_t clocks) override;
    void PushAudio(uint32_t frame);
};
