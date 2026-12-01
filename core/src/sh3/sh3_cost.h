#pragma once

#include <algorithm>
#include <cstdint>

namespace Sh3 {

struct PipelineInstruction {
    enum class Status { none, read, update };
    enum class Multiplier { none, read, write, wordProduct, longProduct };

    unsigned cycles{1};
    uint32_t sources{};
    uint32_t loadTarget{};
    Status status{};
    Multiplier multiplier{};
};

class Pipeline {
   public:
    unsigned cycles() const { return stepCycles; }
    bool sameDependencies(const Pipeline& other) const {
        return loadTarget == other.loadTarget && statusDelay == other.statusDelay && macReadDelay == other.macReadDelay;
    }
    void idle() { stepCycles = 1; }
    void flush() { loadTarget = statusDelay = macReadDelay = 0; }
    void exception() {
        // SH-3 software manual §10.4.7, through the final EX stage.
        stepCycles = 6;
        flush();
    }

    void issue(const PipelineInstruction& instruction) {
        using Status = PipelineInstruction::Status;
        using Multiplier = PipelineInstruction::Multiplier;

        unsigned stall = (instruction.sources & loadTarget) != 0;
        if (instruction.status == Status::read) stall = std::max(stall, statusDelay);
        if (instruction.multiplier == Multiplier::read)
            stall = std::max(stall, macReadDelay);
        else if (instruction.multiplier != Multiplier::none && macReadDelay > 1)
            stall = std::max(stall, macReadDelay - 1);
        stepCycles = instruction.cycles + stall;

        loadTarget = instruction.loadTarget;
        statusDelay = instruction.status == Status::update ? 2 : remaining(statusDelay);
        macReadDelay = remaining(macReadDelay);
        // STS needs one more cycle than a multiply or a write to MACH/MACL.
        if (instruction.multiplier == Multiplier::wordProduct) macReadDelay = 3;
        if (instruction.multiplier == Multiplier::longProduct) macReadDelay = 4;
    }

   private:
    uint32_t loadTarget{};
    unsigned statusDelay{};
    unsigned macReadDelay{};
    unsigned stepCycles{1};

    unsigned remaining(unsigned delay) const { return delay > stepCycles ? delay - stepCycles : 0; }
};

}  // namespace Sh3
