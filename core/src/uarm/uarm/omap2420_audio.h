#ifndef FROND_OMAP2420_AUDIO_H
#define FROND_OMAP2420_AUDIO_H

#include <algorithm>
#include <array>
#include <cstdint>

#include "omap1710_dsp.h"

class Omap2420DspMailbox {
public:
    static constexpr uint32_t base = 0x48094000;

    explicit Omap2420DspMailbox(Omap1710Dsp& dsp) : dsp(dsp) {}

    bool access(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if (offset >= 0x120 || (offset & 3)) return false;
        switch (offset) {
            case 0x00: if (!write) value = 0x10; return true;
            case 0x10:
                if (write && (value & 2)) {
                    irqEnable = {};
                    dsp.reset();
                }
                if (write) config = value & ~2u;
                else value = config;
                return true;
            case 0x14: if (!write) value = 1; return true;
            case 0x40: if (write) dsp.sendMessage(value, now); else value = 0; return true;
            case 0x44: if (!write) value = dsp.popMessage(); return true;
            case 0xc4: if (!write) value = std::min<size_t>(dsp.messageCount(), 4); return true;
        }
        if (offset >= 0x100) {
            const unsigned user = (offset - 0x100) / 8;
            if (offset & 4) {
                if (write) irqEnable[user] = value;
                else value = irqEnable[user];
            } else if (!write) {
                value = user == 0 ? irqStatus() : 0;
            }
            return true;
        }
        if (!write) value = 0;
        return true;
    }

    bool irq() const { return (irqEnable[0] & irqStatus()) != 0; }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    uint32_t irqStatus() const { return 2 | (dsp.irq() ? 4 : 0); }

    Omap1710Dsp& dsp;
    uint32_t config = 0;
    std::array<uint32_t, 4> irqEnable{};
};

class Omap2420Eac {
public:
    static constexpr uint32_t base = 0x48090000;

    bool access(unsigned offset, bool write, uint32_t& value) {
        if (offset >= 0x10a || (offset & 3)) return false;
        switch (offset) {
            case 0x100: if (!write) value = 0x10; break;
            case 0x104:
                if (write && (value & 2)) registers.fill(0);
                if (write) registers[offset / 4] = value & ~2u;
                else value = registers[offset / 4];
                break;
            case 0x108: if (!write) value = 0x3f; break;
            default:
                if (write) registers[offset / 4] = value;
                else value = registers[offset / 4];
                break;
        }
        return true;
    }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    std::array<uint16_t, 0x10c / 4> registers{};
};

class NokiaN810Aic33 {
public:
    static constexpr unsigned address = 0x18;

    NokiaN810Aic33() { reset(); }

    void reset() {
        registers = {};
        page = index = 0;
        registers[0][3] = 0x10;
        registers[0][4] = 0x04;
        registers[0][15] = registers[0][16] = 0x80;
        std::fill_n(registers[0].begin() + 17, 8, 0xff);
        registers[0][42] = 0x80;
        registers[0][43] = registers[0][44] = 0x80;
    }

    uint8_t page0(unsigned reg) const { return registers[0][reg]; }
    void startWrite() { expectingIndex = true; }

    void send(uint8_t value) {
        if (expectingIndex) {
            index = value & 0x7f;
            expectingIndex = false;
            return;
        }
        const unsigned reg = nextRegister();
        if (reg == 0) page = value & 1;
        else if (page == 0 && reg == 1 && (value & 0x80)) reset();
        else if (page != 0 || (reg != 36 && reg != 94 && reg != 95)) registers[page][reg] = value;
    }

    uint8_t receive() {
        const unsigned reg = nextRegister();
        return reg ? registers[page][reg] : page;
    }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    unsigned nextRegister() {
        const unsigned reg = index;
        index = (index + 1) & 0x7f;
        return reg;
    }

    std::array<std::array<uint8_t, 128>, 2> registers{};
    unsigned page = 0, index = 0;
    bool expectingIndex = false;
};

#endif
