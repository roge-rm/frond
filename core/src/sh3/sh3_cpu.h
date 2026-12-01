#pragma once

#include <array>
#include <cstdint>

#include "sh3_cost.h"
#include "sh3_mmu.h"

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
    StepResult step();
    unsigned pipelineCycles() const { return pipeline.cycles(); }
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

    bool privileged() const;
    bool t() const;
    void setT(bool value);
    void setStatus(uint32_t value);
    void enterException(uint32_t savedPc, uint32_t vector);
    void fault(uint16_t event, uint16_t vector);
    void illegal();
    bool acceptInterrupt();
    void branchDelayed(uint32_t target);
    uint32_t literalBase() const;

    bool read(uint32_t address, unsigned size, uint32_t& value, Access access, bool inPrivilegedMode);
    bool write(uint32_t address, unsigned size, uint32_t value);
    void load(uint32_t address, unsigned size, uint32_t& value);
    void multiplyAccumulate(unsigned m, unsigned n, unsigned size);
    void divideStep(unsigned m, unsigned n);

    uint32_t readControl(unsigned reg) const;
    void writeControl(unsigned reg, uint32_t value);
    uint32_t& systemRegister(unsigned reg);
    void execute(uint16_t instruction);
};

}  // namespace Sh3
