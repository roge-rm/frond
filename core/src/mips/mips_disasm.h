#pragma once

#include <cstdint>
#include <string>

// PC bit zero selects MIPS16. Put the first fetched halfword in the low bits.
std::string mipsDisassemble(uint32_t pc, uint32_t bits, unsigned& bytes);
