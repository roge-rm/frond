#pragma once

#include <array>
#include <cstdint>

struct ArmCpu;

// ARM Linux's word-at-a-time CRC32 loop. The first five instructions identify
// a dispatch candidate. The live fetch cache must match the full loop to run it.
inline constexpr std::array<uint32_t, 16> arm1136CrcWords{
    0xe5b13004u, 0xe0200003u, 0xe20030ffu, 0xe79c3103u,
    0xe0230420u, 0xe20030ffu, 0xe79c3103u, 0xe0230420u,
    0xe20030ffu, 0xe79c3103u, 0xe0230420u, 0xe20030ffu,
    0xe79c3103u, 0xe2522001u, 0xe0230420u, 0x1affffefu,
};

uint32_t cpuArm1136Crc(ArmCpu* cpu, uint32_t* regs, uint32_t& cpsr, uint32_t budget);
uint32_t cpuArm1136JitCrc(ArmCpu* cpu, uint32_t* regs, uint32_t& cpsr, uint32_t budget);
