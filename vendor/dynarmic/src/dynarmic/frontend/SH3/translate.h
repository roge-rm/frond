#pragma once

#include "dynarmic/interface/SH3/sh3.h"

namespace Dynarmic::A32 {
class IREmitter;
}

namespace Dynarmic::SH3 {

// A32 has 32 single-word extended registers. Spill late literal slots into R0–R5.
inline constexpr unsigned gbrExtReg = 21;
inline constexpr unsigned firstLiteralExtReg = gbrExtReg + 1;
inline constexpr unsigned branchTReg = 14;
inline constexpr unsigned literalExtRegs = 32 - firstLiteralExtReg;

bool Translate(A32::IREmitter& ir, uint16_t word, unsigned index, bool dependentRead = false);
void TranslateExit(A32::IREmitter& ir, const Jit::Words& words, unsigned count);

}  // namespace Dynarmic::SH3
