#include "../../sh3/sh3_cpu.h"

#ifdef FROND_DYNARMIC
#include "dynarmic/interface/SH3/sh3.h"
#endif

namespace Sh3 {

#ifdef FROND_DYNARMIC
namespace {

class DynarmicCode final : public FastCode {
   public:
    bool run(const Words& words, const Literals& literals, unsigned count, Registers& regs,
             unsigned readMask, Memory memory, bool* branchT) override {
        return jit.Run(words, literals, count, regs.r, regs.pc, regs.sr, regs.mach, regs.macl, regs.pr, regs.gbr,
                       readMask, {memory.context, memory.read}, branchT);
    }

   private:
    Dynarmic::SH3::Jit jit;
};

}  // namespace
#endif

std::unique_ptr<FastCode> makeFastCode() {
#ifdef FROND_DYNARMIC
    return std::make_unique<DynarmicCode>();
#else
    return nullptr;
#endif
}

}  // namespace Sh3
