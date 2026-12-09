#ifndef FROND_PXA3XX_WMMX_H
#define FROND_PXA3XX_WMMX_H

#include <cstdint>

struct ArmCpu;
struct Pxa270wmmx;

Pxa270wmmx* pxa3xxWmmxInit(ArmCpu* cpu);
bool pxa3xxWmmxJitValid(uint32_t word);

#endif
