#pragma once

#include "hplx_machine.h"
#include "sh3_debug.h"

namespace HpLx {

// The GDB server and fault history of an HP LX machine.
class MachineDebugger final : public Sh3::DebugTarget {
   public:
    explicit MachineDebugger(Machine& machine)
        : DebugTarget(machine.soc().cpu()), machine(machine), debugger(*this) {}
    bool start(const Debug::Options& options, std::string& error) { return debugger.start(options, error); }
    // Machine::step with the debugger around it. Waits while the guest is stopped.
    Sh7707::Soc::Step step(uint64_t budgetTicks);
    void halted(const std::string& why) { debugger.halted(why); }
    // The guest went back to a checkpoint. Breakpoints stay.
    void restored() {
        debugger.restored();
        unseen();
    }

    uint64_t cycles() const override { return machine.ticks(); }
    uint64_t instructions() const override { return machine.retiredInstructions(); }
    void waiting(bool on) override { machine.hostPaused(on); }

   protected:
    bool readPhysical(uint32_t address, uint8_t& value) const override;
    bool writePhysical(uint32_t address, uint8_t value) override { return machine.writeRam(address, value); }
    bool writablePhysical(uint32_t address) const override { return machine.isRam(address); }

   private:
    Machine& machine;
    Debug::Debugger debugger;
};

}  // namespace HpLx
