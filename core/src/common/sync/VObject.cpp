#include "VObject.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>

namespace frondSync {
namespace {

constexpr size_t maxObject = 4u << 20;
constexpr size_t maxProperties = 5000;
constexpr unsigned phoneSlots = 7;

std::string Upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : char(c); });
    return text;
}
bool Digits(const std::string& text) {
    return !text.empty() && text.size() <= 9 && text.find_first_not_of("0123456789") == std::string::npos;
}
int Number(const std::string& text, int fallback) { return Digits(text) ? std::atoi(text.c_str()) : fallback; }
std::string Field(const PimRecord& r, const std::string& key) {
    const auto it = r.fields.find(key);
    return it == r.fields.end() ? std::string() : it->second;
}
int NumberField(const PimRecord& r, const std::string& key, int fallback) { return Number(Field(r, key), fallback); }

// Text without the space at its end, and with one kind of line break.
std::string Normal(std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\t')) text.pop_back();
    return text;
}

bool ValidUtf8(const std::string& text) {
    for (size_t i = 0; i < text.size();) {
        const auto c = uint8_t(text[i]);
        const int more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : -1;
        if (more < 0 || i + size_t(more) >= text.size()) return false;
        uint32_t code = more ? c & (0x3f >> more) : c;
        for (int k = 1; k <= more; ++k) {
            const auto next = uint8_t(text[i + size_t(k)]);
            if ((next & 0xc0) != 0x80) return false;
            code = code << 6 | (next & 0x3f);
        }
        if ((more == 2 && (code < 0x800 || (code >= 0xd800 && code < 0xe000))) ||
            (more == 3 && (code < 0x10000 || code > 0x10ffff)))
            return false;
        i += size_t(more) + 1;
    }
    return true;
}
std::string Latin1ToUtf8(const std::string& text) {
    std::string out;
    for (const char ch : text) {
        const auto c = uint8_t(ch);
        if (c < 0x80) out += ch;
        else out += char(0xc0 | c >> 6), out += char(0x80 | (c & 0x3f));
    }
    return out;
}

int Hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
std::string FromQuotedPrintable(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '=' && i + 2 < text.size() + 0 && Hex(text[i + 1]) >= 0 && Hex(text[i + 2]) >= 0) {
            out += char(Hex(text[i + 1]) << 4 | Hex(text[i + 2]));
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

// Splits at a separator that has no backslash before it.
std::vector<std::string> Split(const std::string& text, char separator) {
    std::vector<std::string> parts(1);
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            parts.back() += text[i];
            parts.back() += text[++i];
        } else if (text[i] == separator) {
            parts.emplace_back();
        } else {
            parts.back() += text[i];
        }
    }
    return parts;
}
// Symbian escapes the semicolon and the backslash. A backslash before anything else is itself.
std::string Unescape(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size() && std::strchr(";\\,:", text[i + 1])) ++i;
        if (text[i] == '\r') {
            if (i + 1 >= text.size() || text[i + 1] != '\n') out += '\n';
        } else {
            out += text[i];
        }
    }
    return out;
}
std::string Escape(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == ';' || c == '\\') out += '\\';
        if (c != '\0') out += c;
    }
    return out;
}

// Dates and wall-clock times.
int64_t DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = unsigned(y - era * 400);
    const auto doy = unsigned((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    return era * 146097 + int64_t(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
}
struct Civil {
    int year{1970}, month{1}, day{1};
};
Civil CivilFromDays(int64_t z) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = unsigned(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const int month = int(mp < 10 ? mp + 3 : mp - 9);
    return {int(int64_t(yoe) + era * 400) + (month <= 2), month, int(doy - (153 * mp + 2) / 5 + 1)};
}
int MonthLength(int year, int month) {
    return int(DaysFromCivil(month == 12 ? year + 1 : year, month == 12 ? 1 : month + 1, 1) - DaysFromCivil(year, month, 1));
}
int DayOfWeek(int64_t days) { return int(((days + 4) % 7 + 7) % 7); }  // 0 is Sunday; day 0 was a Thursday

bool TwoDigits(const std::string& text, size_t at, size_t count, int& out) {
    if (at + count > text.size()) return false;
    const auto part = text.substr(at, count);
    if (!Digits(part)) return false;
    out = std::atoi(part.c_str());
    return true;
}
// YYYY-MM-DD, or the compact form with an optional time, as days since 1970 and minutes. Minutes
// can be 1440, as Symbian ends an all-day event at T240000 of its last day.
bool ParseDay(const std::string& text, int64_t& day) {
    int y, m, d;
    const bool dashed = text.size() >= 10 && text[4] == '-' && text[7] == '-';
    if (!TwoDigits(text, 0, 4, y) || !TwoDigits(text, dashed ? 5 : 4, 2, m) || !TwoDigits(text, dashed ? 8 : 6, 2, d))
        return false;
    if (y < 1900 || y > 2200 || m < 1 || m > 12 || d < 1 || d > MonthLength(y, m)) return false;
    day = DaysFromCivil(y, m, d);
    return true;
}
bool ParseMoment(const std::string& text, int64_t& day, int& minute) {
    if (!ParseDay(text, day)) return false;
    minute = 0;
    const auto t = text.find('T');
    if (t == std::string::npos) return true;
    int h, m;
    const bool colon = t + 3 < text.size() && text[t + 3] == ':';
    if (!TwoDigits(text, t + 1, 2, h) || !TwoDigits(text, t + (colon ? 4 : 3), 2, m) || h > 24 || m > 59 || (h == 24 && m))
        return false;
    minute = h * 60 + m;
    return true;
}
std::string DayText(int64_t day) {
    const auto c = CivilFromDays(day);
    char text[48];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d", c.year, c.month, c.day);
    return text;
}
std::string ClockText(int minute) {
    char text[32];
    std::snprintf(text, sizeof(text), "%02d:%02d", minute / 60, minute % 60);
    return text;
}
bool ParseClock(const std::string& text, int& minute) {
    int h, m;
    if (text.size() != 5 || text[2] != ':' || !TwoDigits(text, 0, 2, h) || !TwoDigits(text, 3, 2, m) || h > 23 || m > 59)
        return false;
    minute = h * 60 + m;
    return true;
}
std::string Moment(int64_t day, int minute) {
    const auto c = CivilFromDays(day);
    char text[64];
    std::snprintf(text, sizeof(text), "%04d%02d%02dT%02d%02d00Z", c.year, c.month, c.day, minute / 60, minute % 60);
    return text;
}

// Contacts.

// Profile phone labels: 0 work, 1 home, 2 fax, 3 other, 4 e-mail, 5 main, 6 pager, 7 mobile.
int LabelOf(const VProperty& p) {
    if (p.name == "EMAIL") return 4;
    if (p.Has("FAX")) return 2;
    if (p.Has("PAGER")) return 6;
    if (p.Has("CELL")) return 7;
    for (const char* other : {"CAR", "MSG", "ISDN", "MODEM", "BBS", "VIDEO", "PCS"})
        if (p.Has(other)) return 3;
    if (p.Has("WORK")) return 0;
    if (p.Has("HOME")) return 1;
    return p.Has("PREF") ? 5 : 3;
}
const char* const newLabels[8] = {"TEL;WORK;VOICE", "TEL;HOME;VOICE", "TEL;WORK;FAX", "TEL;VOICE",
                                  "EMAIL;INTERNET", "TEL;PREF", "TEL;PAGER", "TEL;CELL"};

std::string SlotKey(unsigned slot) { return "phone" + std::to_string(slot); }
std::string LabelKey(unsigned slot) { return "phoneLabel" + std::to_string(slot); }
// The property a number has on the device. ReadVItem gives it, and it isn't stored in a profile.
std::string HintKey(unsigned slot) { return "syncmlPhone" + std::to_string(slot); }
int SlotLabel(const PimRecord& r, unsigned slot) {
    return std::clamp(NumberField(r, LabelKey(slot), slot <= 5 ? int(slot - 1) : 3), 0, 7);
}

// A property that repeats has X-SYNCMLREF1, 2 and so on, which tell its copies apart.
constexpr const char* refParam = "X-SYNCMLREF";
VProperty FromLabel(const std::string& label) {
    VProperty p;
    p.params = Split(label, ';');
    p.name = p.params.front();
    p.params.erase(p.params.begin());
    return p;
}
std::string BaseLabel(const std::string& label, int* ref = nullptr) {
    auto p = FromLabel(label);
    if (ref) *ref = 0;
    for (auto it = p.params.begin(); it != p.params.end();) {
        if (Upper(*it).compare(0, std::strlen(refParam), refParam) == 0) {
            if (ref) *ref = Number(it->substr(std::strlen(refParam)), 0);
            it = p.params.erase(it);
        } else {
            ++it;
        }
    }
    return p.Label();
}
std::string WithRef(const std::string& base, int ref) { return base + ";" + refParam + std::to_string(ref); }

constexpr std::array<const char*, 5> addressParts{"street", "city", "state", "postalCode", "country"};
constexpr std::array<const char*, 5> nameParts{"lastName", "firstName", "middleName", "nameTitle", "suffix"};

const std::vector<std::string>& ContactFields() {
    static const std::vector<std::string> fields = [] {
        std::vector<std::string> list(nameParts.begin(), nameParts.end());
        for (const char* suffix : {"", "2"})
            for (const char* part : addressParts) list.push_back(std::string(part) + suffix);
        for (const char* key : {"company", "department", "title", "webpage", "birthday", "note"}) list.push_back(key);
        return list;
    }();
    return fields;
}

const VProperty* Address(const VObject& v, const char* place) {
    const VProperty* found = nullptr;
    for (const auto& p : v.properties)
        if (p.name == "ADR" && (p.Has(place) || (!found && std::strcmp(place, "HOME") == 0 && !p.Has("WORK")))) {
            found = &p;
            if (p.Has(place)) break;
        }
    return found;
}

std::vector<std::string> Parts(const VProperty* p, size_t count) {
    std::vector<std::string> parts;
    if (p) parts = Split(p->value, ';');
    for (auto& part : parts) part = Unescape(part);
    parts.resize(std::max(parts.size(), count));
    return parts;
}
std::string Join(const std::vector<std::string>& parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) out += (i ? ";" : "") + Escape(parts[i]);
    return out;
}

// Numbers and e-mail addresses in a fixed order, as a phone doesn't keep one.
std::vector<const VProperty*> Phones(const VObject& v) {
    std::vector<const VProperty*> phones;
    for (const auto& p : v.properties)
        if ((p.name == "TEL" || p.name == "EMAIL") && !p.value.empty()) phones.push_back(&p);
    std::stable_sort(phones.begin(), phones.end(), [](const VProperty* a, const VProperty* b) {
        return a->name != b->name ? a->name > b->name : a->Label() < b->Label();
    });
    return phones;
}

void ReadContact(const VObject& v, PimRecord& r) {
    r.kind = PimKind::contacts;
    const auto set = [&](const std::string& key, const std::string& value) {
        if (!value.empty()) r.fields[key] = value;
    };
    const auto names = Parts(v.Find("N"), 5);
    for (size_t i = 0; i < nameParts.size(); ++i) set(nameParts[i], names[i]);
    if (names[0].empty() && names[1].empty() && !v.Find("N")) set("lastName", v.Text("FN"));
    const auto org = Parts(v.Find("ORG"), 2);
    set("company", org[0]);
    set("department", org[1]);
    set("title", v.Text("TITLE"));
    set("webpage", v.Text("URL"));
    set("note", v.Text("NOTE"));
    int64_t day;
    if (ParseDay(v.Text("BDAY"), day)) r.fields["birthday"] = DayText(day);
    for (const auto& [place, suffix] : {std::pair{"WORK", ""}, std::pair{"HOME", "2"}}) {
        const auto parts = Parts(Address(v, place), 7);
        for (size_t i = 0; i < addressParts.size(); ++i) set(std::string(addressParts[i]) + suffix, parts[i + 2]);
    }
    unsigned slot = 1;
    for (const auto* p : Phones(v)) {
        if (slot > phoneSlots) break;
        r.fields[SlotKey(slot)] = Unescape(p->value);
        r.fields[LabelKey(slot)] = std::to_string(LabelOf(*p));
        r.fields[HintKey(slot)] = p->Label();
        ++slot;
    }
}

// Gives each number the slot it has in the record: one with the same label and value, one that had the
// property's value before, then one with the same label. Others take free slots.
void ApplyPhones(const PimRecord& from, PimRecord& to, const PimRecord* before) {
    std::map<unsigned, unsigned> places;  // source slot to its slot in the record
    std::set<unsigned> used;
    const auto place = [&](unsigned source, int label, const std::string* value) {
        for (unsigned slot = 1; slot <= phoneSlots; ++slot) {
            const auto now = Field(to, SlotKey(slot));
            if (now.empty() || used.count(slot) || SlotLabel(to, slot) != label || (value && Normal(now) != Normal(*value)))
                continue;
            used.insert(slot);
            places[source] = slot;
            return;
        }
    };
    const auto each = [&](const std::function<void(unsigned)>& run) {
        for (unsigned slot = 1; slot <= phoneSlots; ++slot)
            if (!Field(from, SlotKey(slot)).empty() && !places.count(slot)) run(slot);
    };
    each([&](unsigned source) {
        const auto value = Field(from, SlotKey(source));
        place(source, SlotLabel(from, source), &value);
    });
    if (before)
        each([&](unsigned source) {
            for (unsigned slot = 1; slot <= phoneSlots; ++slot) {
                const auto value = Field(*before, SlotKey(slot));
                if (value.empty() || Field(*before, HintKey(slot)) != Field(from, HintKey(source))) continue;
                return place(source, SlotLabel(*before, slot), &value);
            }
        });
    each([&](unsigned source) { place(source, SlotLabel(from, source), nullptr); });
    each([&](unsigned source) {
        for (unsigned slot = 1; slot <= phoneSlots; ++slot)
            if (used.insert(slot).second) {
                places[source] = slot;
                break;
            }
    });
    // An empty slot keeps the label it shows.
    for (unsigned slot = 1; slot <= phoneSlots; ++slot)
        if (to.fields.count(SlotKey(slot))) to.fields[SlotKey(slot)].clear();
    for (const auto& [source, slot] : places) {
        to.fields[SlotKey(slot)] = Field(from, SlotKey(source));
        to.fields[LabelKey(slot)] = Field(from, LabelKey(source));
    }
}

bool WriteContact(const PimRecord& r, const VObject& before, VObject& send, VObject& view) {
    send.kind = view.kind = "VCARD";
    const bool isNew = before.properties.empty();
    PimRecord old;
    ReadContact(before, old);
    // Sends a property whose value isn't empty, or clears one the device has.
    const auto put = [&](const std::string& label, const std::string& value) {
        auto p = FromLabel(label);
        p.value = value;
        const bool empty = value.find_first_not_of(';') == std::string::npos;
        if (empty && std::none_of(before.properties.begin(), before.properties.end(),
                                  [&](const VProperty& b) { return b.Label() == label; }))
            return;
        send.properties.push_back(p);
        if (!empty) view.properties.push_back(p);
    };

    VProperty name{"N", {}, "", false};
    std::vector<std::string> names;
    for (const char* part : nameParts) names.push_back(Field(r, part));
    name.value = Join(names);
    send.properties.push_back(name);
    view.properties.push_back(name);
    // A display name the device already has follows the name.
    if (before.Find("FN")) {
        std::string full;
        bool same = true;
        for (const size_t i : {3, 1, 2, 0, 4}) {
            if (!names[i].empty()) full += (full.empty() ? "" : " ") + names[i];
            same = same && names[i] == Field(old, nameParts[i]);
        }
        put("FN", same ? before.Find("FN")->value : Escape(full));
    }
    auto org = Parts(before.Find("ORG"), 2);
    org[0] = Field(r, "company");
    org[1] = Field(r, "department");
    put("ORG", Join(org));
    put("TITLE", Escape(Field(r, "title")));
    const auto* url = before.Find("URL");
    put(url ? url->Label() : "URL", Escape(Field(r, "webpage")));
    put("NOTE", Escape(Field(r, "note")));
    int64_t day;
    if (ParseDay(Field(r, "birthday"), day)) {
        auto text = Moment(day, 0);
        put("BDAY", text.substr(0, 8));
    } else if (const auto* kept = before.Find("BDAY")) {
        // A phone keeps a birthday it is told to clear.
        view.properties.push_back(*kept);
    }
    for (const auto& [place, suffix] : {std::pair{"WORK", ""}, std::pair{"HOME", "2"}}) {
        const auto* had = Address(before, place);
        auto parts = Parts(had, 7);
        for (size_t i = 0; i < addressParts.size(); ++i) parts[i + 2] = Field(r, std::string(addressParts[i]) + suffix);
        put(had ? had->Label() : std::string("ADR;") + place, Join(parts));
    }

    // Numbers past the seventh stay as they are.
    std::vector<std::pair<std::string, std::string>> phones;  // property label and value
    std::set<std::string> had, taken;
    for (const auto* p : Phones(before)) {
        had.insert(p->Label());
        if (had.size() > phoneSlots) phones.push_back({p->Label(), p->value}), taken.insert(p->Label());
    }
    // A number goes back to its own property, or to one with its label whose number is gone.
    std::vector<unsigned> fresh;
    for (unsigned slot = 1; slot <= phoneSlots; ++slot)
        if (!Field(r, SlotKey(slot)).empty()) fresh.push_back(slot);
    for (const bool exact : {true, false}) {
        std::vector<unsigned> left;
        for (const auto slot : fresh) {
            std::string hint;
            for (unsigned was = 1; was <= phoneSlots && hint.empty(); ++was) {
                const auto label = Field(old, HintKey(was));
                if (label.empty() || taken.count(label) || SlotLabel(old, was) != SlotLabel(r, slot)) continue;
                if (!exact || Normal(Field(old, SlotKey(was))) == Normal(Field(r, SlotKey(slot)))) hint = label;
            }
            if (hint.empty()) {
                left.push_back(slot);
                continue;
            }
            taken.insert(hint);
            phones.push_back({hint, Escape(Field(r, SlotKey(slot)))});
        }
        fresh = left;
    }
    for (const auto slot : fresh) {
        const std::string base = newLabels[SlotLabel(r, slot)];
        // A second number of a kind replaces a lone one with no reference, so that one gets a reference first.
        for (auto& phone : phones)
            if (phone.first == base) {
                phone.first = WithRef(base, 1);
                taken.insert(phone.first);
            }
        std::string label;
        for (int ref = 1; label.empty(); ++ref) {
            const auto next = WithRef(base, ref);
            if (!had.count(next) && taken.insert(next).second) label = next;
        }
        phones.push_back({label, Escape(Field(r, SlotKey(slot)))});
    }
    // References in order, so a lone number has its reference before the next one arrives.
    std::stable_sort(phones.begin(), phones.end(), [](const auto& a, const auto& b) {
        int ra, rb;
        const auto la = BaseLabel(a.first, &ra), lb = BaseLabel(b.first, &rb);
        return la != lb ? la < lb : ra < rb;
    });
    for (const auto& [label, value] : phones) {
        auto p = FromLabel(label);
        p.value = value;
        send.properties.push_back(p);
        view.properties.push_back(p);
    }
    for (const auto& label : had)
        if (!taken.count(label)) send.properties.push_back(FromLabel(label));

    if (!isNew) {
        static const std::set<std::string> written{"N", "FN", "ORG", "TITLE", "NOTE", "BDAY", "TEL", "EMAIL"};
        const auto *work = Address(before, "WORK"), *home = Address(before, "HOME");
        for (const auto& p : before.properties)
            if (!written.count(p.name) && &p != url && &p != work && &p != home) view.properties.push_back(p);
        return true;
    }
    // A contact with nothing the phone can show stays in the profile.
    return send.properties.size() > 1 || name.value.find_first_not_of(';') != std::string::npos;
}

// Calendar and tasks. Palm repeats: 1 daily, 2 weekly (repeatOn a day mask, bit 0 Sunday), 3 monthly on
// the nth weekday (repeatOn week * 7 + day, week 4 the last), 4 monthly on a date, 5 yearly on a date.
const char* const weekdays[7] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
constexpr const char* entryType = "X-EPOCAGENDAENTRYTYPE";
constexpr const char* todoList = "X-EPOCTODOLIST";
constexpr int maxInterval = 99;

struct Repeat {
    int type{0}, interval{1}, on{0};
    int64_t until{-1};
};

bool Occurs(const Repeat& p, int64_t start, int64_t day) {
    const auto first = CivilFromDays(start), at = CivilFromDays(day);
    const int months = (at.year - first.year) * 12 + at.month - first.month;
    switch (p.type) {
        case 1: return (day - start) % p.interval == 0;
        case 2:
            return ((day - DayOfWeek(day)) - (start - DayOfWeek(start))) / 7 % p.interval == 0 && (p.on >> DayOfWeek(day) & 1);
        case 3: {
            if (months % p.interval || DayOfWeek(day) != p.on % 7) return false;
            const int week = p.on / 7;
            return week == 4 ? at.day + 7 > MonthLength(at.year, at.month) : (at.day - 1) / 7 == week;
        }
        case 4: return months % p.interval == 0 && at.day == first.day;
        case 5: return at.month == first.month && at.day == first.day && (at.year - first.year) % p.interval == 0;
        default: return false;
    }
}

// A vCalendar 1.0 rule: "W2 MO WE 20040401T080000Z", "MP1 2+ TU #10", "D1 #0". False when Palm has no such repeat.
bool ReadRule(const std::string& rule, int64_t start, Repeat& out) {
    std::vector<std::string> words;
    for (size_t at = 0; at < rule.size();) {
        const auto end = std::min(rule.find(' ', at), rule.size());
        if (end > at) words.push_back(Upper(rule.substr(at, end - at)));
        at = end + 1;
    }
    if (words.empty() || words.size() > 20) return false;
    const auto digit = std::min(words[0].find_first_of("0123456789"), words[0].size());
    const auto frequency = words[0].substr(0, digit);
    out.interval = Number(words[0].substr(digit), 0);
    if (out.interval < 1 || out.interval > maxInterval) return false;
    // The rule ends with a count or a date. A missing count means two.
    int count = 2;
    if (words.size() > 1 && words.back()[0] == '#') {
        count = Number(words.back().substr(1), -1);
        if (count < 0) return false;
        words.pop_back();
    } else if (words.size() > 1 && words.back().size() >= 8 && ParseDay(words.back(), out.until)) {
        count = 0;
        if (out.until < start) return false;
        words.pop_back();
    }
    words.erase(words.begin());
    const auto weekday = [](const std::string& word) {
        for (int d = 0; d < 7; ++d)
            if (word == weekdays[d]) return d;
        return -1;
    };
    const auto first = CivilFromDays(start);
    if (frequency == "D") {
        out.type = 1;
        if (!words.empty()) return false;
    } else if (frequency == "W") {
        out.type = 2;
        for (const auto& word : words) {
            const int d = weekday(word);
            if (d < 0) return false;
            out.on |= 1 << d;
        }
        if (!out.on) out.on = 1 << DayOfWeek(start);
    } else if (frequency == "MP") {
        out.type = 3;
        if (words.empty()) {
            out.on = std::min((first.day - 1) / 7, 4) * 7 + DayOfWeek(start);
        } else {
            if (words.size() != 2 || words[0].size() != 2 || weekday(words[1]) < 0) return false;
            const int week = words[0] == "1-" ? 4 : words[0][1] == '+' ? words[0][0] - '1' : -1;
            if (week < 0 || week > 4 || (week == 4 && words[0] != "1-")) return false;
            out.on = week * 7 + weekday(words[1]);
        }
    } else if (frequency == "MD") {
        out.type = 4;
        if (words.size() > 1) return false;
        if (words.size() == 1) {
            auto day = words[0];
            if (day.back() == '+') day.pop_back();
            if (Number(day, 0) != first.day) return false;
        }
    } else if (frequency == "YM") {
        out.type = 5;
        if (words.size() > 1 || (words.size() == 1 && Number(words[0], 0) != first.month)) return false;
    } else {
        return false;
    }
    if (count > 0) {
        // The device's own rules have a date, so a count only has to work, not be quick.
        if (count > 999) return false;
        int64_t day = start;
        for (const int64_t last = start + 366 * 200; day < last; ++day)
            if (Occurs(out, start, day) && --count == 0) break;
        if (count) return false;
        out.until = day;
    }
    return true;
}

std::string WriteRule(const Repeat& p, int64_t start, int minute) {
    const auto interval = std::to_string(p.interval);
    const auto first = CivilFromDays(start);
    std::string rule;
    switch (p.type) {
        case 1: rule = "D" + interval; break;
        case 2:
            rule = "W" + interval;
            for (int d = 0; d < 7; ++d)
                if (p.on >> d & 1) rule += std::string(" ") + weekdays[d];
            break;
        case 3:
            rule = "MP" + interval + " " + (p.on / 7 == 4 ? std::string("1-") : std::to_string(p.on / 7 + 1) + "+") + " " +
                   weekdays[p.on % 7];
            break;
        case 4: rule = "MD" + interval + " " + std::to_string(first.day) + "+"; break;
        default: rule = "YM" + interval + " " + std::to_string(first.month); break;
    }
    return rule + (p.until < 0 ? " #0" : " " + Moment(p.until, minute));
}

struct When {
    int64_t day{0};
    bool timed{false};
    int start{0}, end{0};
};

// An event Palm can hold: within one day, or all day. An end at midnight is the day's last minute.
bool ReadWhen(const VObject& v, When& out) {
    int64_t endDay;
    int endMinute;
    if (!ParseMoment(v.Text("DTSTART"), out.day, out.start) || out.start >= 1440) return false;
    if (!ParseMoment(v.Text("DTEND"), endDay, endMinute)) endDay = out.day, endMinute = out.start;
    if (endMinute == 0 && endDay == out.day + 1) endDay = out.day, endMinute = 1440;
    const auto type = Upper(v.Text(entryType));
    out.timed = type == "APPOINTMENT" || (type.empty() && v.Text("DTSTART").find('T') != std::string::npos);
    if (!out.timed) {
        // A day event of one day ends at its own midnight either way round.
        return out.start == 0 && endDay <= out.day;
    }
    out.end = std::min(endMinute, 1439);
    return endDay == out.day && out.end >= out.start;
}

bool ReadAlarm(const VObject& v, int64_t day, int minute, int& advance, int& unit) {
    const auto* alarm = v.Find("AALARM");
    if (!alarm) alarm = v.Find("DALARM");
    int64_t alarmDay;
    int alarmMinute;
    if (!alarm || !ParseMoment(Split(alarm->value, ';').front(), alarmDay, alarmMinute)) return false;
    const int64_t ahead = (day - alarmDay) * 1440 + minute - alarmMinute;
    if (ahead < 0) return false;
    if (ahead && ahead % 1440 == 0 && ahead / 1440 <= 99) return advance = int(ahead / 1440), unit = 2, true;
    if (ahead && ahead % 60 == 0 && ahead / 60 <= 99) return advance = int(ahead / 60), unit = 1, true;
    if (ahead <= 99) return advance = int(ahead), unit = 0, true;
    return false;
}

std::vector<int64_t> ReadDays(const std::string& text) {
    std::vector<int64_t> days;
    for (const char separator : {';', ','}) {
        if (text.find(separator) == std::string::npos && separator == ';') continue;
        for (const auto& part : Split(text, separator)) {
            int64_t day;
            if (ParseDay(part, day)) days.push_back(day);
        }
        break;
    }
    std::sort(days.begin(), days.end());
    days.erase(std::unique(days.begin(), days.end()), days.end());
    return days;
}
std::string DayList(const std::vector<int64_t>& days) {
    std::string out;
    for (const auto day : days) out += (out.empty() ? "" : ",") + DayText(day);
    return out;
}

bool Private(const VObject& v) {
    const auto text = Upper(v.Text("CLASS"));
    return text == "PRIVATE" || text == "CONFIDENTIAL";
}

VItem ReadEvent(const VObject& v, PimRecord& r) {
    r.kind = PimKind::calendar;
    When when;
    if (!ReadWhen(v, when)) return VItem::deviceOnly;
    r.secret = Private(v);
    r.fields["date"] = DayText(when.day);
    r.fields["startTime"] = when.timed ? ClockText(when.start) : "";
    r.fields["endTime"] = when.timed ? ClockText(when.end) : "";
    r.fields["summary"] = v.Text("SUMMARY");
    for (const auto& [property, key] : {std::pair{"DESCRIPTION", "note"}, std::pair{"LOCATION", "location"}})
        if (const auto text = v.Text(property); !text.empty()) r.fields[key] = text;
    int advance, unit;
    if (ReadAlarm(v, when.day, when.start, advance, unit)) {
        r.fields["alarmAdvance"] = std::to_string(advance);
        r.fields["alarmUnit"] = std::to_string(unit);
    }
    const auto rule = v.Text("RRULE");
    if (rule.empty()) return VItem::mapped;
    Repeat repeat;
    if (!ReadRule(rule, when.day, repeat)) return VItem::deviceOnly;
    r.fields["repeatType"] = std::to_string(repeat.type);
    r.fields["repeatInterval"] = std::to_string(repeat.interval);
    r.fields["repeatOn"] = std::to_string(repeat.on);
    r.fields["repeatUntil"] = repeat.until < 0 ? "" : DayText(repeat.until);
    r.fields["repeatWeekStart"] = "0";
    if (const auto days = ReadDays(v.Text("EXDATE")); !days.empty()) r.fields["exceptions"] = DayList(days);
    return VItem::mapped;
}

// The to-do list each phone starts with, which is where a task with no category goes.
bool DefaultList(const std::string& name) { return name == "To-do list" || name == "ToDo"; }

VItem ReadTask(const VObject& v, PimRecord& r) {
    r.kind = PimKind::tasks;
    if (v.Find("RRULE")) return VItem::deviceOnly;
    r.secret = Private(v);
    int64_t day;
    r.fields["summary"] = v.Text("SUMMARY");
    if (const auto note = v.Text("DESCRIPTION"); !note.empty()) r.fields["note"] = note;
    r.fields["dueDate"] = ParseDay(v.Text("DUE"), day) ? DayText(day) : "";
    r.fields["priority"] = std::to_string(std::clamp(Number(v.Text("PRIORITY"), 1), 1, 5));
    const bool complete = Upper(v.Text("STATUS")) == "COMPLETED" || !v.Text("COMPLETED").empty();
    r.fields["complete"] = complete ? "1" : "0";
    if (complete && ParseDay(v.Text("COMPLETED"), day)) r.fields["completionDate"] = DayText(day);
    if (const auto list = v.Text(todoList); !DefaultList(list)) r.category = list;
    return VItem::mapped;
}

// Properties of a calendar entry, taken from the device's copy where the record still says the same.
class EntryWriter {
   public:
    EntryWriter(const VObject& before, bool readable, VObject& out) : before(before), readable(readable), out(out) {}
    void Keep(const char* name) {
        used.insert(name);
        for (const auto& p : before.properties)
            if (p.name == name) out.properties.push_back(p);
    }
    void Put(const char* name, bool same, const std::string& value) {
        if (same && readable) return Keep(name);
        used.insert(name);
        if (!value.empty()) out.properties.push_back({name, {}, value, false});
    }
    void Rest() {
        // The device sets these itself, and refuses an attachment.
        used.insert({"UID", "LAST-MODIFIED", "ATTACH", "VERSION"});
        for (const auto& p : before.properties)
            if (!used.count(p.name)) out.properties.push_back(p);
    }

   private:
    const VObject& before;
    const bool readable;
    VObject& out;
    std::set<std::string> used;
};

bool WriteEvent(const PimRecord& r, const VObject& before, bool readable, const PimRecord& old, VObject& out) {
    out.kind = "VEVENT";
    When when;
    if (!ParseDay(Field(r, "date"), when.day)) return false;
    when.timed = ParseClock(Field(r, "startTime"), when.start);
    if (!when.timed) when.start = 0;
    else if (!ParseClock(PimDayEnd(r), when.end) || when.end < when.start) when.end = when.start;
    const auto same = [&](std::initializer_list<const char*> keys) {
        return std::all_of(keys.begin(), keys.end(), [&](const char* key) { return Field(r, key) == Field(old, key); });
    };
    EntryWriter write(before, readable, out);
    write.Put("SUMMARY", false, Escape(Field(r, "summary")));
    // The phone refuses an entry with no summary property.
    if (out.properties.empty()) out.properties.push_back({"SUMMARY", {}, "", false});
    write.Put("DESCRIPTION", same({"note"}), Escape(Field(r, "note")));
    const bool sameTime = same({"date", "startTime", "endTime", "endDate"});
    write.Put("DTSTART", sameTime, Moment(when.day, when.start));
    write.Put("DTEND", sameTime, Moment(when.day, when.timed ? when.end : 1440));
    const int type = NumberField(r, "repeatType", 0);
    write.Put(entryType, sameTime && same({"repeatType"}), when.timed ? "APPOINTMENT" : "EVENT");
    if (type) {
        Repeat repeat;
        repeat.type = type;
        repeat.interval = std::max(1, NumberField(r, "repeatInterval", 1));
        repeat.on = NumberField(r, "repeatOn", 0);
        const auto until = Field(r, "repeatUntil");
        if (type > 5 || repeat.interval > maxInterval || (type == 3 && repeat.on > 34) ||
            (!until.empty() && (!ParseDay(until, repeat.until) || repeat.until < when.day)))
            return false;
        if (type == 2 && !(repeat.on &= 0x7f)) repeat.on = 1 << DayOfWeek(when.day);
        write.Put("RRULE", sameTime && same({"repeatType", "repeatInterval", "repeatOn", "repeatUntil"}),
                  WriteRule(repeat, when.day, when.start));
        std::string days;
        for (const auto day : ReadDays(Field(r, "exceptions"))) days += (days.empty() ? "" : ";") + Moment(day, when.start);
        write.Put("EXDATE", sameTime && same({"exceptions"}), days);
    } else {
        write.Put("RRULE", false, "");
        write.Put("EXDATE", false, "");
    }
    const bool alarm = !Field(r, "alarmAdvance").empty();
    if (sameTime && same({"alarmAdvance", "alarmUnit"})) {
        write.Keep("AALARM");
        write.Keep("DALARM");
    } else {
        std::string text;
        std::vector<std::string> params;
        if (alarm) {
            const int unit = NumberField(r, "alarmUnit", 0);
            const int64_t ahead = int64_t(std::min(NumberField(r, "alarmAdvance", 0), 9999)) * (unit == 2 ? 1440 : unit == 1 ? 60 : 1);
            int64_t minutes = when.day * 1440 + when.start - ahead;
            const int64_t day = (minutes - ((minutes % 1440) + 1440) % 1440) / 1440;
            text = Moment(day, int(minutes - day * 1440));
            // The sound the device chose stays.
            if (const auto* had = before.Find("AALARM")) {
                params = had->params;
                const auto semicolon = had->value.find(';');
                if (semicolon != std::string::npos) text += had->value.substr(semicolon);
            }
        }
        write.Put("AALARM", false, text);
        write.Put("DALARM", false, "");
        if (alarm)
            for (auto& p : out.properties)
                if (p.name == "AALARM") p.params = params;
    }
    write.Put("LOCATION", same({"location"}), Escape(Field(r, "location")));
    write.Put("CLASS", r.secret == old.secret, r.secret ? "PRIVATE" : "PUBLIC");
    write.Rest();
    return true;
}

bool WriteTask(const PimRecord& r, const VObject& before, bool readable, const PimRecord& old, VObject& out) {
    out.kind = "VTODO";
    const auto same = [&](const char* key) { return Field(r, key) == Field(old, key); };
    EntryWriter write(before, readable, out);
    write.Put("SUMMARY", false, Escape(Field(r, "summary")));
    if (out.properties.empty()) out.properties.push_back({"SUMMARY", {}, "", false});
    write.Put("DESCRIPTION", same("note"), Escape(Field(r, "note")));
    int64_t day;
    const bool due = ParseDay(Field(r, "dueDate"), day);
    write.Put("DUE", same("dueDate"), due ? Moment(day, 0) : "");
    write.Put("PRIORITY", same("priority"), std::to_string(std::clamp(NumberField(r, "priority", 1), 1, 5)));
    const bool complete = Field(r, "complete") == "1";
    const bool sameState = same("complete") && same("completionDate");
    if (complete && !ParseDay(Field(r, "completionDate"), day) && !due) day = DaysFromCivil(2000, 1, 1);
    write.Put("COMPLETED", sameState, complete ? Moment(day, 0) : "");
    write.Put("STATUS", sameState, complete ? "COMPLETED" : "NEEDS ACTION");
    write.Put(todoList, r.category == old.category || r.category.empty(), Escape(r.category));
    write.Put(entryType, true, "TODO");
    if (readable && !before.Find(entryType)) out.properties.push_back({entryType, {}, "TODO", false});
    write.Put("CLASS", r.secret == old.secret, r.secret ? "PRIVATE" : "PUBLIC");
    write.Rest();
    return true;
}

constexpr std::array<const char*, 13> eventFields{"date", "startTime", "endTime", "summary", "note", "location",
                                                  "alarmAdvance", "alarmUnit", "repeatType", "repeatInterval", "repeatOn",
                                                  "repeatUntil", "exceptions"};
constexpr std::array<const char*, 6> taskFields{"summary", "note", "dueDate", "priority", "complete", "completionDate"};

}  // namespace

bool VProperty::Has(const char* param) const {
    return std::any_of(params.begin(), params.end(), [&](const std::string& p) {
        const auto upper = Upper(p);
        return upper == param || upper == std::string("TYPE=") + param;
    });
}

std::string VProperty::Label() const {
    std::string out = name;
    for (const auto& p : params) out += ";" + p;
    return out;
}

const VProperty* VObject::Find(const char* name) const {
    for (const auto& p : properties)
        if (p.name == name) return &p;
    return nullptr;
}

std::string VObject::Text(const char* name) const {
    const auto* p = Find(name);
    return p ? Unescape(p->value) : std::string();
}

bool ParseVObject(const std::string& text, VObject& out, std::string& error) {
    out = {};
    if (text.size() > maxObject) return error = "The item is too big.", false;
    std::vector<std::string> lines;
    for (size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find('\n', at), text.size());
        auto line = text.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        at = end + 1;
    }
    int depth = 0, inside = 0;
    bool finished = false;
    for (size_t i = 0; i < lines.size() && !finished; ++i) {
        std::string line = lines[i];
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        VProperty p;
        p.params = Split(line.substr(0, colon), ';');
        p.name = Upper(p.params.front());
        p.params.erase(p.params.begin());
        if (const auto dot = p.name.rfind('.'); dot != std::string::npos) p.name.erase(0, dot + 1);
        p.value = line.substr(colon + 1);
        bool quoted = false, base64 = false;
        std::string charset;
        for (auto it = p.params.begin(); it != p.params.end();) {
            const auto param = Upper(*it);
            const bool encoding = param.compare(0, 9, "ENCODING=") == 0;
            const auto value = encoding ? param.substr(9) : param;
            if (value == "QUOTED-PRINTABLE") quoted = true;
            else if (value == "BASE64" || (encoding && value == "B")) base64 = true;
            else if (param.compare(0, 8, "CHARSET=") == 0) charset = param.substr(8);
            else if (!encoding) { ++it; continue; }
            it = p.params.erase(it);
        }
        if (quoted) {
            while (!p.value.empty() && p.value.back() == '=' && i + 1 < lines.size()) {
                p.value.pop_back();
                p.value += lines[++i];
            }
            p.value = FromQuotedPrintable(p.value);
        } else if (base64) {
            // The data ends at an empty line, or at the next property for a writer that leaves it out.
            while (i + 1 < lines.size() && !lines[i + 1].empty() && lines[i + 1].find(':') == std::string::npos) p.value += lines[++i];
            p.value.erase(std::remove_if(p.value.begin(), p.value.end(), [](char c) { return c == ' ' || c == '\t'; }),
                          p.value.end());
            p.binary = true;
        } else {
            // A folded line goes on after a line break and keeps the space that starts it.
            while (i + 1 < lines.size() && !lines[i + 1].empty() && (lines[i + 1][0] == ' ' || lines[i + 1][0] == '\t'))
                p.value += lines[++i];
        }
        if (charset == "ISO-8859-1" || !ValidUtf8(p.value)) p.value = Latin1ToUtf8(p.value);
        p.value.erase(std::remove(p.value.begin(), p.value.end(), '\0'), p.value.end());
        if (p.name == "BEGIN") {
            const auto kind = Upper(p.value);
            if (++depth > 8) return error = "The item is nested too deep.", false;
            if (!inside && (kind == "VCARD" || kind == "VEVENT" || kind == "VTODO")) {
                out.kind = kind;
                inside = depth;
            }
        } else if (p.name == "END") {
            if (inside && depth == inside) finished = true;
            if (--depth < 0) return error = "The item's end doesn't match its start.", false;
        } else if (inside && depth == inside && !p.name.empty()) {
            if (out.properties.size() >= maxProperties) return error = "The item has too many fields.", false;
            for (auto& param : p.params)
                if (!ValidUtf8(param)) param = Latin1ToUtf8(param);
            if (ValidUtf8(p.name)) out.properties.push_back(std::move(p));
        }
    }
    if (!finished) return error = "The item is cut off.", false;
    return true;
}

std::string WriteVObject(const VObject& object) {
    const bool card = object.kind == "VCARD";
    std::string out = card ? "BEGIN:VCARD\r\nVERSION:2.1\r\n" : "BEGIN:VCALENDAR\r\nVERSION:1.0\r\nBEGIN:" + object.kind + "\r\n";
    for (const auto& p : object.properties) {
        if (p.name == "VERSION") continue;
        out += p.Label();
        if (p.binary) {
            out += ";ENCODING=BASE64:";
            for (size_t at = 0; at < p.value.size(); at += 72) out += "\r\n " + p.value.substr(at, 72);
            out += "\r\n\r\n";
            continue;
        }
        const bool plain = p.value.size() <= 200 && std::all_of(p.value.begin(), p.value.end(), [](char c) {
            return uint8_t(c) >= 0x20 && uint8_t(c) < 0x7f;
        }) && (p.value.empty() || (p.value.back() != ' ' && p.value.back() != '='));
        if (plain) {
            out += ":" + p.value + "\r\n";
            continue;
        }
        out += ";ENCODING=QUOTED-PRINTABLE;CHARSET=UTF-8:=\r\n";
        size_t column = 0;
        for (size_t i = 0; i < p.value.size(); ++i) {
            const auto c = uint8_t(p.value[i]);
            const bool safe = c > 0x20 && c < 0x7f && c != '=';
            std::string piece(1, char(c));
            if (c == '\n' && (i == 0 || p.value[i - 1] != '\r')) {
                piece = "=0D=0A";
            } else if (!safe) {
                char text[8];
                std::snprintf(text, sizeof(text), "=%02X", c);
                piece = text;
            }
            if (column + piece.size() > 72) {
                out += "=\r\n";
                column = 0;
            }
            out += piece;
            column += piece.size();
        }
        out += "\r\n";
    }
    return out + (card ? "END:VCARD\r\n" : "END:" + object.kind + "\r\nEND:VCALENDAR\r\n");
}

VItem ReadVItem(const std::string& text, PimRecord& record) {
    record = {};
    VObject v;
    std::string error;
    if (!ParseVObject(text, v, error)) return VItem::unreadable;
    if (v.kind == "VEVENT") return ReadEvent(v, record);
    if (v.kind == "VTODO") return ReadTask(v, record);
    ReadContact(v, record);
    return VItem::mapped;
}

std::string VItemKey(const PimRecord& r) {
    std::string key = PimKindName(r.kind);
    const auto add = [&](const std::string& name, const std::string& value) {
        if (const auto text = Normal(value); !text.empty()) key += '\x01' + name + '\x02' + text;
    };
    if (r.kind == PimKind::contacts) {
        for (const auto& field : ContactFields()) add(field, Field(r, field));
        std::vector<std::string> phones;
        for (unsigned slot = 1; slot <= phoneSlots; ++slot)
            if (const auto value = Normal(Field(r, SlotKey(slot))); !value.empty())
                phones.push_back(std::to_string(SlotLabel(r, slot)) + value);
        std::sort(phones.begin(), phones.end());
        for (const auto& phone : phones) add("phone", phone);
        return key;
    }
    if (r.secret) add("secret", "1");
    if (r.kind == PimKind::calendar) {
        for (const char* field : eventFields) add(field, Field(r, field));
    } else {
        for (const char* field : taskFields) add(field, Field(r, field));
        add("category", r.category);
    }
    return key;
}

std::string VItemDeviceKey(const PimRecord& r) {
    VItemWrite item;
    PimRecord back;
    return WriteVItem(r, "", item) && ReadVItem(item.view, back) == VItem::mapped ? VItemKey(back) : VItemKey(r);
}

void ApplyVItem(const PimRecord& from, PimRecord& to, const PimRecord* before) {
    const auto was = to;
    to.kind = from.kind;
    const auto take = [&](const std::string& key) {
        if (before && Normal(Field(*before, key)) == Normal(Field(from, key))) return;
        const auto it = from.fields.find(key);
        if (it == from.fields.end()) to.fields.erase(key);
        else to.fields[key] = it->second;
    };
    if (from.kind == PimKind::contacts) {
        for (const auto& field : ContactFields()) take(field);
        ApplyPhones(from, to, before);
        return;
    }
    if (!before || before->secret != from.secret) to.secret = from.secret;
    if (from.kind == PimKind::calendar) {
        for (const char* field : eventFields) take(field);
        // The phone has the end on the same day.
        if (Field(to, "endTime") == "23:59" && Field(was, "endTime") != "23:59") KeepPimEnd(was, to);
        else KeepEditedPim(was, to);
        if (Field(from, "repeatType").empty()) to.fields.erase("repeatWeekStart");
        else to.fields.insert({"repeatWeekStart", "0"});
    } else {
        for (const char* field : taskFields) take(field);
        if (!before || before->category != from.category) to.category = from.category;
    }
}

bool SameVItem(const std::string& before, const std::string& after) {
    VObject a, b;
    std::string error;
    if (!ParseVObject(before, a, error) || !ParseVObject(after, b, error) || a.kind != b.kind) return false;
    if (a.kind == "VCARD") {
        // Symbian gives every contact a UID of its own. A copy Frond wrote has none until the phone sends it back.
        const auto first = a.Text("UID"), second = b.Text("UID");
        if (!first.empty() && !second.empty()) return first == second;
        PimRecord x, y;
        ReadContact(a, x);
        ReadContact(b, y);
        const auto name = [](const PimRecord& r) {
            return Normal(Field(r, "lastName")) + '\n' + Normal(Field(r, "firstName")) + '\n' + Normal(Field(r, "company"));
        };
        return name(x) == name(y);
    }
    return Normal(a.Text("SUMMARY")) == Normal(b.Text("SUMMARY")) ||
           (!a.Text("DTSTART").empty() && a.Text("DTSTART") == b.Text("DTSTART"));
}

bool WriteVItem(const PimRecord& record, const std::string& before, VItemWrite& out) {
    out = {};
    VObject had, send, view;
    std::string error;
    if (!before.empty() && !ParseVObject(before, had, error)) had = {};
    if (record.kind == PimKind::contacts) {
        if (!had.kind.empty() && had.kind != "VCARD") return false;
        if (!WriteContact(record, had, send, view)) return false;
        out.send = WriteVObject(send);
        out.view = WriteVObject(view);
        return true;
    }
    PimRecord old;
    const bool readable = !had.kind.empty() && ReadVItem(before, old) == VItem::mapped && old.kind == record.kind;
    // An entry with more to it than the profile knows isn't overwritten.
    if (!had.kind.empty() && !readable) return false;
    if (!readable) old = {};
    if (record.kind == PimKind::calendar ? !WriteEvent(record, had, readable, old, send)
                                         : record.kind != PimKind::tasks || !WriteTask(record, had, readable, old, send))
        return false;
    out.send = out.view = WriteVObject(send);
    return true;
}

}  // namespace frondSync
