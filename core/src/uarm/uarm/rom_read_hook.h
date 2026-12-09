#ifndef FROND_ROM_READ_HOOK_H
#define FROND_ROM_READ_HOOK_H

#include <cstdint>

struct ArmRom;

// Overridden reads return little-endian bus bytes. Bypass pointers are disabled over this range.
using RomReadHook = void (*)(void* context, uint32_t pa, uint_fast8_t size, uint8_t* data);
void romSetReadHook(ArmRom* rom, uint32_t start, uint32_t end, RomReadHook hook, void* context);

#endif
