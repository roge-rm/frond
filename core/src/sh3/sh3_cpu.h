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

enum class RomLoop { none, delay, fill };

struct RunBudget {
    void* context{};
    unsigned (*available)(void*){};
    RomLoop loop{};
    bool chain{};  // The budget covers successive blocks without an intervening device event.
};

enum class StepResult { retired, exception, sleeping };

// Everything that decides what the CPU does next, so a checkpoint can copy it. Decoded blocks aren't in it, as they are
// checked against memory as they run.
struct CpuState {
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

    // The data access a quiet instruction checked, when it hits the MRU line of its set.
    struct QuietAccess {
        uint32_t address;
        uint32_t physical;
        unsigned size;
        Access access;
        bool valid;
    };

    Pipeline pipeline;
    Registers state;
    Mmu memory;
    Delay delay;
    Interrupt interrupt;
    uint32_t instructionPc{};
    uint16_t lastEventCode{};
    uint16_t lastWord{};  // The last instruction that ran in a step by itself
    bool powerDown{};
    unsigned retired{};
    unsigned fastCycles{};
    unsigned shortRetired{};
    bool blockBranchT{};
    bool blockReordered{};
    unsigned interpretedRetired{};
    QuietAccess quietAccess{};
    bool fastExecuted{};
};

class Cpu : private CpuState {
   public:
    explicit Cpu(Bus bus, bool modelPipeline = false);

    void reset(uint32_t pc = 0xa0000000, bool powerOn = true);
    const Registers& registers() const { return state; }
    void setRegisters(const Registers& registers);
    // Between steps. Both forget the decoded blocks, so what follows is the same each time, down to the counters.
    CpuState checkpoint();
    void restore(const CpuState& saved);
    // A debugger's change between steps: sleep and the pipeline stay, and so does a delay slot unless the PC moves.
    void debugRegisters(const Registers& registers);
    Mmu& mmu() { return memory; }
    const Mmu& mmu() const { return memory; }

    // The board supplies its highest-priority interrupt, held until the board clears it.
    void setInterrupt(uint16_t event, unsigned priority);
    void setInterrupt(uint16_t event, uint16_t event2, unsigned priority, bool ignoreBlock = false);
    void clearInterrupt();
    // The guest channel's reserved instruction. Without a handler, or when it returns false, it is illegal.
    // The handler sees every PREF too, which a program uses to ask if there is a channel.
    static constexpr uint16_t hostCallWord = 0xfacf;
    void setHostCall(void* context, bool (*call)(void*, uint16_t instruction, Registers&)) { hostCallContext = context; hostCall = call; }
    // Copies guest memory for the host, RAM and ROM only. missing is the first byte that couldn't be read.
    Mmu::Peek peek(uint32_t address, uint8_t* out, uint32_t size, uint32_t& missing);
    // After a step of one instruction, for the profiler.
    struct Instruction {
        uint8_t loads, stores;  // Accesses, each at most one 32-bit word
        unsigned issueCycles;   // pipelineCycles() without its stalls
    };
    Instruction lastInstruction() const;
    // True during an instruction's own fetch, when it runs in a step by itself.
    bool fetching() const { return state.pc == instructionPc; }
    // fast runs decoded blocks of quiet instructions (both HP LX engines); results and timing match
    // one-instruction steps.
    StepResult step(bool fast = false, RunBudget budget = {});
    unsigned retiredInstructions() const { return retired; }
    unsigned compiledInstructions() const { return fastExecuted ? retired - shortRetired - interpretedRetired : 0; }
    unsigned interpretedInstructions() const { return interpretedRetired; }
    unsigned shortPlanInstructions() const { return shortRetired; }
    unsigned pipelineCycles() const { return fastCycles ? fastCycles : pipeline.cycles(); }
    uint16_t lastEvent() const { return lastEventCode; }
    bool inDelaySlot() const { return delay.active; }
    uint32_t delayTarget() const { return delay.target; }
    bool sleeping() const { return powerDown; }
    void enterSleep() {
        powerDown = true;
        if (modelPipeline) pipeline.flush();
    }

   private:
    // A decoded block runs ops until one would leave the quiet path, all on one clock boundary.
    // The op's word is in Block::words at the same index.
    struct BlockOp {
        uint32_t value;   // Branch: its address. PC-relative: the address or MOVA result.
        uint16_t cycles;  // Cycles from the block start through this op on its longest path
        uint8_t run;      // Its op function in blockOpTable
    };
    static constexpr unsigned blockLimit = 32;
    static constexpr unsigned blockSideExits = 4;
    // A BT or BF before the block's end: the block goes on past it when it isn't taken.
    struct SideExit {
        uint16_t cycles;  // Cycles from the block start through the taken branch
        uint8_t index;
        Pipeline taken;
    };
    static constexpr unsigned blockLines = (2 * blockLimit + 14) / 16 + 1;
    // The fields runFast reads for a short block come first, so they share a few cache lines.
    struct Block {
        uint32_t pc{};
        bool privileged{};
        // The first word can't start a block in this mode.
        bool rejected{};
        uint8_t count{};
        uint8_t lineCount{};
        uint8_t branchIndex{};  // count when the block has no branch
        bool alternateOnT{};
        uint16_t cycles{};
        uint16_t alternateCycles{};
        uint8_t otherPages{};  // Bit per code line in another 1 KB page than the first
        uint16_t worstCycles{};  // The longest path's cycles, through any exit
        uint32_t sideMask{};     // Bit per op index that is a side exit
        Pipeline input;
        std::array<uint32_t, blockLines> linePhysical{};
        std::array<uint8_t, blockLines + 1> lineStart{};  // First op index in each code line
        std::array<const uint8_t*, blockLines> lineBytes{};
        const Block* next{};  // The block that ran after this one last time, to prefetch
        Pipeline end;
        Pipeline alternate;
        std::array<uint16_t, blockLimit> words{};
        std::array<BlockOp, blockLimit> ops{};
        std::array<SideExit, blockSideExits> sides{};
    };

    // Two ways a set; blockRecent marks the way to keep when a new block replaces one.
    static constexpr unsigned blockSets = 8192;
    std::unique_ptr<Block[]> blocks;
    std::unique_ptr<uint8_t[]> blockRecent;
    std::unique_ptr<uint32_t[]> blockSeen;  // The last start that missed in each set
    // A block start whose first op just failed; the next runFast call there goes straight to step().
    uint32_t blockMissPc = 1;
    Block* lastBlock{};  // The block before this one in the chain
    const Block* runningBlock{};
    bool blockCodeStore{};  // An op stored into the running block's code
    Bus bus;
    const bool modelPipeline;
    void* hostCallContext{};
    bool (*hostCall)(void*, uint16_t, Registers&){};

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
    static bool runBlockOp(Cpu& cpu, const BlockOp& block, uint16_t word);
    template <std::size_t... index>
    static constexpr auto blockOpTable(std::index_sequence<index...>);
    bool blockEligible(Dynarmic::SH3::Op op, unsigned m, bool slot) const;
    bool buildBlock(Block& block, uint32_t pc, uint32_t physical, const uint8_t* lineBytes);
    void timeBlock(Block& block);
    void forgetBlocks();
    bool runFast(RunBudget budget, unsigned& available, uint32_t& fetchedWord);
    unsigned fetchLine(const Block& block, unsigned line, Mmu::TouchUndo& undo);
    bool skipDelayLoop(RunBudget budget);
    bool skipFillLoop(RunBudget budget);
};

}  // namespace Sh3
