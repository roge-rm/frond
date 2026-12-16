#ifndef UARM_OMAP3430_IVA_H
#define UARM_OMAP3430_IVA_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

struct Omap3430SnapshotCodec;

namespace omap3430 {

class Iva2 {
public:
    static constexpr uint32_t mmuBase = 0x5d000000, mmuSize = 0x1000;
    static constexpr uint32_t l2Base = 0x5c7f8000, l2Size = 0x18000;
    static constexpr uint32_t l1pBase = 0x5ce00000, l1pSize = 0x8000;
    static constexpr uint32_t l1dBase = 0x5cf04000, l1dSize = 0x14000;

    explicit Iva2(bool trace) : trace(trace) {}

    bool memory(uint32_t address, unsigned size, bool write, void* data) {
        return memoryBank(l2, l2Base, address, size, write, data) ||
               memoryBank(l1p, l1pBase, address, size, write, data) ||
               memoryBank(l1d, l1dBase, address, size, write, data);
    }

    bool mmu(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if (offset == 0x60 && (size == 1 || size == 4)) {
            if (write && (value & 1)) {
                for (auto& entry : tlb) {
                    if (!(entry.cam & 8)) entry = {};
                }
            }
            if (!write) value = 0;
            return true;
        }
        if (size != 4 || (offset & 3) || offset >= sizeof(regs)) return false;
        const unsigned victim = (regs[0x50 / 4] >> 4) & 31;
        if (!write) {
            if (offset == 0x14) value = 1;
            else if (offset == 0x68) value = tlb[victim].cam;
            else if (offset == 0x6c) value = tlb[victim].ram;
            else value = regs[offset / 4];
            return true;
        }
        switch (offset) {
            case 0x10:
                if (value & 2) resetMmu();
                regs[offset / 4] = value & 0x19;
                break;
            case 0x18:
                regs[offset / 4] &= ~value;
                break;
            case 0x54:
                if (value & 1) tlb[victim] = {regs[0x58 / 4], regs[0x5c / 4]};
                break;
            case 0x64:
                if (value & 1) {
                    const uint32_t address = regs[0x58 / 4] & 0xfffff000;
                    for (auto& entry : tlb) {
                        if (entry.maps(address)) entry = {};
                    }
                }
                break;
            case 0x00: case 0x14: case 0x68: case 0x6c:
                break;
            default:
                regs[offset / 4] = value;
                break;
        }
        return true;
    }

    template <class RamAccess>
    void resetLines(uint32_t oldValue, uint32_t value, uint32_t bootAddress, uint32_t bootMode,
                    const RamAccess& ramAccess) {
        if (value & 2) resetMmu();
        if (!(oldValue & 1) || (value & 3)) return;
        if (trace) std::fprintf(stderr, "n900 iva2 release %08x mode %u\n", bootAddress, bootMode);
        // The stock RX-51 Bridge base image starts an idle C64x+ message server.
        // Its DOFF entry and linker symbols describe the shared-memory boot ABI.
        constexpr uint32_t bridgeEntry = 0x203e3c00;
        constexpr uint32_t syncWord = 0x11000004;  // _SHM_BEG + 4
        constexpr uint32_t traceBegin = 0x1100b000;  // _SYS_PUTCBEG
        constexpr uint32_t traceCursor = 0x1100c01c;  // _BRIDGE_SYS_PUTC_current
        if (bootAddress != bridgeEntry || bootMode != 0 || !(regs[0x44 / 4] & 2)) return;
        uint32_t syncPhysical, tracePhysical;
        if (!translate(syncWord, syncPhysical, ramAccess) ||
            !translate(traceCursor, tracePhysical, ramAccess))
            return;
        uint32_t sync = 0;
        if (!ramAccess(syncPhysical, false, sync) || sync != UINT32_MAX) return;
        uint32_t cursor = traceBegin;
        if (!ramAccess(tracePhysical, true, cursor)) return;
        sync = 0;
        if (!ramAccess(syncPhysical, true, sync)) return;
        if (trace) std::fprintf(stderr, "n900 iva2 bridge ready sync %08x trace %08x\n",
                                syncPhysical, tracePhysical);
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    struct TlbEntry {
        uint32_t cam = 0, ram = 0;
        uint32_t mask() const {
            constexpr uint32_t masks[]{0xfff00000, 0xffff0000, 0xfffff000, 0xff000000};
            return masks[cam & 3];
        }
        bool maps(uint32_t address) const {
            return (cam & 4) && (cam & mask()) == (address & mask());
        }
    };

    const bool trace;
    std::array<uint8_t, l2Size> l2{};
    std::array<uint8_t, l1pSize> l1p{};
    std::array<uint8_t, l1dSize> l1d{};
    std::array<uint32_t, 0x70 / 4> regs{};
    std::array<TlbEntry, 32> tlb{};

    template <size_t Count>
    static bool memoryBank(std::array<uint8_t, Count>& bank, uint32_t base, uint32_t address,
                           unsigned size, bool write, void* data) {
        const unsigned offset = address - base;
        if (offset > Count - size) return false;
        if (write) std::memcpy(bank.data() + offset, data, size);
        else std::memcpy(data, bank.data() + offset, size);
        return true;
    }

    void resetMmu() {
        regs.fill(0);
        tlb.fill({});
    }

    template <class RamAccess>
    bool translate(uint32_t address, uint32_t& physical, const RamAccess& ramAccess) const {
        for (const auto& entry : tlb) {
            if (!entry.maps(address)) continue;
            const uint32_t mask = entry.mask();
            physical = (entry.ram & mask) | (address & ~mask);
            return true;
        }
        if (!(regs[0x44 / 4] & 4)) return false;
        const uint32_t table = regs[0x4c / 4] & 0xffffc000;
        uint32_t page;
        if (!ramAccess(table + (address >> 20) * 4, false, page)) return false;
        if ((page & 3) == 2) {
            const uint32_t mask = (page & (1u << 18)) ? 0xff000000 : 0xfff00000;
            physical = (page & mask) | (address & ~mask);
            return true;
        }
        if ((page & 3) != 1 ||
            !ramAccess((page & 0xfffffc00) + ((address >> 12) & 255) * 4, false, page) ||
            (page & 3) == 0 || (page & 3) == 3)
            return false;
        const uint32_t mask = (page & 3) == 1 ? 0xffff0000 : 0xfffff000;
        physical = (page & mask) | (address & ~mask);
        return true;
    }
};

}  // namespace omap3430

#endif
