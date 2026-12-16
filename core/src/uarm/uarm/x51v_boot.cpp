#include "x51v_boot.h"

#include <cstring>

#include "CPU.h"
#include "mem.h"
#include "memory_buffer.h"
#include "pxa_PwrClk.h"
#include "storage/FatNames.h"
#include "x51v_image.h"

X51vBoot::KernelImage X51vBoot::Kernel(const uint8_t* disk, size_t size) {
    constexpr size_t sectorBytes = 512;
    if (!disk || size != x51vImage::diskBytes) return {};
    for (unsigned i = 0; i < 4; ++i) {
        const auto* entry = disk + 0x1be + i * 16;
        if (entry[4] != 0x23) continue;
        const auto offset = uint64_t(frondStorage::fat::get32(entry + 8)) * sectorBytes;
        const auto bytes = uint64_t(frondStorage::fat::get32(entry + 12)) * sectorBytes;
        if (bytes < sectorBytes || offset > size || bytes > size - offset ||
            std::memcmp(disk + offset + 0x40, "ECEC", 4) != 0)
            return {};
        return {disk + offset, size_t(bytes)};
    }
    return {};
}

bool X51vBoot::Start(KernelImage kernel, MemoryBuffer& ram, ArmCpu* cpu,
                    ArmMem* mem, PxaPwrClk* clocks) {
    if (!kernel.size) return false;
    std::memcpy(static_cast<uint8_t*>(ram.buffer) + kernelOffset, kernel.data, kernel.size);
    memoryBufferMarkRangeDirty(&ram, kernelOffset, kernel.size);

    // Cold entry with the SDRAM bank on SDCS2 and the CPU in turbo mode.
    uint32_t cccr = 0x00000310;
    if (!memAccess(mem, 0x41300000, 4, true, &cccr)) return false;
    pxaPwrClkSetClockConfig(clocks, 3);
    pxaPwrClkSetResetCause(clocks, 1);
    cpuInvalidateCodeCache(cpu);
    cpuSetReg(cpu, 15, ramBase + kernelOffset);
    return true;
}
