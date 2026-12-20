#include "mc68349_sram.h"

#include "mc68349_registers.h"

namespace Mc68349 {
namespace {

template <size_t Capacity>
bool contains(uint32_t base, uint32_t address) {
    return (address & ~(uint32_t{Capacity} - 1)) == base;
}

template <size_t Capacity>
M68k32::BusResult transfer(std::array<uint8_t, Capacity>& bank, const M68k32::Access& access,
                         bool protectedWrite) {
    const unsigned start = access.address & (Capacity - 1);
    const unsigned width = static_cast<unsigned>(access.size);
    if ((access.write && protectedWrite) || start + width > Capacity)
        return {0, 0, M68k32::BusStatus::error};

    M68k32::BusResult result{};
    for (unsigned byte = 0; byte < width; ++byte) {
        if (access.write)
            bank[start + byte] = access.value >> (8 * (width - 1 - byte));
        else
            result.value = (result.value << 8) | bank[start + byte];
    }
    return result;
}

}  // namespace

void Sram::reset() {
    resetMappings();
    quadControl = cacheControl = 0;
}

void Sram::resetMappings() {
    for (auto& base : quadBase) base &= ~1u;
    cacheBase.fill(0);
}

uint32_t Sram::read(unsigned offset) const {
    if (offset == 0xc00) return quadControl;
    if (offset == 0xfc0) return cacheControl;
    if (offset >= 0xc10 && offset <= 0xc1c) return quadBase[(offset - 0xc10) / 4];
    if (offset >= 0xfc4 && offset <= 0xfd0) return cacheBase[(offset - 0xfc4) / 4];
    return 0;
}

void Sram::write(unsigned offset, uint32_t value, uint32_t mask) {
    if (offset == 0xc00) {
        quadControl = mergeRegister(quadControl, value, mask & 0x8000);
    } else if (offset == 0xfc0) {
        // The invalidate bits are strobes and always read zero.
        cacheControl = mergeRegister(cacheControl, value, mask & 0x1e1f);
    } else if (offset >= 0xc10 && offset <= 0xc1c && !quadControl) {
        auto& base = quadBase[(offset - 0xc10) / 4];
        base = mergeRegister(base, value, mask & 0xfffffc07);
    } else if (offset >= 0xfc4 && offset <= 0xfd0) {
        auto& base = cacheBase[(offset - 0xfc4) / 4];
        base = mergeRegister(base, value, mask & 0xfffffe01);
    }
}

std::optional<M68k32::BusResult> Sram::access(const M68k32::Access& access) {
    const auto fc = static_cast<unsigned>(access.space);
    if ((fc & 7) != 1 && (fc & 7) != 2 && (fc & 7) != 5 && (fc & 7) != 6)
        return std::nullopt;
    if (!quadControl) {
        for (unsigned bank = 0; bank < quadBase.size(); ++bank) {
            const uint32_t base = quadBase[bank];
            if ((base & 1) && ((fc & 4) || (base & 4)) &&
                contains<1024>(base & ~0x3ffu, access.address))
                return transfer(quadBanks[bank], access, base & 2);
        }
    }
    if (cacheControl & 1) {
        for (unsigned bank = 0; bank < cacheBase.size(); ++bank) {
            const uint32_t base = cacheBase[bank];
            if ((cacheControl & (2u << bank)) &&
                contains<512>(base & ~0x1ffu, access.address)) {
                if (!(fc & 4) && !(base & 1)) return M68k32::BusResult{0, 0, M68k32::BusStatus::error};
                return transfer(cacheBanks[bank], access, cacheControl & (0x200u << bank));
            }
        }
    }
    return std::nullopt;
}

bool Sram::instructionCacheEnabled() const {
    return (cacheControl & 1) && (cacheControl & 0x1e) != 0x1e;
}

}  // namespace Mc68349
