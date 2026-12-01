#pragma once

#include <cstdint>
#include <string>

namespace Sh3 {
std::string disassemble(uint16_t instruction, uint32_t pc);
}
