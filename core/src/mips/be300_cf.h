#pragma once
#include "be300_camera.h"
#include "be300_communications.h"
#include "../uarm/uarm/cf_ata.h"

// The caller holds the Blocks open for the whole insertion.
struct Be300Cf {
    Be300Camera camera;
    Be300Communications* link{};
    CfAta ata;
    CfConfig config;
    CfAta::Bus bus{};
    // The card accepts the data first. Hold the completion interrupt and
    // report BSY after the final sector until programming finishes.
    uint64_t program{};
    uint64_t busy() const { return program && !ata.Writing() ? program : 0; }
    bool occupied() const { return link || camera.inserted || bus.sectors != 0; }

    template<class Blocks>
    bool insert(Blocks& blocks, bool writable) {
        const auto size = blocks.length();
        if (occupied() || size <= 0 || size % 512 || size / 512 > CfAta::maxSectors) return false;
        bus = {uint32_t(size/512), writable, true, &blocks,
            [](void* p, uint32_t sector, uint8_t* data) {
                try { static_cast<Blocks*>(p)->read(int64_t(sector)*512, (char*)data, 512); }
                catch (...) { return false; }
                return true;
            },
            [](void* p, uint32_t sector, const uint8_t* data) {
                try { static_cast<Blocks*>(p)->write(int64_t(sector)*512, (const char*)data, 512); }
                catch (...) { return false; }
                return true;
            },
            [](void* p) {
                try { static_cast<Blocks*>(p)->sync(); }
                catch (...) { return false; }
                return true;
            }, nullptr};
        return true;
    }

    static unsigned ataRegister(unsigned a) {
        unsigned reg = a-0xc000;
        if (reg == 0x376 || reg == 0x3f6) return 14;
        if ((reg & ~7u) == 0x170 || (reg & ~7u) == 0x1f0) return reg & 7;
        return reg;
    }

    uint64_t access(unsigned a, unsigned n, bool write, uint64_t value, bool powered, unsigned hz) {
        if (!occupied() || !powered) return ~uint64_t(0);
        if (link) return link->access(*link,a,n,write,value);
        if (camera.inserted) {
            if (a < 0xd000) return 0xffff;
            return camera.access(a,write,value,n);
        }
        if (a >= 0xd000) {
            auto result = config.Attribute(a-0xd000, write, value, true, true, !busy() && ata.PendingIrq(), false, true);
            if (config.ResetAsserted()) { ata = {}; program = 0; }
            return result;
        }
        unsigned reg = ataRegister(a);
        if (reg > 15) return ~uint64_t(0);
        if (write && reg == 14 && (value & 4)) program = 0;
        if (busy() && !(write && reg == 14))
            return reg == 7 || reg == 14 ? 0x80 : ~uint64_t(0);
        uint8_t data[8]{};
        for (unsigned i=0; i<n; ++i) data[i] = value >> (8*i);
        const bool writing = ata.Writing();
        ata.Access(bus, reg, n, write, data);
        if (write && reg == 7) {
            program = 0;
            if (ata.Writing() && (data[0] == 0x30 || data[0] == 0x31 || data[0] == 0xc5)) {
                // Estimated from 4 and 64 KiB rewrites on one BE-300 card.
                uint8_t count;
                ata.Access(bus, 2, 1, false, &count);
                unsigned us = 15700 + 100 * (count ? count : 256u);
                program = (uint64_t(us) * hz + 999999) / 1000000;
            }
        } else if (writing && !ata.Writing()) {
            uint8_t status;
            ata.Access(bus, 14, 1, false, &status);
            if (status & 1) program = 0;
        }
        value = 0;
        while (n) value = (value << 8) | data[--n];
        return value;
    }
};
