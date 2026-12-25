#include "PocketOutlookRecord.h"

#include <algorithm>
#include <cstdio>
#include <optional>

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
constexpr uint16_t noteId = 0x0017, birthdayId = 0x4001, anniversaryId = 0x4003, categoryId = 0x4005;

const RraValue* Find(const RraRecord& record, uint16_t id) {
    for (const auto& value : record.values)
        if (value.id == id && !(value.type & rraEmpty)) return &value;
    return nullptr;
}

std::string Text(const RraRecord& record, uint16_t id) {
    const auto* value = Find(record, id);
    return value ? RraText(*value) : std::string();
}

// A FILETIME, whose date is taken as it is: the handheld puts no time zone in it.
std::string Date(const RraValue* value) {
    if (!value || value->data.size() != 8) return {};
    uint64_t ticks = 0;
    for (int i = 7; i >= 0; --i) ticks = ticks << 8 | value->data[size_t(i)];
    if (!ticks) return {};
    // Days since 1601, moved to 1970.
    const int64_t days = int64_t(ticks / 864000000000ull) - 134774;
    // A year past 9999 has no place in a date field.
    if (days > 2932896) return {};
    // Days to a date in the calendar that starts in March.
    const int64_t z = days + 719468, era = z / 146097, day = z - era * 146097;
    const int64_t year = (day - day / 1460 + day / 36524 - day / 146096) / 365;
    const int64_t inYear = day - (365 * year + year / 4 - year / 100), month = (5 * inYear + 2) / 153;
    char text[32];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d", int(year + era * 400 + (month >= 10)), int(month < 10 ? month + 3 : month - 9),
                  int(inYear - (153 * month + 2) / 5 + 1));
    return text;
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

}  // namespace

void ApplyRraContact(const RraRecord& in, PimRecord& contact) {
    contact.kind = PimKind::contacts;
    for (const auto& map : contactText) Store(contact, map.field, Text(in, map.id));
    std::map<ContactPhone, std::string> phones;
    std::set<ContactPhone> known;
    for (const auto& map : contactPhones) {
        known.insert(map.phone);
        if (auto text = Text(in, map.id); !text.empty()) phones[map.phone] = std::move(text);
    }
    ApplyContactPhones(phones, known, contact);
    Store(contact, "birthday", Date(Find(in, birthdayId)));
    Store(contact, "anniversary", Date(Find(in, anniversaryId)));
    if (const auto note = Note(Find(in, noteId))) Store(contact, "note", *note);
    // The profile has one category for each record.
    const auto categories = Text(in, categoryId);
    contact.category = categories.substr(0, categories.find(','));
}

}  // namespace frondSync
