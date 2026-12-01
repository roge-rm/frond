#include <cassert>
#include <cstdint>
#include <vector>

#include "sh3_mmu.h"
#include "sh7707_bsc.h"

namespace {

struct Transfer {
    uint32_t address;
    unsigned size;
    bool write;
};

struct CacheTrace {
    Sh3::Mmu mmu;
    std::vector<Transfer> transfers;
    const Sh3::Bus bus{&transfers, nullptr, nullptr,
        [](void* context, uint32_t address, unsigned size, bool write) {
            static_cast<std::vector<Transfer>*>(context)->push_back({address, size, write});
        }};

    void access(uint32_t address, Sh3::Access type = Sh3::Access::read, unsigned size = 4) {
        const auto translation = mmu.translate(address, type, true);
        assert(!translation.event && !translation.internal);
        mmu.accountBusAccess(bus, address, translation, size, type);
    }

    void control(uint32_t address, uint32_t value) {
        Sh3::Translation fault;
        assert(mmu.writeInternal(address, 4, value, bus, fault));
        assert(!fault.event);
    }

    void expect(uint32_t address, unsigned size, bool write = false) {
        assert(!transfers.empty());
        const auto entry = transfers.front();
        assert(entry.address == address && entry.size == size && entry.write == write);
        transfers.erase(transfers.begin());
    }
};

void testCache() {
    constexpr uint32_t ccr = 0xffffffec;
    CacheTrace trace;
    trace.access(0x80000004);
    trace.expect(4, 4);
    trace.access(0xa0000000, Sh3::Access::fetch, 2);
    trace.expect(0, 4);
    trace.access(0xa0000002, Sh3::Access::fetch, 2);
    assert(trace.transfers.empty());
    trace.access(0xa0000002, Sh3::Access::fetch, 2);
    trace.expect(2, 2);
    trace.control(ccr, 1);
    trace.access(0x80000004, Sh3::Access::fetch, 2);
    trace.expect(0, 16);
    trace.access(0x80000008);
    trace.access(0xa0000008);
    trace.expect(8, 4);
    trace.access(0x8000000c, Sh3::Access::write);
    assert(trace.transfers.empty());

    // Four ways share address bits 10–4. A dirty eviction fills before writing back.
    for (auto offset : {0x800u, 0x1000u, 0x1800u, 0x2000u}) {
        trace.access(0x80000000u + offset);
        trace.expect(offset, 16);
    }
    trace.expect(0, 16, true);
    assert(trace.transfers.empty());

    // Write-through misses do not allocate. The CB bit applies only in P1.
    trace.control(ccr, 0x0d);
    trace.access(0x80000004, Sh3::Access::write);
    trace.expect(4, 4, true);
    trace.access(0x80000004);
    trace.expect(0, 16);
    trace.access(0x80000004, Sh3::Access::write);
    trace.expect(4, 4, true);
    trace.access(0x00000004, Sh3::Access::write);
    assert(trace.transfers.empty());
    trace.control(0xf0000008, 0);
    trace.expect(0, 16, true);
    trace.access(0x80000004);
    trace.expect(0, 16);

    trace.access(0x00000004, Sh3::Access::write);
    trace.control(0xf0001000, 0);
    trace.expect(0, 16, true);
    trace.mmu.prefetch(trace.bus, 0x80000004, true);
    trace.expect(0, 16);
    trace.access(0x80000004);
    assert(trace.transfers.empty());

    trace.control(ccr, 0x21);
    for (auto offset : {0u, 0x800u, 0x1000u, 0u}) {
        trace.access(0x80000000u + offset);
        trace.expect(offset, 16);
    }
    assert(trace.transfers.empty());
}

void testBsc() {
    Sh7707::Bsc bus;
    assert(bus.accessCycles(0, 2) == 12);
    assert(bus.accessCycles(0, 16) == 96);
    assert(bus.accessCycles(0x04000000, 4) == 0);
    assert(bus.write(0xffffff66, 2, 2));
    assert(bus.accessCycles(0, 4) == 8);
    assert(bus.write(0xffffff60, 2, 0x400));
    assert(bus.accessCycles(0, 16) == 25);
    assert(bus.accessCycles(0, 16, true) == 32);

    assert(bus.write(0xffffff60, 2, 0x12));  // DRAM in area 3 and PCC in area 5.
    assert(bus.write(0xffffff68, 2, 0x0040));
    assert(bus.accessCycles(0x0c000000, 16) == 9);  // Row setup and four 32-bit column cycles.
    assert(bus.write(0xffffff68, 2, 0x4040));
    assert(bus.intercycleIdle(0x0c000000, false, 0x0c000010, false) == 2);
    assert(bus.write(0xffffff6c, 2, 0x54));
    assert(bus.accessCycles(0x14000000, 2) == 4);  // Two setup and hold clocks.
    assert(bus.intercycleIdle(0, false, 0x14000000, true) == 3);
}

}  // namespace

void testBusCost() {
    testCache();
    testBsc();
}
