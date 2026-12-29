#pragma once

#include <utility>
#include "SoC.h"
#include "../../mips/mips_state.h"

// The board owns its bus, session sections and peripheral clocks.
template<class Machine>
class SocMips : public SoC {
   public:
    uint64_t CoreHz() const override { return machine.cpu().pclockHz; }
    uint64_t RetiredInstructions() const { return machine.cpu().retired; }
    uint64_t JitInstructions() const { return machine.cpu().jitInstructions; }
    uint32_t Pc() const { return machine.cpu().pc; }
    uint32_t CpuDigest() { return mipsDigest(machine.cpu()); }
    uint64_t Run(uint64_t cycles, uint64_t rate) override { return machine.run(cycles, rate); }

   protected:
    template<class... Args>
    explicit SocMips(Args&&... args) : machine(std::forward<Args>(args)...) {}
    Machine machine;
};
