#pragma once

#include <cstdint>
#include <string>

namespace M68k32 {

// The trace reader peeks memory without starting a CPU bus cycle.
using PeekWord = uint16_t (*)(void*, uint32_t);
std::string disassemble(uint32_t pc, PeekWord peek, void* context);

}  // namespace M68k32
