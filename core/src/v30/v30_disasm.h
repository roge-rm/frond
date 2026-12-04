#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace v30 {

struct Disassembly {
    std::string text;
    size_t length;
};

// ip is the offset of bytes[0] in CS. A truncated instruction has length zero.
Disassembly disassemble(const uint8_t* bytes, size_t size, uint16_t ip = 0);

}  // namespace v30
