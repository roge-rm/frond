namespace {
constexpr unsigned RtcCrystal = 32768;
constexpr uint64_t RtcNever = UINT64_MAX;
constexpr uint8_t RtcUpdate = 0x10, RtcAlarm = 0x20, RtcPeriodic = 0x40, RtcIrq = 0x80;
}

uint64_t Board::nextRtcEdge(unsigned interval) const {
    const auto phase = (timerCycles % cpuClock() + rtcPhase) % cpuClock();
    const auto ticks = phase * RtcCrystal / cpuClock();
    const auto boundary = (ticks / interval + 1) * interval;
    return timerCycles + (boundary * cpuClock() + RtcCrystal - 1) / RtcCrystal - phase;
}

void Board::scheduleRtc() {
    rtcSecond = rtcPeriodic = RtcNever;
    if ((cmos[0x0a] & 0x70) == 0x20) {
        if (!(cmos[0x0b] & 0x80)) rtcSecond = nextRtcEdge(RtcCrystal);
        auto rate = cmos[0x0a] & 15;
        if (rate && !(cmos[0x0c] & RtcPeriodic)) {
            if (rate <= 2) rate += 7;
            rtcPeriodic = nextRtcEdge(1u << (rate - 1));
        }
    }
    rtcDeadline = std::min(rtcSecond, rtcPeriodic);
}

void Board::setRtcIrq() {
    const bool old = cmos[0x0c] & RtcIrq;
    cmos[0x0c] &= ~RtcIrq;
    if (cmos[0x0c] & cmos[0x0b] & 0x70) {
        cmos[0x0c] |= RtcIrq;
        if (!old) slave.pending |= 1;
        if ((cmos[0x0c] & cmos[0x0b] & RtcAlarm) && (csc[0x52] & 2)) resumeSc();
        if (isE3g() && (cmos[0x0c] & cmos[0x0b] & RtcAlarm) &&
            !(slave.mask & 1) && !(master.mask & 4)) e3gPorts[0xcae] &= ~0x80;
    }
}

void Board::tickRtcCalendar() {
    const bool binary = cmos[0x0b] & 4, mode24 = cmos[0x0b] & 2;
    const auto decode = [binary](unsigned v) { return binary ? v : ((v >> 4) * 10 + (v & 15)); };
    const auto encode = [binary](unsigned v) { return binary ? v : ((v / 10) * 16 + v % 10); };
    unsigned second = decode(cmos[0]), minute = decode(cmos[2]);
    unsigned hour = mode24 ? decode(cmos[4]) :
        (decode(cmos[4] & 0x7f) % 12 + ((cmos[4] & 0x80) ? 12 : 0));
    if (++second >= 60) {
        second = 0;
        if (++minute >= 60) {
            minute = 0;
            if (++hour >= 24) {
                hour = 0;
                const auto weekday = decode(cmos[6]);
                cmos[6] = encode(weekday >= 7 ? 1 : weekday + 1);
                auto day = decode(cmos[7]);
                auto month = std::clamp(decode(cmos[8]), 1u, 12u);
                auto year = decode(cmos[9]) % 100;
                auto century = decode(cmos[0x32]) % 100;
                const auto fullYear = century * 100 + year;
                constexpr unsigned months[] = {31,28,31,30,31,30,31,31,30,31,30,31};
                const auto days = months[month - 1] +
                    (month == 2 && fullYear % 4 == 0 && (fullYear % 100 != 0 || fullYear % 400 == 0));
                if (++day > days) {
                    day = 1;
                    if (++month > 12) {
                        month = 1;
                        if (++year == 100) {
                            year = 0;
                            century = (century + 1) % 100;
                        }
                    }
                }
                cmos[7] = encode(day);
                cmos[8] = encode(month);
                cmos[9] = encode(year);
                cmos[0x32] = encode(century);
            }
        }
    }
    cmos[0] = encode(second);
    cmos[2] = encode(minute);
    cmos[4] = mode24 ? encode(hour) : (encode(hour % 12 ? hour % 12 : 12) | (hour >= 12 ? 0x80 : 0));
}

void Board::advanceRtc() {
    if (timerCycles >= rtcPeriodic) cmos[0x0c] |= RtcPeriodic;
    if (timerCycles >= rtcSecond) {
        tickRtcCalendar();
        cmos[0x0c] |= RtcUpdate;
        const auto matches = [&](unsigned reg) {
            return cmos[reg] == cmos[reg + 1] || (cmos[reg + 1] & 0xc0) == 0xc0;
        };
        if (matches(0) && matches(2) && matches(4)) cmos[0x0c] |= RtcAlarm;
    }
    setRtcIrq();
    scheduleRtc();
}

uint8_t Board::readRtc() {
    const auto value = cmos[cmosIndex];
    if (cmosIndex == 0x0a && rtcSecond != RtcNever &&
        rtcSecond - timerCycles <= (8 * cpuClock() + RtcCrystal - 1) / RtcCrystal)
        return value | 0x80;
    if (cmosIndex == 0x0c) {
        cmos[0x0c] = 0;
        scheduleRtc();
    }
    return value;
}

void Board::writeRtc(uint8_t value) {
    if (cmosIndex == 0x0c || cmosIndex == 0x0d) return;
    if (cmosIndex == 0x0a) {
        if ((cmos[0x0a] ^ value) & 0x70)
            rtcPhase = (cpuClock() - timerCycles % cpuClock()) % cpuClock();
        value &= 0x7f;
    }
    cmos[cmosIndex] = value;
    if (cmosIndex == 0x0a || cmosIndex == 0x0b) {
        setRtcIrq();
        scheduleRtc();
    }
}
