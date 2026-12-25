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
constexpr uint16_t noteId = 0x0017, birthdayId = 0x4001, anniversaryId = 0x4003, categoryId = 0x4005,
                   fileAsId = 0x4013;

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

// The handheld keeps what a change leaves out, so a property that goes stays in the record as an empty one.
void Set(RraRecord& record, uint16_t id, uint16_t type, Bytes data) {
    const auto at = std::find_if(record.values.begin(), record.values.end(), [&](const auto& value) { return value.id == id; });
    if (data.empty() && at == record.values.end()) return;
    const RraValue value{id, uint16_t(data.empty() ? type | rraEmpty : type), std::move(data)};
    if (at != record.values.end()) *at = value;
    else record.values.push_back(value);
}

void SetText(RraRecord& record, uint16_t id, const std::string& text) { Set(record, id, 31, RraTextData(text)); }

void SetCategories(RraRecord& record, const std::vector<std::string>& all) {
    std::string text;
    for (const auto& one : all) text += (text.empty() ? "" : ", ") + one;
    SetText(record, categoryId, text);
}

// Midnight of the date, as the handheld has it: no time zone.
Bytes DateData(const std::string& date) {
    int year = 0, month = 0, day = 0;
    if (std::sscanf(date.c_str(), "%4d-%2d-%2d", &year, &month, &day) != 3 || year < 1601 || month < 1 || month > 12 ||
        day < 1 || day > 31) return {};
    const int64_t y = year - (month <= 2), era = y / 400, inEra = y - era * 400;
    const int64_t inYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int64_t days = era * 146097 + inEra * 365 + inEra / 4 - inEra / 100 + inYear - 719468 + 134774;
    if (days <= 0) return {};
    Bytes out;
    for (uint64_t ticks = uint64_t(days) * 864000000000ull, i = 0; i < 8; ++i, ticks >>= 8) out.push_back(uint8_t(ticks));
    return out;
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

}  // namespace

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
    const auto note = Note(Find(in, noteId));
    if (note && (!had || note != Note(Find(*had, noteId)))) Store(contact, "note", *note);
    // The profile has one category for each record: the one it had, or the first.
    const auto all = RraCategories(in);
    if ((!had || RraCategories(*had) != all) && std::find(all.begin(), all.end(), contact.category) == all.end())
        contact.category = all.empty() ? std::string() : all.front();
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
    if (Note(Find(record, noteId)) && Field(contact, "note") != Field(shown, "note"))
        Set(record, noteId, 65, NoteData(Field(contact, "note")));
    auto all = RraCategories(record);
    // A comma would make two of it.
    auto category = contact.category;
    std::replace(category.begin(), category.end(), ',', ' ');
    if (category == shown.category) return;
    if (!all.empty()) all.erase(all.begin());
    all.erase(std::remove(all.begin(), all.end(), category), all.end());
    if (!category.empty()) all.insert(all.begin(), category);
    SetCategories(record, all);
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
