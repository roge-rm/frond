//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "ROM.h"
#include "rom_read_hook.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "CPEndian.h"
#include "cputil.h"
#include "guest_memory.h"
#include "mem.h"

struct ArmRom {
    uint32_t base, size;
    uint32_t *data;
    uint32_t *dataPeephole;
    bool ownsData;
    bool protectedFlash;
    RomWriteHook writeHook;
    void *writeHookContext;
    RomReadHook readHook;
    void* readHookContext;
    uint32_t readOverrideStart, readOverrideEnd;
    uint8_t* hookedCode;  // per 4 KiB page: code was fetched through the read hook
};

template <int size>
static bool access(uint8_t *source, void *bufP) {
    switch (size) {
        case 1:

            *(uint8_t *)bufP = *((uint8_t *)source);
            break;

        case 2:

            *(uint16_t *)bufP = le16toh(*((uint16_t *)source));
            break;

        case 4:

            *(uint32_t *)bufP = le32toh(*((uint32_t *)source));
            break;

        case 64:
            ((uint64_t *)bufP)[4] = le64toh(*((uint64_t *)(source + 32)));
            ((uint64_t *)bufP)[5] = le64toh(*((uint64_t *)(source + 40)));
            ((uint64_t *)bufP)[6] = le64toh(*((uint64_t *)(source + 48)));
            ((uint64_t *)bufP)[7] = le64toh(*((uint64_t *)(source + 56)));
            // fallthrough
        case 32:

            ((uint64_t *)bufP)[2] = le64toh(*((uint64_t *)(source + 16)));
            ((uint64_t *)bufP)[3] = le64toh(*((uint64_t *)(source + 24)));
            // fallthrough
        case 16:

            ((uint64_t *)bufP)[1] = le64toh(*((uint64_t *)(source + 8)));
            // fallthrough
        case 8:
            ((uint64_t *)bufP)[0] = le64toh(*((uint64_t *)(source + 0)));
            break;

        default:

            return false;
    }

    return true;
}

template <int size>
static bool romRead(ArmRom* rom, uint32_t pa, void* bufP, uint32_t* backing) {
    if (rom->readHook && pa >= rom->readOverrideStart && uint64_t(pa) + size <= rom->readOverrideEnd) {
        alignas(uint64_t) uint8_t data[size];
        rom->readHook(rom->readHookContext, pa, size, data);
        return access<size>(data, bufP);
    }
    return access<size>((uint8_t*)backing + (pa - rom->base), bufP);
}

template <int size, bool write>
bool romAccessF(void *userData, uint32_t pa, void *bufP) {
    struct ArmRom *rom = (struct ArmRom *)userData;
    if constexpr (write) {
        if (rom->writeHook) return rom->writeHook(rom->writeHookContext, pa, size, bufP);
        return rom->protectedFlash;
    }

    return romRead<size>(rom, pa, bufP, rom->data);
}

#define DECLARE_ACCESS_F_SIZE(sz)                                                \
    template bool romAccessF<sz, true>(void *userData, uint32_t pa, void *bufP); \
    template bool romAccessF<sz, false>(void *userData, uint32_t pa, void *bufP);

DECLARE_ACCESS_F_SIZE(1)
DECLARE_ACCESS_F_SIZE(2)
DECLARE_ACCESS_F_SIZE(4)
DECLARE_ACCESS_F_SIZE(8)
DECLARE_ACCESS_F_SIZE(16)
DECLARE_ACCESS_F_SIZE(32)
DECLARE_ACCESS_F_SIZE(64)

bool romAccessF(void *userData, uint32_t pa, uint_fast8_t size, bool write, void *bufP) {
    if (write) {
        ArmRom *rom = static_cast<ArmRom*>(userData);
        if (rom->writeHook) return rom->writeHook(rom->writeHookContext, pa, size, bufP);
        return rom->protectedFlash;
    }

    switch (size) {
        case 1:
            return romAccessF<1, false>(userData, pa, bufP);

        case 2:
            return romAccessF<2, false>(userData, pa, bufP);

        case 4:
            return romAccessF<4, false>(userData, pa, bufP);

        case 8:
            return romAccessF<8, false>(userData, pa, bufP);

        case 16:
            return romAccessF<16, false>(userData, pa, bufP);

        case 32:
            return romAccessF<32, false>(userData, pa, bufP);

        case 64:
            return romAccessF<64, false>(userData, pa, bufP);

        default:
            return false;
    }
}

template <int size>
bool romInstructionFetch(void *userData, uint32_t pa, void *bufP) {
    struct ArmRom *rom = (struct ArmRom *)userData;

    if (rom->readHook && pa - rom->base < rom->size) rom->hookedCode[(pa - rom->base) >> 12] = 1;
    return romRead<size>(rom, pa, bufP, rom->dataPeephole);
}

template bool romInstructionFetch<1>(void *userData, uint32_t pa, void *bufP);
template bool romInstructionFetch<2>(void *userData, uint32_t pa, void *bufP);
template bool romInstructionFetch<4>(void *userData, uint32_t pa, void *bufP);
template bool romInstructionFetch<8>(void *userData, uint32_t pa, void *bufP);
template bool romInstructionFetch<16>(void *userData, uint32_t pa, void *bufP);
template bool romInstructionFetch<32>(void *userData, uint32_t pa, void *bufP);
template bool romInstructionFetch<64>(void *userData, uint32_t pa, void *bufP);

uint32_t romGetSize(struct ArmRom *rom) { return rom->size; }

void *romGetData(struct ArmRom *rom) { return rom->data; }

void *romResolveAddress(struct ArmRom *rom, uint32_t pa, uint32_t size) {
    const uint64_t end = uint64_t(pa) + size;
    if (pa < rom->base || end > uint64_t(rom->base) + rom->size) return nullptr;
    if (rom->readHook && pa < rom->readOverrideEnd && end > rom->readOverrideStart) return nullptr;

    return reinterpret_cast<uint8_t *>(rom->data) + (pa - rom->base);
}

struct ArmRom *romInit(struct ArmMem *mem, uint32_t adr, void *data, uint32_t size, bool sharedCopy) {
    struct ArmRom *rom = (struct ArmRom *)malloc(sizeof(*rom));
    if (!rom) ERR("cannot alloc ROM at 0x%08x", adr);

    memset(rom, 0, sizeof(*rom));

    rom->base = adr;
    rom->data = (uint32_t *)data;
    rom->size = size;
    if (sharedCopy) {
        if (void *copy = GuestMemory::allocateShared(size)) {
            memcpy(copy, data, size);
            rom->data = static_cast<uint32_t *>(copy);
            rom->ownsData = true;
        }
    }

    rom->dataPeephole = reinterpret_cast<uint32_t *>(malloc(size));
    if (!rom->dataPeephole) ERR("failed to allocate shadow buffer for peephole optimizations");

    memcpy(rom->dataPeephole, rom->data, rom->size);

    if (!memRegionAddRom(mem, adr, size, romAccessF, rom))
        ERR("cannot add RAM at 0x%08x to MEM\n", adr);

    return rom;
}

void romSetProtectedFlash(ArmRom* rom) { rom->protectedFlash = true; }

void romSetWriteHook(ArmRom* rom, RomWriteHook hook, void *context) {
    rom->writeHook = hook;
    rom->writeHookContext = context;
}

void romSetReadHook(ArmRom* rom, uint32_t start, uint32_t end, RomReadHook hook, void* context) {
    if (hook && !rom->hookedCode) {
        rom->hookedCode = static_cast<uint8_t*>(calloc((uint64_t(rom->size) + 0xfff) >> 12, 1));
        if (!rom->hookedCode) ERR("cannot allocate the ROM's code pages");
    }
    rom->readHook = hook;
    rom->readHookContext = context;
    rom->readOverrideStart = start;
    rom->readOverrideEnd = end;
}

bool romTakeHookedCode(ArmRom* rom, uint32_t start, uint32_t end) {
    if (!rom->hookedCode || start < rom->base || end > uint64_t(rom->base) + rom->size) return false;
    for (uint32_t pa = start & ~0xfffu; pa < end; pa += 0x1000) {
        if (!rom->hookedCode[(pa - rom->base) >> 12]) continue;
        memset(rom->hookedCode, 0, (uint64_t(rom->size) + 0xfff) >> 12);
        return true;
    }
    return false;
}

void romRelease(struct ArmRom *rom) {
    if (!rom) return;
    if (rom->ownsData) GuestMemory::releaseShared(rom->data);
    free(rom->dataPeephole);
    free(rom->hookedCode);
    free(rom);
}

void *romGetPeepholeBuffer(struct ArmRom *rom) { return rom->dataPeephole; }
