#include "sh7707_dmac.h"

#include <cassert>

namespace {

struct DmaClockFixture {
    Sh7707::Dmac dma;
    std::array<uint8_t, 8> data{2, 0x21, 0x42, 0, 0, 0, 0, 0};
    unsigned reads{};
    unsigned writes{};

    void start(unsigned channel, uint32_t control, unsigned count = 2) {
        const uint32_t base = 0x04000020 + channel * 0x10;
        assert(dma.write(base, 4, 0));
        assert(dma.write(base + 4, 4, 4));
        assert(dma.write(base + 8, 4, count));
        assert(dma.write(base + 12, 4, control));
        assert(dma.write(0x04000060, 2, 1));
    }

    void cycles(unsigned count) {
        const Sh3::Bus bus{
            this,
            [](void* context, uint32_t address, unsigned size, uint32_t& value) {
                auto& f = *static_cast<DmaClockFixture*>(context);
                assert(address + size <= f.data.size());
                ++f.reads;
                value = 0;
                for (unsigned i = 0; i < size; ++i) value |= uint32_t{f.data[address + i]} << (8 * i);
                return true;
            },
            [](void* context, uint32_t address, unsigned size, uint32_t value) {
                auto& f = *static_cast<DmaClockFixture*>(context);
                assert(address + size <= f.data.size());
                ++f.writes;
                for (unsigned i = 0; i < size; ++i) f.data[address + i] = value >> (8 * i);
                return true;
            },
        };
        while (count--) {
            assert(dma.busRequested(true));
            dma.advanceBusCycle(bus, nullptr, this,
                                [](void*, uint32_t, unsigned, bool write) { return write ? 3u : 2u; });
        }
    }
};

void testTimedDma() {
    DmaClockFixture steal;
    steal.start(0, 0x5405);  // Auto, cycle steal, increment, completion IRQ.
    steal.cycles(1);
    assert(steal.dma.busAccessActive() && steal.reads == 0);
    steal.cycles(1);
    assert(!steal.dma.busAccessActive() && steal.dma.busRequested(true) && steal.reads == 1);
    steal.cycles(2);
    assert(steal.dma.busAccessActive() && steal.writes == 0);
    steal.cycles(1);
    assert(steal.writes == 1 && steal.data[4] == 2);
    assert(steal.dma.busRequested(false) && !steal.dma.busRequested(true));
    steal.dma.cpuBusGranted();
    steal.cycles(5);
    assert(steal.writes == 2 && steal.data[5] == 0x21 && steal.dma.interrupt(0));

    DmaClockFixture burst;
    burst.start(1, 0x5425);
    burst.cycles(10);
    assert(burst.writes == 2 && !burst.dma.busRequested(true));

    DmaClockFixture priority;
    priority.start(0, 0x5401, 1);  // Cycle-steal channel has the first grant.
    priority.start(1, 0x4421, 512);
    assert(!priority.dma.longBurstPending());
    priority.cycles(5);
    assert(!priority.dma.longBurstPending() && !priority.dma.busRequested(true));
    priority.dma.cpuBusGranted();
    assert(priority.dma.longBurstPending());

    DmaClockFixture external;
    external.start(0, 0x25);  // Level-sensed DREQ, burst.
    external.dma.setExternalRequest(0, false);
    assert(external.dma.requestClockLimit() == 3 && !external.dma.busRequested(true));
    external.dma.advanceRequestClocks(2);
    assert(external.dma.requestClockLimit() == 1 && !external.dma.busRequested(true));
    external.dma.advanceRequestClocks(1);
    assert(external.dma.requestClockLimit() == UINT64_MAX && external.dma.busRequested(true));
    external.cycles(2);
    external.dma.setExternalRequest(0, true);
    external.cycles(3);
    assert(external.writes == 1 && !external.dma.interrupt(0) && !external.dma.busRequested(true));

    DmaClockFixture indirect;
    indirect.start(3, 0x100405, 1);
    indirect.data[1] = indirect.data[2] = 0;  // 32-bit pointer value 2.
    indirect.cycles(2);
    assert(indirect.reads == 1 && !indirect.dma.busAccessActive());
    indirect.data[2] = 0x42;
    indirect.cycles(1);  // One CKIO between reading the pointer and reading the data.
    assert(indirect.reads == 1 && !indirect.dma.busAccessActive());
    indirect.cycles(5);
    assert(indirect.reads == 2 && indirect.data[4] == 0x42 && indirect.dma.interrupt(3));

    DmaClockFixture interrupted;
    interrupted.start(1, 0x5425, 1);
    interrupted.cycles(1);
    interrupted.dma.nmi();
    interrupted.cycles(4);
    uint32_t count{};
    assert(interrupted.dma.read(0x04000038, 4, count) && count == 0);
    assert(interrupted.writes == 1 && !interrupted.dma.busRequested(true) && !interrupted.dma.interrupt(1));
}

}  // namespace
