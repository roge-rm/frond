#pragma once

#include "mc68349_dma.h"
#include "mc68349_serial.h"
#include "mc68349_sram.h"
#include "mc68349_timer.h"

namespace Mc68349 {

enum class Chip { mc68349, mc68340 };
enum class Port { a, b };

struct ChipSelect {
    unsigned number;
    uint64_t blockBytes;
    unsigned width;
    unsigned waitStates;
    bool writeProtected;
};

class Sim {
   public:
    explicit Sim(Chip variant = Chip::mc68349);
    void reset(uint8_t cause = 0x40);
    void resetInstruction();
    std::optional<M68k32::BusResult> access(const M68k32::Access& access);
    std::optional<ChipSelect> chipSelect(const M68k32::Access& access) const;
    void advance(unsigned systemClocks, unsigned cpuInterruptMask, const DmaBus& bus = {});
    uint32_t clockHz() const;
    uint64_t elapsedNanoseconds() const;
    unsigned idleClocks(unsigned grant) const;
    unsigned interruptLevel() const;
    bool watchdogReset() const { return watchdogResetPending; }
    void setExternalInterrupt(unsigned level, bool asserted,
                              M68k32::BusResult response = {0, 0, M68k32::BusStatus::autovector});
    void setPortInput(Port port, uint8_t pins);
    uint8_t portOutputEnable(Port port) const;
    uint8_t portOutput(Port port) const;

    Dma& dma() { return dmaUnit; }
    const Dma& dma() const { return dmaUnit; }
    Serial& serial() { return serialUnit; }
    Sram& sram() { return sramUnit; }
    Timer& timer(unsigned index) { return timers.at(index); }

    template <class Archive> void session(Archive& archive) {
        archive.Do32(mbar).Do16(module).Do16(synthesizer).Do8(autovectors)
            .Do8(resetStatus).Do8(softwareVector).Do8(protection).DoBool(protectionLocked)
            .DoBool(lowPowerStop).Do16(picr).Do16(pitr);
        for (auto& value : chipMask) archive.Do32(value);
        for (auto& value : chipBase) archive.Do32(value);
        archive.DoBool(globalChipSelect);
        for (auto& port : ports) archive.Do8(port.data).Do8(port.direction).Do8(port.input);
        archive.Do8(assignA1).Do8(assignA2).Do8(assignB).Do64(timeRemainder)
            .Do64(pitElapsed).Do64(watchdogElapsed).Do64(watchdogTimeout)
            .DoBool(pitPending).DoBool(watchdogKey).DoBool(watchdogPending)
            .DoBool(watchdogResetPending).Require(watchdogTimeout != 0, "watchdog period");
        for (auto& pending : externalInterrupts) archive.DoBool(pending);
        for (auto& vector : externalVectors)
            archive.Do32(vector.value).Do32(vector.waitCycles).DoEnum(vector.status, 4);
        for (auto& timer : timers) timer.session(archive);
        dmaUnit.session(archive);
        serialUnit.session(archive);
        sramUnit.session(archive);
    }

   private:
    struct Pins {
        uint8_t data{};
        uint8_t direction{};
        uint8_t input{0xff};
    };

    uint32_t readSim(unsigned offset) const;
    void writeSim(unsigned offset, uint32_t value, uint32_t mask);
    M68k32::BusResult registers(const M68k32::Access& access);
    Interrupt simInterrupt(unsigned level) const;
    M68k32::BusResult acknowledge(unsigned level);
    uint8_t readPort(Port port) const;
    uint64_t pitPeriod() const;
    uint64_t watchdogPeriod() const;

    Chip chip;
    uint32_t mbar{};
    uint16_t module{};
    uint16_t synthesizer{};
    uint8_t autovectors{};
    uint8_t resetStatus{};
    uint8_t softwareVector{};
    uint8_t protection{};
    bool protectionLocked{};
    bool lowPowerStop{};
    uint16_t picr{};
    uint16_t pitr{};
    std::array<uint32_t, 4> chipMask{};
    std::array<uint32_t, 4> chipBase{};
    bool globalChipSelect{};
    std::array<Pins, 2> ports{};
    uint8_t assignA1{};
    uint8_t assignA2{};
    uint8_t assignB{};
    // Monotonic host-peripheral clock in 32.32 seconds.
    uint64_t elapsedTime{};
    uint64_t timeRemainder{};
    uint64_t pitElapsed{};
    uint64_t watchdogElapsed{};
    uint64_t watchdogTimeout{};
    bool pitPending{};
    bool watchdogKey{};
    bool watchdogPending{};
    bool watchdogResetPending{};
    std::array<bool, 8> externalInterrupts{};
    std::array<M68k32::BusResult, 8> externalVectors{};

    std::array<Timer, 2> timers{};
    Dma dmaUnit;
    Serial serialUnit;
    Sram sramUnit;
};

}  // namespace Mc68349
