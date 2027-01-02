#ifndef FROND_OMAP2420_MCSPI_H
#define FROND_OMAP2420_MCSPI_H

#include <array>
#include <cstdint>

struct Omap2420SnapshotCodec;
struct Omap3430SnapshotCodec;

namespace omap2420 {

class McSpi {
public:
    struct Target {
        void* context = nullptr;
        void (*select)(void*, bool) = nullptr;
        uint32_t (*exchange)(void*, uint32_t, unsigned, bool) = nullptr;
    };

    explicit McSpi(unsigned channels) : channelCount(channels) {}

    void attach(unsigned cs, Target device) { targets[cs] = device; }
    bool dmaRequest(unsigned cs, bool write) const {
        const auto& channel = channels[cs];
        return (channel.control & enable) && (channel.configuration & (write ? 1u << 14 : 1u << 15));
    }

    void dmaWrite(unsigned cs, uint32_t value) {
        exchange(cs, value);
    }

    uint32_t dmaRead(unsigned cs) {
        auto& channel = channels[cs];
        if (!channel.rxValid) exchange(cs, channel.tx);
        channel.rxValid = false;
        return channel.rx;
    }

    // Receive-only channels keep clocking while the guest waits for RX_FULL.
    void clockReceive() {
        for (unsigned cs = 0; cs < channelCount; ++cs) {
            auto& channel = channels[cs];
            if ((irqEnable & (4u << (4 * cs))) && channel.rxStream && !channel.rxValid)
                exchange(cs, channel.tx);
        }
    }

    bool irq() const { return (irqStatus & irqEnable) != 0; }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if (size != 4 || (offset & 3)) return false;
        if (offset >= 0x2c) {
            const unsigned cs = (offset - 0x2c) / 0x14;
            if (cs >= channelCount) return false;
            return channelAccess(cs, (offset - 0x2c) % 0x14, write, value);
        }
        switch (offset) {
            case 0x00: if (!write) value = 0x21; return true;
            case 0x10:
                if (write && (value & 2)) reset();
                if (write) sysconfig = value & ~2u;
                else value = sysconfig;
                return true;
            case 0x14: if (!write) value = 1; return true;
            case 0x18: if (write) irqStatus &= ~value; else value = irqStatus; return true;
            case 0x1c: return reg(irqEnable, write, value);
            case 0x20: return reg(wakeup, write, value);
            case 0x24: return reg(test, write, value);
            case 0x28: return reg(mode, write, value);
            default: return false;
        }
    }

private:
    friend struct ::Omap2420SnapshotCodec;
    friend struct ::Omap3430SnapshotCodec;
    static constexpr uint32_t force = 1u << 20, enable = 1u, rxOnly = 1u << 12, txOnly = 2u << 12;
    static constexpr uint32_t transferMode = 3u << 12;
    struct Channel {
        uint32_t configuration = 0, control = 0, tx = 0, rx = 0;
        bool rxValid = false, rxStream = false;
    };

    static bool reg(uint32_t& state, bool write, uint32_t& value) {
        if (write) state = value;
        else value = state;
        return true;
    }

    void select(unsigned cs, bool active) {
        const auto& target = targets[cs];
        if (target.select) target.select(target.context, active);
    }

    void reset() {
        for (unsigned cs = 0; cs < channelCount; ++cs)
            if (channels[cs].configuration & force) select(cs, false);
        channels = {};
        sysconfig = irqStatus = irqEnable = wakeup = test = mode = 0;
    }

    void exchange(unsigned cs, uint32_t word) {
        auto& channel = channels[cs];
        const unsigned bits = ((channel.configuration >> 7) & 31) + 1;
        const uint32_t mask = UINT32_MAX >> (32 - bits);
        const uint32_t direction = channel.configuration & transferMode;
        const auto& target = targets[cs];
        const bool selected = (channel.configuration & force) != 0;
        if (!selected) select(cs, true);
        const uint32_t response =
            target.exchange ? target.exchange(target.context, word & mask, bits, direction == rxOnly) : mask;
        if (!selected) select(cs, false);
        irqStatus |= 1u << (4 * cs);
        // With CS held, a transmit-only transfer runs out of data after the last word.
        if (selected && direction == txOnly) irqStatus |= 2u << (4 * cs);
        if (direction != txOnly) {
            channel.rx = response & mask;
            channel.rxValid = true;
            irqStatus |= 1u << (4 * cs + 2);
        }
    }

    bool channelAccess(unsigned cs, unsigned offset, bool write, uint32_t& value) {
        auto& channel = channels[cs];
        switch (offset) {
            case 0x00:
                if (write) {
                    const uint32_t changed = channel.configuration ^ value;
                    channel.configuration = value;
                    if (changed & transferMode) channel.rxStream = false;
                    if (changed & force) select(cs, (value & force) != 0);
                } else {
                    value = channel.configuration;
                }
                return true;
            case 0x04:
                if (!write) {
                    if ((channel.control & enable) && channel.rxStream && !channel.rxValid) exchange(cs, channel.tx);
                    value = (channel.control & enable ? 6u : 0u) | uint32_t(channel.rxValid);
                }
                return true;
            case 0x08:
                if (write && !(value & enable)) channel.rxStream = false;
                return reg(channel.control, write, value);
            case 0x0c:
                if (write) {
                    channel.tx = value;
                    if (channel.control & enable) {
                        channel.rxStream = (channel.configuration & transferMode) == rxOnly;
                        exchange(cs, value);
                    }
                } else {
                    value = channel.tx;
                }
                return true;
            case 0x10:
                if (!write) {
                    value = channel.rx;
                    channel.rxValid = false;
                }
                return true;
            default:
                return false;
        }
    }

    unsigned channelCount;
    std::array<Target, 4> targets{};
    std::array<Channel, 4> channels{};
    uint32_t sysconfig = 0, irqStatus = 0, irqEnable = 0, wakeup = 0, test = 0, mode = 0;
};

} // namespace omap2420

#endif
