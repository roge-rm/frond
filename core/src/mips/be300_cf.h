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

    uint64_t access(unsigned a, unsigned n, bool write, uint64_t value, bool powered) {
        if (!occupied() || !powered) return ~uint64_t(0);
        if (link) return link->access(*link,a,n,write,value);
        if (camera.inserted) {
            if (a < 0xd000) return 0xffff;
            return camera.access(a,write,value,n);
        }
        if (a >= 0xd000) {
            auto result = config.Attribute(a-0xd000, write, value, true, true, ata.PendingIrq(), false, true);
            if (config.ResetAsserted()) ata = {};
            return result;
        }
        unsigned reg = a-0xc000;
        if (reg == 0x376 || reg == 0x3f6) reg = 14;
        else if ((reg & ~7u) == 0x170 || (reg & ~7u) == 0x1f0) reg &= 7;
        else if (reg > 15) return ~uint64_t(0);
        uint8_t data[8]{};
        for (unsigned i=0; i<n; ++i) data[i] = value >> (8*i);
        ata.Access(bus, reg, n, write, data);
        value = 0;
        while (n) value = (value << 8) | data[--n];
        return value;
    }
};
