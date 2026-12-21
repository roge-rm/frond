#ifndef FROND_NEWTON_MACHINE_H
#define FROND_NEWTON_MACHINE_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "device_type5.h"
#include "memory_buffer.h"
#include "newton_runt.h"
#include "newton_internal_flash.h"

struct ArmCpu;
struct ArmMem;
struct ArmRom;
struct ArmRam;
struct PacePatch;
struct PatchDispatch;
struct SystemState;

class NewtonMachine {
  public:
    struct BusAccess {
        uint64_t clocks;
        uint32_t pc, address, value;
        uint_fast8_t size;
        bool write;
    };
    using BusTrace = void (*)(void*, const BusAccess&);

    // The Runt board takes a validated ROM in guest byte order.
    static std::unique_ptr<NewtonMachine> create(std::vector<uint8_t> rom, DeviceType5 device = deviceTypeNewtonOmp,
                                                  uint32_t memorySize = 0);
    ~NewtonMachine();

    void setBusTrace(BusTrace trace, void* context);
    uint32_t step();
    bool runTo(uint64_t deadline);
    void reset(bool erase);
    bool saveState(std::vector<uint8_t>& out, std::string& why);
    bool loadState(const uint8_t* data, size_t size, std::string& why);
    std::vector<uint8_t> firmware() const;
    uint32_t pc() const;
    uint32_t cpsr() const;
    uint64_t clocks() const;
    void setPcmOutput(NewtonRunt::PcmOutput output, void* context) {
        pcmOutput = output;
        pcmContext = context;
        runt.setPcmOutput(output, context);
    }
    bool readRamWord(uint32_t pa, uint32_t& value) const;
    NewtonScc85c30& localTalk() { return runt.localTalk(); }
    HostUartPort& serialPort() { return runt.serialPort(); }
    HostUartPort& infraredPort() { return runt.infraredPort(); }
    void setBattery(BatteryPower setting) { runt.setBattery(setting); }
    const BatteryPower& batterySetting() const { return runt.batterySetting(); }
    void setBackupBattery(unsigned percent) { runt.setBackupBattery(percent); }
    void pressPower() { runt.pressPower(); updateIrq(); }
    void setPen(int x, int y, bool down) { runt.setPen(x, y, down); updateIrq(); }
    bool insertCard(NewtonPcCard::Type type, std::vector<uint8_t> image, bool locked, unsigned = 0) {
        if (!runt.insertCard(type, std::move(image), locked)) return false;
        updateIrq();
        return true;
    }
    bool ejectCard(unsigned = 0) {
        if (!runt.ejectCard()) return false;
        updateIrq();
        return true;
    }
    bool reinsertCard(unsigned = 0) {
        if (!runt.reinsertCard()) return false;
        updateIrq();
        return true;
    }
    const NewtonPcCard& pcCard(unsigned = 0) const { return runt.pcCard(); }
    bool protectCard(bool locked, unsigned = 0) { return runt.protectCard(locked); }
    bool displayPowered() const { return runt.displayPowered(); }
    bool backlightOn() const { return runt.backlightOn(); }
    const NewtonLcdA& display() const { return runt.display(); }
    bool stopped() const { return busStopped; }
    BusAccess stopAccess() const { return fault; }

  private:
    NewtonMachine(bool lindy, unsigned flashChips, bool dante);
    void updateIrq();
    static bool runtDmaByte(void*, uint32_t, bool, uint8_t&);
    static bool boardAccess(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool sramMirror(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool byteSram(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool mirrorAccess(void*, uint32_t, uint_fast8_t, bool, void*);

    std::vector<uint8_t> romBytes;
    uint32_t romCrc = 0;
    MemoryBuffer lowRam{}, highRam{};
    NewtonRunt runt;
    NewtonInternalFlash internalFlash;
    unsigned flashChips;
    ArmMem* mem = nullptr;
    ArmRom* rom = nullptr;
    ArmRam* firstBank = nullptr;
    ArmRam* secondBank = nullptr;
    PatchDispatch* patches = nullptr;
    std::unique_ptr<PacePatch> pace;
    SystemState* state = nullptr;
    ArmCpu* cpu = nullptr;
    NewtonRunt::PcmOutput pcmOutput = nullptr;
    void* pcmContext = nullptr;
    BusTrace trace = nullptr;
    void* traceContext = nullptr;
    bool busStopped = false, irqRaised = false, fiqRaised = false, runningBatch = false;
    BusAccess fault{};
};

#endif
