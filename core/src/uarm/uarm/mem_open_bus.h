#ifndef FROND_MEM_OPEN_BUS_H
#define FROND_MEM_OPEN_BUS_H

#include <cstdint>

struct ArmMem;

// An unpopulated bus range. Read zero, discard writes and leave it out of the data cache.
bool memRegionAddOpenBus(ArmMem* mem, uint32_t address, uint32_t size);
bool memIsOpenBus(ArmMem* mem, uint32_t address, uint32_t size);

#endif
