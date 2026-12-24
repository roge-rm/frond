#ifndef FROND_PXA3XX_REGISTERS_H
#define FROND_PXA3XX_REGISTERS_H

#include <array>
#include "savestate/ChunkTypeUarm.h"

template <typename T> class Savestate;
template <typename T> class SavestateLoader;
#include <cstddef>
#include <cstdint>

constexpr uint32_t pxa310CpuId = 0x69056892;

struct ArmCpu;
struct ArmMem;
struct PxaIc;

// The PXA310 register blocks that differ from the PXA27x peripherals.
class Pxa3xxRegisters {
public:
    Pxa3xxRegisters(ArmMem* memory, ArmCpu* cpu, PxaIc* interrupt);
    ~Pxa3xxRegisters();
    Pxa3xxRegisters(const Pxa3xxRegisters&) = delete;
    Pxa3xxRegisters& operator=(const Pxa3xxRegisters&) = delete;

    void SetGpioInput(unsigned pin, bool level);
    bool GpioOutput(unsigned pin) const;
    void SetExternalWakeInput(bool level, bool reportEdge = true);
    bool Sleeping() const { return powerMode == 2 || powerMode == 3 || DeepSleeping(); }
    // S2/D3 and S3/D4: the core and most peripherals are off, waking goes through the boot ROM.
    bool DeepSleeping() const { return powerMode == 6 || powerMode == 7; }
    using Resume = void (*)(void*, bool deep);
    void AttachResume(Resume callback, void* context) { resume = callback; resumeContext = context; }
    using GpioLevels = uint32_t (*)(void* context, unsigned bank, uint32_t levels, uint32_t outputs);
    void AttachGpioLevels(GpioLevels levels, void* context) { gpioLevels = levels; gpioContext = context; }
    // Called after a write to the clock enables or PWRMODE.
    using PowerChange = void (*)(void* context);
    void AttachPowerChange(PowerChange change, void* context) { powerChange = change; powerContext = context; }
    void SetSystemWake(uint32_t sources);
    void SetApplicationWake(uint32_t sources);
    void TickMiniLcd();
    using OneWireTransfer = uint8_t (*)(void* context, bool reset, uint8_t value);
    void AttachOneWire(OneWireTransfer transfer, void* context);
    uint32_t CoreClockHz() const;
    struct Clocks {
        uint32_t core, bus, memory;  // kHz
    };
    Clocks RunningClocks() const;
    bool ClockEnabled(unsigned line) const;
    bool CoreIdle() const { return powerMode == 1; }

    template <typename T> void Save(T& state);
    void Load(SavestateLoader<ChunkType>& loader);

private:
    template <typename T> void DoSaveLoad(T& state);
    struct GpioBank {
        uint32_t inputs = 0, outputs = 0, direction = 0, rise = 0, fall = 0, edges = 0;
        uint32_t Level() const { return (inputs & ~direction) | (outputs & direction); }
    };

    static bool Access(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool Cp14(ArmCpu*, void*, bool, bool, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t);
    bool Transfer(uint32_t address, bool write, uint32_t& value);
    bool Gpio(uint32_t offset, bool write, uint32_t& value);
    bool Clock(uint32_t address, bool write, uint32_t& value);
    bool Power(uint32_t address, bool write, uint32_t& value);
    bool OneWire(uint32_t offset, bool write, uint32_t& value);
    void GpioIrq();
    void UpdateExternalWakeIrq();
    void ResumeSleep();
    void OneWireIrq();
    bool PerfCounter(uint8_t crn, uint8_t crm, bool read, uint32_t& value);
    void SyncCycleCounter();
    void SyncCost();

    ArmMem* memory;
    ArmCpu* cpu;
    PxaIc* ic;
    std::array<GpioBank, 4> banks{};
    std::array<uint16_t, 0x67c / 4> pinControl{};
    std::array<uint32_t, 5> miniLcd{{1, 0, 0, 0, 0}};
    uint32_t miniLcdFrames = 0;
    uint32_t wtmControl = 0;
    std::array<uint32_t, 17> dmc{};
    uint32_t usbDmaControl = 0;
    uint32_t usbControl = 0;
    uint32_t usbOtgControl = 0, usbOtgIrqEnable = 0;
    uint32_t usbUlpiAccess = 0, usbHostPortControl = 0;
    std::array<uint8_t, 6> usbUlpiConfig{{0x41}};
    uint32_t debugControl = 0;
    std::array<uint32_t, 2> usbIrqEnable{};
    std::array<uint32_t, 16> usbEndpointConfig{};
    std::array<uint32_t, 16> usbEndpointInfo{};
    std::array<uint32_t, 14> smc{};
    std::array<uint32_t, 11> servicePower{};
    std::array<uint32_t, 14> applicationPower{};
    std::array<uint32_t, 4> monitorEvents{};
    uint32_t arbiter[3]{};
    uint32_t accr = 0x00000108, aicsr = 0, cken[2]{}, ac97Div = 0, oscc = 0x07e5;
    uint32_t activeCoreRatios = 0x108, clkcfg = 0, powerMode = 0;
    uint32_t perfControl = 0, cycleCount = 0, perfEventSelect = 0, perfIrqEnable = 0, perfOverflow = 0;
    std::array<uint32_t, 4> eventCounters{};
    uint64_t cycleAnchor = 0;
    unsigned cycleDividerPhase = 0;
    uint8_t oneWireCommand = 0, oneWireData = 0xff, oneWireStatus = 0x0e;
    uint8_t oneWireEnable = 0, oneWireDiv = 0;
    GpioLevels gpioLevels = nullptr;
    void* gpioContext = nullptr;
    OneWireTransfer oneWireTransfer = nullptr;
    void* oneWireContext = nullptr;
    Resume resume = nullptr;
    void* resumeContext = nullptr;
    PowerChange powerChange = nullptr;
    void* powerContext = nullptr;
};

#endif
