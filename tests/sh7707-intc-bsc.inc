#include "sh7707_bsc.h"
#include "sh7707_intc.h"

#include <cassert>

namespace {

void testInterruptController() {
    Sh7707::Intc intc;
    uint32_t value = 0;
    constexpr uint32_t icr0 = 0xfffffee0;
    constexpr uint32_t ipra = 0xfffffee2;
    constexpr uint32_t iprb = 0xfffffee4;
    constexpr uint32_t irr0 = 0x04000004;
    constexpr uint32_t icr1 = 0x04000010;
    constexpr uint32_t icr2 = 0x04000012;
    constexpr uint32_t pinter = 0x04000014;
    constexpr uint32_t iprc = 0x04000016;
    constexpr uint32_t iprd = 0x04000018;
    constexpr uint32_t ipre = 0x0400001a;
    constexpr uint32_t iprf = 0x0400001c;

    assert(intc.read(0xa4000010, 2, value) && value == 0x4000);
    assert(!intc.read(icr1, 4, value));
    assert(!intc.read(0x0400000e, 1, value));
    assert(!intc.write(0x04000006, 1, 0));
    assert(intc.write(iprb, 2, 0xffff) && intc.read(iprb, 2, value) && value == 0xfff0);
    assert(intc.write(iprf, 2, 0xf987) && intc.read(iprf, 2, value) && value == 0x0987);

    intc.setIrl(5);
    intc.advance(1);
    assert(!intc.pending().event);
    intc.advance(1);
    assert(intc.pending().event == 0x2a0 && intc.pending().event2 == 0x2a0);
    assert(intc.pending().priority == 10);
    assert(intc.pending(true).event == 0x2a0 && !intc.pending(true, false).event);
    intc.setIrl(15);
    intc.advance(2);
    assert(!intc.pending().event);

    assert(intc.write(icr1, 2, 0x0002));  // IRQ0 low level, IRQ1 falling edge.
    assert(intc.write(iprc, 2, 0x00a9));
    intc.setIrq(1, false);
    intc.advance(2);
    assert(!intc.pending().event);
    intc.advance(1);
    assert(intc.pending().event == 0x2a0 && intc.pending().event2 == 0x620);
    intc.setIrq(1, true);
    intc.advance(3);
    assert(intc.write(irr0, 1, 0));
    assert(intc.pending().event2 == 0x620);  // The flag must be read before clearing.
    assert(intc.read(irr0, 1, value) && value == 2);
    assert(intc.write(irr0, 1, 0) && !intc.pending().event);
    intc.setIrq(0, false);
    intc.advance(1);
    assert(intc.read(irr0, 1, value) && value == 1);
    assert(intc.write(irr0, 1, 0) && intc.pending().event2 == 0x600);
    assert(intc.pending(true).event2 == 0x600);
    intc.setIrq(0, true);
    intc.advance(1);
    assert(!intc.pending().event);

    assert(intc.write(iprd, 2, 0xbb00));
    assert(intc.write(pinter, 2, 0x0201));
    assert(intc.write(icr2, 2, 0x0200));  // PINT0 low level, PINT9 high level.
    intc.setPintPins(0x0200, 0x0201);
    assert(intc.read(irr0, 1, value) && value == 0xc0);
    assert(intc.pending().event2 == 0x700 && intc.pending().priority == 11);
    assert(!intc.pending(true).event);
    intc.setPintPins(0x0200, 0x0200);
    assert(intc.pending().event2 == 0x720);
    assert(intc.write(pinter, 2, 0));

    assert(intc.write(ipre, 2, 0x0c00));
    assert(intc.write(ipra, 2, 0xc000));
    intc.setSource(0x400, true);
    intc.setSource(0x8c0, true);
    intc.setSource(0x880, true);
    assert(intc.read(0x04000006, 1, value) && value == 0x50);
    assert(intc.pending().event2 == 0x880 && intc.pending().event == 0x260);
    assert(intc.pending(true).event2 == 0x400);
    intc.setSource(0x880, false);
    assert(intc.pending().event2 == 0x8c0);
    intc.setSource(0x8c0, false);
    assert(intc.pending().event == 0x400 && intc.pending().event2 == 0x400);
    intc.setSource(0x400, false);

    intc.setPccInterrupts(0, 0x88);
    intc.setPccInterrupts(1, 0xff);
    assert(intc.read(0x0400000a, 1, value) && value == 8);
    assert(intc.read(0x0400000c, 1, value) && value == 0x1f);
    assert(intc.pending().event2 == 0x9c0);
    intc.setPccInterrupts(0, 0);
    assert(intc.pending().event2 == 0x9e0);

    assert(intc.write(icr0, 2, 0xffff));
    intc.setNmi(false);
    intc.advance(19);
    assert(!intc.setNmi(true));
    assert(intc.pending().event2 == 0x9e0);
    intc.setNmi(false);
    intc.advance(1);
    assert(intc.setNmi(true));
    assert(intc.read(icr0, 2, value) && value == 0x8100);
    assert(intc.pending().priority == 16);
    assert(intc.pending(true, false).event == 0x1c0);
    assert(!intc.pending().ignoreBlock);
    assert(intc.write(icr1, 2, 0x2000) && intc.pending().ignoreBlock);
    assert(intc.write(icr1, 2, 0xa000) && !intc.pending(true).event);
    // Masked NMI does not hide an RTC alarm while the pin is high.
    assert(intc.write(ipra, 2, 0xc00f));
    intc.setSource(0x480, true);
    assert(intc.pending(true).event == 0x480);
    assert(!intc.setNmi(false));
    assert(!intc.pending().event && !intc.pending(true).event);
    assert(intc.setNmi(true));
    intc.setSource(0x480, false);
    assert(intc.write(icr1, 2, 0x2000));
    intc.acknowledge(0x1c0);
    assert(intc.pending().event2 == 0x9e0);

    intc.setModuleSources(Sh7707::Intc::sourceBit(0x400), 0);
    assert(intc.pending().event2 == 0x400);
    assert(intc.write(ipra, 2, 0));
    assert(!intc.pending().event);
    intc.setModuleSources(0, 0x0008);
    assert(intc.pending().event2 == 0x9c0);
}

void testBusController() {
    Sh7707::Bsc bsc(1);
    uint32_t value = 0;
    constexpr uint32_t bcr1 = 0xffffff60;
    constexpr uint32_t bcr2 = 0xffffff62;
    constexpr uint32_t wcr2 = 0xffffff66;
    constexpr uint32_t mcr = 0xffffff68;
    constexpr uint32_t pcr = 0xffffff6c;
    constexpr uint32_t rtcsr = 0xffffff6e;
    constexpr uint32_t rtcnt = 0xffffff70;
    constexpr uint32_t rtcor = 0xffffff72;
    constexpr uint32_t rfcr = 0xffffff74;
    constexpr uint32_t bcr3 = 0xffffff7e;

    assert(bsc.read(bcr1, 2, value) && value == 0x0800);
    assert(bsc.read(bcr2, 2, value) && value == 0x3ff0);
    assert(!bsc.read(bcr1, 4, value) && !bsc.write(rtcor, 1, 2));
    assert(!bsc.read(0xffffff76, 2, value));
    assert(bsc.waitStates(0, 4) == 40);
    assert(bsc.busWidth(0xa0000000) == 1 && bsc.busWidth(0xa4000000) == 0);
    assert(bsc.busWidth(0xa8000000) == 4);
    assert(bsc.intercycleIdle(0, false, 0, false) == 0);
    assert(bsc.intercycleIdle(0, false, 0, true) == 3);
    assert(bsc.intercycleIdle(0, false, 0x0c000000, false) == 3);

    assert(bsc.write(bcr1, 2, 0x0013) && bsc.read(bcr1, 2, value) && value == 0x0813);
    assert(bsc.write(bcr2, 2, 0x3abf) && bsc.read(bcr2, 2, value) && value == 0x3ab0);
    assert(bsc.write(wcr2, 2, 0x2455));
    assert(bsc.busWidth(0x0c000000) == 2 && bsc.waitStates(0x0c000000, 4) == 4);
    assert(bsc.write(mcr, 2, 0x2004));
    assert(bsc.waitStates(0x0c000000, 4) == 8);
    assert(bsc.write(bcr3, 2, 0x88c0) && bsc.read(bcr3, 2, value) && value == 0x8800);
    assert(bsc.waitStates(0x0c000000, 4, true) == 4);
    assert(bsc.write(pcr, 2, 0x0048));
    assert(bsc.busWidth(0x14000000) == 2 && bsc.waitStates(0x14000000, 2) == 4);
    assert(bsc.refreshMode(3) == Sh7707::Bsc::RefreshMode::casBeforeRas);

    assert(bsc.write(rtcor, 2, 2) && bsc.read(rtcor, 2, value) && value == 0);
    assert(bsc.write(rtcor, 2, 0xa502));
    assert(bsc.write(rtcsr, 2, 0xa548));  // CKIO/4 and compare match IRQ.
    bsc.advance(7);
    assert(bsc.read(rtcnt, 2, value) && value == 1 && !bsc.compareInterrupt());
    bsc.advance(1);
    assert(bsc.read(rtcnt, 2, value) && value == 0 && bsc.compareInterrupt());
    assert(bsc.read(rfcr, 2, value) && value == 1);
    assert(bsc.pendingRefreshTicks() == 5);
    assert(bsc.advance(1) == 1 && !bsc.compareInterrupt());
    assert(bsc.refreshBusyTicks() == 4);

    assert(bsc.write(mcr, 2, 6) && bsc.refreshMode(3) == Sh7707::Bsc::RefreshMode::selfRefresh);
    assert(bsc.write(mcr, 2, 0));
    assert(bsc.advance(4) == 0 && !bsc.refreshBusyTicks());
    assert(bsc.pendingRefreshTicks() == 5);
    assert(bsc.advance(1) == 1 && !bsc.compareInterrupt());
    assert(bsc.write(rtcsr, 2, 0xa54b) && !bsc.compareInterrupt());
    assert(bsc.write(rfcr, 2, 0x95ff));  // One short of the 512-refresh limit.
    assert(bsc.write(rtcnt, 2, 0xa501));
    bsc.advance(1, true);
    assert(bsc.read(rfcr, 2, value) && value == 0);
    assert(bsc.compareInterrupt() && bsc.overflowInterrupt());
    bsc.advance(5, true);
    assert(bsc.read(rtcnt, 2, value) && value == 1);
    assert(bsc.read(rfcr, 2, value) && value == 2);
    assert(bsc.write(rtcsr, 2, 0xa54b) && !bsc.compareInterrupt() && !bsc.overflowInterrupt());

    // Compare zero occurs on an 8-bit counter wrap.
    assert(bsc.write(rtcor, 2, 0xa500) && bsc.write(rtcnt, 2, 0xa5fe));
    bsc.advance(1, true);
    assert(bsc.read(rtcnt, 2, value) && value == 0xff && !bsc.compareInterrupt());
    bsc.advance(1, true);
    assert(bsc.read(rtcnt, 2, value) && value == 0 && bsc.compareInterrupt());
}

void testRefreshBus() {
    constexpr uint32_t bcr1 = 0xffffff60;
    constexpr uint32_t mcr = 0xffffff68;
    constexpr uint32_t dcr = 0xffffff6a;
    constexpr uint32_t rtcsr = 0xffffff6e;
    constexpr uint32_t rtcnt = 0xffffff70;
    constexpr uint32_t rtcor = 0xffffff72;
    constexpr uint32_t rfcr = 0xffffff74;

    Sh7707::Bsc bsc;
    assert(bsc.write(bcr1, 2, 0x14));  // DRAM in areas 2 and 3.
    assert(bsc.write(mcr, 2, 0x4104) && bsc.write(dcr, 2, 0x4104));
    assert(bsc.write(rtcor, 2, 0xa504) && bsc.write(rtcsr, 2, 0xa548));
    assert(bsc.idleBusLimit(false) == 15);

    // The compare lands while another owner has the bus. Both areas refresh on one grant.
    assert(bsc.advance(19, false, false) == 0);
    assert(bsc.compareInterrupt() && bsc.idleBusLimit(false) == 0);
    assert(!bsc.refreshBusyTicks() && bsc.pendingRefreshTicks() == 7);
    assert(bsc.advance(1) == 1 && !bsc.compareInterrupt());
    assert(bsc.refreshBusyTicks() == 6 && bsc.idleBusLimit(false) == 0);
    assert(bsc.advance(6) == 0 && !bsc.refreshBusyTicks());
    assert(bsc.idleBusLimit(false) == 5);

    auto dma = bsc;
    assert(dma.write(mcr, 2, 0x5144));  // 16-byte burst and a longer CPU row delay.
    assert(dma.write(0xffffff66, 2, 0) && dma.write(0xffffff7e, 2, 0x9111));
    assert(dma.accessCycles(0x0c000000, 16) == 18);  // 16-bit CPU bus, eight 2-clock columns.
    assert(dma.accessCycles(0x0c000000, 16, false, true) == 9);
    assert(dma.intercycleIdle(0x0c000000, false, 0x0c000010, false, true) == 2);

    // The timer can fire again during a refresh. A batch reaches the same clock state as single ticks.
    for (bool quarterClock : {false, true}) {
        auto batched = bsc;
        auto singles = bsc;
        constexpr unsigned span = 10'017;
        const auto groupedStarts = batched.advance(span, quarterClock);
        uint64_t singleStarts = 0;
        for (unsigned tick = 0; tick < span; ++tick) singleStarts += singles.advance(1, quarterClock);
        assert(groupedStarts == singleStarts);
        assert(batched.refreshBusyTicks() == singles.refreshBusyTicks());
        assert(batched.pendingRefreshTicks() == singles.pendingRefreshTicks());
        assert(batched.idleBusLimit(quarterClock) == singles.idleBusLimit(quarterClock));
        for (auto address : {rtcsr, rtcnt, rfcr}) {
            uint32_t left{}, right{};
            assert(batched.read(address, 2, left) && singles.read(address, 2, right));
            assert(left == right);
        }
    }
}

void testIntcBsc() {
    testInterruptController();
    testBusController();
    testRefreshBus();
}

}  // namespace
