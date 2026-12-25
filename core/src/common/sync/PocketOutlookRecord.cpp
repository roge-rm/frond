#include "PocketOutlookRecord.h"

#include <algorithm>
#include <cstdio>
#include <optional>
#include <tuple>

#include "AirSync.h"
#include "PwiNote.h"

namespace frondSync {
namespace {

struct TextField {
    uint16_t id;
    const char* field;
};
constexpr TextField contactText[]{
    {0x3a05, "suffix"}, {0x3a06, "firstName"}, {0x3a11, "lastName"}, {0x3a16, "company"}, {0x3a17, "title"},
    {0x3a18, "department"}, {0x3a19, "officeLocation"}, {0x4002, "assistantName"}, {0x4004, "assistantPhone"},
    {0x4006, "children"}, {0x4008, "webpage"}, {0x400a, "spouse"}, {0x4023, "nameTitle"}, {0x4024, "middleName"},
    {0x4040, "street2"}, {0x4041, "city2"}, {0x4042, "state2"}, {0x4043, "postalCode2"}, {0x4044, "country2"},
    {0x4045, "street"}, {0x4046, "city"}, {0x4047, "state"}, {0x4048, "postalCode"}, {0x4049, "country"},
    {0x404a, "street3"}, {0x404b, "city3"}, {0x404c, "state3"}, {0x404d, "postalCode3"}, {0x404e, "country3"},
};
struct PhoneField {
    uint16_t id;
    ContactPhone phone;
};
constexpr PhoneField contactPhones[]{
    {0x3a08, ContactPhone::work}, {0x4007, ContactPhone::work2}, {0x3a09, ContactPhone::home},
    {0x3a2f, ContactPhone::home2}, {0x3a24, ContactPhone::workFax}, {0x3a25, ContactPhone::homeFax},
    {0x3a1d, ContactPhone::radio}, {0x3a1e, ContactPhone::car}, {0x4083, ContactPhone::email},
    {0x4093, ContactPhone::email2}, {0x40a3, ContactPhone::email3}, {0x4009, ContactPhone::pager},
    {0x3a1c, ContactPhone::mobile},
};
constexpr uint16_t noteId = 0x0017, birthdayId = 0x4001, anniversaryId = 0x4003, categoryId = rraCategoriesId,
                   fileAsId = 0x4013;
// A task's. The date it was done and whether it is share a number.
constexpr uint16_t subjectId = 0x0037, importanceId = 0x0026, privateId = 0x0004, startId = 0x4104, dueId = 0x4105,
                   doneId = 0x410f, repeatsId = 0x4126, patternId = 0x4116, soundId = 0x4509, minutesId = 0x4501,
                   remindsId = 0x4503, alertId = 0x450a;
constexpr uint16_t shortType = 2, longType = 3, textType = 31, timeType = 64, blobType = 65;

// With no type, whichever it has.
const RraValue* Find(const RraRecord& record, uint16_t id, uint16_t type = 0) {
    for (const auto& value : record.values)
        if (value.id == id && !(value.type & rraEmpty) && (!type || value.type == type)) return &value;
    return nullptr;
}

// A number of either size, or other when it isn't there.
int32_t Number(const RraRecord& record, uint16_t id, int32_t other = 0) {
    for (const auto type : {shortType, longType})
        if (const auto* value = Find(record, id, type)) {
            uint32_t out = 0;
            for (size_t i = value->data.size(); i--;) out = out << 8 | value->data[i];
            return type == shortType ? int16_t(out) : int32_t(out);
        }
    return other;
}

std::string Text(const RraRecord& record, uint16_t id) {
    const auto* value = Find(record, id);
    return value ? RraText(*value) : std::string();
}

// Dates are counted in days since 1601, with no time zone anywhere.
constexpr uint64_t dayTicks = 864000000000ull;
constexpr int64_t lastDay = 3067670;  // 9999-12-31, as a year past that has no place in a date field

std::string DateText(int64_t days) {
    if (days < 0 || days > lastDay) return {};
    // Days to a date in the calendar that starts in March.
    const int64_t z = days - 134774 + 719468, era = z / 146097, day = z - era * 146097;
    const int64_t year = (day - day / 1460 + day / 36524 - day / 146096) / 365;
    const int64_t inYear = day - (365 * year + year / 4 - year / 100), month = (5 * inYear + 2) / 153;
    char text[32];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d", int(year + era * 400 + (month >= 10)), int(month < 10 ? month + 3 : month - 9),
                  int(inYear - (153 * month + 2) / 5 + 1));
    return text;
}

int64_t DaysTo(int64_t year, int month, int day) {
    const int64_t y = year - (month <= 2), era = y / 400, inEra = y - era * 400;
    const int64_t inYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    return era * 146097 + inEra * 365 + inEra / 4 - inEra / 100 + inYear - 719468 + 134774;
}

struct Day {
    int year{0}, month{0}, day{0};
};
std::optional<Day> ReadDay(const std::string& date) {
    Day out;
    if (std::sscanf(date.c_str(), "%4d-%2d-%2d", &out.year, &out.month, &out.day) != 3 || out.year < 1601 || out.month < 1 ||
        out.month > 12 || out.day < 1 || out.day > 31) return std::nullopt;
    return out;
}
// Or -1.
int64_t Days(const std::string& date) {
    const auto day = ReadDay(date);
    return day ? DaysTo(day->year, day->month, day->day) : -1;
}

// A FILETIME, whose date is taken as it is: the handheld puts no time zone in it.
std::string Date(const RraValue* value) {
    if (!value || value->data.size() != 8) return {};
    uint64_t ticks = 0;
    for (int i = 7; i >= 0; --i) ticks = ticks << 8 | value->data[size_t(i)];
    return ticks ? DateText(int64_t(ticks / dayTicks)) : std::string();
}

// Plain text or a Pocket Word note. Nothing for one with a drawing or other formatting.
std::optional<std::string> Note(const RraValue* value) {
    if (!value) return std::string();
    static constexpr char pwi[] = "{\\pwi";
    if (value->data.size() >= 5 && std::equal(pwi, pwi + 5, value->data.begin())) return ReadPwiNote(value->data);
    Bytes text = value->data;
    // An odd length is made even with one of these.
    while (!text.empty() && (text.back() == 0 || text.back() == 3)) text.pop_back();
    for (const auto byte : text)
        if (!byte) return std::nullopt;
    std::string out = PalmPimText(text), lines;
    for (size_t i = 0; i < out.size(); ++i)
        if (out[i] != '\r') lines += out[i];
        else if (i + 1 == out.size() || out[i + 1] != '\n') lines += '\n';
    return lines;
}

void Store(PimRecord& record, const char* field, const std::string& value) {
    if (value.empty()) record.fields.erase(field);
    else record.fields[field] = value;
}

// The handheld keeps what a change leaves out, so a property that goes stays in the record as an empty one.
void Set(RraRecord& record, uint16_t id, uint16_t type, Bytes data) {
    const auto at = std::find_if(record.values.begin(), record.values.end(), [&](const auto& value) {
        return value.id == id && (id != doneId || (value.type & ~rraEmpty) == type);
    });
    if (data.empty() && at == record.values.end()) return;
    const RraValue value{id, uint16_t(data.empty() ? type | rraEmpty : type), std::move(data)};
    if (at != record.values.end()) *at = value;
    else record.values.push_back(value);
}

void SetNumber(RraRecord& record, uint16_t id, uint16_t type, uint32_t value) {
    Bytes data;
    for (int i = 0; i < (type == shortType ? 2 : 4); ++i, value >>= 8) data.push_back(uint8_t(value));
    Set(record, id, type, std::move(data));
}

void SetText(RraRecord& record, uint16_t id, const std::string& text) { Set(record, id, 31, RraTextData(text)); }

void SetCategories(RraRecord& record, const std::vector<std::string>& all) {
    std::string text;
    for (const auto& one : all) text += (text.empty() ? "" : ", ") + one;
    SetText(record, categoryId, text);
}

Bytes TimeData(uint64_t ticks) {
    Bytes out;
    for (int i = 0; i < 8; ++i, ticks >>= 8) out.push_back(uint8_t(ticks));
    return out;
}

// Midnight of the date, as the handheld has it: no time zone.
Bytes DateData(const std::string& date) {
    const auto days = Days(date);
    return days > 0 ? TimeData(uint64_t(days) * dayTicks) : Bytes();
}

// Lines end in CR LF. A character the handheld has no place for in a note becomes a question mark.
Bytes NoteData(const std::string& text) {
    Bytes out;
    for (size_t i = 0; i < text.size();) {
        size_t size = 1;
        while (i + size < text.size() && (uint8_t(text[i + size]) & 0xc0) == 0x80) ++size;
        const auto letter = text.substr(i, size);
        i += size;
        Bytes encoded;
        if (letter == "\r" || letter == "\n") {
            if (letter == "\r" && i < text.size() && text[i] == '\n') continue;
            encoded = {'\r', '\n'};
        } else if (!EncodePalmPimText(letter, encoded)) encoded = {'?'};
        out.insert(out.end(), encoded.begin(), encoded.end());
    }
    return out;
}

std::string Field(const PimRecord& record, const char* field) {
    const auto at = record.fields.find(field);
    return at == record.fields.end() ? std::string() : at->second;
}

void ApplyNote(const RraRecord& in, PimRecord& record, const RraRecord* had) {
    const auto note = Note(Find(in, noteId));
    if (note && (!had || note != Note(Find(*had, noteId)))) Store(record, "note", *note);
}
void ApplyCategories(const RraRecord& in, PimRecord& record, const RraRecord* had) {
    // The profile has one category for each record: the one it had, or the first.
    const auto all = RraCategories(in);
    if ((!had || RraCategories(*had) != all) && std::find(all.begin(), all.end(), record.category) == all.end())
        record.category = all.empty() ? std::string() : all.front();
}
// shown is the record as it is now.
void EditNote(RraRecord& record, const PimRecord& from, const PimRecord& shown) {
    if (Note(Find(record, noteId)) && Field(from, "note") != Field(shown, "note"))
        Set(record, noteId, blobType, NoteData(Field(from, "note")));
}
void EditCategories(RraRecord& record, const PimRecord& from, const PimRecord& shown) {
    auto all = RraCategories(record);
    // A comma would make two of it.
    auto category = from.category;
    std::replace(category.begin(), category.end(), ',', ' ');
    if (category == shown.category) return;
    if (!all.empty()) all.erase(all.begin());
    all.erase(std::remove(all.begin(), all.end(), category), all.end());
    if (!category.empty()) all.insert(all.begin(), category);
    SetCategories(record, all);
}

// The number or address as it ends up in a contact.
std::string PhoneShown(ContactPhone phone, const std::string& text) {
    if (text.empty()) return {};
    PimRecord one;
    ApplyContactPhones({{phone, text}}, {phone}, one);
    return ContactPhones(one)[phone];
}

// The name a contact is listed under.
std::string FileAs(const PimRecord& contact) {
    const auto first = Field(contact, "firstName"), last = Field(contact, "lastName");
    if (!first.empty() && !last.empty()) return last + ", " + first;
    return !last.empty() ? last : !first.empty() ? first : Field(contact, "company");
}

// What the handheld has for no date: 4501-01-01.
constexpr uint64_t noDate = 915151392000000000ull;
constexpr uint32_t noEnd = 0x5ae980df;  // and for a repeat that never ends, in minutes
constexpr int dayMinutes = 1440, mostMinutes = 65535;
// Every pattern as long as the handheld makes a task's.
constexpr size_t taskPatternBytes = 104;

std::string TaskDate(const RraRecord& record, uint16_t id) {
    const auto* value = Find(record, id, timeType);
    return value && value->data != TimeData(noDate) ? Date(value) : std::string();
}
void SetTaskDate(RraRecord& record, uint16_t id, const std::string& date) {
    auto data = DateData(date);
    Set(record, id, timeType, data.empty() ? TimeData(noDate) : std::move(data));
}
// The date as the handheld would have it, or empty.
std::string KeptDate(const std::string& date) {
    const auto days = Days(date);
    return days > 0 ? DateText(days) : std::string();
}

// 1 high, 2 normal, 3 low, for the same priorities as over AirSync.
int Importance(const PimRecord& task) {
    const auto text = Field(task, "priority");
    const int priority = text.empty() ? 1 : std::atoi(text.c_str());
    return priority <= 1 ? 1 : priority <= 3 ? 2 : 3;
}

// A reminder is in minutes before the start of the due date. The profile has a time some days before it.
std::optional<int> Reminder(const RraRecord& record) {
    const int minutes = Number(record, minutesId);
    if (Number(record, remindsId) != 1 || TaskDate(record, dueId).empty() || minutes < 0 || minutes > mostMinutes) return std::nullopt;
    return minutes;
}
std::optional<int> Reminder(const PimRecord& task) {
    int hour = 0, minute = 0;
    if (KeptDate(Field(task, "dueDate")).empty() || std::sscanf(Field(task, "alarmTime").c_str(), "%2d:%2d", &hour, &minute) != 2)
        return std::nullopt;
    int minutes = std::clamp(std::atoi(Field(task, "alarmDays").c_str()), 0, 1000) * dayMinutes - (hour * 60 + minute);
    // The handheld can't ring later than the start of the due date, or more than 45 days before it.
    while (minutes > mostMinutes) minutes -= dayMinutes;
    return std::max(minutes, 0);
}

uint32_t Word(const Bytes& data, size_t at) {
    uint32_t out = 0;
    for (size_t i = 4; i--;) out = out << 8 | data[at + i];
    return out;
}

int64_t WeekDay(int64_t days) { return (days + 1) % 7; }  // 1601-01-01 was a Monday

// The day in the month, counted from January 1601, that type 3 to 5 falls on, or -1 when it has none.
int64_t RepeatDay(int type, int on, int64_t month, int day) {
    const int64_t first = DaysTo(1601 + month / 12, int(month % 12) + 1, 1);
    const int64_t next = DaysTo(1601 + (month + 1) / 12, int((month + 1) % 12) + 1, 1);
    if (type != 3) return first + day <= next ? first + day - 1 : -1;
    int64_t at = first + (on % 7 - WeekDay(first) + 7) % 7 + on / 7 * 7;
    while (at >= next) at -= 7;
    return at;
}

std::optional<RraRepeat> TaskRepeat(const RraRecord& record) {
    const auto* pattern = Find(record, patternId, blobType);
    if (!pattern || !Number(record, repeatsId)) return RraRepeat();
    auto out = ReadRraRepeat(pattern->data);
    if (out && (!out->deleted.empty() || out->moved)) out.reset();
    return out;
}
// The profile's, as it would come back from the handheld.
RraRepeat TaskRepeat(const PimRecord& task) {
    const auto number = [&](const char* field, int other) {
        const auto text = Field(task, field);
        return text.empty() ? other : std::atoi(text.c_str());
    };
    RraRepeat out;
    out.type = number("repeatType", 0);
    out.interval = number("repeatInterval", 1);
    out.on = number("repeatOn", 0);
    out.occurrences = number("repeatOccurrences", 0);
    out.weekStart = number("repeatWeekStart", 0);
    out.until = Field(task, "repeatUntil");
    for (const char* field : {"repeatStart", "dueDate", "startDate"})
        if (out.start.empty()) out.start = Field(task, field);
    return ReadRraRepeat(RraRepeatData(out)).value_or(RraRepeat());
}

}  // namespace

bool operator==(const RraRepeat& a, const RraRepeat& b) {
    const auto all = [](const RraRepeat& r) {
        return std::tie(r.type, r.interval, r.on, r.occurrences, r.weekStart, r.start, r.until, r.deleted, r.moved);
    };
    return all(a) == all(b);
}

// Two versions, how it's shown, the kind, where the first period starts, its length, 0, then what the kind needs,
// the end, a count, the first day of the week, the deleted and moved dates, and the first and last day. A week or
// month belongs to it when it's a whole number of periods from the first. Times are minutes since 1601.
std::optional<RraRepeat> ReadRraRepeat(const Bytes& pattern) {
    constexpr size_t head = 22;
    if (pattern.size() < head || Word(pattern, 0) != 0x30043004) return std::nullopt;
    const auto kind = Word(pattern, 6), first = Word(pattern, 10), period = Word(pattern, 14);
    size_t at = head;
    bool cut = false;
    const auto next = [&]() -> uint32_t {
        if (cut |= pattern.size() - at < 4; cut) return 0;
        return at += 4, Word(pattern, at - 4);
    };
    if (kind > 3 || !period) return std::nullopt;
    const uint32_t on = kind ? next() : 0, nth = kind == 3 ? next() : 0, end = next(), count = next(), weekStart = next();
    RraRepeat out;
    for (auto left = next(); left && !cut; --left) out.deleted.push_back(DateText(next() / dayMinutes));
    out.moved = next();
    for (auto left = out.moved; left && !cut; --left) next();
    const int64_t start = next() / dayMinutes, last = next() / dayMinutes;
    if (cut || weekStart > 6 || start > lastDay) return std::nullopt;
    out.weekStart = int(weekStart);

    int64_t day = start;
    if (!kind) {
        if (period % dayMinutes || period / dayMinutes > 99) return std::nullopt;
        out.type = 1, out.interval = int(period / dayMinutes);
    } else if (kind == 1) {
        if (!on || on > 0x7f || period > 99) return std::nullopt;
        out.type = 2, out.interval = int(period), out.on = int(on);
        const auto week = [&](int64_t each) { return each - (WeekDay(each) - out.weekStart + 7) % 7; };
        while ((week(day) - week(first / dayMinutes)) % (7 * int64_t(period)) || !(on >> WeekDay(day) & 1)) ++day;
    } else {
        const bool yearly = period % 12 == 0 && kind == 2;
        if ((yearly ? period / 12 : period) > 99) return std::nullopt;
        out.interval = int(yearly ? period / 12 : period);
        out.type = kind == 3 ? 3 : yearly ? 5 : 4;
        if (kind == 3) {
            // One day of the week. More of them, as for the last weekday of a month, have no place here.
            if (!on || on > 0x7f || on & (on - 1) || !nth || nth > 5) return std::nullopt;
            while (!(on >> out.on & 1)) ++out.on;
            out.on += int(nth - 1) * 7;
        } else if (!on || on > 31) return std::nullopt;
        const auto from = ReadDay(DateText(start)), phase = ReadDay(DateText(first / dayMinutes));
        if (!phase) return std::nullopt;
        const int64_t startMonth = (from->year - 1601) * 12 + from->month - 1;
        int64_t month = startMonth + (((phase->year - 1601) * 12 + phase->month - 1 - startMonth) % int64_t(period) + period) % period;
        // February 29 comes again within 8 years, at an interval of 99 years within 400 of them.
        for (int tries = 0; (day = RepeatDay(out.type, out.on, month, int(on))) < start; month += period)
            if (++tries > 500) return std::nullopt;
    }
    out.start = DateText(day);
    if (out.start.empty()) return std::nullopt;
    if (end == 0x2021 || end == 0x2022) {
        out.until = DateText(last);
        if (out.until.empty()) return std::nullopt;
        if (end == 0x2022) out.occurrences = int(std::min<uint32_t>(count, 999));
    } else if (end != 0x2023 && end != 0xffffffff) return std::nullopt;
    return out;
}

Bytes RraRepeatData(const RraRepeat& repeat) {
    const auto start = Days(repeat.start), until = Days(repeat.until);
    const auto date = ReadDay(DateText(start));
    if (!date || start <= 0 || start > lastDay || repeat.type < 1 || repeat.type > 5 || repeat.interval > 99) return {};
    const auto interval = uint32_t(std::max(repeat.interval, 1));
    const int weekDay = int(WeekDay(start)), weekStart = std::clamp(repeat.weekStart, 0, 6);
    const bool nth = repeat.type == 3, months = repeat.type >= 3;
    Bytes out;
    const auto put = [&](uint32_t value, int size = 4) {
        for (; size; --size, value >>= 8) out.push_back(uint8_t(value));
    };
    const uint32_t period = repeat.type == 1 ? interval * dayMinutes : repeat.type == 5 ? interval * 12 : interval;
    put(0x3004, 2), put(0x3004, 2);
    put(repeat.type == 1 ? 0x200a : repeat.type == 2 ? 0x200b : period % 12 ? 0x200c : 0x200d, 2);
    put(nth ? 3 : uint32_t(std::min(repeat.type - 1, 2)));
    if (repeat.type == 1) put(uint32_t(start % interval) * dayMinutes);
    else if (!months) put(uint32_t((start - (weekDay - weekStart + 7) % 7) % (7 * interval)) * dayMinutes);
    else {
        const auto month = ((date->year - 1601) * 12 + date->month - 1) % int64_t(period);
        put(uint32_t(DaysTo(1601 + month / 12, int(month % 12) + 1, 1)) * dayMinutes);
    }
    put(period), put(0);
    if (repeat.type == 2) put(uint32_t(repeat.on & 0x7f ? repeat.on & 0x7f : 1 << weekDay));
    else if (nth) put(1u << std::max(repeat.on, 0) % 7), put(uint32_t(std::clamp(repeat.on / 7, 0, 4)) + 1);
    else if (months) put(uint32_t(date->day));
    // A count only as long as it still comes to the end date.
    const bool ends = until > 0 && until <= lastDay;
    const bool counted = ends && repeat.occurrences > 0 &&
                         PimOccurrence(repeat.type, int(interval), repeat.on, repeat.start, repeat.occurrences) == repeat.until;
    put(!ends ? 0x2023 : counted ? 0x2022 : 0x2021);
    put(!ends ? 0 : counted ? uint32_t(repeat.occurrences) : 10);  // the handheld has 10 with an end date
    put(uint32_t(weekStart)), put(0), put(0);
    put(uint32_t(start) * dayMinutes), put(ends ? uint32_t(until) * dayMinutes : noEnd);
    return out;
}

bool RraTaskKeepsRepeat(const RraRecord& record) { return !TaskRepeat(record); }

void ApplyRraTask(const RraRecord& in, PimRecord& task, const RraRecord* had) {
    task.kind = PimKind::tasks;
    auto& f = task.fields;
    if (!had || Text(in, subjectId) != Text(*had, subjectId)) Store(task, "summary", Text(in, subjectId));
    if (const auto date = TaskDate(in, startId); !had || date != TaskDate(*had, startId)) Store(task, "startDate", date);
    if (const auto date = TaskDate(in, dueId); !had || date != TaskDate(*had, dueId)) f["dueDate"] = date;
    const auto done = [](const RraRecord& record) {
        const bool complete = Number(record, doneId) != 0;
        return std::pair(complete, complete ? TaskDate(record, doneId) : std::string());
    };
    if (const auto now = done(in); !had || now != done(*had)) {
        f["complete"] = now.first ? "1" : "0";
        Store(task, "completionDate", now.second);
    }
    const int importance = std::clamp(Number(in, importanceId, 2), 1, 3);
    if ((!had || Number(*had, importanceId, 2) != Number(in, importanceId, 2)) && (!f.count("priority") || Importance(task) != importance))
        f["priority"] = importance == 1 ? "1" : importance == 2 ? "3" : "5";
    const auto isPrivate = [](const RraRecord& record) { return Number(record, privateId) != 0; };
    if (!had || isPrivate(in) != isPrivate(*had)) task.secret = isPrivate(in);
    if (const auto minutes = Reminder(in); minutes != (had ? Reminder(*had) : Reminder(task))) {
        if (minutes) {
            const int days = (*minutes + dayMinutes - 1) / dayMinutes, time = days * dayMinutes - *minutes;
            char text[16];
            std::snprintf(text, sizeof(text), "%02d:%02d", time / 60 % 24, time % 60);
            f["alarmTime"] = text;
            f["alarmDays"] = std::to_string(days);
        } else f.erase("alarmTime"), f.erase("alarmDays");
    }
    const auto repeat = TaskRepeat(in).value_or(RraRepeat());
    if (!(repeat == (had ? TaskRepeat(*had).value_or(RraRepeat()) : TaskRepeat(task)))) {
        for (const char* field : {"repeatType", "repeatInterval", "repeatOn", "repeatWeekStart", "repeatStart", "repeatUntil", "repeatOccurrences"})
            f.erase(field);
        if (repeat.type) {
            f["repeatType"] = std::to_string(repeat.type);
            f["repeatInterval"] = std::to_string(repeat.interval);
            f["repeatOn"] = std::to_string(repeat.on);
            f["repeatWeekStart"] = std::to_string(repeat.weekStart);
            f["repeatStart"] = repeat.start;
            f["repeatUntil"] = repeat.until;
            if (repeat.occurrences) f["repeatOccurrences"] = std::to_string(repeat.occurrences);
        }
    }
    ApplyNote(in, task, had);
    ApplyCategories(in, task, had);
}

void EditRraTask(RraRecord& record, const PimRecord& task) {
    if (record.values.empty()) {
        // Without the dates the handheld shows it as late, and without the sound its form hangs on a reminder.
        SetNumber(record, importanceId, longType, 2);
        SetNumber(record, privateId, shortType, 0);
        SetNumber(record, 0x0005, shortType, 0);
        SetTaskDate(record, startId, {});
        SetTaskDate(record, dueId, {});
        SetNumber(record, doneId, shortType, 0);
        SetNumber(record, repeatsId, shortType, 0);
        SetText(record, soundId, "reminder");
        SetNumber(record, minutesId, longType, 0);
        SetNumber(record, 0x0003, shortType, 0);
        SetNumber(record, remindsId, shortType, 0);
        SetNumber(record, alertId, longType, 13);
    }
    PimRecord shown;
    ApplyRraTask(record, shown);
    if (const auto text = Field(task, "summary"); text != Field(shown, "summary")) SetText(record, subjectId, text);
    const auto due = KeptDate(Field(task, "dueDate"));
    auto start = KeptDate(Field(task, "startDate"));
    // Moved here to before its start.
    if (!due.empty() && start > due) start = due;
    const auto wants = Reminder(task), reminds = Reminder(record);
    const auto repeat = TaskRepeat(task);
    const auto repeats = TaskRepeat(record);
    if (start != Field(shown, "startDate") || due != Field(shown, "dueDate")) {
        SetTaskDate(record, startId, start);
        SetTaskDate(record, dueId, due);
        SetNumber(record, 0x0003, shortType, start != due);
    }
    const bool complete = Field(task, "complete") == "1";
    if (complete != (Field(shown, "complete") == "1")) SetNumber(record, doneId, shortType, complete);
    if (const auto done = KeptDate(Field(task, "completionDate")); complete && done != Field(shown, "completionDate"))
        SetTaskDate(record, doneId, done);
    if (Importance(task) != Importance(shown)) SetNumber(record, importanceId, longType, uint32_t(Importance(task)));
    if (task.secret != shown.secret) SetNumber(record, privateId, shortType, task.secret);
    if (wants != reminds) {
        SetNumber(record, remindsId, shortType, wants.has_value());
        if (wants) {
            SetNumber(record, minutesId, longType, uint32_t(*wants));
            if (Text(record, soundId).empty()) SetText(record, soundId, "reminder");
            if (!Find(record, alertId)) SetNumber(record, alertId, longType, 13);
        }
    }
    if (repeats && !(repeat == *repeats)) {
        auto pattern = RraRepeatData(repeat);
        if (!pattern.empty() && pattern.size() < taskPatternBytes) pattern.resize(taskPatternBytes);
        SetNumber(record, repeatsId, shortType, !pattern.empty());
        Set(record, patternId, blobType, std::move(pattern));
    }
    EditNote(record, task, shown);
    EditCategories(record, task, shown);
}

void ApplyRraContact(const RraRecord& in, PimRecord& contact, const RraRecord* had) {
    contact.kind = PimKind::contacts;
    const auto same = [&](uint16_t id) { return had && Text(in, id) == Text(*had, id); };
    for (const auto& map : contactText)
        if (!same(map.id)) Store(contact, map.field, Text(in, map.id));
    // A number there was no room for so far is tried again.
    const auto place = ContactPhones(contact);
    std::map<ContactPhone, std::string> phones;
    std::set<ContactPhone> known;
    for (const auto& map : contactPhones) {
        auto text = Text(in, map.id);
        if (same(map.id) && (text.empty() || place.count(map.phone))) continue;
        known.insert(map.phone);
        if (!text.empty()) phones[map.phone] = std::move(text);
    }
    if (!known.empty()) ApplyContactPhones(phones, known, contact);
    for (const auto& [id, field] : {std::pair{birthdayId, "birthday"}, {anniversaryId, "anniversary"}}) {
        const auto date = Date(Find(in, id));
        if (!had || date != Date(Find(*had, id))) Store(contact, field, date);
    }
    ApplyNote(in, contact, had);
    ApplyCategories(in, contact, had);
}

void EditRraContact(RraRecord& record, const PimRecord& contact) {
    PimRecord shown;
    ApplyRraContact(record, shown);
    for (const auto& map : contactText)
        if (const auto text = Field(contact, map.field); text != Field(shown, map.field)) SetText(record, map.id, text);
    auto phones = ContactPhones(contact);
    size_t count = phones.count(ContactPhone::companyMain);
    for (const auto& map : contactPhones) count += !Text(record, map.id).empty();
    for (const auto& map : contactPhones) {
        const auto& want = phones[map.phone];
        const auto text = Text(record, map.id);
        if (want == PhoneShown(map.phone, text)) continue;
        // With more numbers than a contact has room for here, one that isn't there may only have been left out.
        if (!want.empty() || count <= contactPhoneSlots) SetText(record, map.id, want);
    }
    for (const auto& [id, field] : {std::pair{birthdayId, "birthday"}, {anniversaryId, "anniversary"}})
        if (const auto date = Field(contact, field); date != Field(shown, field)) Set(record, id, 64, DateData(date));
    if (FileAs(contact) != FileAs(shown) && (Text(record, fileAsId).empty() || Text(record, fileAsId) == FileAs(shown)))
        SetText(record, fileAsId, FileAs(contact));
    EditNote(record, contact, shown);
    EditCategories(record, contact, shown);
}

std::vector<std::string> RraCategories(const RraRecord& record) {
    std::vector<std::string> out;
    const auto text = Text(record, categoryId);
    for (size_t from = 0; from < text.size();) {
        const auto end = std::min(text.find(',', from), text.size());
        auto one = text.substr(from, end - from);
        one.erase(0, one.find_first_not_of(' '));
        one.erase(one.find_last_not_of(' ') + 1);
        if (!one.empty() && std::find(out.begin(), out.end(), one) == out.end()) out.push_back(one);
        from = end + 1;
    }
    return out;
}

void ShowRraCategory(RraRecord& record, const std::string& category) {
    auto all = RraCategories(record);
    const auto at = std::find(all.begin(), all.end(), category);
    if (at == all.end() || at == all.begin()) return;
    std::rotate(all.begin(), at, at + 1);
    SetCategories(record, all);
}

}  // namespace frondSync
