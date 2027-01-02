#include "sh7707_soc.h"

#include <algorithm>

namespace Sh7707 {
namespace {

constexpr uint16_t serialDmaEvents[] = {0x8e0, 0x8a0, 0x960, 0x920, 0x980};
constexpr unsigned firstDmaSource = static_cast<unsigned>(Dmac::Request::irdaTx);
constexpr uint16_t nmiEvent = 0x1c0;
constexpr uint32_t standbyAddress = 0xffffff82;
constexpr uint32_t frqcrAddress = 0xffffff80;
constexpr uint32_t moduleAddress = 0xffffff88;
constexpr uint32_t tmuStop = 4;
constexpr uint32_t dmaStop = 0x80;

bool onChip(uint32_t address) {
    return (address >= 0x04000000 && address < 0x08000000) || address >= 0xe0000000;
}

bool validAccess(uint32_t address, unsigned size) {
    return (size == 1 || size == 2 || size == 4) && !(address & (size - 1));
}

}  // namespace

Soc::Soc(Sh3::Bus external, ClockInput input, Io::Hooks hooks, bool modelCost, const ReadMap* readMap)
    : SocState(input, hooks),
      external(external),
      readMap(readMap),
      modelCost(modelCost),
      processor({
          this,
          readMap ? +[](void* context, uint32_t address, unsigned size, uint32_t& value) {
              auto& soc = *static_cast<Soc*>(context);
              // Bus accounting can advance DMA and raise a fault before the CPU reads.
              if (!soc.fault && validAccess(address, size) && !onChip(address) &&
                  soc.readMap->read(address, size, value))
                  return true;
              return soc.read(address, size, value, false);
          } : +[](void* context, uint32_t address, unsigned size, uint32_t& value) {
              return static_cast<Soc*>(context)->read(address, size, value, false);
          },
          [](void* soc, uint32_t address, unsigned size, uint32_t value) {
              return static_cast<Soc*>(soc)->write(address, size, value, false);
          },
          modelCost ? +[](void* soc, uint32_t address, unsigned size, bool write) {
              static_cast<Soc*>(soc)->accountTransfer(address, size, write);
          } : nullptr,
          external.peekCode ? +[](void* context, uint32_t address, unsigned size, uint32_t& value) {
              const auto& bus = static_cast<Soc*>(context)->external;
              return bus.peekCode(bus.context, address, size, value);
          } : nullptr,
          external.fillWords ? +[](void* context, uint32_t address, unsigned words, uint32_t value) {
              const auto& bus = static_cast<Soc*>(context)->external;
              return bus.fillWords(bus.context, address, words, value);
          } : nullptr,
          external.peekCodeLine ? +[](void* context, uint32_t address, Sh3::Bus::CodeLine& words) {
              const auto& bus = static_cast<Soc*>(context)->external;
              return bus.peekCodeLine(bus.context, address, words);
          } : nullptr,
          readMap,
          &fault,
      }, modelCost) {}

Soc::Checkpoint Soc::checkpoint() {
    flushClocks();
    return {*this, processor.checkpoint()};
}

void Soc::restore(const Checkpoint& saved) {
    flushClocks();
    static_cast<SocState&>(*this) = saved.modules;
    processor.restore(saved.cpu);
}

void Soc::reset(bool powerOn) {
    flushClocks();
    reset(powerOn, false);
}

void Soc::reset(bool powerOn, bool watchdog) {
    processor.reset(0xa0000000, powerOn);
    cpg.reset(powerOn, watchdog);
    if (powerOn) bsc = Bsc{};
    intc = {};
    timers.reset(powerOn);
    ports.reset(powerOn);
    ports.advance(0, cpg.standbyControl(), cpg.moduleControl());
    dmac = {};
    fault.reset();
    wakeRequest = {};
    interruptSourcesDirty = true;
    dmaIoGeneration = UINT64_MAX;
    ++scheduleGeneration;
    clearBusTiming();
    cpuBusTicksAhead = 0;
    previousBusAccess = previousDmaAccess = false;
}

bool Soc::refreshOwnsBus() const {
    const bool dmaAccess = !(cpg.moduleControl() & dmaStop) && dmac.busAccessActive();
    return bsc.refreshBusyTicks() || (!dmaAccess && bsc.pendingRefreshTicks());
}

void Soc::advanceRefresh(uint64_t ticks, bool quarterBus, bool busAvailable) {
    bsc.advance(ticks, quarterBus, busAvailable);
    if (!(cpg.moduleControl() & dmaStop)) dmac.advanceRequestClocks(ticks);
}

Sh3::Bus Soc::dmaMemory() {
    return {
        this,
        [](void* soc, uint32_t address, unsigned size, uint32_t& value) {
            return static_cast<Soc*>(soc)->read(address, size, value, true);
        },
        [](void* soc, uint32_t address, unsigned size, uint32_t value) {
            return static_cast<Soc*>(soc)->write(address, size, value, true);
        },
    };
}

void Soc::acknowledgeDma(void* context, Dmac::Request request) {
    auto& soc = *static_cast<Soc*>(context);
    const unsigned index = static_cast<unsigned>(request) - firstDmaSource;
    if (index < sizeof(serialDmaEvents) / sizeof(*serialDmaEvents)) {
        const uint16_t event = serialDmaEvents[index];
        soc.ports.dmaAcknowledged(event);
        soc.dmac.setRequest(request, soc.ports.dmaRequested(event));
    }
}

void Soc::advanceDmaCycle(bool quarterBus) {
    previousBusAccess = false;
    dmac.advanceBusCycle(dmaMemory(), &Soc::acknowledgeDma, this,
        [](void* context, uint32_t address, unsigned size, bool write) {
            auto& soc = *static_cast<Soc*>(context);
            const uint32_t physical = address & 0x1fffffff;
            unsigned cycles = soc.bsc.accessCycles(physical, size, write, true);
            if (!cycles) return 1u;
            if (soc.previousDmaAccess) {
                cycles += soc.bsc.intercycleIdle(soc.previousDmaAddress, soc.previousDmaWrite,
                                                 physical, write, true);
            }
            soc.previousDmaAddress = physical;
            soc.previousDmaWrite = write;
            soc.previousDmaAccess = true;
            return cycles;
        });
    advanceRefresh(1, quarterBus, false);
}

void Soc::advanceExactBus(uint64_t ticks, bool quarterBus) {
    const bool dmaRuns = !(cpg.moduleControl() & dmaStop);
    while (ticks && !fault) {
        if (dmaRuns && dmac.busRequested(false)) {
            if (refreshOwnsBus()) {
                previousBusAccess = previousDmaAccess = false;
                advanceRefresh(1, quarterBus, true);
            } else {
                advanceDmaCycle(quarterBus);
            }
            --ticks;
            continue;
        }

        const auto limit = dmaRuns ? dmac.requestClockLimit() : UINT64_MAX;
        const auto span = std::min(ticks, limit);
        previousDmaAccess = false;
        if (bsc.advance(span, quarterBus) || bsc.refreshBusyTicks())
            previousBusAccess = previousDmaAccess = false;
        if (dmaRuns) dmac.advanceRequestClocks(span);
        ticks -= span;
    }
}

void Soc::accountTransfer(uint32_t address, unsigned size, bool write) {
    unsigned cycles = bsc.accessCycles(address, size, write);
    if (!cycles) return;
    flushClocks();

    // Bus accesses advance the controller before the board clock accounts for them.
    ++scheduleGeneration;
    // Finish the current owner and any pending refresh before the CPU touches memory.
    const bool quarterBus = cpg.quarterBus();
    uint64_t stalled = 0;
    bool refreshed = false;
    while (!fault) {
        if (bsc.refreshBusyTicks() || (!refreshed && refreshOwnsBus())) {
            previousBusAccess = previousDmaAccess = false;
            advanceRefresh(1, quarterBus, true);
            refreshed = true;
        } else if (!(cpg.moduleControl() & dmaStop) && dmac.busRequested(true) &&
                   (dmac.transferUnitActive() || !dmac.longBurstPending())) {
            advanceDmaCycle(quarterBus);
            refreshed = false;
        } else {
            break;
        }
        ++stalled;
    }
    if (fault) return;
    if (previousBusAccess)
        cycles += bsc.intercycleIdle(previousBusAddress, previousBusWrite, address, write);
    dmac.cpuBusGranted();
    advanceRefresh(cycles, quarterBus, false);
    stepBusCycles += stalled + cycles;
    if (busMeter) busMeter(external.context, address, size, write, stalled, cycles);
    cpuBusTicksAhead += stalled + cycles;
    previousBusAddress = address;
    previousBusWrite = write;
    previousBusAccess = true;
    previousDmaAccess = false;
}

bool Soc::rtcRegistersStopped(uint32_t address) const {
    return (cpg.standbyControl() & 2) && address >= 0xfffffec0 && address <= 0xfffffede;
}

bool Soc::readOnChip(uint32_t address, unsigned size, uint32_t& value, bool dma) {
    if (dma) return ports.dmaRead(address, size, value) || ports.read(address, size, value);
    if (rtcRegistersStopped(address)) return false;
    return cpg.read(address, size, value) || bsc.read(address, size, value) ||
           intc.read(address, size, value) || timers.read(address, size, value) ||
           ports.read(address, size, value) || dmac.read(address, size, value);
}

bool Soc::writeOnChip(uint32_t address, unsigned size, uint32_t value) {
    if (rtcRegistersStopped(address)) return false;
    if (cpg.write(address, size, value)) {
        if (address == standbyAddress && (value & tmuStop)) timers.stopTmuPeripheralInputs();
        if (address == frqcrAddress && cpg.settling()) timers.stopTmuPeripheralInputs();
        if (address == standbyAddress || address == moduleAddress) {
            ports.advance(0, cpg.standbyControl(), cpg.moduleControl());
        }
        return true;
    }
    return bsc.write(address, size, value) || intc.write(address, size, value) ||
           timers.write(address, size, value) || ports.write(address, size, value) ||
           dmac.write(address, size, value);
}

bool Soc::read(uint32_t address, unsigned size, uint32_t& value, bool dma) {
    const uint32_t physical = dma ? address & 0x1fffffff : address;
    if (!fault && validAccess(physical, size)) {
        if (onChip(physical)) {
            if (!dma) {
                flushClocks();
                clockBatchBarrier = true;
            }
            if (readOnChip(physical, size, value, dma)) {
                ++scheduleGeneration;
                return true;
            }
        } else if (external.read && external.read(external.context, physical, size, value)) {
            return true;
        }
    }
    if (!fault) {
        if (!dma) flushClocks();
        fault = BusFault{address, size, false, dma};
    }
    return false;
}

bool Soc::write(uint32_t address, unsigned size, uint32_t value, bool dma) {
    const uint32_t physical = dma ? address & 0x1fffffff : address;
    if (!fault && validAccess(physical, size)) {
        if (onChip(physical)) {
            if (!dma) {
                flushClocks();
                clockBatchBarrier = true;
            }
            if (dma ? ports.write(physical, size, value) : writeOnChip(physical, size, value)) {
                ++scheduleGeneration;
                interruptSourcesDirty = true;
                return true;
            }
        } else if (external.write && external.write(external.context, physical, size, value)) {
            return true;
        }
    }
    if (!fault) {
        if (!dma) flushClocks();
        fault = BusFault{address, size, true, dma};
    }
    return false;
}

void Soc::setNmi(bool high) {
    flushClocks();
    ++scheduleGeneration;
    if (intc.setNmi(high)) dmac.nmi();
}

void Soc::setTimerClockPin(bool high) {
    flushClocks();
    ++scheduleGeneration;
    const bool running = cpg.power() == Cpg::Power::running || cpg.power() == Cpg::Power::sleep;
    timers.setTimerClockPin(high, running && !(cpg.standbyControl() & tmuStop));
}

void Soc::updateInterrupts() {
    const bool watchdog = cpg.watchdogInterrupt();
    const auto ioGeneration = ports.interruptGeneration();
    if (interruptSourcesDirty || watchdog != watchdogPending || ioGeneration != irqIoGeneration ||
        timers.interruptsChanged() || bsc.interruptsChanged() || dmac.interruptsChanged()) {
        const bool deepSleep = cpg.power() == Cpg::Power::standby || cpg.power() == Cpg::Power::waking;
        const bool tmuClock = !deepSleep && !(cpg.standbyControl() & tmuStop);
        uint32_t sources = ports.moduleInterrupts() | timers.moduleInterrupts(tmuClock);
        if (watchdog) sources |= Intc::sourceBit(0x560);
        if (bsc.compareInterrupt()) sources |= Intc::sourceBit(0x580);
        if (bsc.overflowInterrupt()) sources |= Intc::sourceBit(0x5a0);
        if (!(cpg.moduleControl() & dmaStop)) sources |= dmac.moduleInterrupts();
        intc.setModuleSources(sources, ports.pccInterruptFlags());
        interruptSourcesDirty = false;
        watchdogPending = watchdog;
        irqIoGeneration = ioGeneration;
        timers.clearInterruptChange();
        bsc.clearInterruptChange();
        dmac.clearInterruptChange();
    }
    if (intc.pintEnabled()) {
        const auto pins = ports.gpioPintPins();
        intc.setPintPins(pins.levels, pins.inputs);
    }
}

void Soc::armWake() {
    if (cpg.power() != Cpg::Power::standby && cpg.power() != Cpg::Power::waking) return;
    const auto request = intc.pending(true, rtcRunning());
    const unsigned mask = (processor.registers().sr >> 4) & 15;
    if (request.event && (request.event == nmiEvent || request.priority > mask) &&
        request.priority > wakeRequest.priority) {
        wakeRequest = request;
        cpg.beginWake();
    }
}

void Soc::enterSleep() {
    ++scheduleGeneration;
    cpg.enterSleep();
    if (cpg.power() == Cpg::Power::standby) {
        wakeRequest = {};
        interruptSourcesDirty = true;
        timers.enterStandby();
        ports.enterStandby();
    }
}

Soc::Step Soc::step(bool fast, Sh3::RunBudget budget) {
    clockBatchBarrier = false;
    if (!stepBusCycles) previousBusAccess = false;
    stepBusCycles = 0;
    if (fault) return Step::busFault;
    // No device source changes before the end of a deferred clock window.
    // Cpu::step still checks masks and delay slots at every boundary.
    if (!flushDeferredClocks) {
        updateInterrupts();
        armWake();
        if (cpg.settling() || cpg.power() == Cpg::Power::standby || cpg.power() == Cpg::Power::waking)
            return Step::halted;

        // Let timers and input advance between units of a long DMA burst.
        if (modelCost && !(cpg.moduleControl() & dmaStop) && dmac.longBurstPending())
            return Step::halted;

        stepRequest = wakeRequest.event ? wakeRequest : intc.pending();
        processor.setInterrupt(stepRequest.event, stepRequest.event2,
                               stepRequest.priority, stepRequest.ignoreBlock);
    }

    const bool wasAsleep = processor.sleeping();
    const auto result = processor.step(fast, budget);
    if (fault) return Step::busFault;
    if (result == Sh3::StepResult::exception) {
        flushClocks();
        if (stepRequest.event && processor.lastEvent() == stepRequest.event) {
            intc.acknowledge(stepRequest.event2);
            wakeRequest = {};
        }
        if (wasAsleep && !processor.sleeping()) cpg.finishSleep();
        return Step::exception;
    }
    if (!wasAsleep && processor.sleeping()) {
        flushClocks();
        enterSleep();
    }
    return result == Sh3::StepResult::retired ? Step::retired : Step::halted;
}

std::optional<Soc::IdleLimits> Soc::idleLimits() {
    if (fault || !processor.sleeping() || processor.inDelaySlot() ||
        cpg.power() != Cpg::Power::sleep || cpg.settling())
        return std::nullopt;

    updateInterrupts();
    const auto request = wakeRequest.event ? wakeRequest : intc.pending();
    const unsigned mask = (processor.registers().sr >> 4) & 15;
    if (request.event && (request.event == nmiEvent || request.priority > mask))
        return std::nullopt;

    return clockLimits(modelCost || !cpg.sleepStopsBusController());
}

std::optional<Soc::IdleLimits> Soc::standbyLimits() {
    if (fault || cpg.power() != Cpg::Power::standby) return std::nullopt;

    updateInterrupts();
    const auto request = intc.pending(true, rtcRunning());
    const unsigned mask = (processor.registers().sr >> 4) & 15;
    if (request.event && (request.event == nmiEvent || request.priority > mask))
        return std::nullopt;

    if (!rtcRunning()) return IdleLimits{UINT64_MAX, UINT64_MAX, UINT64_MAX};
    // In standby the RTC oscillator also clocks the IRQ pin synchronisers.
    return IdleLimits{UINT64_MAX, UINT64_MAX,
                      std::min(intc.idlePeripheralLimit(), timers.idleRtcLimit())};
}

std::optional<Soc::IdleLimits> Soc::runningLimits() const {
    if (cpg.power() != Cpg::Power::running || cpg.settling()) return std::nullopt;
    // The peripheral limit ends the window before another CMT request.
    return clockLimits(true, modelCost);
}

std::optional<Soc::IdleLimits> Soc::settlingLimits() const {
    if (fault || cpg.power() != Cpg::Power::running || !cpg.settling()) return std::nullopt;
    return clockLimits(true);
}

std::optional<Soc::IdleLimits> Soc::clockLimits(bool busRuns, bool allowWaitingCmt) const {
    if (busRuns && !(cpg.moduleControl() & dmaStop) && !dmac.idle(allowWaitingCmt))
        return std::nullopt;

    const auto watchdogLimit = cpg.idlePeripheralLimit();
    const auto ioLimit = ports.idlePeripheralLimit();
    // Stopped serial can reset on a bus or RTC advance with no peripheral ticks.
    if (!watchdogLimit || !ioLimit) return std::nullopt;
    return IdleLimits{
        std::min({watchdogLimit, intc.idlePeripheralLimit(),
                  timers.idlePeripheralLimit(!(cpg.standbyControl() & tmuStop)),
                  ioLimit}),
        busRuns ? std::min(bsc.idleBusLimit(cpg.quarterBus()), ports.idleBusLimit()) : UINT64_MAX,
        timers.idleRtcLimit(),
    };
}

void Soc::advance(uint64_t peripheralCycles, uint64_t busCycles, uint64_t rtcCycles, bool quarterBus) {
    if (fault) return;
    if (!rtcOscillator) rtcCycles = 0;
    const auto before = cpg.power();
    const bool deepSleep = before == Cpg::Power::standby || before == Cpg::Power::waking;
    const bool peripheralsRun = !deepSleep && !cpg.stopsPeripheralsWhileSettling();
    const bool busRuns = !deepSleep &&
                         (modelCost || before != Cpg::Power::sleep || !cpg.sleepStopsBusController());
    intc.advance(deepSleep ? (rtcRunning() ? rtcCycles : 0) : peripheralCycles);
    const auto watchdog = cpg.advance(peripheralCycles);
    if (watchdog != Cpg::WatchdogReset::none) {
        reset(watchdog == Cpg::WatchdogReset::powerOn, true);
        return;
    }
    if (before == Cpg::Power::waking && cpg.power() == Cpg::Power::running) {
        ports.leaveStandby();
        interruptSourcesDirty = true;
    }
    const auto accountedBusTicks = std::min<uint64_t>(busCycles, cpuBusTicksAhead);
    cpuBusTicksAhead -= accountedBusTicks;
    if (busRuns && modelCost && busCycles != accountedBusTicks)
        advanceExactBus(busCycles - accountedBusTicks, quarterBus);

    const auto timerPeripheral = peripheralsRun ? peripheralCycles : 0;
    const auto pulses = timerPeripheral || rtcCycles ?
                            timers.advance(timerPeripheral, rtcCycles,
                                           peripheralsRun && !(cpg.standbyControl() & tmuStop), peripheralsRun) :
                            0;
    if (peripheralsRun) ports.advance(peripheralCycles, cpg.standbyControl(), cpg.moduleControl());
    if (busRuns) {
        const bool dmaRuns = !(cpg.moduleControl() & dmaStop);
        if (dmaRuns) {
            const auto ioGeneration = ports.interruptGeneration();
            if (ioGeneration != dmaIoGeneration) {
                dmac.setPeripheralRequests(ports.dmaRequests());
                dmaIoGeneration = ioGeneration;
            }
            if (pulses && dmac.requestCmt(pulses)) ++scheduleGeneration;
        }
        if (!modelCost) {
            bsc.advance(busCycles, quarterBus);
            if (dmaRuns) dmac.advance(busCycles, dmaMemory(), &Soc::acknowledgeDma, this);
        }
        if (busCycles) ports.advanceLcd(busCycles);
    }
    if (before != Cpg::Power::standby && cpg.power() == Cpg::Power::standby) {
        processor.enterSleep();
        enterSleep();
    }
    if (cpg.power() == Cpg::Power::standby || cpg.power() == Cpg::Power::waking) {
        updateInterrupts();
        armWake();
    }
}

}  // namespace Sh7707
