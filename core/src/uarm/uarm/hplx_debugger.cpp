#include "hplx_debugger.h"

namespace HpLx {

Sh7707::Soc::Step MachineDebugger::step(uint64_t budgetTicks) {
    using Step = Sh7707::Soc::Step;
    const auto& cpu = machine.soc().cpu();
    debugger.boundary(cpu.sleeping());
    const bool single = debugger.needsSteps();
    machine.setDebugStep(single);
    if (!single) {
        debugger.unrecorded();
        unseen();
        return machine.step(budgetTicks, true);
    }
    auto instruction = before();
    const auto result = machine.step(budgetTicks, true);
    if (result == Step::retired || result == Step::exception) {
        after(instruction, result == Step::exception);
        debugger.completed(instruction);
    }
    return result;
}

bool MachineDebugger::readPhysical(uint32_t address, uint8_t& value) const {
    uint32_t word;
    if (!machine.readPhysical(address, 1, word)) return false;
    value = uint8_t(word);
    return true;
}

}  // namespace HpLx
