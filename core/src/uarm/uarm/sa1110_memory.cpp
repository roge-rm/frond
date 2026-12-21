#include "soc_SA11x0.h"

uint32_t Sa11x0::dramDecodeBytes(unsigned bank, unsigned columns) const {
    if (bank >= 4 || columns < 8 || columns > 12) return 0;
    if (!sa1110) {
        if (!(memory[0] & (1u << bank))) return 0;
        const unsigned rows = 9 + ((memory[0] >> 4) & 3);
        return 1u << (rows + columns + 2);
    }
    const uint32_t config = memory[0] >> (bank >= 2 ? 16 : 0);
    const unsigned rows = (config >> 4) & 7;
    if (!(config & (1u << (bank & 1))) || rows == 7) return 0;
    // DRAC includes the SDRAM's internal bank address bits.
    return 1u << (9 + rows + columns + ((config & 8) ? 1 : 2));
}

uint16_t Sa11x0::staticConfig(unsigned chip) const {
    if (chip >= (sa1110 ? 6u : 4u)) return 0;
    constexpr unsigned msc[3] = {4, 5, 11};
    return memory[msc[chip / 2]] >> ((chip & 1) * 16);
}

bool Sa11x0::alternateBusGranted() const {
    constexpr uint32_t grant = 1u << 21, request = 1u << 22;
    return !sleep && (testControl & (1u << 10)) && (gpioAlt & (grant | request)) == (grant | request) &&
           (gpioDir & (grant | request)) == grant && (gpioIn & request);
}
