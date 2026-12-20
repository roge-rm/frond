#include "soc_SA11x0.h"

bool Sa11x0::accessIcp(unsigned reg, bool write, uint32_t& value) {
    // Serial infrared uses UTCR4 and the UART FIFOs. Choosing HSSP disconnects
    // those FIFOs. The FIR side has no peer and cannot signal receive or transmit.
    switch (reg) {
        case 0x60:
        case 0x64:
            if (write) hssp[(reg - 0x60) >> 2] = value;
            else value = hssp[(reg - 0x60) >> 2];
            return true;
        case 0x6c:
        case 0x74:
        case 0x78:
            if (!write) value = 0;
            return true;
        default:
            return false;
    }
}
