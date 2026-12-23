#include "helen_machine.h"

#include <algorithm>

HelenMachine::HelenMachine(const Omap1510Board& board) : soc(board) { soc.setTrace(observe, this); }

std::unique_ptr<HelenMachine> HelenMachine::create(Model model, const std::vector<uint8_t>& core, Engine engine) {
    const Omap1510Board* board = nullptr;
    switch (model) {
        case Model::nokia9300: board = &helenBoard; break;
    }
    constexpr uint32_t offset = coreAddress - 0x10000000, end = loaderRecord - 0x10000000;
    if (!board || core.empty() || core.size() > end - offset) return nullptr;
    std::unique_ptr<HelenMachine> machine(new HelenMachine(*board));
    std::copy(core.begin(), core.end(), machine->soc.sdram() + offset);
    if (engine == Engine::fast && !machine->soc.enableFast()) return nullptr;
    return machine;
}

void HelenMachine::setTrace(Omap1510::Trace callback, void* context) {
    trace = callback;
    traceContext = context;
}

void HelenMachine::observe(void* context, const Omap1510::Access& access) {
    auto& self = *static_cast<HelenMachine*>(context);
    if (!access.mapped && !self.lastFault.size) self.lastFault = access;
    if (self.trace) self.trace(self.traceContext, access);
}

bool HelenMachine::step(uint64_t until) {
    if (!soc.passWait(until)) soc.step();
    return !soc.stopped();
}

bool HelenMachine::run(uint64_t until) {
    soc.runUntil(until);
    return !soc.stopped();
}
