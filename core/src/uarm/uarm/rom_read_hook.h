#ifndef FROND_ROM_READ_HOOK_H
#define FROND_ROM_READ_HOOK_H

#include <cstdint>

struct ArmRom;

// Overridden reads return little-endian bus bytes. Bypass pointers are disabled over this range.
using RomReadHook = void (*)(void* context, uint32_t pa, uint_fast8_t size, uint8_t* data);
void romSetReadHook(ArmRom* rom, uint32_t start, uint32_t end, RomReadHook hook, void* context);

// Whether code was fetched through the hook from the 4 KiB pages holding [start, end) since this was last true.
// True forgets every page, for a board that drops all translated code when flash it ran from changes.
bool romTakeHookedCode(ArmRom* rom, uint32_t start, uint32_t end);

#endif
