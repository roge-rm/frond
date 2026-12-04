#pragma once

#include <array>
#include <cstdint>

namespace v30::cost {

// NEC V20/V30 User's Manual, section 12, uPD70116 even-address clocks.
// Memory forms include the two-clock effective address generator.
inline constexpr unsigned busCycle = 4;
inline constexpr unsigned effectiveAddress = 2;
inline constexpr unsigned prefix = 2;
inline constexpr unsigned interrupt = 38;
inline constexpr unsigned irq = interrupt + 8; // Two interrupt acknowledge transfers.
inline constexpr unsigned poll = 5;

constexpr unsigned operand(unsigned reg, unsigned mem, bool isRegister) {
    return isRegister ? reg : mem + effectiveAddress;
}

inline constexpr std::array<unsigned, 256> base = {{
    // 0x00-0x3f: ALU, segment stack operations and decimal adjustments.
    2,2,2,2,4,4,8,8, 2,2,2,2,4,4,8,0,
    2,2,2,2,4,4,8,8, 2,2,2,2,4,4,8,8,
    2,2,2,2,4,4,0,3, 2,2,2,2,4,4,0,3,
    2,2,2,2,4,4,0,7, 2,2,2,2,4,4,0,7,
    // 0x40-0x7f: INC/DEC, PUSH/POP, strings and conditional jumps.
    2,2,2,2,2,2,2,2, 2,2,2,2,2,2,2,2,
    8,8,8,8,8,8,8,8, 8,8,8,8,8,8,8,8,
    35,43,18,2,0,0,2,2, 8,39,7,31,10,10,10,10,
    4,4,4,4,4,4,4,4, 4,4,4,4,4,4,4,4,
    // 0x80-0xbf: Group ALU, transfers, POLL and strings.
    4,4,4,4,2,2,3,3, 2,2,2,2,2,0,2,0,
    3,3,3,3,3,3,3,3, 2,4,21,3,8,8,3,2,
    10,10,9,9,11,11,13,13, 4,4,7,7,7,7,7,7,
    4,4,4,4,4,4,4,4, 4,4,4,4,4,4,4,4,
    // 0xc0-0xff: Shifts, control flow, ports and flag operations.
    0,0,20,15,0,0,0,0, 12,6,24,21,0,0,2,27,
    0,0,0,0,15,7,9,9, 2,2,2,2,2,2,2,2,
    5,5,5,5,9,9,8,8, 16,12,15,12,8,8,8,8,
    0,0,0,0,2,2,0,0, 2,2,2,2,2,2,0,0,
}};

struct Repeat {
    unsigned setup;
    unsigned iteration;
};

constexpr Repeat string(uint8_t opcode) {
    switch (opcode & 0xfe) {
        case 0x6c: case 0x6e: return {9, 8};
        case 0xa4: return {11, 8};
        case 0xa6: return {7, 14};
        case 0xaa: return {7, 4};
        case 0xac: return {7, 9};
        default: return {7, 10};
    }
}

}
