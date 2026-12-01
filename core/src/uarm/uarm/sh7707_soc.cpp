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

Soc::Soc(Sh3::Bus external, ClockInput input, Io::Hooks hooks, bool modelCost)
    : external(external),
      modelCost(modelCost),
      rtcOscillator(input.rtcOscillator),
      processor({
          this,
          [](void* soc, uint32_t address, unsigned size, uint32_t& value) {
              return static_cast<Soc*>(soc)->read(address, size, value, false);
          },
          [](void* soc, uint32_t address, unsigned size, uint32_t value) {
              return static_cast<Soc*>(soc)->write(address, size, value, false);
          },
          modelCost ? +[](void* soc, uint32_t address, unsigned size, bool write) {
              static_cast<Soc*>(soc)->accountTransfer(address, size, write);
          } : nullptr,
      }, modelCost),
      cpg(input),
      ports(hooks) {}

void Soc::reset(bool powerOn) { reset(powerOn, false); }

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

void Soc::syncDmaRequests() {
    for (unsigned i = 0; i < sizeof(serialDmaEvents) / sizeof(*serialDmaEvents); ++i) {
        dmac.setRequest(static_cast<Dmac::Request>(firstDmaSource + i),
                        ports.dmaRequested(serialDmaEvents[i]));
    }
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
            if (readOnChip(physical, size, value, dma)) return true;
        } else if (external.read && external.read(external.context, physical, size, value)) {
            return true;
        }
    }
    if (!fault) fault = BusFault{address, size, false, dma};
    return false;
}

bool Soc::write(uint32_t address, unsigned size, uint32_t value, bool dma) {
    const uint32_t physical = dma ? address & 0x1fffffff : address;
    if (!fault && validAccess(physical, size)) {
        if (onChip(physical)) {
            if (dma ? ports.write(physical, size, value) : writeOnChip(physical, size, value)) return true;
        } else if (external.write && external.write(external.context, physical, size, value)) {
            return true;
        }
    }
    if (!fault) fault = BusFault{address, size, true, dma};
    return false;
}

void Soc::setNmi(bool high) {
    if (intc.setNmi(high)) dmac.nmi();
}

void Soc::setTimerClockPin(bool high) {
    const bool running = cpg.power() == Cpg::Power::running || cpg.power() == Cpg::Power::sleep;
    timers.setTimerClockPin(high, running && !(cpg.standbyControl() & tmuStop));
}

void Soc::updateInterrupts() {
    const bool deepSleep = cpg.power() == Cpg::Power::standby || cpg.power() == Cpg::Power::waking;
    for (unsigned channel = 0; channel < 3; ++channel) {
        const bool clocked = timers.tmuUsesRtc(channel) || (!deepSleep && !(cpg.standbyControl() & tmuStop));
        intc.setSource(0x400 + channel * 0x20, clocked && timers.tmuInterrupt(channel));
    }
    intc.setSource(0x460, !deepSleep && !(cpg.standbyControl() & tmuStop) && timers.tmuCaptureInterrupt());
    intc.setSource(0x480, timers.rtcAlarmInterrupt());
    intc.setSource(0x4a0, timers.rtcPeriodicInterrupt());
    intc.setSource(0x4c0, timers.rtcCarryInterrupt());
    for (uint16_t event = 0x4e0; event <= 0x540; event += 0x20)
        intc.setSource(event, ports.interruptPending(event));
    intc.setSource(0x560, cpg.watchdogInterrupt());
    intc.setSource(0x580, bsc.compareInterrupt());
    intc.setSource(0x5a0, bsc.overflowInterrupt());
    for (unsigned channel = 0; channel < 4; ++channel)
        intc.setSource(0x800 + channel * 0x20, !(cpg.moduleControl() & dmaStop) && dmac.interrupt(channel));
    for (uint16_t event = 0x880; event <= 0x9a0; event += 0x20)
        intc.setSource(event, ports.interruptPending(event));
    for (unsigned slot = 0; slot < 2; ++slot) intc.setPccInterrupts(slot, ports.pccInterrupts(slot));
    intc.setPintPins(ports.gpioPintLevels(), ports.gpioPintInputMask());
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
    cpg.enterSleep();
    if (cpg.power() == Cpg::Power::standby) {
        wakeRequest = {};
        timers.enterStandby();
        ports.enterStandby();
    }
}

Soc::Step Soc::step() {
    if (!stepBusCycles) previousBusAccess = false;
    stepBusCycles = 0;
    if (fault) return Step::busFault;
    updateInterrupts();
    armWake();
    if (cpg.settling() || cpg.power() == Cpg::Power::standby || cpg.power() == Cpg::Power::waking)
        return Step::halted;

    // Let timers and input advance between units of a long DMA burst.
    if (modelCost && !(cpg.moduleControl() & dmaStop) && dmac.longBurstPending())
        return Step::halted;

    const auto pending = intc.pending();
    const auto request = wakeRequest.event ? wakeRequest : pending;
    processor.setInterrupt(request.event, request.event2, request.priority, request.ignoreBlock);

    const bool wasAsleep = processor.sleeping();
    const auto result = processor.step();
    if (fault) return Step::busFault;
    if (result == Sh3::StepResult::exception) {
        if (request.event && processor.lastEvent() == request.event) {
            intc.acknowledge(request.event2);
            wakeRequest = {};
        }
        if (wasAsleep && !processor.sleeping()) cpg.finishSleep();
        return Step::exception;
    }
    if (!wasAsleep && processor.sleeping()) enterSleep();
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

    const bool busRuns = modelCost || !cpg.sleepStopsBusController();
    if (busRuns && !(cpg.moduleControl() & dmaStop) && !dmac.idle())
        return std::nullopt;

    const auto watchdogLimit = cpg.idlePeripheralLimit();
    if (!watchdogLimit) return std::nullopt;
    return IdleLimits{
        std::min({watchdogLimit, intc.idlePeripheralLimit(),
                  timers.idlePeripheralLimit(!(cpg.standbyControl() & tmuStop)),
                  ports.idlePeripheralLimit()}),
        busRuns ? std::min(bsc.idleBusLimit(cpg.quarterBus()), ports.idleBusLimit()) : UINT64_MAX,
        timers.idleRtcLimit(),
    };
}

void Soc::advance(uint64_t peripheralCycles, uint64_t busCycles, uint64_t rtcCycles, bool quarterBus) {
    if (fault) return;
    if (!rtcOscillator) rtcCycles = 0;
    updateInterrupts();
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
    if (before == Cpg::Power::waking && cpg.power() == Cpg::Power::running) ports.leaveStandby();
    const auto accountedBusTicks = std::min<uint64_t>(busCycles, cpuBusTicksAhead);
    cpuBusTicksAhead -= accountedBusTicks;
    if (busRuns && modelCost) advanceExactBus(busCycles - accountedBusTicks, quarterBus);

    const auto pulses = timers.advance(peripheralsRun ? peripheralCycles : 0, rtcCycles,
                                       peripheralsRun && !(cpg.standbyControl() & tmuStop), peripheralsRun);
    if (peripheralsRun) ports.advance(peripheralCycles, cpg.standbyControl(), cpg.moduleControl());
    if (busRuns) {
        const bool dmaRuns = !(cpg.moduleControl() & dmaStop);
        if (dmaRuns) {
            syncDmaRequests();
            dmac.requestCmt(pulses);
        }
        if (!modelCost) {
            bsc.advance(busCycles, quarterBus);
            if (dmaRuns) dmac.advance(busCycles, dmaMemory(), &Soc::acknowledgeDma, this);
        }
        ports.advanceLcd(busCycles);
    }
    if (before != Cpg::Power::standby && cpg.power() == Cpg::Power::standby) {
        processor.enterSleep();
        enterSleep();
    }
    updateInterrupts();
    armWake();
}

}  // namespace Sh7707
