#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "sh7707_soc.h"

namespace HpLx {

enum class Board { luke, spitfire };

class Machine {
   public:
    static constexpr unsigned screenWidth = 640;
    static constexpr unsigned screenHeight = 240;
    static constexpr uint32_t ramBytes = 8u << 20;

    Machine(Board board, std::vector<uint8_t> rom, bool oracleTiming = false, bool modelCost = true,
            bool fastEngine = false);
    // A run loop can defer device clocks between steps. Flush before handing
    // control back to the host or using a borrowed device reference.
    Sh7707::Soc::Step step(uint64_t budgetTicks = 1, bool batchClocks = false);
    void flushClocks() { chip.flushClocks(); }
    uint64_t batchedClockSteps() const { return deferredSteps; }
    uint64_t clockBatches() const { return deferredBatches; }
    bool fastEngine() const { return bool(fastCode); }
    uint64_t compiledInstructions() const { return jitInstructions; }
    uint64_t shortPlanInstructions() const { return shortInstructions; }
    uint64_t skippedLoopInstructions() const { return loopInstructions; }
    uint64_t skippedIdleSteps() const { return idleSteps; }
    void softReset();
    void hardReset();

    // A session keeps battery-backed RAM and starts a warm boot when loaded.
    bool saveState(std::vector<uint8_t>& out, std::string& why) const;
    bool loadState(const uint8_t* data, size_t size, std::string& why);

    void setEnter(bool down);
    void setPen(bool down, int x = 0, int y = 0);
    Sh7707::Soc& soc() { return chip; }
    const Sh7707::Soc& soc() const { return chip; }
    uint64_t ticks() const { return elapsedHalfTicks / 2; }
    uint32_t clockHz() const { return cpuHz; }
    const std::vector<uint8_t>& romImage() const { return flash; }
    std::string_view debugOutput() const { return debug; }

    bool readPhysical(uint32_t address, unsigned size, uint32_t& value) const;
    bool displayActive() const;
    bool screen(std::vector<uint8_t>& grey) const;

   private:
    const Board board;
    const uint32_t cpuHz;
    const bool oracleTiming;
    const bool idleSkip;
    const std::vector<uint8_t> flash;
    const std::string romHash;
    const bool delayLoop;
    const bool fillLoop;
    std::vector<uint8_t> ram;
    const Sh7707::ReadMap readMap;
    std::array<uint8_t, 0x101> asic{};
    std::string debug;
    uint64_t elapsedHalfTicks{};
    uint64_t idleSteps{};
    uint64_t lastRunningHalfTicks{2};
    uint64_t peripheralPhase{};
    uint64_t busPhase{};
    uint64_t rtcPhase{};
    uint64_t executionDeadline{};
    uint64_t deadlineGeneration{};
    uint64_t deferredHalfTicks{};
    uint64_t deferredSteps{};
    uint64_t deferredBatches{};
    Sh7707::ClockRates deferredRates{};
    bool mayDeferUntilDeadline{};
    bool previousQuietStep{};
    bool enterDown{};
    bool penDown{};
    uint16_t penX{};
    uint16_t penY{};
    Sh7707::Soc chip;
    std::unique_ptr<Sh3::FastCode> fastCode;
    uint64_t jitInstructions{};
    uint64_t shortInstructions{};
    uint64_t loopInstructions{};

    bool read(uint32_t address, unsigned size, uint32_t& value);
    bool write(uint32_t address, unsigned size, uint32_t value);
    void initialiseInputs();
    void reset(bool cold);
    void updateEnter();
    void updatePen();
    uint16_t adcSample(unsigned channel) const;
    uint64_t clockTicks(uint64_t& phase, uint32_t rate, uint64_t halfTicks) const;
    uint64_t idleDuration(uint64_t budgetTicks, Sh7707::ClockRates rates);
    uint64_t timeBeforeEvent(const Sh7707::Soc::IdleLimits& limits, Sh7707::ClockRates rates,
                             uint64_t halfTicks) const;
    void advanceClocks(Sh7707::ClockRates rates, uint64_t halfTicks);
    bool updateDeadline(Sh7707::ClockRates rates);
    bool deferClocks(Sh7707::ClockRates rates, uint64_t halfTicks);
};

}  // namespace HpLx
