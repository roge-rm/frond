#include "sh7707_timers.h"

#include <cassert>
#include <cstdint>

namespace {

void testTimers() {
    constexpr uint32_t tmu = 0xfffffe90;
    constexpr uint32_t rtc = 0xfffffec0;
    constexpr uint32_t cmt = 0xa4000070;

    Sh7707::Timers timers;
    auto read = [&](uint32_t address, unsigned size) {
        uint32_t value = 0;
        assert(timers.read(address, size, value));
        return value;
    };
    auto write = [&](uint32_t address, unsigned size, uint32_t value) {
        assert(timers.write(address, size, value));
    };

    uint32_t ignored = 0;
    assert(!timers.read(tmu + 1, 1, ignored));
    assert(!timers.read(tmu + 8, 2, ignored));
    assert(!timers.write(tmu + 0x28, 4, 0));
    assert(!timers.write(rtc, 1, 0));
    assert(!timers.read(rtc + 2, 2, ignored));
    assert(!timers.read(cmt + 2, 4, ignored));
    assert(!timers.read(cmt + 8, 1, ignored));

    assert(read(tmu + 4, 4) == 0xffffffff);
    assert(read(tmu + 8, 4) == 0xffffffff);
    write(tmu + 0x0c, 2, 0xffff);
    assert(read(tmu + 0x0c, 2) == 0x003f);
    write(tmu + 4, 4, 2);
    write(tmu + 8, 4, 1);
    write(tmu + 0x0c, 2, 0x21);
    write(tmu + 2, 1, 1);
    timers.advance(15, 0);
    assert(read(tmu + 8, 4) == 1);
    timers.advance(1, 0);
    assert(read(tmu + 8, 4) == 0);
    assert(!timers.tmuInterrupt(0));
    timers.advance(16, 0);
    assert(read(tmu + 8, 4) == 2);
    assert(timers.tmuInterrupt(0));
    write(tmu + 0x0c, 2, 0x121);
    assert(timers.tmuInterrupt(0));
    write(tmu + 0x0c, 2, 0x21);
    assert(!timers.tmuInterrupt(0));
    timers.advance(16 * 7, 0);
    assert(read(tmu + 8, 4) == 1);
    assert(timers.tmuInterrupt(0));

    write(tmu + 0x14, 4, 1);
    write(tmu + 0x18, 2, 0x2d);
    write(tmu + 0x20, 4, 0xabcd);
    write(tmu + 0x24, 2, 0xc8);
    write(tmu + 2, 1, 7);
    timers.setTimerClockPin(true);
    assert(read(tmu + 0x14, 4) == 1);
    assert(!timers.tmuCaptureInterrupt());
    timers.setTimerClockPin(false);
    assert(read(tmu + 0x14, 4) == 0);
    assert(read(tmu + 0x28, 4) == 0xabcd);
    assert(timers.tmuCaptureInterrupt());
    write(tmu, 1, 1);
    timers.setTimerClockPin(true);
    timers.setTimerClockPin(false);
    assert(read(tmu + 0x14, 4) == 0);
    assert(!timers.tmuInterrupt(1));
    write(tmu, 1, 0);
    timers.setTimerClockPin(true);
    timers.setTimerClockPin(false);
    assert(timers.tmuInterrupt(1));

    write(tmu + 0x24, 2, 0x2e4);
    write(tmu + 0x20, 4, 1);
    assert(timers.tmuUsesRtc(2));
    timers.enterStandby();
    assert(read(tmu + 2, 1) == 4);
    assert(!timers.tmuInterrupt(0));
    assert(!timers.tmuInterrupt(1));
    assert(!timers.tmuCaptureInterrupt());
    timers.advance(0, 1, false, false);
    assert(read(tmu + 0x20, 4) == 1);
    timers.advance(0, 1, false, false);
    assert(read(tmu + 0x20, 4) == 0);
    timers.advance(0, 2, false, false);
    assert(timers.tmuInterrupt(2));

    Sh7707::Timers wide;
    assert(wide.write(tmu + 0x0c, 2, 0x20));
    assert(wide.write(tmu + 2, 1, 1));
    wide.advance(UINT64_C(1) << 34, 0);
    assert(wide.tmuInterrupt(0));
    assert(wide.read(tmu + 8, 4, ignored) && ignored == 0xffffffff);

    write(rtc + 0x1e, 1, 0x0a);
    assert(read(rtc + 0x1e, 1) == 0x08);
    write(rtc + 2, 1, 0x59);
    write(rtc + 4, 1, 0x59);
    write(rtc + 6, 1, 0x23);
    write(rtc + 8, 1, 6);
    write(rtc + 0x0a, 1, 0x28);
    write(rtc + 0x0c, 1, 2);
    write(rtc + 0x0e, 1, 0x04);
    write(rtc + 0x10, 1, 0x80);
    write(rtc + 0x18, 1, 0xa9);
    write(rtc + 0x1c, 1, 0x18);
    write(rtc + 0x1e, 1, 0x19);
    timers.advance(0, 127);
    assert(!timers.rtcPeriodicInterrupt());
    assert(!timers.rtcCarryInterrupt());
    timers.advance(0, 1);
    assert(timers.rtcPeriodicInterrupt());
    assert(!timers.rtcCarryInterrupt());
    timers.advance(0, 128);
    assert(timers.rtcCarryInterrupt());
    assert(read(rtc, 1) == 1);
    assert(!timers.rtcAlarmInterrupt());
    timers.advance(0, 32768 - 256);
    assert(timers.rtcAlarmInterrupt());
    assert(read(rtc + 2, 1) == 0);
    assert(read(rtc + 4, 1) == 0);
    assert(read(rtc + 6, 1) == 0);
    assert(read(rtc + 8, 1) == 0);
    assert(read(rtc + 0x0a, 1) == 0x29);
    assert(read(rtc + 0x0c, 1) == 2);
    write(rtc + 0x1c, 1, 0x19);
    assert(!timers.rtcCarryInterrupt());
    assert(timers.rtcAlarmInterrupt());
    write(rtc + 0x1c, 1, 0x18);
    assert(!timers.rtcAlarmInterrupt());

    write(rtc + 0x1e, 1, 0x0a);
    write(rtc + 2, 1, 0x30);
    write(rtc + 4, 1, 0x59);
    write(rtc + 6, 1, 0x23);
    write(rtc + 0x0a, 1, 0x28);
    write(rtc + 0x0e, 1, 0x05);
    write(rtc + 0x1e, 1, 0x0c);
    assert(read(rtc + 2, 1) == 0);
    assert(read(rtc + 4, 1) == 0);
    assert(read(rtc + 0x0a, 1) == 1);
    assert(read(rtc + 0x0c, 1) == 3);
    assert(read(rtc, 1) == 0);
    timers.advance(0, 32768);
    assert(read(rtc + 2, 1) == 0);

    write(rtc + 0x1e, 1, 0x79);
    timers.advance(0, 32767);
    assert(!timers.rtcPeriodicInterrupt());
    timers.advance(0, 1);
    assert(timers.rtcPeriodicInterrupt());
    assert(read(rtc + 2, 1) == 1);
    write(rtc + 0x1e, 1, 0x01);
    timers.advance(0, 65536);
    assert(read(rtc + 2, 1) == 1);
    assert(read(rtc, 1) == 0);

    assert(read(cmt, 4) == 0);
    assert(read(cmt + 4, 4) == 0xffff0000);
    write(cmt + 4, 4, 0x00020000);
    write(cmt, 4, 0x00010001);
    assert(read(cmt, 4) == 0x00010001);
    assert(timers.advance(16, 0) == 0);
    assert(read(cmt + 4, 2) == 2);
    assert(timers.advance(8, 0) == 1);
    assert(read(cmt + 4, 2) == 0);
    write(cmt + 2, 1, 1);
    assert(read(cmt + 2, 1) == 0x81);
    write(cmt + 2, 1, 1);
    assert(read(cmt + 2, 1) == 1);
    assert(timers.advance(240, 0, true, false) == 0);
    assert(timers.advance(8 * 10, 0) == 3);
    assert(read(cmt + 4, 2) == 1);
    write(cmt + 7, 1, 0x12);
    assert(read(cmt + 6, 2) == 0x1202);
    write(cmt + 6, 2, 0);
    write(cmt + 4, 2, 0xffff);
    assert(timers.advance(8, 0) == 0);
    assert(timers.advance(8, 0) == 1);

    timers.reset();
    assert(read(rtc + 2, 1) == 1);
    assert(read(rtc + 0x18, 1) == 0x29);
    assert(read(rtc + 0x1e, 1) == 0x09);
    assert(read(cmt, 4) == 0);
    assert(read(tmu + 2, 1) == 0);
}

}  // namespace
