#include "rita_intc.h"

uint32_t RitaIntc::pending(unsigned bank) const {
    auto raw = banks[bank].raw;
    if (!bank) {
        const auto pic = pending(1);
        if (pic & ~banks[1].fiq) raw |= 1u << 19;
        if (pic & banks[1].fiq) raw |= 1u << 20;
    }
    return raw & banks[bank].enable;
}

uint32_t RitaIntc::read(unsigned offset) const {
    const unsigned bank = offset >> 8;
    const auto& state = banks[bank];
    switch (offset & 0xff) {
        case 0: return state.enable;
        case 8: return pending(bank);
        case 0xc: return state.priorityLow;
        case 0x10: return state.priorityHigh;
        case 0x14: return state.fiq;
        default: return 0;
    }
}

void RitaIntc::write(unsigned offset, uint32_t value) {
    auto& state = banks[offset >> 8];
    switch (offset & 0xff) {
        case 0: state.enable = value; break;
        case 4: state.raw &= ~value; break;
        case 0xc: state.priorityLow = value; break;
        case 0x10: state.priorityHigh = value; break;
        case 0x14: state.fiq = value; break;
    }
}

void RitaIntc::set(unsigned source, bool level) {
    auto& raw = banks[source >> 5].raw;
    const uint32_t bit = 1u << (source & 31);
    if (level) raw |= bit;
    else raw &= ~bit;
}

bool RitaIntc::irq() const { return (pending(0) & ~banks[0].fiq) != 0; }
bool RitaIntc::fiq() const { return (pending(0) & banks[0].fiq) != 0; }
