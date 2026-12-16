#ifndef FROND_OMAP3430_MUSB_IDLE_H
#define FROND_OMAP3430_MUSB_IDLE_H

#include <array>
#include <cstdint>

#include "tusb6010.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {

// The Mentor peripheral controller and ISP1707A.
class MusbIdle {
public:
    enum class Cable { None, Data, Charger };

    MusbIdle() {
        core.setPowered(true);
        core.enableMentorSof();
    }

    UsbDevicePort port() { return core.port(); }
    bool irq() const { return core.mentorIrq(); }
    bool vbusPresent() const { return cable != Cable::None; }
    bool standby() const { return (wrapper[4] & 1) || !vbusPresent(); }

    void setCable(Cable next) {
        cable = next;
        syncCable();
    }

    void setPhyEnabled(bool enabled) {
        if (phyEnabled == enabled) return;
        phyEnabled = enabled;
        if (!enabled) phy = phyDefaults;
        syncCable();
    }

    using DmaMemory = bool (*)(void*, uint32_t address, void* bytes, unsigned size, bool write);

    bool dmaIrq() const { return dmaStatus != 0; }

    bool dmaPending() const {
        for (const auto& channel : dma)
            if (dmaReady(channel)) return true;
        return false;
    }

    // Move at most one packet per ready channel at a board tick.
    void serviceDma(DmaMemory memory, void* context) {
        if (!memory) return;
        for (unsigned i = 0; i < dma.size(); ++i) {
            auto& channel = dma[i];
            if (!dmaReady(channel)) continue;
            const unsigned ep = endpoint(channel);
            const bool transmit = channel.control & 2;
            const bool streaming = channel.control & 4;
            const unsigned available = core.mentorDmaBytes(ep, transmit);
            const unsigned count = std::min(channel.count, available);
            bool success = true;
            const bool shortReceive = !transmit && available < core.mentorPacketSize(ep, false);
            if (count) {
                if (transmit) {
                    success = memory(context, channel.address, core.mentorDmaTransmitData(ep), count, false);
                    if (success) core.mentorDmaTransmit(ep, count, streaming);
                } else {
                    std::array<uint8_t, 1024> bytes{};
                    std::memcpy(bytes.data(), core.mentorDmaReceiveData(ep), count);
                    success = memory(context, channel.address, bytes.data(), count, true);
                    if (success) core.mentorDmaReceive(ep, count, streaming);
                }
                if (success) {
                    channel.address += count;
                    channel.count -= count;
                }
            }
            if (!success) channel.control |= 0x100;
            if (!success || !channel.count || shortReceive) {
                if (channel.control & 8) dmaStatus |= 1u << i;
                channel.control &= ~1u;
            }
        }
    }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if (offset >= 0x2000 || (size != 1 && size != 2 && size != 4) || (offset & (size - 1)))
            return false;
        if (size == 1 && offset >= 0x74 && offset <= 0x76) {
            ulpi(offset, write, value);
            return true;
        }
        if (offset >= 0x100 && offset < 0x200 && size <= 0x10 - (offset & 0xf)) {
            uint32_t old = 0, index = (offset - 0x100) >> 4;
            core.access(0x40e, 1, false, old);
            core.access(0x40e, 1, true, index);
            const bool ok = core.access(0x410 + (offset & 0xf), size, write, value);
            core.access(0x40e, 1, true, old);
            return ok;
        }
        if (offset >= 0x20 && offset < 0x60) {
            core.mentorFifo((offset - 0x20) / 4, size, write, value);
            return true;
        }
        if (!write && offset < 0x0b && ((offset + size > 2 && offset < 6) || offset + size > 0x0a)) {
            value = 0;
            for (unsigned i = 0; i < size; ++i)
                value |= uint32_t(core.takeMentorInterruptByte(offset + i)) << (8 * i);
            return true;
        }
        if (offset < 0x100) {
            const bool ok = core.access(0x400 + offset, size, write, value);
            if (ok && !write && offset == 0x60 && vbusPresent()) value |= 0x18;
            return ok;
        }
        if (offset >= 0x200 && offset < 0x280) return accessDma(offset, size, write, value);
        if (offset >= 0x404 && offset <= 0x414 && size == 4) {
            if (offset == 0x408) {
                if (!write) value = 1;  // RESETDONE.
                return true;
            }
            auto& reg = wrapper[(offset - 0x404) / 4];
            if (write && offset == 0x404 && (value & 2)) {
                core.setPowered(false);
                core.setPowered(true);
                core.enableMentorSof();
                wrapper.fill(0);
                dma.fill({});
                dmaStatus = 0;
                ulpiAddress = ulpiData = ulpiControl = 0;
                value &= ~2u;
            }
            if (write) reg = value;
            else value = reg;
            return true;
        }
        if (!write) value = 0;
        return false;
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    struct Channel {
        uint32_t address = 0, count = 0;
        uint16_t control = 0;
    };

    static unsigned endpoint(const Channel& channel) { return (channel.control >> 4) & 15; }

    bool dmaReady(const Channel& channel) const {
        const unsigned ep = endpoint(channel);
        if (!(channel.control & 1) || !ep) return false;
        const bool transmit = channel.control & 2;
        if (!core.mentorDmaEnabled(ep, transmit)) return false;
        if (transmit) return core.mentorDmaBytes(ep, true) != 0;
        if (!core.mentorDmaReceiveReady(ep)) return false;
        // A short packet interrupts the guest in streaming mode so it can drain the FIFO.
        return !(channel.control & 4) ||
               core.mentorDmaBytes(ep, false) >= core.mentorPacketSize(ep, false);
    }

    bool accessDma(unsigned offset, unsigned size, bool write, uint32_t& value) {
        const unsigned relative = offset - 0x200;
        if (!relative) {
            if (!write) {
                value = dmaStatus;
                dmaStatus = 0;
            }
            return true;
        }
        auto& channel = dma[relative / 16];
        switch (relative & 15) {
            case 4:
                if (size < 2) return false;
                if (write) channel.control = value & 0x6ff;
                else value = channel.control;
                return true;
            case 8:
                if (size != 4) return false;
                if (write) channel.address = value;
                else value = channel.address;
                return true;
            case 12:
                if (size != 4) return false;
                if (write) channel.count = value;
                else value = channel.count;
                return true;
            default:
                if (!write) value = 0;
                return false;
        }
    }

    void syncCable() { core.setCable(phyEnabled && cable == Cable::Data); }

    uint8_t readPhy(uint8_t address) const {
        if (!phyEnabled) return 0;
        if (address == 0x13) return vbusPresent() ? 6 : 8;
        if (address == 0x3d) {
            const bool detected = cable == Cable::Charger && (phy[address] & 0x41) == 0x41;
            return (phy[address] & ~0x20u) | (detected ? 0x20 : 0);
        }
        return phy[address];
    }

    void writePhy(uint8_t address, uint8_t value) {
        if (!phyEnabled) return;
        for (const unsigned base : {4, 7, 0x0a, 0x0d, 0x10, 0x16, 0x3d}) {
            if (address < base || address > base + 2) continue;
            uint8_t next = value;
            if (address == base + 1) next |= phy[base];
            if (address == base + 2) next = phy[base] & ~value;
            if (base == 4 && (next & 0x20)) {
                phy = phyDefaults;
                return;
            }
            phy[base] = base == 0x3d ? next & ~0x20u : next;
            return;
        }
    }

    void ulpi(unsigned offset, bool write, uint32_t& value) {
        if (offset == 0x74) {
            if (write) ulpiData = value;
            else value = ulpiData;
        } else if (offset == 0x75) {
            if (write) ulpiAddress = value;
            else value = ulpiAddress;
        } else if (!write) {
            value = ulpiControl;
        } else {
            ulpiControl = value & 6;
            if (!(value & 1)) return;
            if (value & 4) ulpiData = readPhy(ulpiAddress);
            else writePhy(ulpiAddress, ulpiData);
            ulpiControl |= 2;
        }
    }

    Tusb6010 core;
    std::array<uint32_t, 5> wrapper{};
    std::array<Channel, 8> dma{};
    uint8_t dmaStatus = 0;
    static constexpr std::array<uint8_t, 256> phyDefaults{0xcc, 0x04, 0x07, 0x17, 0x41};
    std::array<uint8_t, 256> phy = phyDefaults;
    Cable cable = Cable::None;
    bool phyEnabled = true;
    uint8_t ulpiAddress = 0, ulpiData = 0, ulpiControl = 0;
};

}  // namespace omap3430

#endif
