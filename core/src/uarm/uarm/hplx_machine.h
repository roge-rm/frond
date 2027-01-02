#pragma once

#include "cf_ata.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "BatteryPower.h"
#include "guest_tools/GuestJobs.h"
#include "guest_tools/TimedInput.h"
#include "sh7707_soc.h"

namespace HpLx {

enum class Board { luke, spitfire };

// The board round the chip as a checkpoint copies it, without its RAM.
struct MachineState {
    struct IoCard {
        void* context{};
        void (*access)(void*, bool attribute, uint32_t offset, bool write, uint8_t*, unsigned){};
        void (*reset)(void*){};
        bool (*irq)(void*){};
    };
    struct Card {
        CfAta ata{};
        CfConfig config{};
        CfAta::Bus storage{};
        IoCard io{};
    };
    std::array<Card, 2> cards{};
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
    std::array<uint16_t, 8> keysByRow{};
    bool keysHeld{};
    enum class PowerKey { released, chord, contact };
    PowerKey powerKey{};
    bool spaceWake{};
    BatteryPower battery{};
    bool penDown{};
    uint16_t penX{};
    uint16_t penY{};
    uint64_t audioPhase{};
    uint8_t audioLevel{};
    bool audioActive{};
    bool serialCable{}, serialCts{};
    uint64_t retiredCount{};
    uint64_t jitInstructions{};
    uint64_t shortInstructions{};
    uint64_t loopInstructions{};
};

class Machine : private MachineState {
   public:
    static constexpr unsigned screenWidth = 640;
    static constexpr unsigned screenHeight = 240;
    static constexpr uint32_t ramBytes = 8u << 20;

    Machine(Board board, std::vector<uint8_t> rom, bool oracleTiming = false, bool modelCost = true,
            bool fastEngine = false);
    // A run loop can defer device clocks between steps. Flush before handing
    // control back to the host or using a borrowed device reference.
    Sh7707::Soc::Step step(uint64_t budgetTicks = 1, bool batchClocks = false) {
        return observing ? observedStep(budgetTicks, batchClocks) : plainStep(budgetTicks, batchClocks);
    }
    void flushClocks() { chip.flushClocks(); }
    // For a debugger: each step runs one instruction, with the same results and timing as the block runner.
    void setDebugStep(bool on) { debugStep = on; }
    uint64_t batchedClockSteps() const { return deferredSteps; }
    uint64_t clockBatches() const { return deferredBatches; }
    bool fastEngine() const { return fastOn; }
    uint64_t retiredInstructions() const { return retiredCount; }
    uint64_t compiledInstructions() const { return jitInstructions; }
    uint64_t shortPlanInstructions() const { return shortInstructions; }
    uint64_t skippedLoopInstructions() const { return loopInstructions; }
    uint64_t skippedIdleSteps() const { return idleSteps; }
    // The guest profiler, made when first asked for. An open window runs one instruction a step, with the
    // same results and timing. The guest channel's instruction is illegal until it is turned on.
    frondTools::Profiler& profiler();
    void enableGuestChannel();
    // Programs started from the host, or null with the channel off.
    frondTools::GuestJobs* guestJobs();
    // A debugger holds the guest from on to off. A profile leaves that host time out.
    void hostPaused(bool on);
    void softReset();
    void hardReset();

    // The whole guest between steps, for the same Machine only: RAM, chip, board, cards without their contents, and the
    // guest's side of the tools. What runs after each restore is the same, cycle for cycle. Refused with an I/O card in,
    // whose state is the host's.
    struct Checkpoint;
    std::shared_ptr<const Checkpoint> checkpoint(std::string& why);
    // Ends an open profile window and a job in progress first, as they belong to the run that is left behind.
    bool restore(const Checkpoint& saved, std::string& why);
    // Input at exact cycles. The caller delivers it.
    frondTools::TimedInput& timedInput();
    // A marker from the host, between steps.
    void hostMarker(uint32_t id, uint32_t value);

    // A session keeps battery-backed RAM and starts a warm boot when loaded.
    bool saveState(std::vector<uint8_t>& out, std::string& why) const;
    bool loadState(const uint8_t* data, size_t size, std::string& why);

    // Keys use the indices in the HP keyboard art.
    void setKey(unsigned key, bool down);
    void setPowerKey(bool down);
    void setBattery(const BatteryPower& value);
    bool powerSleeping() const;
    void setAudioOutput(void* context, void (*output)(void*, uint32_t));
    static constexpr unsigned infraredChannel = 1;
    static constexpr unsigned serialChannel = 2;
    using SerialOutput = void (*)(void*, uint8_t);
    void setSerialOutput(void* context, SerialOutput output);
    void setInfraredOutput(void* context, SerialOutput output, void (*changed)(void*));
    void setSerialInputs(bool cable, bool cts);
    bool serialDtr() const;
    static constexpr unsigned pcCardSocket = 0, compactFlashSocket = 1;
    using MachineState::IoCard;
    bool insertStorage(unsigned socket, CfAta::Bus bus);
    bool insertIoCard(IoCard card);
    void ejectCard(unsigned socket);
    void setStorageWritable(unsigned socket, bool writable);
    bool cardInserted(unsigned socket) const;
    void refreshCardPins(unsigned socket);
    void setPen(bool down, int x = 0, int y = 0);
    Sh7707::Soc& soc() { return chip; }
    const Sh7707::Soc& soc() const { return chip; }
    uint64_t ticks() const { return elapsedHalfTicks / 2; }
    uint32_t clockHz() const { return cpuHz; }
    const std::vector<uint8_t>& romImage() const { return flash; }
    std::string_view debugOutput() const { return debug; }

    bool readPhysical(uint32_t address, unsigned size, uint32_t& value) const;
    // A debugger's RAM write, outside guest time. Fails for anything but RAM.
    bool writeRam(uint32_t address, uint8_t value) { return readMap.write(address, 1, value); }
    bool isRam(uint32_t address) const { return readMap.writableAt(address, 1); }
    bool displayActive() const;
    bool backlightOn() const;
    static uint32_t panelPixel(uint8_t grey, bool backlight);
    bool screen(std::vector<uint8_t>& grey) const;

   private:
    const Board board;
    const uint32_t cpuHz;
    const bool oracleTiming;
    const bool idleSkip;
    const std::vector<uint8_t> flash;
    const std::string romHash;
    static constexpr uint32_t delayLoopAddress = 0x8000b5f6, fillLoopAddress = 0x8000c3a0;
    const bool delayLoop;
    const bool fillLoop;
    std::vector<uint8_t> ram;
    const Sh7707::ReadMap readMap;
    void* audioContext{};
    void (*audioOutput)(void*, uint32_t){};
    void* serialContext{};
    SerialOutput serialOutput{};
    void* infraredContext{};
    SerialOutput infraredOutput{};
    void (*infraredChanged)(void*){};
    Sh7707::Soc chip;
    bool accessCard(uint32_t address, unsigned size, bool write, uint32_t& value);
    void resetCard(unsigned socket);
    void cardControlChanged(unsigned socket, uint8_t old, uint8_t value);
    bool fastOn{};
    bool singleStep{};  // Test-only single-instruction Exact
    bool runnerOn{};    // Decoded block runner, in Fast and Exact
    bool debugStep{};

    struct Tools;  // hplx_tools.cpp
    std::shared_ptr<Tools> tools;
    bool observing{};  // The profiler needs to see every step

    Sh7707::Soc::Step plainStep(uint64_t budgetTicks, bool batchClocks);
    Sh7707::Soc::Step observedStep(uint64_t budgetTicks, bool batchClocks);
    void resetTools();
    void readDebugPort(char value);
    void updateObserving();
    bool read(uint32_t address, unsigned size, uint32_t& value);
    bool write(uint32_t address, unsigned size, uint32_t value);
    void initialiseInputs();
    void reset(bool cold);
    void updateKeys();
    void updateBatteryPins();
    bool onKeyDown() const { return spaceWake || powerKey == PowerKey::contact; }
    void updatePowerKey(bool wasOn);
    void updateAudio(uint64_t halfTicks);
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
