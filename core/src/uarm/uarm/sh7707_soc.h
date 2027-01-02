#pragma once

#include <array>
#include <optional>

#include "sh3_cpu.h"
#include "sh7707_bsc.h"
#include "sh7707_cpg.h"
#include "sh7707_dmac.h"
#include "sh7707_intc.h"
#include "sh7707_io.h"
#include "sh7707_timers.h"

namespace Sh7707 {

using ReadMap = Sh3::ReadMap;

// The on-chip modules and the bus as a checkpoint copies them. The CPU has its own.
struct SocState {
    SocState(ClockInput input, Io::Hooks hooks) : rtcOscillator(input.rtcOscillator), cpg(input), ports(hooks) {}

    bool rtcOscillator;
    Cpg cpg;
    Bsc bsc;
    Intc intc;
    Timers timers;
    Io ports;
    Dmac dmac;
    std::optional<Sh3::BusFault> fault;
    Intc::Request wakeRequest{};
    Intc::Request stepRequest{};
    bool interruptSourcesDirty{true};
    bool watchdogPending{};
    // IRQ arbitration and DMA sample I/O on separate boundaries.
    uint64_t irqIoGeneration{};
    uint64_t dmaIoGeneration{UINT64_MAX};
    // Clock advance alone respects the current limits. An access or input can move them.
    uint64_t scheduleGeneration{};
    bool clockBatchBarrier{};
    uint64_t stepBusCycles{};
    uint32_t previousBusAddress{};
    bool previousBusWrite{};
    bool previousBusAccess{};
    uint64_t cpuBusTicksAhead{};
    uint32_t previousDmaAddress{};
    bool previousDmaWrite{};
    bool previousDmaAccess{};
};

class Soc : private SocState {
   public:
    enum class Step { retired, exception, halted, busFault };
    using BusFault = Sh3::BusFault;

    explicit Soc(Sh3::Bus external, ClockInput input = {}, Io::Hooks hooks = {}, bool modelCost = false,
                 const ReadMap* readMap = nullptr);
    Soc(const Soc&) = delete;
    Soc& operator=(const Soc&) = delete;

    void reset(bool powerOn = true);
    // Between steps. A checkpoint is for the same object only, as it keeps the board's hooks.
    struct Checkpoint {
        SocState modules;
        Sh3::CpuState cpu;
    };
    Checkpoint checkpoint();
    void restore(const Checkpoint& saved);
    Step step(bool fast = false, Sh3::RunBudget budget = {});
    unsigned cpuCycles() const { return processor.pipelineCycles(); }
    uint64_t busCycles() const { return stepBusCycles; }
    void clearBusTiming() { stepBusCycles = 0; }
    // For the profiler: told of each CPU transfer's bus cycles, which add up to busCycles(). waited is
    // the part spent behind DMA and refresh.
    using BusMeter = void (*)(void*, uint32_t address, unsigned size, bool write, uint64_t waited, uint64_t cycles);
    void setBusMeter(BusMeter meter) { busMeter = meter; }

    // Each limit stops before the next event in that clock domain.
    struct IdleLimits {
        uint64_t peripheral;
        uint64_t bus;
        uint64_t rtc;
    };
    std::optional<IdleLimits> idleLimits();
    std::optional<IdleLimits> standbyLimits();
    std::optional<IdleLimits> runningLimits() const;
    uint64_t deadlineGeneration() const { return scheduleGeneration + ports.deadlineGeneration(); }
    std::optional<IdleLimits> settlingLimits() const;
    bool runningClocksCanWait() const {
        return !clockBatchBarrier && !stepBusCycles && !cpuBusTicksAhead && cpg.power() == Cpg::Power::running &&
               !cpg.settling();
    }
    void deferClocks(void (*flush)(void*)) { flushDeferredClocks = flush; }
    void flushClocks() const {
        if (auto flush = flushDeferredClocks) {
            flushDeferredClocks = nullptr;
            flush(external.context);
        }
    }
    ClockRates clocks() const { return cpg.clocks(); }
    Cpg::Power power() const { return cpg.power(); }

    // Supply elapsed ticks in each domain. The watchdog still takes peripheral
    // input ticks during oscillator settling, when the other consumers can be stopped.
    void advance(uint64_t peripheralCycles, uint64_t busCycles, uint64_t rtcCycles) {
        advance(peripheralCycles, busCycles, rtcCycles, cpg.quarterBus());
    }
    void advance(uint64_t peripheralCycles, uint64_t busCycles, uint64_t rtcCycles, bool quarterBus);
    const std::optional<BusFault>& busFault() const { return fault; }

    Sh3::Cpu& cpu() { return processor; }
    Io& io() {
        flushClocks();
        return ports;
    }
    const Io& io() const {
        flushClocks();
        return ports;
    }
    // Panel configuration does not depend on elapsed scan clocks.
    uint8_t gpioOutput(Io::Port port) const { return ports.gpioOutput(port); }
    Io::LcdFrame lcdFrame() const { return ports.lcdFrame(); }
    const auto& lcdPalette() const { return ports.lcdPalette(); }
    const Bsc& busController() const {
        flushClocks();
        return bsc;
    }
    void setNmi(bool high);
    void setIrq(unsigned pin, bool high) {
        flushClocks();
        ++scheduleGeneration;
        intc.setIrq(pin, high);
    }
    void setIrl(unsigned pins) {
        flushClocks();
        ++scheduleGeneration;
        intc.setIrl(pins);
    }
    void setDreq(unsigned channel, bool high) {
        flushClocks();
        ++scheduleGeneration;
        dmac.setExternalRequest(channel, high);
    }
    void setTimerClockPin(bool high);

   private:
    Sh3::Bus external;
    const ReadMap* const readMap;
    const bool modelCost;
    Sh3::Cpu processor;
    mutable void (*flushDeferredClocks)(void*){};
    BusMeter busMeter{};  // Called with the board's bus context

    void reset(bool powerOn, bool watchdog);
    bool read(uint32_t address, unsigned size, uint32_t& value, bool dma);
    bool write(uint32_t address, unsigned size, uint32_t value, bool dma);
    void accountTransfer(uint32_t address, unsigned size, bool write);
    bool refreshOwnsBus() const;
    void advanceRefresh(uint64_t ticks, bool quarterBus, bool busAvailable);
    void advanceExactBus(uint64_t ticks, bool quarterBus);
    void advanceDmaCycle(bool quarterBus);
    Sh3::Bus dmaMemory();
    static void acknowledgeDma(void* context, Dmac::Request request);
    bool readOnChip(uint32_t address, unsigned size, uint32_t& value, bool dma);
    bool writeOnChip(uint32_t address, unsigned size, uint32_t value);
    bool rtcRegistersStopped(uint32_t address) const;
    bool rtcRunning() const { return rtcOscillator && timers.rtcOscillatorEnabled(); }
    void updateInterrupts();
    void armWake();
    std::optional<IdleLimits> clockLimits(bool busRuns, bool allowWaitingCmt = false) const;
    void enterSleep();
};

}  // namespace Sh7707
