#ifndef FROND_NOKIA_DATE_H
#define FROND_NOKIA_DATE_H

#include <array>
#include <cstdint>
#include <optional>

// Seconds since the start of 2000 and the date they make, for the clocks in Nokia's phones.
namespace nokiaDateDetail {
inline constexpr std::array<uint8_t, 12> monthDays{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
inline unsigned daysIn(unsigned year, unsigned month) { return monthDays[month] + (month == 1 && !(year % 4)); }
}  // namespace nokiaDateDetail

// Year (high byte first), month, day, hour, minute and second. Right for 2000 to 2099.
inline std::array<uint8_t, 7> nokiaDate(uint32_t seconds) {
    using nokiaDateDetail::daysIn;
    uint32_t days = seconds / 86400;
    unsigned year = 0, month = 0;
    for (; days >= (year % 4 ? 365u : 366u); ++year) days -= year % 4 ? 365 : 366;
    for (; days >= daysIn(year, month); ++month) days -= daysIn(year, month);
    year += 2000;
    return {uint8_t(year >> 8), uint8_t(year), uint8_t(month + 1), uint8_t(days + 1),
            uint8_t(seconds / 3600 % 24), uint8_t(seconds / 60 % 60), uint8_t(seconds % 60)};
}

// Back to seconds since 2000, or nothing for a date the clock can't hold.
inline std::optional<uint32_t> nokiaSeconds(const std::array<uint8_t, 7>& date) {
    using nokiaDateDetail::daysIn;
    const unsigned year = (date[0] << 8 | date[1]) - 2000u, month = date[2] - 1u, day = date[3] - 1u;
    if (year >= 100 || month >= 12 || day >= daysIn(year, month) || date[4] > 23 || date[5] > 59 || date[6] > 59)
        return std::nullopt;
    uint32_t days = year * 365 + (year + 3) / 4 + day;
    for (unsigned m = 0; m < month; ++m) days += daysIn(year, m);
    return ((days * 24 + date[4]) * 60 + date[5]) * 60 + date[6];
}

#endif
