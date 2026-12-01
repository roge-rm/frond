#pragma once

#include <array>
#include <cstdint>

#include "sh3_mmu.h"

namespace Sh7707 {

class Dmac {
   public:
    enum class Request : unsigned { external = 0, automatic = 4, irdaTx = 10, irdaRx, scifTx, scifRx, adc, cmt };

    bool read(uint32_t address, unsigned size, uint32_t& value);
    bool write(uint32_t address, unsigned size, uint32_t value);
    void setExternalRequest(unsigned channel, bool high);
    void setRequest(Request request, bool high);
    void setPeripheralRequests(uint16_t levels);
    bool requestCmt(uint64_t matches);
    void nmi();
    bool interrupt(unsigned channel) const;
    uint32_t moduleInterrupts() const;
    bool interruptsChanged() const { return irqChanged; }
    void clearInterruptChange() { irqChanged = false; }
    bool idle(bool allowWaitingCmt) const;

    using Acknowledge = void (*)(void*, Request);
    void advance(uint64_t busCycles, const Sh3::Bus& bus, Acknowledge ack, void* context);

    using AccessCycles = unsigned (*)(void*, uint32_t address, unsigned size, bool write);
    bool busRequested(bool cpuWaiting) const;
    bool longBurstPending() const;
    bool transferUnitActive() const { return timed.phase != TransferPhase::idle; }
    bool busAccessActive() const { return timed.cyclesRemaining != 0; }
    void cpuBusGranted() { yieldToCpu = false; }
    uint64_t requestClockLimit() const;
    void advanceRequestClocks(uint64_t busCycles);
    void advanceBusCycle(const Sh3::Bus& bus, Acknowledge ack, void* context, AccessCycles cost);

   private:
    struct Channel {
        uint32_t source{};
        uint32_t destination{};
        uint32_t count{};
        uint32_t control{};
        uint32_t reloadSource{};
        unsigned reloadCount{};
        uint64_t requests{};
        bool endRead{};
        bool burstActive{};
    };

    enum class TransferPhase { idle, indirectAddress, indirectWait, read, write };

    struct TimedTransfer {
        TransferPhase phase{};
        unsigned channel{};
        unsigned cyclesRemaining{};
        unsigned size{};
        uint32_t source{};
        uint32_t destination{};
        uint32_t control{};
        uint32_t value{};
    };

    std::array<Channel, 4> channels{};
    std::array<unsigned, 4> roundRobin{0, 1, 2, 3};
    std::array<bool, 2> externalHigh{true, true};
    std::array<unsigned, 2> externalDelay{};
    TimedTransfer timed{};
    bool yieldToCpu{};
    uint16_t sourceLevels{};
    uint16_t operation{};
    bool nmiRead{};
    bool irqChanged{};

    bool enabled(unsigned channel) const;
    bool queue(Request request, uint64_t pulses);
    bool ready(unsigned channel) const;
    bool transfer(unsigned channel, const Sh3::Bus& bus);
    void finishTransfer(unsigned index, unsigned size, uint32_t control, bool signalEnd = true);
    bool timedReady(unsigned index) const;
    unsigned timedChannel(bool cpuWaiting) const;
    void finishTimedTransfer(Acknowledge ack, void* context);
    void cancel(unsigned channel);
};

}  // namespace Sh7707
