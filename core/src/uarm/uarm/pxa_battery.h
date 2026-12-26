#ifndef FROND_PXA_BATTERY_H
#define FROND_PXA_BATTERY_H

#include <cstdint>

// The battery percent each PXA board's DAL works out from its battery ADC count, and its inverse for the battery
// setting. The E2, TX and Zire 72 read WM9712L BMON (ADC channel 6, 12 bits, 3.3 V full scale behind a divide by
// three); the TG50, NX and NZ90 read AD7873 VBAT (12 bits, 2.5 V reference behind a divide by four). Each DAL filters the count
// and steps the shown percent towards the result, so a steady count settles on these percents.
//
// The TX, E2 and Zire 72 clamp the count to a calibration range from the 'adcc' ROM token ({centivolts, count} at
// two points; low count at +2, high at +6), else DAL defaults:
// - TX (DAL 20099db8): token in the NAND, 355 cV = 1491, 400 cV = 1682 (default 1446..1629).
// - E2 (DAL 2009eec8): token in the NAND, 340 cV = 1400, 400 cV = 1641 (default 1407..1647).
// - Zire 72 (DAL 200998a4): no token in the ROM, so its defaults 1509..1695.

enum class PxaBatteryBoard { tx, e2, zire72, tg50, zire31, tungstenC, tungstenT3, clieNx70, clieNx73, clieNz90 };

// The counts every board read before the battery curves: 4200 mV, above each DAL's 100%. Maximum keeps them.
constexpr uint16_t pxaBatteryFullBmon = 1737;
constexpr uint16_t pxaBatteryFullVbat = 1720;

// TX (DAL 20099824, 2009eb1c) and Zire 72 (DAL 20099998, 200a59d0): a table of 11 counts for 0%, 10% ... 100%,
// the low end, low + f * (high - low) / 100 for each factor f, then the high end. The percent is
// 10 * i + (10 * (count - t[i]) + d / 2) / d between t[i] and t[i + 1], d = t[i + 1] - t[i].
struct PxaBatteryTable {
    uint16_t low, high;
    uint8_t factor[9];
};
constexpr PxaBatteryTable pxaBatteryTx{1491, 1682, {13, 22, 29, 33, 38, 47, 56, 69, 84}};
constexpr PxaBatteryTable pxaBatteryZire72{1509, 1695, {9, 16, 22, 29, 35, 47, 58, 71, 85}};

// Zire 31 DAL at 0x2008f2b8 uses the count breakpoints from the ROM's amdd table.
constexpr uint16_t pxaBatteryZire31[11] = {1560, 1573, 1581, 1593, 1610, 1627, 1643, 1656, 1672, 1693, 1714};

constexpr unsigned pxaBatteryCountsPercent(const uint16_t (&t)[11], unsigned count) {
    if (count <= t[0]) return 0;
    if (count >= t[10]) return 100;
    unsigned i = 0;
    while (count >= t[i + 1]) ++i;
    const uint32_t d = t[i + 1] - t[i];
    return 10 * i + (10 * (count - t[i]) + d / 2) / d;
}

constexpr unsigned pxaBatteryTablePercent(const PxaBatteryTable& table, unsigned count) {
    uint16_t counts[11]{};
    counts[0] = table.low;
    for (unsigned i = 1; i < 10; ++i)
        counts[i] = table.low + table.factor[i - 1] * uint32_t(table.high - table.low) / 100;
    counts[10] = table.high;
    return pxaBatteryCountsPercent(counts, count);
}

// E2 (DAL 200a5fc8, 200a6162): the clamped count scaled to a level 0-255. On external power (GPIO9 high, state
// byte +0x9c) the DAL takes off for the charge current: level = 255 - min(255, ((255 - level) * 1150 + 500) / 1000).
// Then mV = 3400 + level * 600 / 255 on its curve (DAL 200baf8c, millivolts for 0%, 10% ... 100%).
constexpr uint16_t pxaBatteryE2Low = 1400, pxaBatteryE2High = 1641;
constexpr uint16_t pxaBatteryE2Curve[11] = {3400, 3578, 3632, 3670, 3688, 3703, 3745, 3785, 3840, 3904, 4000};

constexpr unsigned pxaBatteryE2Percent(unsigned count, bool externalPower) {
    if (count > pxaBatteryE2High) count = pxaBatteryE2High;
    if (count < pxaBatteryE2Low) count = pxaBatteryE2Low;
    unsigned level = (count - pxaBatteryE2Low) * 255 / (pxaBatteryE2High - pxaBatteryE2Low);
    if (externalPower) {
        const unsigned drop = ((255 - level) * 1150 + 500) / 1000;
        level = 255 - (drop > 255 ? 255 : drop);
    }
    const unsigned mV = 3400 + level * 600 / 255;
    for (unsigned i = 0; i < 10; ++i) {
        const unsigned low = pxaBatteryE2Curve[i], high = pxaBatteryE2Curve[i + 1];
        if (high > mV && low <= mV) return 10 * i + (10 * (mV - low) + (high - low) / 2) / (high - low);
    }
    return 100;
}

// TG50 (DAL 200233e8, 20022b98, 20022978): level = VBAT >> 3, then centivolts ((level + offset) * 100 + steps / 2)
// / steps from the DAL's Li-ion battery record (ROM 20049320: 51 steps per volt, offset 0, curve below for 0%,
// 10% ... 100%). ASSUMPTION "TG50 steps": no 'adcc' token (it would recompute steps and offset) and DAL state
// flag +0x4a bit 6 clear (it would set 85 steps).
// The NX models and the NZ90 have the same code with their own records (NX70V and NX60 ROM 200488d0, NX73V 200e856c,
// NX80V 200e8234, NZ90 20048f08).
struct PxaBatteryLithium {
    uint16_t steps, offset;
    uint16_t curve[11];
};
constexpr PxaBatteryLithium pxaBatteryTg50{51, 0, {356, 361, 364, 366, 368, 370, 373, 378, 383, 389, 396}};
constexpr PxaBatteryLithium pxaBatteryClieNx70{52, 3, {356, 362, 365, 368, 371, 373, 377, 381, 386, 392, 398}};
constexpr PxaBatteryLithium pxaBatteryClieNx73{51, 2, {356, 364, 367, 370, 372, 375, 379, 383, 387, 394, 400}};
constexpr PxaBatteryLithium pxaBatteryClieNz90{52, 3, {354, 358, 366, 372, 378, 381, 385, 388, 392, 396, 400}};

constexpr unsigned pxaBatteryLithiumPercent(const PxaBatteryLithium& battery, unsigned count) {
    const unsigned centivolts = (((count >> 3) + battery.offset) * 100 + battery.steps / 2) / battery.steps;
    unsigned i = 10;
    while (i > 0 && battery.curve[i] > centivolts) --i;
    if (i >= 10) return 100;
    const unsigned low = battery.curve[i], high = battery.curve[i + 1];
    if (centivolts < low) return 0;
    return 10 * i + (10 * (centivolts - low) + (high - low) / 2) / (high - low);
}

// Tungsten C (DAL 200e5778, 200e57e2): the UCB1400 AD0 count, 10 bits, scaled to a level 0-255. On external
// power the DAL takes off for the charge current: level = 255 - min(255, ((255 - level) * 1286 + 500) / 1000).
// Then centivolts = (level * 440 / 255 + 3685) / 10 on its curve (DAL 200f843c, for 0%, 10% ... 100%).
constexpr uint16_t pxaBatteryTungstenCLow = 505, pxaBatteryTungstenCHigh = 564;
constexpr uint16_t pxaBatteryTungstenCCurve[11] = {368, 372, 375, 378, 380, 383, 388, 394, 399, 406, 412};

constexpr unsigned pxaBatteryTungstenCPercent(unsigned count, bool externalPower) {
    if (count > pxaBatteryTungstenCHigh) count = pxaBatteryTungstenCHigh;
    if (count < pxaBatteryTungstenCLow) count = pxaBatteryTungstenCLow;
    unsigned level = (count - pxaBatteryTungstenCLow) * 255 / (pxaBatteryTungstenCHigh - pxaBatteryTungstenCLow);
    if (externalPower) {
        const unsigned drop = ((255 - level) * 1286 + 500) / 1000;
        level = 255 - (drop > 255 ? 255 : drop);
    }
    return pxaBatteryCountsPercent(pxaBatteryTungstenCCurve, (level * 440 / 255 + 3685) / 10);
}

// Tungsten T3 (DAL 200acfb4, 200ad168, 200ad01c): the TSC2101 battery count as centivolts on its curve (DAL 200c7418,
// for 0%, 10% ... 100%). The ROM's 'adcc' token at 20020024 (377 cV = 152, 420 cV = 169) gives 40 steps a volt, less one.
constexpr uint16_t pxaBatteryTungstenT3Curve[11] = {375, 377, 378, 380, 383, 387, 392, 395, 400, 407, 414};
constexpr uint16_t pxaBatteryTungstenT3High = 1336;

constexpr unsigned pxaBatteryTungstenT3Percent(unsigned count) {
    const unsigned level = count >> 3;
    return pxaBatteryCountsPercent(pxaBatteryTungstenT3Curve, level ? (level * 100 - 80) / 40 : 0);
}

constexpr unsigned pxaBatteryGuestPercent(PxaBatteryBoard board, unsigned count, bool externalPower) {
    switch (board) {
        case PxaBatteryBoard::tx: return pxaBatteryTablePercent(pxaBatteryTx, count);
        case PxaBatteryBoard::zire72: return pxaBatteryTablePercent(pxaBatteryZire72, count);
        case PxaBatteryBoard::zire31: return pxaBatteryCountsPercent(pxaBatteryZire31, count);
        case PxaBatteryBoard::e2: return pxaBatteryE2Percent(count, externalPower);
        case PxaBatteryBoard::tg50: return pxaBatteryLithiumPercent(pxaBatteryTg50, count);
        case PxaBatteryBoard::clieNx70: return pxaBatteryLithiumPercent(pxaBatteryClieNx70, count);
        case PxaBatteryBoard::clieNx73: return pxaBatteryLithiumPercent(pxaBatteryClieNx73, count);
        case PxaBatteryBoard::clieNz90: return pxaBatteryLithiumPercent(pxaBatteryClieNz90, count);
        case PxaBatteryBoard::tungstenC: return pxaBatteryTungstenCPercent(count, externalPower);
        case PxaBatteryBoard::tungstenT3: return pxaBatteryTungstenT3Percent(count);
    }
    return 100;
}

// The ADC count that reads as percent: the middle of the counts the DAL reads as exactly that percent, else the
// count of the nearest percent it can show (the lower one on a tie). 0% is the highest count that reads 0, at the
// bottom of the DAL's range; 100% is the full count above.
constexpr uint16_t pxaBatteryCount(PxaBatteryBoard board, unsigned percent, bool externalPower) {
    const bool vbat = board == PxaBatteryBoard::tg50 || board == PxaBatteryBoard::clieNx70 ||
                      board == PxaBatteryBoard::clieNx73 || board == PxaBatteryBoard::clieNz90;
    if (percent >= 100 && board == PxaBatteryBoard::tungstenC) return pxaBatteryTungstenCHigh;
    if (percent >= 100 && board == PxaBatteryBoard::tungstenT3) return pxaBatteryTungstenT3High;
    if (percent >= 100) return vbat ? pxaBatteryFullVbat : pxaBatteryFullBmon;
    unsigned first = 0, last = 0, bestShown = 0, bestDistance = 1000;
    bool found = false;
    for (unsigned count = 0; count < 4096; ++count) {
        const unsigned shown = pxaBatteryGuestPercent(board, count, externalPower);
        if (shown == percent) {
            if (!found) first = count;
            found = true;
            last = count;
        } else if (found) {
            break;
        }
        const unsigned distance = shown > percent ? shown - percent : percent - shown;
        if (distance < bestDistance) bestDistance = distance, bestShown = shown;
    }
    if (!found) return pxaBatteryCount(board, bestShown, externalPower);
    return uint16_t(percent == 0 ? last : (first + last) / 2);
}

#endif
