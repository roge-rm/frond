#ifndef FROND_PXA3XX_GCU_2D_H
#define FROND_PXA3XX_GCU_2D_H

#include <array>
#include <cstdint>

struct ArmMem;

// The pixels of the PXA31x 2D graphics controller. No registers here: each call gets the surfaces, the settings and
// the instruction's words, and draws all of it at once.
namespace pxa3xxGcu2d {
constexpr uint32_t sramBase = 0x5c000000, sramSize = 0x40000;
constexpr unsigned lastFormat = 0xb;

struct Surface {
    uint32_t base, step, stride, format;
};

// A pixel as the unit works on it: blue, green, red and alpha from the bottom, 16 bits each.
using Pixel = uint64_t;

// GCALPHASET and GCTSET: the value, and bit 16 when it's to be used.
struct Defaults {
    uint32_t alpha, transparency;
};

// Bytes of a pixel in the scratch register instructions, which have no step size.
unsigned PackedBytes(unsigned format);
Pixel Expand(unsigned format, uint64_t raw, const Defaults& defaults);
uint64_t Reduce(unsigned format, Pixel pixel, const Defaults& defaults);

// Reads or writes bytes of guest RAM, ROM (reads only) or internal SRAM. False, with nothing done, anywhere else.
bool Access(ArmMem* memory, uint32_t address, unsigned bytes, bool write, void* data);

enum class Result {
    drawn,
    badAddress,   // nothing answers at address: it stopped there
    sourceShort,  // a stretch needs more source pixels than its source size gives
    malformed,    // a wrong length or a reserved field: nothing drawn
    unknown,      // not in the manual: nothing drawn
};
struct Outcome {
    Result result;
    uint32_t address;
    bool wrote;
};

// The work in an instruction: clocks of the unit's own, on the system bus, and of the memory.
struct Work {
    uint64_t bus, memory;
};
// ASSUMPTION: the manual has no rates, so these are estimates by instruction, size and format. Nothing for an
// instruction Draw() leaves out. An instruction that stops early is charged for all of it.
Work Estimate(const Surface& destination, const std::array<Surface, 2>& sources, const uint32_t* packet, unsigned words);

// packet is a whole 2D instruction, words long with its first. scratch is the eight scratch registers' words.
Outcome Draw(ArmMem* memory, const Surface& destination, const std::array<Surface, 2>& sources, const Defaults& defaults,
             const uint32_t* packet, unsigned words, const uint32_t* scratch);
}

#endif
