#include "PocketOutlookRecord.h"

#include <algorithm>
#include <cstdio>
#include <map>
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
constexpr uint16_t noteId = rraNoteId, birthdayId = 0x4001, anniversaryId = 0x4003, categoryId = rraCategoriesId,
                   fileAsId = 0x4013;
// A task's. The date it was done and whether it is share a number.
constexpr uint16_t subjectId = 0x0037, importanceId = 0x0026, privateId = 0x0004, startId = 0x4104, dueId = 0x4105,
                   doneId = 0x410f, repeatsId = 0x4126, patternId = 0x4116, soundId = 0x4509, minutesId = 0x4501,
                   remindsId = 0x4503, alertId = 0x450a;
// An appointment's. Type 1 is all day, 2 is timed.
constexpr uint16_t beginsId = 0x420d, lengthId = 0x4213, dayTypeId = 0x4215, placeId = 0x4208, recursId = 0x4223,
                   recurrenceId = 0x4015, repeatZoneId = 0x0001, busyId = 0x000f;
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

bool IsPwi(const RraValue& value) {
    static constexpr char pwi[] = "{\\pwi";
    return value.data.size() >= 5 && std::equal(pwi, pwi + 5, value.data.begin());
}

// Plain text or the typed text of a Pocket Word note. Nothing when that can't be read.
std::optional<std::string> Note(const RraValue* value) {
    if (!value) return std::string();
    if (IsPwi(*value)) {
        auto typed = ReadPwiNote(value->data);
        return typed ? typed : ReadDrawnPwiNote(value->data);
    }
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
    if (!RraKeepsNote(record) && Field(from, "note") != Field(shown, "note"))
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
// Every pattern is at least as long as the handheld makes them.
constexpr size_t patternBytes = 104;

std::string TaskDate(const RraRecord& record, uint16_t id) {
    const auto* value = Find(record, id, timeType);
    return value && value->data != TimeData(noDate) ? Date(value) : std::string();
}
// The time on a task's due date, or empty at midnight.
std::string DueTime(const RraRecord& record) {
    const auto* value = Find(record, dueId, timeType);
    if (!value || TaskDate(record, dueId).empty()) return {};
    uint64_t ticks = 0;
    for (auto i = value->data.rbegin(); i != value->data.rend(); ++i) ticks = ticks << 8 | *i;
    const int minutes = int(ticks % dayTicks / (dayTicks / dayMinutes));
    if (!minutes) return {};
    char text[16];
    std::snprintf(text, sizeof(text), "%02d:%02d", minutes / 60, minutes % 60);
    return text;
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
RraRepeat FieldRepeat(const PimRecord& task) {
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
    return out;
}
std::map<std::string, std::string> RepeatFields(const RraRepeat& repeat) {
    const auto number = [&](int value) { return repeat.type ? std::to_string(value) : std::string(); };
    return {{"repeatType", number(repeat.type)}, {"repeatInterval", number(repeat.interval)}, {"repeatOn", number(repeat.on)},
            {"repeatWeekStart", number(repeat.weekStart)}, {"repeatStart", repeat.start}, {"repeatUntil", repeat.until},
            {"repeatOccurrences", repeat.occurrences ? number(repeat.occurrences) : std::string()}};
}
// The profile's, as it would come back from the handheld.
RraRepeat TaskRepeat(const PimRecord& task) {
    auto out = FieldRepeat(task);
    for (const char* field : {"repeatStart", "dueDate", "startDate"})
        if (out.start.empty()) out.start = Field(task, field);
    return ReadRraRepeat(RraRepeatData(out)).value_or(RraRepeat());
}

// Times are minutes since 1601, on the handheld's clock when nothing else is said.
constexpr int64_t minutes1970 = 134774LL * dayMinutes;

// A TIME_ZONE_INFORMATION in base64 out of the 48 bytes of a repeating appointment: the bias, those of standard and
// daylight time, a year, when standard time starts, a year, and when daylight time does.
std::string ZoneText(const RraValue* value) {
    if (!value || value->data.size() < 48) return {};
    Bytes out(172, 0);
    const auto copy = [&](size_t to, size_t from, size_t count) { std::copy_n(value->data.begin() + long(from), count, out.begin() + long(to)); };
    copy(0, 0, 4), copy(84, 4, 4), copy(168, 8, 4), copy(68, 14, 16), copy(152, 32, 16);
    return AirSyncBase64(out);
}
int64_t ToUtc(const std::string& zone, int64_t wall) { return PimZoneToUtc(zone, (wall - minutes1970) * 60) / 60 + minutes1970; }
int64_t ToWall(const std::string& zone, int64_t utc) { return PimZoneToWall(zone, (utc - minutes1970) * 60) / 60 + minutes1970; }

// When an appointment is.
struct Timing {
    int64_t start{-1}, length{0};  // no start is no appointment
    bool allDay{false};
    RraRepeat repeat;       // deleted has only the ones that aren't anywhere
    bool kept{false};       // it repeats in a way that isn't in repeat
    int shift{0};           // days from the pattern's to the handheld's zone
    size_t rest{0};         // where the pattern's own times are, after the end date
    std::vector<std::string> moved;  // the dates that occurrences with changes of their own had, in the pattern's zone
};

std::string Moved(const std::string& date, int days) { return DateText(Days(date) + days); }

// The original dates of the changed occurrences. Each has its start, end and first start, what has changed and those
// values. False when there's anything unknown.
bool ReadMoved(const Bytes& pattern, size_t at, uint32_t count, std::vector<std::string>& out) {
    const auto short16 = [&](size_t from) { return uint32_t(pattern[from] | pattern[from + 1] << 8); };
    if (!count) return true;
    if (pattern.size() < at + 18 || short16(at + 16) != count) return false;
    for (at += 18; count; --count) {
        if (pattern.size() < at + 14) return false;
        out.push_back(DateText(Word(pattern, at + 8) / dayMinutes));
        const auto changes = short16(at + 12);
        at += 14;
        if (changes & ~0x01bdu) return false;
        for (const uint32_t each : {0x01, 0x04, 0x08, 0x10, 0x20, 0x80, 0x100}) {
            if (!(changes & each)) continue;
            // Texts have two lengths, a note one in bytes, and the others are a number.
            if (pattern.size() < at + 4) return false;
            const size_t size = each & 0x19 ? size_t(short16(at + 2)) * 2 : each == 0x100 ? Word(pattern, at) : 0;
            at += 4;
            if (pattern.size() - at < size) return false;
            at += size;
        }
    }
    return true;
}

Timing ReadTiming(const RraRecord& record) {
    Timing out;
    const auto* begins = Find(record, beginsId, timeType);
    const auto zone = ZoneText(Find(record, rraZoneId, blobType));
    if (!begins || begins->data.size() != 8 || zone.empty()) return out;
    uint64_t ticks = 0;
    for (int i = 7; i >= 0; --i) ticks = ticks << 8 | begins->data[size_t(i)];
    const auto utc = int64_t(ticks / (dayTicks / dayMinutes));
    if (utc < dayMinutes || utc / dayMinutes >= lastDay) return out;
    out.allDay = Number(record, dayTypeId, 2) == 1;
    out.length = std::max(Number(record, lengthId), 0);
    out.start = ToWall(zone, utc);
    // The start of the day where it was made. Anywhere else the handheld shows the nearest date in UTC.
    if (out.allDay && out.start % dayMinutes) out.start = (utc + dayMinutes / 2) / dayMinutes * dayMinutes;
    const auto* pattern = Find(record, recurrenceId, blobType);
    if (!pattern || !Number(record, recursId)) return out;

    auto repeat = ReadRraRepeat(pattern->data, &out.rest);
    out.kept = !repeat || pattern->data.size() < out.rest + 16 || !ReadMoved(pattern->data, out.rest, repeat->moved, out.moved);
    if (out.kept) return out;
    // Its times are on the clock where it was made, the handheld's when it doesn't say.
    auto own = ZoneText(Find(record, repeatZoneId, blobType));
    if (own.empty()) own = zone;
    const auto first = Days(repeat->start);
    out.start = first * dayMinutes;
    if (!out.allDay) {
        out.start += Word(pattern->data, out.rest + 8) % dayMinutes;
        if (own != zone) out.start = ToWall(zone, ToUtc(own, out.start));
        out.shift = int(out.start / dayMinutes - first);
    }
    // On another day here. Dates of a month don't all move the same way.
    if (out.shift && repeat->type > 2) return out.kept = true, out;
    for (const auto& date : out.moved) repeat->deleted.erase(std::remove(repeat->deleted.begin(), repeat->deleted.end(), date), repeat->deleted.end());
    if (out.shift) {
        repeat->start = Moved(repeat->start, out.shift);
        if (!repeat->until.empty()) repeat->until = Moved(repeat->until, out.shift);
        for (auto& date : repeat->deleted) date = Moved(date, out.shift);
        const int by = (out.shift % 7 + 7) % 7;
        if (repeat->type == 2) repeat->on = (repeat->on << by | repeat->on >> (7 - by)) & 0x7f;
        repeat->weekStart = (repeat->weekStart + by) % 7;
    }
    out.repeat = *repeat;
    return out;
}

bool Occurs(RraRepeat repeat, const std::string& date) {
    const auto day = Days(date), first = Days(repeat.start);
    if (day < first || (!repeat.until.empty() && date > repeat.until)) return false;
    if (repeat.type == 1) return (day - first) % repeat.interval == 0;
    // The first one from that day on, in the same weeks or months.
    repeat.deleted.clear();
    auto pattern = RraRepeatData(repeat);
    if (pattern.size() < 8) return false;
    for (int i = 0; i < 4; ++i) pattern[pattern.size() - 8 + size_t(i)] = uint8_t(uint32_t(day * dayMinutes) >> 8 * i);
    const auto from = ReadRraRepeat(pattern);
    return from && from->start == date;
}

// The profile's, as it would come back from the handheld.
Timing ReadTiming(const PimRecord& event) {
    Timing out;
    const auto day = Days(KeptDate(Field(event, "date")));
    if (day <= 0) return out;
    const auto clock = [&](const char* field) {
        int hour = 0, minute = 0;
        const bool good = std::sscanf(Field(event, field).c_str(), "%2d:%2d", &hour, &minute) == 2 && hour >= 0 && hour < 24 && minute >= 0 && minute < 60;
        return good ? hour * 60 + minute : -1;
    };
    const int from = clock("startTime"), to = clock("endTime");
    out.allDay = from < 0;
    out.start = day * dayMinutes + std::max(from, 0);
    const auto days = PimEndsLater(event) ? *PimDay(Field(event, "endDate")) - *PimDay(Field(event, "date")) : 0;
    out.length = out.allDay ? 1 : int(std::clamp<int64_t>(days * dayMinutes + to - from, 0, INT32_MAX));
    auto repeat = FieldRepeat(event);
    repeat.start = DateText(day);
    if (!repeat.until.empty() && KeptDate(repeat.until) < repeat.start) repeat.until = repeat.start;
    out.repeat = ReadRraRepeat(RraRepeatData(repeat)).value_or(RraRepeat());
    if (!out.repeat.type) return out;
    out.start += (Days(out.repeat.start) - day) * dayMinutes;
    const auto dates = Field(event, "exceptions");
    auto& deleted = out.repeat.deleted;
    for (size_t at = 0; at < dates.size(); at = dates.find(',', at) == dates.npos ? dates.size() : dates.find(',', at) + 1)
        if (const auto date = KeptDate(dates.substr(at, 10)); !date.empty() && Occurs(out.repeat, date)) deleted.push_back(date);
    std::sort(deleted.begin(), deleted.end());
    deleted.erase(std::unique(deleted.begin(), deleted.end()), deleted.end());
    return out;
}

// The fields of the profile that say when it is.
std::map<std::string, std::string> TimingFields(const Timing& timing) {
    std::map<std::string, std::string> out;
    if (timing.start < 0) return out;
    out = RepeatFields(timing.repeat);
    out.erase("repeatStart");
    const auto clock = [](int64_t minute) {
        char text[16];
        std::snprintf(text, sizeof(text), "%02d:%02d", int(minute / 60), int(minute % 60));
        return std::string(text);
    };
    const auto from = timing.start % dayMinutes;
    out["date"] = DateText(timing.start / dayMinutes);
    out["startTime"] = timing.allDay ? "" : clock(from);
    out["endTime"] = timing.allDay ? "" : clock((from + timing.length) % dayMinutes);
    out["endDate"] = timing.allDay || from + timing.length < dayMinutes ? "" : DateText((timing.start + timing.length) / dayMinutes);
    auto& deleted = out["exceptions"];
    for (const auto& date : timing.repeat.deleted) deleted += (deleted.empty() ? "" : ",") + date;
    return out;
}

// A reminder in minutes, as over AirSync.
std::optional<int> Alarm(const RraRecord& record) {
    if (Number(record, remindsId) != 1) return std::nullopt;
    return std::max(Number(record, minutesId), 0);
}
std::optional<int> Alarm(const PimRecord& event) {
    if (Field(event, "alarmAdvance").empty()) return std::nullopt;
    const auto unit = Field(event, "alarmUnit");
    return std::clamp(std::atoi(Field(event, "alarmAdvance").c_str()), 0, 999) * (unit == "2" ? dayMinutes : unit == "1" ? 60 : 1);
}

void SetTiming(RraRecord& record, const PimRecord& event) {
    const auto zone = Find(record, rraZoneId, blobType)->data;
    const auto had = ReadTiming(record);
    auto want = ReadTiming(event);
    // The profile was never told that it ends on a later day: that end stays unless one is set here.
    if (!event.fields.count("endDate") && had.start >= 0 && !had.allDay && !want.allDay && had.start % dayMinutes + had.length >= dayMinutes &&
        want.start >= 0 && want.start % dayMinutes + want.length == dayMinutes - 1)
        want.length = had.length - (want.start % dayMinutes - had.start % dayMinutes);
    const auto before = TimingFields(had), after = TimingFields(want);
    if (want.start < 0 || before == after) return;
    const auto minutes = [](const std::vector<std::string>& dates, int shift) {
        std::vector<uint32_t> out;
        for (const auto& date : dates) out.push_back(uint32_t((Days(date) + shift) * dayMinutes));
        return out;
    };
    const auto put = [](Bytes& out, uint32_t value) {
        for (int i = 0; i < 4; ++i, value >>= 8) out.push_back(uint8_t(value));
    };
    if (had.kept) return;
    if (!had.moved.empty()) {
        // Only the ones deleted can change, with the rest as it is.
        auto same = want;
        same.repeat.deleted = had.repeat.deleted;
        if (TimingFields(same) != before) return;
        auto pattern = Find(record, recurrenceId, blobType)->data;
        auto all = minutes(want.repeat.deleted, -had.shift);
        for (const auto each : minutes(had.moved, 0)) all.push_back(each);
        std::sort(all.begin(), all.end());
        all.erase(std::unique(all.begin(), all.end()), all.end());
        const auto kind = Word(pattern, 6);
        const size_t at = 22 + (kind == 3 ? 8 : kind ? 4 : 0) + 12;
        Bytes out(pattern.begin(), pattern.begin() + long(at));
        put(out, uint32_t(all.size()));
        for (const auto each : all) put(out, each);
        out.insert(out.end(), pattern.begin() + long(at + 4 + Word(pattern, at) * 4), pattern.end());
        return Set(record, recurrenceId, blobType, std::move(out));
    }
    if (had.start >= 0 && had.allDay && want.allDay) want.length = had.length;
    const auto text = ZoneText(Find(record, rraZoneId, blobType));
    Set(record, beginsId, timeType, TimeData(uint64_t(ToUtc(text, want.start)) * (dayTicks / dayMinutes)));
    SetNumber(record, lengthId, longType, uint32_t(want.length));
    SetNumber(record, dayTypeId, longType, want.allDay ? 1 : 2);
    const bool repeats = want.repeat.type != 0;
    SetNumber(record, recursId, shortType, repeats);
    if (!repeats) return Set(record, repeatZoneId, blobType, {}), Set(record, recurrenceId, blobType, {});
    auto pattern = RraRepeatData(want.repeat), rules = zone;
    const auto from = uint32_t(want.start % dayMinutes);
    put(pattern, 0x3005), put(pattern, 0x3005), put(pattern, from), put(pattern, from + uint32_t(want.length));
    pattern.resize(std::max(pattern.size() + 2, patternBytes));  // and no changed occurrences
    rules.resize(patternBytes);
    Set(record, repeatZoneId, blobType, std::move(rules));
    Set(record, recurrenceId, blobType, std::move(pattern));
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
std::optional<RraRepeat> ReadRraRepeat(const Bytes& pattern, size_t* rest) {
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
    if (rest) *rest = at;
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
    put(uint32_t(weekStart)), put(uint32_t(repeat.deleted.size()));
    for (const auto& date : repeat.deleted) put(uint32_t(std::max<int64_t>(Days(date), 0)) * dayMinutes);
    put(0);
    put(uint32_t(start) * dayMinutes), put(ends ? uint32_t(until) * dayMinutes : noEnd);
    return out;
}

bool RraKeepsNote(const RraRecord& record) {
    const auto* note = Find(record, noteId);
    return note && (IsPwi(*note) ? !ReadPwiNote(note->data) : !Note(note));
}

bool RraTaskKeepsRepeat(const RraRecord& record) { return !TaskRepeat(record); }

void ApplyRraTask(const RraRecord& in, PimRecord& task, const RraRecord* had) {
    task.kind = PimKind::tasks;
    auto& f = task.fields;
    if (!had || Text(in, subjectId) != Text(*had, subjectId)) Store(task, "summary", Text(in, subjectId));
    if (const auto date = TaskDate(in, startId); !had || date != TaskDate(*had, startId)) Store(task, "startDate", date);
    if (const auto date = TaskDate(in, dueId); !had || date != TaskDate(*had, dueId)) f["dueDate"] = date;
    if (const auto time = DueTime(in); (!had || time != DueTime(*had)) && (!time.empty() || f.count("dueTime"))) f["dueTime"] = time;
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
        for (const auto& [field, value] : RepeatFields(repeat)) {
            if (repeat.type && (!value.empty() || field == "repeatUntil")) f[field] = value;
            else f.erase(field);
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
    // One the profile was never told stays.
    const auto time = due.empty() ? std::string() : Field(task.fields.count("dueTime") ? task : shown, "dueTime");
    if (start != Field(shown, "startDate") || due != Field(shown, "dueDate") || time != Field(shown, "dueTime")) {
        SetTaskDate(record, startId, start);
        SetTaskDate(record, dueId, due);
        int hour = 0, minute = 0;
        if (std::sscanf(time.c_str(), "%2d:%2d", &hour, &minute) == 2 && hour >= 0 && hour < 24 && minute >= 0 && minute < 60)
            Set(record, dueId, timeType, TimeData(uint64_t(Days(due)) * dayTicks + uint64_t(hour * 60 + minute) * (dayTicks / dayMinutes)));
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
        if (!pattern.empty() && pattern.size() < patternBytes) pattern.resize(patternBytes);
        SetNumber(record, repeatsId, shortType, !pattern.empty());
        Set(record, patternId, blobType, std::move(pattern));
    }
    EditNote(record, task, shown);
    EditCategories(record, task, shown);
}

std::optional<RraValue> RraZone(const std::string& zone) {
    Bytes info;
    if (!AirSyncUnbase64(zone, info) || info.size() != 172 || info[70] > 12 || info[154] > 12) return std::nullopt;
    Bytes out(48, 0);
    const auto copy = [&](size_t to, size_t from, size_t count) { std::copy_n(info.begin() + long(from), count, out.begin() + long(to)); };
    copy(0, 0, 4), copy(4, 84, 4), copy(8, 168, 4), copy(14, 68, 16), copy(32, 152, 16);
    return RraValue{rraZoneId, blobType, std::move(out)};
}

bool RraAppointmentKeepsRepeat(const RraRecord& record) {
    const auto timing = ReadTiming(record);
    return timing.kept || !timing.moved.empty();
}

unsigned RraChangedOccurrences(const RraRecord& record, const RraRecord* had) {
    // They come after the pattern's own times.
    const auto read = [](const RraRecord& from) {
        std::pair<unsigned, Bytes> out;
        const auto* pattern = Find(from, recurrenceId, blobType);
        size_t rest = 0;
        const auto repeat = pattern && Number(from, recursId) ? ReadRraRepeat(pattern->data, &rest) : std::nullopt;
        if (repeat && repeat->moved && pattern->data.size() > rest + 16) out = {repeat->moved, {pattern->data.begin() + long(rest) + 16, pattern->data.end()}};
        return out;
    };
    const auto now = read(record);
    return had && read(*had) == now ? 0 : now.first;
}

void ApplyRraAppointment(const RraRecord& in, PimRecord& event, const RraRecord* had) {
    event.kind = PimKind::calendar;
    auto& f = event.fields;
    for (const auto& [id, field] : {std::pair{subjectId, "summary"}, {placeId, "location"}})
        if (!had || Text(in, id) != Text(*had, id)) Store(event, field, Text(in, id));
    const auto before = had ? TimingFields(ReadTiming(*had)) : std::map<std::string, std::string>();
    const auto now = TimingFields(ReadTiming(in));
    if (const auto end = [](auto& all) { return all.count("endTime") ? std::pair(all.at("endTime"), all.at("endDate")) : std::pair<std::string, std::string>(); };
        !now.empty() && (!had || end(before) != end(now))) {
        f["endTime"] = now.at("endTime");
        if (!now.at("endDate").empty() || f.count("endDate")) f["endDate"] = now.at("endDate");
    }
    // Moved to another day, it ends on the day the handheld says.
    if (!now.empty() && f.count("endDate") && before.count("date") && before.at("date") != now.at("date")) f["endDate"] = now.at("endDate");
    for (const auto& [field, value] : now) {
        if (field == "endTime" || field == "endDate") continue;
        if (const auto at = before.find(field); at != before.end() && at->second == value) continue;
        // An event all day has empty times, and one that repeats without an end an empty end.
        if (!value.empty() || field == "startTime") f[field] = value;
        else f.erase(field);
    }
    if (f.count("repeatType") && !f.count("repeatUntil")) f["repeatUntil"] = "";
    else if (!f.count("repeatType")) f.erase("repeatUntil");
    if (const auto minutes = Alarm(in); !had || minutes != Alarm(*had)) {
        if (minutes) {
            const bool days = *minutes && *minutes % dayMinutes == 0 && *minutes / dayMinutes <= 99;
            const bool hours = !days && *minutes && *minutes % 60 == 0 && *minutes / 60 <= 99;
            f["alarmAdvance"] = std::to_string(days ? *minutes / dayMinutes : hours ? *minutes / 60 : std::min(*minutes, 99));
            f["alarmUnit"] = days ? "2" : hours ? "1" : "0";
        } else f.erase("alarmAdvance"), f.erase("alarmUnit");
    }
    // Busy is what an event is when nobody said.
    const auto busy = [](const RraRecord& record) { return Number(record, busyId, 2); };
    if (const int now = busy(in); now >= 0 && now <= 3 && (!had || now != busy(*had)) && (now != 2 || f.count("busyStatus")))
        f["busyStatus"] = std::to_string(now);
    const auto isPrivate = [](const RraRecord& record) { return Number(record, privateId) != 0; };
    if (!had || isPrivate(in) != isPrivate(*had)) event.secret = isPrivate(in);
    ApplyNote(in, event, had);
    ApplyCategories(in, event, had);
}

void EditRraAppointment(RraRecord& record, const PimRecord& event) {
    if (!Find(record, rraZoneId, blobType)) return record.values.clear();
    const bool made = !Find(record, beginsId);
    if (made) {
        if (ReadTiming(event).start < 0) return record.values.clear();
        // What the handheld gives its own.
        SetNumber(record, minutesId, longType, 15);
        SetNumber(record, remindsId, shortType, 0);
        SetNumber(record, alertId, longType, 13);
        SetNumber(record, busyId, shortType, 2);
        SetNumber(record, privateId, shortType, 0);
        SetText(record, soundId, "reminder");
        SetNumber(record, 0x4171, longType, 0);
    }
    PimRecord shown;
    ApplyRraAppointment(record, shown);
    for (const auto& [id, field] : {std::pair{subjectId, "summary"}, {placeId, "location"}})
        if (const auto text = Field(event, field); text != Field(shown, field)) SetText(record, id, text);
    if (const auto busy = Field(event, "busyStatus"); busy.size() == 1 && busy[0] >= '0' && busy[0] <= '3' && busy[0] - '0' != Number(record, busyId, 2))
        SetNumber(record, busyId, shortType, uint32_t(busy[0] - '0'));
    SetTiming(record, event);
    if (const auto wants = Alarm(event); wants != Alarm(shown)) {
        SetNumber(record, remindsId, shortType, wants.has_value());
        if (wants) {
            SetNumber(record, minutesId, longType, uint32_t(*wants));
            if (Text(record, soundId).empty()) SetText(record, soundId, "reminder");
            if (!Find(record, alertId)) SetNumber(record, alertId, longType, 13);
        }
    }
    if (event.secret != shown.secret) SetNumber(record, privateId, shortType, event.secret);
    EditNote(record, event, shown);
    EditCategories(record, event, shown);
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
