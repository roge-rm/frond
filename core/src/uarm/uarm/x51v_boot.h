#pragma once

#include <cstddef>
#include <cstdint>

struct ArmCpu;
struct ArmMem;
struct MemoryBuffer;
struct PxaPwrClk;

namespace X51vBoot {
constexpr uint32_t ramBase = 0xa8000000;
constexpr uint32_t kernelOffset = 0x00200000;

struct KernelImage {
    const uint8_t* data{};
    size_t size{};
};

KernelImage Kernel(const uint8_t* disk, size_t size);
bool Start(KernelImage kernel, MemoryBuffer& ram, ArmCpu* cpu, ArmMem* mem, PxaPwrClk* clocks);
}
