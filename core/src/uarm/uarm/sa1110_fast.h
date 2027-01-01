#ifndef FROND_SA1110_FAST_H
#define FROND_SA1110_FAST_H

#include <cstdint>

struct ArmCpu;

// Same StrongARM short blocks, including cached RAM lines on boards that report physical stores.
uint32_t cpuSa1100RunCachedRamJit(ArmCpu*, uint32_t budget, int* stop, uint32_t* instructions);
// A RAM write outside the CPU store path, such as DMA or cache writeback.
void cpuArm920PhysicalStore(ArmCpu*, uint32_t address, uint32_t size);

#endif
