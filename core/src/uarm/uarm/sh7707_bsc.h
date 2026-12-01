#pragma once

#include <cstdint>

namespace Sh7707 {

class Bsc {
   public:
    enum class RefreshMode { disabled, casBeforeRas, selfRefresh };

    // Area 0 width and byte order are strapped by MD3–MD5 at reset.
    explicit Bsc(unsigned area0Bytes = 2, bool littleEndian = true);

    bool read(uint32_t address, unsigned size, uint32_t& value) const;
    bool write(uint32_t address, unsigned size, uint32_t value);

    // Cycles are from CKIO after any sleep clock reduction. Returns the number of refreshes started.
    uint64_t advance(uint64_t busCycles, bool quarterClock = false, bool busAvailable = true);
    unsigned refreshBusyTicks() const { return refreshBusy; }
    unsigned pendingRefreshTicks() const;
    uint64_t idleBusLimit(bool quarterClock) const;
    bool compareInterrupt() const;
    bool overflowInterrupt() const;
    bool interruptsChanged() const { return irqChanged; }
    void clearInterruptChange() { irqChanged = false; }
    RefreshMode refreshMode(unsigned area) const;

    unsigned busWidth(uint32_t physicalAddress) const;
    // Additional CKIO cycles above two per beat; intercycle idle is separate.
    unsigned waitStates(uint32_t physicalAddress, unsigned size, bool peripheralBus = false) const;
    unsigned accessCycles(uint32_t physicalAddress, unsigned size, bool write = false,
                          bool peripheralBus = false) const;
    unsigned intercycleIdle(uint32_t previousAddress, bool previousWrite, uint32_t address, bool write,
                            bool peripheralBus = false) const;

   private:
    bool dram(unsigned area) const;
    bool pcmcia(unsigned area) const;
    void updateRefreshMode();
    unsigned ticksUntilCompare() const;
    uint64_t clocksBeforeCompare(bool quarterClock) const;
    void advanceRefreshTimer(uint64_t busCycles, bool quarterClock);
    void setDramControl(uint16_t& control, uint16_t value);
    unsigned singleBeatWait(unsigned area, bool peripheralBus) const;
    unsigned dramPrecharge(unsigned area, bool peripheralBus) const;
    unsigned dramRowToColumn(unsigned area, bool peripheralBus) const;

    unsigned area0Width;
    uint16_t bcr1;
    uint16_t bcr2{0x3ff0};
    uint16_t bcr3{};
    uint16_t wcr1{0x3ff3};
    uint16_t wcr2{0xffff};
    uint16_t mcr{};
    uint16_t dcr{};
    uint8_t pcr{};
    uint8_t rtcsr{};
    uint8_t rtcnt{};
    uint8_t rtcor{};
    uint16_t rfcr{};
    unsigned refreshPhase{};
    unsigned refreshBusy{};
    uint8_t selfRefreshExitAreas{};
    bool casBeforeRas{};
    bool irqChanged{};
};

}  // namespace Sh7707
