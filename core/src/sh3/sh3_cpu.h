#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <utility>

#include "sh3_cost.h"
#include "sh3_mmu.h"

namespace Dynarmic::SH3 { enum class Op : uint8_t; }

namespace Sh3 {

struct Registers {
    std::array<uint32_t, 16> r{};
    std::array<uint32_t, 8> bank{};  // Inactive R0–R7 bank.
    uint32_t pc{};
    uint32_t sr{};
    uint32_t gbr{};
    uint32_t vbr{};
    uint32_t ssr{};
    uint32_t spc{};
    uint32_t mach{};
    uint32_t macl{};
    uint32_t pr{};
};

class FastCode {
   public:
    static constexpr unsigned capacity = 2 * Bus::CodeLine{}.size();
    using Words = std::array<uint16_t, capacity>;
    virtual ~FastCode() = default;
    using Literals = std::array<uint32_t, capacity>;
    struct Memory {
        void* context;
        bool (*read)(void*, uint32_t, unsigned, uint32_t&);
    };
    virtual bool run(const Words& words, const Literals& literals, unsigned count, Registers& regs,
                     unsigned readMask = 0, Memory memory = {nullptr, nullptr}, bool* branchT = nullptr) = 0;
};

std::unique_ptr<FastCode> makeFastCode();

enum class RomLoop { none, delay, fill };

struct RunBudget {
    void* context{};
    unsigned (*available)(void*){};
    RomLoop loop{};
    bool chain{};  // The budget covers successive blocks without an intervening device event.
};

enum class StepResult { retired, exception, sleeping };

class Cpu {
   public:
    explicit Cpu(Bus bus, bool modelPipeline = false);

    void reset(uint32_t pc = 0xa0000000, bool powerOn = true);
    const Registers& registers() const { return state; }
    void setRegisters(const Registers& registers);
    Mmu& mmu() { return memory; }
    const Mmu& mmu() const { return memory; }

    // The board supplies its highest-priority interrupt, held until the board clears it.
    void setInterrupt(uint16_t event, unsigned priority);
    void setInterrupt(uint16_t event, uint16_t event2, unsigned priority, bool ignoreBlock = false);
    void clearInterrupt();
    StepResult step(FastCode* fast = nullptr, RunBudget budget = {});
    unsigned retiredInstructions() const { return retired; }
    unsigned compiledInstructions() const { return fastExecuted ? retired - shortRetired - interpretedRetired : 0; }
    unsigned interpretedInstructions() const { return interpretedRetired; }
    unsigned shortPlanInstructions() const { return shortRetired; }
    unsigned pipelineCycles() const { return fastCycles ? fastCycles : pipeline.cycles(); }
    uint16_t lastEvent() const { return lastEventCode; }
    bool inDelaySlot() const { return delay.active; }
    bool sleeping() const { return powerDown; }
    void enterSleep() {
        powerDown = true;
        if (modelPipeline) pipeline.flush();
    }

   private:
    struct Delay {
        uint32_t origin{};
        uint32_t target{};
        bool active{};
        bool fetchPrivileged{};
    };

    struct Interrupt {
        uint16_t event{};
        uint16_t event2{};
        unsigned priority{};
        bool ignoreBlock{};
    };

    using ShortOp = void (*)(Cpu&, uint16_t, uint32_t);
    static constexpr unsigned shortPlanLimit = 10;

    struct FastPlan {
        FastCode::Words words;
        Pipeline input;
        Pipeline end;
        Pipeline alternate;
        uint32_t pc;
        unsigned count{};
        unsigned literalMask;
        unsigned readMask;
        unsigned cycles;
        unsigned alternateCycles;
        bool alternateOnT;
        std::array<ShortOp, shortPlanLimit> shortOps{};
        unsigned branchIndex{shortPlanLimit};
        // Code at pc whose first two words can't start a block, whatever the state.
        bool rejected{};
    };

    static constexpr unsigned fastPlanCount = 1024;
    std::unique_ptr<FastPlan[]> fastPlans;
    Bus bus;
    const bool modelPipeline;
    Pipeline pipeline;
    Registers state;
    Mmu memory;
    Delay delay;
    Interrupt interrupt;
    uint32_t instructionPc{};
    uint16_t lastEventCode{};
    bool powerDown{};
    unsigned retired{};
    unsigned fastCycles{};
    unsigned shortRetired{};
    unsigned interpretedRetired{};
    // The data access a quiet instruction checked, when it hits the MRU line of its set.
    struct QuietAccess {
        uint32_t address;
        uint32_t physical;
        unsigned size;
        Access access;
        bool valid;
    } quietAccess{};
    bool fastExecuted{};

    bool privileged() const;
    bool t() const;
    void setT(bool value);
    void setStatus(uint32_t value);
    void enterException(uint32_t savedPc, uint32_t vector);
    void fault(uint16_t event, uint16_t vector);
    void illegal();
    bool interruptReady() const;
    bool acceptInterrupt();
    bool illegalInstruction(Dynarmic::SH3::Op op, unsigned m) const;
    bool quietData(uint32_t address, unsigned size, Access access);
    bool quietInstruction(uint16_t instruction, Pipeline& issued);
    void branchDelayed(uint32_t target);
    uint32_t literalBase() const;

    template <Access access>
    bool read(uint32_t address, unsigned size, uint32_t& value, bool inPrivilegedMode);
    bool write(uint32_t address, unsigned size, uint32_t value);
    void load(uint32_t address, unsigned size, uint32_t& value);
    void multiplyAccumulate(unsigned m, unsigned n, unsigned size);
    void divideStep(unsigned m, unsigned n);

    uint32_t readControl(unsigned reg) const;
    void writeControl(unsigned reg, uint32_t value);
    uint32_t& systemRegister(unsigned reg);
    void execute(uint16_t instruction, const Pipeline* issued = nullptr);
    template <Dynarmic::SH3::Op operation>
    void executeDecoded(Dynarmic::SH3::Op op, uint16_t instruction, uint32_t literal);
    template <Dynarmic::SH3::Op op>
    static void executeShortOp(Cpu& cpu, uint16_t instruction, uint32_t literal);
    template <std::size_t... index>
    static constexpr auto shortOpTable(std::index_sequence<index...>);
    static void prepareShortPlan(FastPlan& plan);
    bool runShortPlan(const FastPlan& plan, const FastCode::Literals& literals);
    bool runFast(FastCode& fast, RunBudget budget, unsigned& available, uint32_t& fetchedWord,
                 bool allowDependentReads = true);
    bool skipDelayLoop(RunBudget budget);
    bool skipFillLoop(RunBudget budget);
    bool fastRead(uint16_t word, uint32_t pcBase, uint32_t& value);
    bool peekFastData(uint32_t address, unsigned size, uint32_t& value);
};

}  // namespace Sh3
