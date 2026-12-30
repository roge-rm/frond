#include "AirSync.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <optional>
#include <set>
#include <tuple>
#include <stdexcept>

#include "Sha256.h"
#include "Wbxml.h"

namespace frondSync {
namespace {

// MS-ASWBXML code pages and the tokens used here.
constexpr uint8_t pageAirSync = 0, pageContacts = 1, pageCalendar = 4, pageEstimate = 6, pageFolders = 7,
                  pageTasks = 9, pageContacts2 = 12;
namespace as {
constexpr uint8_t Sync = 0x05, Responses = 0x06, Add = 0x07, Change = 0x08, Delete = 0x09, Fetch = 0x0a,
                  SyncKey = 0x0b, ClientId = 0x0c, ServerId = 0x0d, Status = 0x0e, Collection = 0x0f, Class = 0x10,
                  CollectionId = 0x12, GetChanges = 0x13, MoreAvailable = 0x14, WindowSize = 0x15, Commands = 0x16,
                  Options = 0x17, Truncation = 0x19, Collections = 0x1c, ApplicationData = 0x1d, Supported = 0x20;
}
namespace fh {
constexpr uint8_t DisplayName = 0x07, ServerId = 0x08, ParentId = 0x09, Type = 0x0a, Status = 0x0c, Changes = 0x0e,
                  Add = 0x0f, SyncKey = 0x12, FolderSync = 0x16, Count = 0x17;
}
namespace ge {
constexpr uint8_t GetItemEstimate = 0x05, Collections = 0x07, Collection = 0x08, Class = 0x09, CollectionId = 0x0a,
                  Estimate = 0x0c, Response = 0x0d, Status = 0x0e;
}
namespace ct {
constexpr uint8_t Birthday = 0x08, Body = 0x09, BodySize = 0x0a, BodyTruncated = 0x0b, Business2Phone = 0x0c, BusinessCity = 0x0d,
                  BusinessCountry = 0x0e, BusinessPostalCode = 0x0f, BusinessState = 0x10, BusinessStreet = 0x11,
                  BusinessFax = 0x12, BusinessPhone = 0x13, CarPhone = 0x14, Categories = 0x15, Category = 0x16,
                  CompanyName = 0x19, Email1 = 0x1b, Email2 = 0x1c, Email3 = 0x1d, FileAs = 0x1e, FirstName = 0x1f,
                  Home2Phone = 0x20, HomeCity = 0x21, HomeCountry = 0x22, HomePostalCode = 0x23, HomeState = 0x24,
                  HomeStreet = 0x25, HomeFax = 0x26, HomePhone = 0x27, JobTitle = 0x28, LastName = 0x29,
                  MobilePhone = 0x2b, OtherCity = 0x2d, OtherCountry = 0x2e, OtherPostalCode = 0x2f, OtherState = 0x30,
                  OtherStreet = 0x31, Pager = 0x32, RadioPhone = 0x33, WebPage = 0x37;
constexpr uint8_t Anniversary = 0x05, AssistantName = 0x06, AssistantPhone = 0x07, Children = 0x17, Child = 0x18,
                  Department = 0x1a, MiddleName = 0x2a, OfficeLocation = 0x2c, Spouse = 0x34, Suffix = 0x35,
                  Title = 0x36, YomiCompanyName = 0x38, YomiFirstName = 0x39, YomiLastName = 0x3a, Rtf = 0x3b, Picture = 0x3c;
// Contacts2
constexpr uint8_t CustomerId = 0x05, GovernmentId = 0x06, IMAddress = 0x07, IMAddress2 = 0x08, IMAddress3 = 0x09,
                  ManagerName = 0x0a, CompanyMainPhone = 0x0b, AccountName = 0x0c, NickName = 0x0d, MMS = 0x0e;
}
namespace cal {
constexpr uint8_t TimeZone = 0x05, AllDayEvent = 0x06, Body = 0x0b, BodyTruncated = 0x0c, BusyStatus = 0x0d,
                  Categories = 0x0e, Category = 0x0f, Rtf = 0x10, DtStamp = 0x11, EndTime = 0x12, Exception = 0x13, Exceptions = 0x14,
                  Deleted = 0x15, ExceptionStartTime = 0x16, Location = 0x17, MeetingStatus = 0x18, Recurrence = 0x1b,
                  Type = 0x1c, Until = 0x1d, Occurrences = 0x1e, Interval = 0x1f, DayOfWeek = 0x20, DayOfMonth = 0x21,
                  WeekOfMonth = 0x22, MonthOfYear = 0x23, Reminder = 0x24, Sensitivity = 0x25, Subject = 0x26,
                  StartTime = 0x27, UID = 0x28;
}
namespace tk {
constexpr uint8_t Body = 0x05, BodySize = 0x06, BodyTruncated = 0x07, Categories = 0x08, Category = 0x09, Complete = 0x0a,
                  DateCompleted = 0x0b, DueDate = 0x0c, UtcDueDate = 0x0d, Importance = 0x0e, Sensitivity = 0x1d,
                  Subject = 0x20, Rtf = 0x21;
}

struct FolderInfo {
    PimKind kind;
    const char* id;
    const char* className;
    const char* name;
    const char* type;  // MS-ASCMD default folder types
};
constexpr std::array<FolderInfo, 3> folderInfo{{
    {PimKind::contacts, "1", "Contacts", "Contacts", "9"},
    {PimKind::calendar, "2", "Calendar", "Calendar", "8"},
    {PimKind::tasks, "3", "Tasks", "Tasks", "7"},
}};

const FolderInfo* FindFolder(const std::string& id, const std::string& className) {
    for (const auto& folder : folderInfo)
        if (id.empty() ? className == folder.className : id == folder.id && (className.empty() || className == folder.className))
            return &folder;
    return nullptr;
}
// The folder if this server offers it.
const FolderInfo* OfferedFolder(const std::string& id, const std::string& className, const std::vector<PimKind>& kinds) {
    const auto* folder = FindFolder(id, className);
    return folder && std::find(kinds.begin(), kinds.end(), folder->kind) != kinds.end() ? folder : nullptr;
}

std::string Field(const PimRecord& r, const std::string& key) {
    auto it = r.fields.find(key);
    return it == r.fields.end() ? std::string() : it->second;
}

int Number(const std::string& text, int fallback = 0) {
    if (text.empty()) return fallback;
    char* end = nullptr;
    errno = 0;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (!end || *end || errno || value < INT32_MIN || value > INT32_MAX) return fallback;
    return int(value);
}

// A SyncKey or a Content-Length: digits only, short enough for int64.
bool Digits(const std::string& text) {
    return !text.empty() && text.size() <= 15 && text.find_first_not_of("0123456789") == std::string::npos;
}

// Record ids kept in a device value, comma separated.
std::set<int64_t> ParseIds(const std::string& text) {
    std::set<int64_t> ids;
    size_t from = 0;
    while (from < text.size()) {
        const auto comma = std::min(text.find(',', from), text.size());
        const auto item = text.substr(from, comma - from);
        if (Digits(item)) ids.insert(std::stoll(item));
        from = comma + 1;
    }
    return ids;
}
std::string FormatIds(const std::set<int64_t>& ids) {
    std::string text;
    for (const auto id : ids) text += (text.empty() ? "" : ",") + std::to_string(id);
    return text;
}

// Times. Profile dates and clock times are local to the host, as Palm Desktop keeps them;
// AirSync times are UTC.
struct Civil {
    int year{0}, month{0}, day{0}, hour{0}, minute{0}, second{0};
};

bool ParseDate(const std::string& text, Civil& c) {
    return text.size() == 10 && std::sscanf(text.c_str(), "%4d-%2d-%2d", &c.year, &c.month, &c.day) == 3;
}
bool ParseClock(const std::string& text, Civil& c) {
    return text.size() == 5 && std::sscanf(text.c_str(), "%2d:%2d", &c.hour, &c.minute) == 2;
}
std::string FormatDate(const Civil& c) {
    char text[16];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d", c.year, c.month, c.day);
    return text;
}
std::string FormatClock(const Civil& c) {
    char text[8];
    std::snprintf(text, sizeof(text), "%02d:%02d", c.hour, c.minute);
    return text;
}

int64_t DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = (153 * unsigned(m + (m > 2 ? -3 : 9)) + 2) / 5 + unsigned(d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + int64_t(doe) - 719468;
}
Civil CivilFromSeconds(int64_t seconds) {
    int64_t days = seconds / 86400, rest = seconds % 86400;
    if (rest < 0) rest += 86400, --days;
    days += 719468;
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const unsigned doe = unsigned(days - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    Civil c;
    c.day = int(doy - (153 * mp + 2) / 5 + 1);
    c.month = int(mp < 10 ? mp + 3 : mp - 9);
    c.year = int(int64_t(yoe) + era * 400 + (c.month <= 2));
    c.hour = int(rest / 3600);
    c.minute = int(rest / 60 % 60);
    c.second = int(rest % 60);
    return c;
}
int64_t UtcSeconds(const Civil& c) {
    return DaysFromCivil(c.year, c.month, c.day) * 86400 + c.hour * 3600 + c.minute * 60 + c.second;
}

int64_t HostToUtc(const Civil& c) {
    std::tm tm{};
    tm.tm_year = c.year - 1900;
    tm.tm_mon = c.month - 1;
    tm.tm_mday = c.day;
    tm.tm_hour = c.hour;
    tm.tm_min = c.minute;
    tm.tm_sec = c.second;
    tm.tm_isdst = -1;
    return int64_t(std::mktime(&tm));
}
Civil HostFromUtc(int64_t seconds) {
    const std::time_t t = std::time_t(seconds);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec};
}

std::string Compact(int64_t utc) {
    const auto c = CivilFromSeconds(utc);
    char text[24];
    std::snprintf(text, sizeof(text), "%04d%02d%02dT%02d%02d%02dZ", c.year, c.month, c.day, c.hour, c.minute, c.second);
    return text;
}
std::string Extended(const Civil& c) {
    char text[32];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.000Z", c.year, c.month, c.day, c.hour, c.minute,
                  c.second);
    return text;
}
// Both the compact and the extended ISO 8601 forms, as UTC.
bool ParseUtc(const std::string& text, int64_t& utc) {
    Civil c;
    if (std::sscanf(text.c_str(), "%4d%2d%2dT%2d%2d%2d", &c.year, &c.month, &c.day, &c.hour, &c.minute, &c.second) != 6 &&
        std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &c.year, &c.month, &c.day, &c.hour, &c.minute, &c.second) != 6)
        return false;
    if (c.month < 1 || c.month > 12 || c.day < 1 || c.day > 31) return false;
    utc = UtcSeconds(c);
    return true;
}

std::string Base64(const Bytes& data) { return AirSyncBase64(data); }
bool Unbase64(const std::string& text, Bytes& out) { return AirSyncUnbase64(text, out); }

// The device's wall clock. Profile times are wall-clock times, as on a Palm, so they convert
// with the device's TIME_ZONE_INFORMATION (172 bytes, as AirSync's TimeZone carries it), or
// with the host's zone until the device has given one.
class Zone {
   public:
    Zone() = default;
    explicit Zone(const std::string& base64) {
        Bytes b;
        if (!Unbase64(base64, b) || b.size() != 172) return;
        const auto i32 = [&](size_t at) { return int32_t(b[at] | b[at + 1] << 8 | b[at + 2] << 16 | uint32_t(b[at + 3]) << 24); };
        const auto rule = [&](size_t at) {
            const auto u16 = [&](size_t o) { return int(b[at + o] | b[at + o + 1] << 8); };
            return Rule{u16(0), u16(2), u16(4), u16(6), u16(8), u16(10)};
        };
        bias = i32(0);
        standardDate = rule(68);
        standardBias = i32(84);
        daylightDate = rule(152);
        daylightBias = i32(168);
        if (std::abs(bias) > 24 * 60 || standardDate.month > 12 || daylightDate.month > 12) return;
        blob = base64;
    }
    bool Valid() const { return !blob.empty(); }
    bool SameRules(const Zone& other) const {
        const auto same = [](const Rule& a, const Rule& b) {
            return a.year == b.year && a.month == b.month && a.dayOfWeek == b.dayOfWeek && a.day == b.day &&
                   a.hour == b.hour && a.minute == b.minute;
        };
        return Valid() && other.Valid() && bias == other.bias && standardBias == other.standardBias &&
               daylightBias == other.daylightBias && same(standardDate, other.standardDate) &&
               same(daylightDate, other.daylightDate);
    }
    // The TimeZone to send: the device's, or UTC with host-converted instants.
    std::string Blob() const { return Valid() ? blob : Base64(Bytes(172, 0)); }

    int64_t ToUtc(const Civil& c) const {
        if (!Valid()) return HostToUtc(c);
        const int64_t wall = UtcSeconds(c);
        return wall + int64_t(bias + (Daylight(wall, c.year) ? daylightBias : standardBias)) * 60;
    }
    Civil ToLocal(int64_t utc) const {
        if (!Valid()) return HostFromUtc(utc);
        const int64_t daylight = utc - int64_t(bias + daylightBias) * 60;
        if (standardDate.month && Daylight(daylight, CivilFromSeconds(daylight).year)) return CivilFromSeconds(daylight);
        return CivilFromSeconds(utc - int64_t(bias + standardBias) * 60);
    }

   private:
    struct Rule {
        int year, month, dayOfWeek, day, hour, minute;
    };
    // The rule's wall-clock time in a year: day is the week (5 is the last) unless year is set.
    static int64_t Transition(const Rule& r, int year) {
        if (r.year) return UtcSeconds({r.year, r.month, r.day, r.hour, r.minute, 0});
        const int64_t first = DaysFromCivil(year, r.month, 1);
        const int firstDay = int(((first + 4) % 7 + 7) % 7);  // 1970-01-01 was a Thursday
        const int length = int(DaysFromCivil(r.month == 12 ? year + 1 : year, r.month == 12 ? 1 : r.month + 1, 1) - first);
        int day = 1 + (r.dayOfWeek - firstDay + 7) % 7 + (r.day - 1) * 7;
        while (day > length) day -= 7;
        return (first + day - 1) * 86400 + r.hour * 3600 + r.minute * 60;
    }
    bool Daylight(int64_t wall, int year) const {
        if (!standardDate.month || !daylightDate.month) return false;
        const int64_t start = Transition(daylightDate, year), end = Transition(standardDate, year);
        return start < end ? wall >= start && wall < end : wall >= start || wall < end;
    }

    std::string blob;
    int bias{0}, standardBias{0}, daylightBias{0};
    Rule standardDate{}, daylightDate{};
};

void AddText(WbxmlNode& node, uint8_t page, uint8_t tag, const std::string& value) {
    if (!value.empty()) node.Add(page, tag, value);
}

void AddCategory(WbxmlNode& node, uint8_t page, uint8_t list, uint8_t item, const std::string& category) {
    if (!category.empty()) node.Add(page, list).Add(page, item, category);
}
std::string ReadCategory(const WbxmlNode& data, uint8_t page, uint8_t list, uint8_t item) {
    const auto* categories = data.Find(page, list);
    return categories ? categories->Text(page, item) : std::string();
}

std::string Strip(std::string text) {
    // Pocket Outlook sends e-mail as "Name" <address>.
    const auto open = text.rfind('<');
    if (open != std::string::npos && !text.empty() && text.back() == '>') text = text.substr(open + 1, text.size() - open - 2);
    return text;
}

// Contacts.
struct TextMap {
    const char* field;
    uint8_t page, tag;
};
// The fields after birthday have no place in the Palm formats; the profile keeps them for
// Windows Mobile.
constexpr std::array<TextMap, 42> contactText{{
    {"firstName", pageContacts, ct::FirstName}, {"lastName", pageContacts, ct::LastName},
    {"company", pageContacts, ct::CompanyName}, {"title", pageContacts, ct::JobTitle},
    {"webpage", pageContacts, ct::WebPage},
    {"chat1", pageContacts2, ct::IMAddress}, {"chat2", pageContacts2, ct::IMAddress2},
    {"street", pageContacts, ct::BusinessStreet}, {"city", pageContacts, ct::BusinessCity},
    {"state", pageContacts, ct::BusinessState}, {"postalCode", pageContacts, ct::BusinessPostalCode},
    {"country", pageContacts, ct::BusinessCountry}, {"street2", pageContacts, ct::HomeStreet},
    {"city2", pageContacts, ct::HomeCity}, {"state2", pageContacts, ct::HomeState},
    {"postalCode2", pageContacts, ct::HomePostalCode}, {"country2", pageContacts, ct::HomeCountry},
    {"street3", pageContacts, ct::OtherStreet}, {"city3", pageContacts, ct::OtherCity},
    {"state3", pageContacts, ct::OtherState}, {"postalCode3", pageContacts, ct::OtherPostalCode},
    {"country3", pageContacts, ct::OtherCountry}, {"birthday", pageContacts, ct::Birthday},
    {"anniversary", pageContacts, ct::Anniversary}, {"department", pageContacts, ct::Department},
    {"officeLocation", pageContacts, ct::OfficeLocation}, {"middleName", pageContacts, ct::MiddleName},
    {"suffix", pageContacts, ct::Suffix}, {"nameTitle", pageContacts, ct::Title},
    {"spouse", pageContacts, ct::Spouse}, {"assistantName", pageContacts, ct::AssistantName},
    {"assistantPhone", pageContacts, ct::AssistantPhone}, {"yomiFirstName", pageContacts, ct::YomiFirstName},
    {"yomiLastName", pageContacts, ct::YomiLastName}, {"yomiCompany", pageContacts, ct::YomiCompanyName},
    {"chat3", pageContacts2, ct::IMAddress3}, {"managerName", pageContacts2, ct::ManagerName},
    {"nickname", pageContacts2, ct::NickName}, {"customerId", pageContacts2, ct::CustomerId},
    {"governmentId", pageContacts2, ct::GovernmentId}, {"accountName", pageContacts2, ct::AccountName},
    {"mms", pageContacts2, ct::MMS},
}};
bool IsDate(const TextMap& map) { return map.page == pageContacts && (map.tag == ct::Birthday || map.tag == ct::Anniversary); }
// Children is a list of Child; the profile keeps them in one field, comma separated.
constexpr const char* childSeparator = ", ";

using Tag = uint16_t;  // page << 8 | token

constexpr Tag T(uint8_t page, uint8_t tag) { return Tag(page << 8 | tag); }

using SupportedFields = std::optional<std::set<Tag>>;

bool Updates(const WbxmlNode& data, uint8_t page, uint8_t tag, const SupportedFields& supported) {
    return !supported || supported->count(T(page, tag)) || data.Find(page, tag);
}

// AirSync phone fields for each Palm phone label: work, home, fax, other, e-mail, main, pager, mobile.
const std::vector<Tag>& PhoneTags(int label) {
    static const std::array<std::vector<Tag>, 8> tags{{
        {T(pageContacts, ct::BusinessPhone), T(pageContacts, ct::Business2Phone)},
        {T(pageContacts, ct::HomePhone), T(pageContacts, ct::Home2Phone)},
        {T(pageContacts, ct::BusinessFax), T(pageContacts, ct::HomeFax)},
        {T(pageContacts, ct::RadioPhone), T(pageContacts, ct::CarPhone)},
        {T(pageContacts, ct::Email1), T(pageContacts, ct::Email2), T(pageContacts, ct::Email3)},
        {T(pageContacts2, ct::CompanyMainPhone)},
        {T(pageContacts, ct::Pager)},
        {T(pageContacts, ct::MobilePhone)},
    }};
    static const std::vector<Tag> none;
    return label >= 0 && label < 8 ? tags[size_t(label)] : none;
}
constexpr unsigned phoneSlots = contactPhoneSlots;

std::string PhoneTagField(unsigned slot) { return "airsyncPhoneTag" + std::to_string(slot); }

int SlotPhoneLabel(const PimRecord& r, unsigned slot) {
    const int fallback = slot <= 5 ? int(slot - 1) : 3;
    return Number(Field(r, "phoneLabel" + std::to_string(slot)), fallback);
}

// Reserve saved wire fields first. Palm edits keep the slot, but can change its label.
std::map<unsigned, Tag> PhonePlaces(const PimRecord& r) {
    std::map<unsigned, Tag> places;
    std::set<Tag> used;
    for (unsigned slot = 1; slot <= phoneSlots; ++slot) {
        if (Field(r, "phone" + std::to_string(slot)).empty()) continue;
        const auto& tags = PhoneTags(SlotPhoneLabel(r, slot));
        const int tag = Number(Field(r, PhoneTagField(slot)), -1);
        if (std::find(tags.begin(), tags.end(), tag) != tags.end() && used.insert(Tag(tag)).second)
            places[slot] = Tag(tag);
    }
    for (unsigned slot = 1; slot <= phoneSlots; ++slot) {
        if (places.count(slot) || Field(r, "phone" + std::to_string(slot)).empty()) continue;
        for (const auto tag : PhoneTags(SlotPhoneLabel(r, slot))) {
            if (used.insert(tag).second) {
                places[slot] = tag;
                break;
            }
        }
    }
    return places;
}

// Recover legacy assignments when the saved wire value identifies one current slot.
bool RecoverPhoneTags(PimRecord& record, const WbxmlNode& view) {
    std::map<Tag, std::vector<unsigned>> matches;
    std::map<unsigned, unsigned> candidates;
    std::set<Tag> reserved;
    for (const auto& [slot, tag] : PhonePlaces(record))
        if (Number(Field(record, PhoneTagField(slot)), -1) == tag) reserved.insert(tag);

    for (unsigned slot = 1; slot <= phoneSlots; ++slot) {
        const auto& tags = PhoneTags(SlotPhoneLabel(record, slot));
        const auto saved = Number(Field(record, PhoneTagField(slot)), -1);
        const auto value = Field(record, "phone" + std::to_string(slot));
        if (value.empty() || std::find(tags.begin(), tags.end(), saved) != tags.end()) continue;
        for (const auto tag : tags) {
            if (reserved.count(tag) || view.Text(uint8_t(tag >> 8), uint8_t(tag)) != value) continue;
            matches[tag].push_back(slot);
            ++candidates[slot];
        }
    }
    bool changed = false;
    for (const auto& [tag, slots] : matches) {
        if (slots.size() != 1 || candidates.at(slots.front()) != 1) continue;
        record.fields[PhoneTagField(slots.front())] = std::to_string(tag);
        changed = true;
    }
    return changed;
}

// Birthdays and anniversaries go as the device's local midnight in UTC, as the device sends them.
WbxmlNode ContactData(const PimRecord& r, const Zone& zone) {
    WbxmlNode data(pageAirSync, as::ApplicationData);
    for (const auto& map : contactText) {
        auto value = Field(r, map.field);
        if (IsDate(map)) {
            Civil c;
            value = ParseDate(value, c) ? Extended(CivilFromSeconds(zone.ToUtc(c))) : std::string();
        }
        AddText(data, map.page, map.tag, value);
    }
    const auto last = Field(r, "lastName"), first = Field(r, "firstName");
    auto fileAs = !last.empty() && !first.empty() ? last + ", " + first : !last.empty() ? last : !first.empty() ? first
                                                                                                                : Field(r, "company");
    AddText(data, pageContacts, ct::FileAs, fileAs);
    for (const auto& [slot, tag] : PhonePlaces(r))
        data.Add(uint8_t(tag >> 8), uint8_t(tag), Field(r, "phone" + std::to_string(slot)));
    const auto children = Field(r, "children");
    if (!children.empty()) {
        auto& list = data.Add(pageContacts, ct::Children);
        size_t from = 0;
        for (;;) {
            const auto at = children.find(childSeparator, from);
            AddText(list, pageContacts, ct::Child, children.substr(from, at == std::string::npos ? at : at - from));
            if (at == std::string::npos) break;
            from = at + std::strlen(childSeparator);
        }
    }
    AddCategory(data, pageContacts, ct::Categories, ct::Category, r.category);
    return data;
}

void ApplyContact(const WbxmlNode& data, PimRecord& r, const Zone& zone, const SupportedFields& supported) {
    for (const auto& map : contactText) {
        if (!Updates(data, map.page, map.tag, supported)) continue;
        auto value = data.Text(map.page, map.tag);
        if (IsDate(map) && !value.empty()) {
            int64_t utc;
            // Local midnight in UTC; the nearest local midnight gives the day.
            value = ParseUtc(value, utc) ? FormatDate(zone.ToLocal(utc + 12 * 3600)) : std::string();
        }
        if (value.empty()) r.fields.erase(map.field);
        else r.fields[map.field] = value;
    }
    // Phones the record had keep their slot and label; new ones take a free slot.
    std::map<Tag, std::string> phones;
    for (int label = 0; label < 8; ++label)
        for (const auto tag : PhoneTags(label)) {
            auto value = data.Text(uint8_t(tag >> 8), uint8_t(tag));
            if (label == 4) value = Strip(value);
            if (!value.empty()) phones[tag] = value;
        }
    for (const auto& [slot, tag] : PhonePlaces(r)) {
        const auto n = std::to_string(slot);
        const int label = SlotPhoneLabel(r, slot);
        // Palm's encoder needs an explicit label to keep the slot's default type.
        r.fields["phoneLabel" + n] = std::to_string(label);
        if (PhoneTags(label).size() > 1) r.fields[PhoneTagField(slot)] = std::to_string(tag);
        if (!Updates(data, uint8_t(tag >> 8), uint8_t(tag), supported)) continue;
        auto it = phones.find(tag);
        if (it == phones.end()) {
            r.fields["phone" + n] = "";
        } else {
            r.fields["phone" + n] = it->second;
            phones.erase(it);
        }
    }
    for (int label = 0; label < 8 && !phones.empty(); ++label) {
        for (const auto tag : PhoneTags(label)) {
            auto it = phones.find(tag);
            if (it == phones.end()) continue;
            for (unsigned slot = 1; slot <= phoneSlots; ++slot) {
                const auto n = std::to_string(slot);
                if (!Field(r, "phone" + n).empty()) continue;
                r.fields["phone" + n] = it->second;
                r.fields["phoneLabel" + n] = std::to_string(label);
                if (PhoneTags(label).size() > 1) r.fields[PhoneTagField(slot)] = std::to_string(tag);
                else r.fields.erase(PhoneTagField(slot));
                break;
            }
            phones.erase(it);
        }
    }
    if (Updates(data, pageContacts, ct::Children, supported)) {
        std::string children;
        if (const auto* list = data.Find(pageContacts, ct::Children))
            for (const auto& child : list->children)
                if (child.page == pageContacts && child.tag == ct::Child && !child.text.empty())
                    children += (children.empty() ? "" : childSeparator) + child.text;
        if (children.empty()) r.fields.erase("children");
        else r.fields["children"] = children;
    }
    if (Updates(data, pageContacts, ct::Categories, supported))
        r.category = ReadCategory(data, pageContacts, ct::Categories, ct::Category);
}

// Calendar.
// Palm repeats: 1 daily, 2 weekly (repeatOn a day mask, bit 0 Sunday), 3 monthly on the nth
// weekday (repeatOn week * 7 + day, week 4 the last), 4 monthly on a date, 5 yearly on a date.
// AirSync's yearly nth weekday (Type 6) is a Palm monthly nth weekday every 12 months.
int DayOfWeekOf(int64_t days) { return int(((days + 4) % 7 + 7) % 7); }  // 1970-01-01 was a Thursday
int MonthLength(int year, int month) {
    return int(DaysFromCivil(month == 12 ? year + 1 : year, month == 12 ? 1 : month + 1, 1) - DaysFromCivil(year, month, 1));
}

// Outlook's largest occurrence count.
constexpr int maxOccurrences = 999;

// The day of the nth occurrence (1 is the start) of a Palm repeat, or -1 if it can't be found.
int64_t NthOccurrence(int type, int interval, int on, const Civil& start, int n) {
    const int64_t first = DaysFromCivil(start.year, start.month, start.day);
    interval = std::min(std::max(1, interval), 1200);
    if (n < 1 || n > maxOccurrences) return -1;
    if (type == 1) return first + int64_t(n - 1) * interval;
    int count = 0;
    if (type == 2) {
        if (!(on & 0x7f)) return -1;
        // Every interval-th week from the start's week; at least one day a week matches.
        const int64_t weekStart = first - DayOfWeekOf(first);
        for (int64_t week = 0; week <= n; ++week)
            for (int dow = 0; dow < 7; ++dow) {
                const int64_t day = weekStart + week * interval * 7 + dow;
                if (day >= first && (on >> dow & 1) && ++count == n) return day;
            }
        return -1;
    }
    for (int64_t step = 0; step < 5000; ++step) {
        const int64_t months = type == 5 ? step * interval * 12 : step * interval;
        if (months > 12 * 10000) return -1;
        const int year = int(start.year + (start.month - 1 + months) / 12), month = int((start.month - 1 + months) % 12 + 1);
        int64_t day = -1;
        if (type == 3) {
            const int week = on / 7, dow = on % 7;
            const int64_t monthStart = DaysFromCivil(year, month, 1);
            int date = 1 + (dow - DayOfWeekOf(monthStart) + 7) % 7 + std::min(week, 4) * 7;
            while (date > MonthLength(year, month)) date -= 7;
            day = monthStart + date - 1;
        } else if (type == 4 || type == 5) {
            if (start.day <= MonthLength(year, month)) day = DaysFromCivil(year, month, start.day);
        } else {
            return -1;
        }
        if (day >= first && ++count == n) return day;
    }
    return -1;
}

void AddRecurrence(WbxmlNode& data, const PimRecord& r, const Civil& start, const Zone& zone) {
    const int type = Number(Field(r, "repeatType"));
    if (type < 1 || type > 5) return;
    auto& rec = data.Add(pageCalendar, cal::Recurrence);
    const int on = Number(Field(r, "repeatOn"));
    int interval = std::max(1, Number(Field(r, "repeatInterval"), 1));
    const bool yearlyNth = type == 3 && interval % 12 == 0;
    const char* asType = "0";
    if (type == 2) asType = "1";
    else if (yearlyNth) asType = "6", interval /= 12;
    else if (type == 3) asType = "3";
    else if (type == 4) asType = "2";
    else if (type == 5) asType = "5";
    // Schema order: Type, Occurrences, Interval, WeekOfMonth, DayOfWeek, MonthOfYear, Until, DayOfMonth.
    rec.Add(pageCalendar, cal::Type, asType);
    Civil until;
    const bool ends = ParseDate(Field(r, "repeatUntil"), until);
    // A count from the device goes back as a count while the end date still matches it.
    const int occurrences = Number(Field(r, "repeatOccurrences"));
    const bool counted = ends && occurrences > 0 &&
                         NthOccurrence(type, Number(Field(r, "repeatInterval"), 1), on, start, occurrences) ==
                             DaysFromCivil(until.year, until.month, until.day);
    if (counted) rec.Add(pageCalendar, cal::Occurrences, std::to_string(occurrences));
    rec.Add(pageCalendar, cal::Interval, std::to_string(interval));
    if (type == 3) rec.Add(pageCalendar, cal::WeekOfMonth, std::to_string(on / 7 + 1));
    if (type == 2) rec.Add(pageCalendar, cal::DayOfWeek, std::to_string(on & 0x7f));
    if (type == 3) rec.Add(pageCalendar, cal::DayOfWeek, std::to_string(1 << (on % 7)));
    if (type == 5 || yearlyNth) rec.Add(pageCalendar, cal::MonthOfYear, std::to_string(start.month));
    if (ends && !counted) {
        until.hour = start.hour;
        until.minute = start.minute;
        rec.Add(pageCalendar, cal::Until, Compact(zone.ToUtc(until)));
    }
    if (type == 4 || type == 5) rec.Add(pageCalendar, cal::DayOfMonth, std::to_string(start.day));
}

bool ValidBusy(const std::string& status) { return status.size() == 1 && status[0] >= '0' && status[0] <= '3'; }

// Whether a repeating event has an occurrence on this day.
bool Occurs(const PimRecord& r, const Civil& start, int64_t day) {
    const int type = Number(Field(r, "repeatType")), on = Number(Field(r, "repeatOn"));
    const int64_t first = DaysFromCivil(start.year, start.month, start.day);
    const int64_t interval = std::max(1, Number(Field(r, "repeatInterval"), 1));
    Civil until;
    if (day < first || (ParseDate(Field(r, "repeatUntil"), until) && day > DaysFromCivil(until.year, until.month, until.day))) return false;
    if (type == 1) return (day - first) % interval == 0;
    if (type == 2) {
        const int dow = DayOfWeekOf(day);
        return (on >> dow & 1) && ((day - dow) - (first - DayOfWeekOf(first))) / 7 % interval == 0;
    }
    const auto at = CivilFromSeconds(day * 86400);
    const int64_t months = int64_t(at.year - start.year) * 12 + at.month - start.month;
    if (type < 3 || type > 5 || months % (type == 5 ? interval * 12 : interval) != 0) return false;
    if (type != 3) return at.day == start.day;
    if (DayOfWeekOf(day) != on % 7) return false;
    return on / 7 >= 4 ? at.day + 7 > MonthLength(at.year, at.month) : (at.day - 1) / 7 == on / 7;
}

// The changed occurrences of a repeating event are kept as an Exceptions element with only those, each as the device
// sent it, and the zone its times are in at the end.
Bytes PackMoved(const WbxmlNode& list, const Zone& zone) {
    WbxmlNode kept(pageCalendar, cal::Exceptions);
    for (const auto& item : list.children) {
        int64_t when;
        if (item.Text(pageCalendar, cal::Deleted) == "1" || !ParseUtc(item.Text(pageCalendar, cal::ExceptionStartTime), when)) continue;
        auto& own = kept.children.emplace_back(item);
        own.children.erase(std::remove_if(own.children.begin(), own.children.end(), [](const WbxmlNode& n) {
            return n.page == pageCalendar && n.tag == cal::DtStamp;
        }), own.children.end());
    }
    if (kept.children.empty()) return {};
    std::stable_sort(kept.children.begin(), kept.children.end(), [](const WbxmlNode& a, const WbxmlNode& b) {
        return a.Text(pageCalendar, cal::ExceptionStartTime) < b.Text(pageCalendar, cal::ExceptionStartTime);
    });
    kept.Add(pageCalendar, cal::TimeZone, zone.Blob());
    return EncodeWbxml(kept);
}

// Those that still belong to an occurrence, in this zone and at the event's time. deleted: days that are gone.
void AddMoved(std::vector<WbxmlNode>& list, const PimRecord& r, const Civil& start, const Zone& zone, const std::set<std::string>& deleted) {
    const auto bytes = r.extras.find(pimMovedKey);
    WbxmlNode kept;
    std::string error;
    if (bytes == r.extras.end() || bytes->second.empty() || Field(r, "repeatType").empty() ||
        !DecodeWbxml(bytes->second.data(), bytes->second.size(), kept, error)) return;
    const Zone its(kept.Text(pageCalendar, cal::TimeZone));
    const auto& from = its.Valid() ? its : zone;
    for (auto item : kept.children) {
        int64_t when;
        if (item.tag != cal::Exception || !ParseUtc(item.Text(pageCalendar, cal::ExceptionStartTime), when)) continue;
        auto day = from.ToLocal(when);
        if (deleted.count(FormatDate(day)) || !Occurs(r, start, DaysFromCivil(day.year, day.month, day.day))) continue;
        day.hour = start.hour;
        day.minute = start.minute;
        for (auto& n : item.children) {
            if (n.page != pageCalendar) continue;
            int64_t at;
            if (n.tag == cal::ExceptionStartTime) n.text = Compact(zone.ToUtc(day));
            else if ((n.tag == cal::StartTime || n.tag == cal::EndTime) && ParseUtc(n.text, at)) n.text = Compact(zone.ToUtc(from.ToLocal(at)));
        }
        list.push_back(std::move(item));
    }
}

// Elements in the order of the MS-ASCMD calendar schema. The stamp is left out of item hashes.
WbxmlNode CalendarData(const PimRecord& r, const Zone& zone, bool stamp) {
    WbxmlNode data(pageAirSync, as::ApplicationData);
    data.Add(pageCalendar, cal::TimeZone, zone.Blob());
    Civil start, end;
    if (!ParseDate(Field(r, "date"), start)) throw std::runtime_error("Calendar event without a date");
    end = start;
    const bool timed = ParseClock(Field(r, "startTime"), start);
    if (timed) {
        if (!ParseClock(Field(r, "endTime"), end)) end.hour = start.hour, end.minute = start.minute;
        if (PimEndsLater(r)) {
            Civil last;
            if (ParseDate(Field(r, "endDate"), last)) end.year = last.year, end.month = last.month, end.day = last.day;
        }
    } else {
        start.hour = start.minute = 0;
        end = CivilFromSeconds(UtcSeconds(start) + 86400);
    }
    data.Add(pageCalendar, cal::AllDayEvent, timed ? "0" : "1");
    const auto busy = Field(r, "busyStatus");
    data.Add(pageCalendar, cal::BusyStatus, ValidBusy(busy) ? busy : "2");
    if (stamp) data.Add(pageCalendar, cal::DtStamp, Compact(int64_t(std::time(nullptr))));
    data.Add(pageCalendar, cal::EndTime, Compact(zone.ToUtc(end)));
    AddText(data, pageCalendar, cal::Location, Field(r, "location"));
    if (r.fields.count("alarmAdvance")) {
        const int unit = Number(Field(r, "alarmUnit"));
        const int minutes = Number(Field(r, "alarmAdvance")) * (unit == 2 ? 1440 : unit == 1 ? 60 : 1);
        data.Add(pageCalendar, cal::Reminder, std::to_string(minutes));
    }
    data.Add(pageCalendar, cal::Sensitivity, r.secret ? "2" : "0");
    AddText(data, pageCalendar, cal::Subject, Field(r, "summary"));
    data.Add(pageCalendar, cal::StartTime, Compact(zone.ToUtc(start)));
    const auto name = "Frond calendar " + std::to_string(r.id);
    auto uid = Sha256Hex(reinterpret_cast<const uint8_t*>(name.data()), name.size()).substr(0, 32);
    std::transform(uid.begin(), uid.end(), uid.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    data.Add(pageCalendar, cal::UID, uid);
    data.Add(pageCalendar, cal::MeetingStatus, "0");
    AddCategory(data, pageCalendar, cal::Categories, cal::Category, r.category);
    AddRecurrence(data, r, start, zone);
    const auto exceptions = Field(r, "exceptions");
    std::vector<WbxmlNode> list;
    std::set<std::string> deleted;
    if (!exceptions.empty()) {
        size_t from = 0;
        while (from <= exceptions.size()) {
            const auto comma = std::min(exceptions.find(',', from), exceptions.size());
            Civil day;
            if (ParseDate(exceptions.substr(from, comma - from), day)) {
                day.hour = start.hour;
                day.minute = start.minute;
                deleted.insert(FormatDate(day));
                auto& item = list.emplace_back(pageCalendar, cal::Exception);
                item.Add(pageCalendar, cal::Deleted, "1");
                item.Add(pageCalendar, cal::ExceptionStartTime, Compact(zone.ToUtc(day)));
            }
            from = comma + 1;
        }
    }
    AddMoved(list, r, start, zone, deleted);
    if (!list.empty() || !exceptions.empty()) data.Add(pageCalendar, cal::Exceptions).children = std::move(list);
    return data;
}

void ApplyCalendar(const WbxmlNode& data, PimRecord& r, const Zone& zone, const SupportedFields& supported) {
    const auto updates = [&](uint8_t tag) { return Updates(data, pageCalendar, tag, supported); };
    const bool timingChanged = updates(cal::StartTime) || updates(cal::EndTime) || updates(cal::AllDayEvent);
    const bool timingGhosted = !updates(cal::StartTime) || !updates(cal::EndTime) || !updates(cal::AllDayEvent);
    WbxmlNode previous;
    if (timingGhosted) previous = CalendarData(r, zone, false);
    const auto timing = [&](uint8_t tag) {
        return (updates(tag) ? data : previous).Text(pageCalendar, tag);
    };
    int64_t startUtc = 0, endUtc = 0;
    if (!ParseUtc(timing(cal::StartTime), startUtc))
        throw std::runtime_error("Calendar item without a start time");
    if (!ParseUtc(timing(cal::EndTime), endUtc)) endUtc = startUtc;
    const bool allDay = timing(cal::AllDayEvent) == "1";
    // An all-day event's midnight is the device's; the nearest local midnight gives the day.
    const Civil start = zone.ToLocal(allDay ? startUtc + 12 * 3600 : startUtc);
    Civil end = zone.ToLocal(endUtc);
    if (timingChanged) {
        const auto was = r;
        r.fields["date"] = FormatDate(start);
        if (allDay) {
            r.fields["startTime"] = "";
            r.fields["endTime"] = "";
        } else {
            const bool later = endUtc > startUtc && FormatDate(end) > FormatDate(start);
            if (!later && (FormatDate(end) != FormatDate(start) || endUtc < startUtc)) end.hour = 23, end.minute = 59;
            r.fields["startTime"] = FormatClock(start);
            r.fields["endTime"] = FormatClock(end);
            if (later) r.fields["endDate"] = FormatDate(end);
            else if (r.fields.count("endDate")) r.fields["endDate"] = "";
        }
        if (allDay) KeepPimEnd(was, r);
    }
    const auto set = [&](const char* field, const std::string& value) {
        if (value.empty()) r.fields.erase(field);
        else r.fields[field] = value;
    };
    // Busy is what an event is when nobody said.
    if (const auto busy = data.Text(pageCalendar, cal::BusyStatus); ValidBusy(busy) && (busy != "2" || r.fields.count("busyStatus")))
        r.fields["busyStatus"] = busy;
    if (updates(cal::Subject)) set("summary", data.Text(pageCalendar, cal::Subject));
    if (updates(cal::Location)) set("location", data.Text(pageCalendar, cal::Location));
    if (updates(cal::Reminder)) {
        const auto reminder = data.Text(pageCalendar, cal::Reminder);
        if (reminder.empty()) {
            r.fields.erase("alarmAdvance");
            r.fields.erase("alarmUnit");
        } else {
            const int minutes = std::max(0, Number(reminder));
            const int unit = minutes && minutes % 1440 == 0 && minutes / 1440 <= 99 ? 2 : minutes % 60 == 0 && minutes / 60 <= 99 && minutes ? 1 : 0;
            const int advance = unit == 2 ? minutes / 1440 : unit == 1 ? minutes / 60 : std::min(minutes, 99);
            r.fields["alarmAdvance"] = std::to_string(advance);
            r.fields["alarmUnit"] = std::to_string(unit);
        }
    }
    if (updates(cal::Recurrence)) {
        for (const char* key : {"repeatType", "repeatUntil", "repeatInterval", "repeatOn", "repeatWeekStart", "repeatOccurrences"})
            r.fields.erase(key);
        if (const auto* rec = data.Find(pageCalendar, cal::Recurrence)) {
            const int type = Number(rec->Text(pageCalendar, cal::Type), -1);
            const int dayOfWeek = Number(rec->Text(pageCalendar, cal::DayOfWeek));
            int interval = std::min(std::max(Number(rec->Text(pageCalendar, cal::Interval), 1), 1), 99);
            int palm = 0, on = 0;
            if (type == 0) palm = 1;
            else if (type == 1) palm = 2, on = dayOfWeek & 0x7f;
            else if (type == 2) palm = 4;
            else if (type == 3 || type == 6) {
                int dow = 0;
                while (dow < 6 && !(dayOfWeek >> dow & 1)) ++dow;
                palm = 3;
                on = (std::min(std::max(Number(rec->Text(pageCalendar, cal::WeekOfMonth), 1), 1), 5) - 1) * 7 + dow;
                if (type == 6) interval = std::min(interval, 8) * 12;
            } else if (type == 5) palm = 5;
            if (palm) {
                r.fields["repeatType"] = std::to_string(palm);
                r.fields["repeatInterval"] = std::to_string(interval);
                r.fields["repeatOn"] = std::to_string(on);
                r.fields["repeatWeekStart"] = "0";
                int64_t until;
                const int occurrences = Number(rec->Text(pageCalendar, cal::Occurrences));
                const int64_t last = occurrences > 0 ? NthOccurrence(palm, interval, on, start, occurrences) : -1;
                if (ParseUtc(rec->Text(pageCalendar, cal::Until), until)) {
                    r.fields["repeatUntil"] = FormatDate(zone.ToLocal(until));
                } else if (last >= 0) {
                    // Palm repeats end on a date: the last occurrence's, with the count kept for AirSync.
                    r.fields["repeatUntil"] = FormatDate(CivilFromSeconds(last * 86400));
                    r.fields["repeatOccurrences"] = std::to_string(occurrences);
                } else {
                    r.fields["repeatUntil"] = "";
                }
            }
        }
    }
    // Exceptions a repeating event leaves out stay too.
    if (data.Find(pageCalendar, cal::Exceptions) || Field(r, "repeatType").empty()) {
        std::string exceptions;
        if (const auto* list = data.Find(pageCalendar, cal::Exceptions)) {
            for (const auto& item : list->children) {
                int64_t when;
                if (item.Text(pageCalendar, cal::Deleted) != "1" || !ParseUtc(item.Text(pageCalendar, cal::ExceptionStartTime), when))
                    continue;
                if (!exceptions.empty()) exceptions += ',';
                exceptions += FormatDate(zone.ToLocal(when));
            }
        }
        const auto* list = data.Find(pageCalendar, cal::Exceptions);
        const auto moved = list && !Field(r, "repeatType").empty() ? PackMoved(*list, zone) : Bytes();
        if (!moved.empty() || r.extras.count(pimMovedKey)) r.extras[pimMovedKey] = moved;
        set("exceptions", exceptions);
    }
    const auto sensitivity = data.Text(pageCalendar, cal::Sensitivity);
    if (updates(cal::Sensitivity)) r.secret = sensitivity == "2" || sensitivity == "3";
    if (updates(cal::Categories)) r.category = ReadCategory(data, pageCalendar, cal::Categories, cal::Category);
}

// Tasks. Palm priority 1 is the highest; AirSync importance 2 is high.
int Importance(int priority) { return priority <= 1 ? 2 : priority <= 3 ? 1 : 0; }

WbxmlNode TaskData(const PimRecord& r, const Zone& zone) {
    WbxmlNode data(pageAirSync, as::ApplicationData);
    AddCategory(data, pageTasks, tk::Categories, tk::Category, r.category);
    const bool complete = Field(r, "complete") == "1";
    data.Add(pageTasks, tk::Complete, complete ? "1" : "0");
    Civil done;
    if (complete && ParseDate(Field(r, "completionDate"), done))
        data.Add(pageTasks, tk::DateCompleted, Extended(CivilFromSeconds(zone.ToUtc(done))));
    Civil due;
    if (ParseDate(Field(r, "dueDate"), due)) {
        ParseClock(Field(r, "dueTime"), due);
        data.Add(pageTasks, tk::DueDate, Extended(due));
        data.Add(pageTasks, tk::UtcDueDate, Extended(CivilFromSeconds(zone.ToUtc(due))));
    }
    data.Add(pageTasks, tk::Importance, std::to_string(Importance(Number(Field(r, "priority"), 1))));
    data.Add(pageTasks, tk::Sensitivity, r.secret ? "2" : "0");
    AddText(data, pageTasks, tk::Subject, Field(r, "summary"));
    return data;
}

void ApplyTask(const WbxmlNode& data, PimRecord& r, const Zone& zone, const SupportedFields& supported) {
    const auto updates = [&](uint8_t tag) { return Updates(data, pageTasks, tag, supported); };
    if (updates(tk::Subject)) r.fields["summary"] = data.Text(pageTasks, tk::Subject);
    if (updates(tk::Complete)) r.fields["complete"] = data.Text(pageTasks, tk::Complete) == "1" ? "1" : "0";
    const bool complete = Field(r, "complete") == "1";
    int64_t when;
    if (updates(tk::DateCompleted)) {
        if (complete && ParseUtc(data.Text(pageTasks, tk::DateCompleted), when))
            r.fields["completionDate"] = FormatDate(zone.ToLocal(when));
        else
            r.fields.erase("completionDate");
    }
    // DueDate is the device's local date written as UTC.
    const auto due = data.Text(pageTasks, tk::DueDate);
    if (updates(tk::DueDate)) {
        const bool dated = ParseUtc(due, when);
        const auto at = dated ? CivilFromSeconds(when) : Civil();
        // Windows Mobile keeps only the day, so midnight there says nothing about the time here.
        const bool same = dated && Field(r, "dueDate") == FormatDate(at);
        r.fields["dueDate"] = dated ? FormatDate(at) : "";
        const bool timed = dated && (at.hour || at.minute);
        if (timed || (!same && r.fields.count("dueTime"))) r.fields["dueTime"] = timed ? FormatClock(at) : "";
    }
    const int importance = Number(data.Text(pageTasks, tk::Importance), 1);
    // A new record needs it stored even when it is what no priority counts as.
    if (updates(tk::Importance) &&
        (!r.id || Importance(Number(Field(r, "priority"), 1)) != importance))
        r.fields["priority"] = importance >= 2 ? "1" : importance == 1 ? "3" : "5";
    const auto sensitivity = data.Text(pageTasks, tk::Sensitivity);
    if (updates(tk::Sensitivity)) r.secret = sensitivity == "2" || sensitivity == "3";
    if (updates(tk::Categories)) r.category = ReadCategory(data, pageTasks, tk::Categories, tk::Category);
}

// Desktop AirSync 2.5 uses legacy RTF tags, including ones removed from later specs.
struct BodyTags {
    uint8_t page, body, size, truncated, rtf;
};

BodyTags LegacyBody(PimKind kind) {
    switch (kind) {
        case PimKind::contacts: return {pageContacts, ct::Body, ct::BodySize, ct::BodyTruncated, ct::Rtf};
        case PimKind::calendar: return {pageCalendar, cal::Body, 0, cal::BodyTruncated, cal::Rtf};
        case PimKind::tasks: return {pageTasks, tk::Body, tk::BodySize, tk::BodyTruncated, tk::Rtf};
        default: throw std::runtime_error("Unsupported AirSync item");
    }
}

constexpr size_t maxPicture = 48 * 1024, maxRtf = 64 * 1024, maxRawRtf = 1024 * 1024;
constexpr size_t maxIncomingBody = 256 * 1024;
constexpr size_t maxReplayResponse = 8u << 20;

uint32_t RtfWord(const Bytes& bytes, size_t offset) {
    return uint32_t(bytes[offset]) | uint32_t(bytes[offset + 1]) << 8 |
           uint32_t(bytes[offset + 2]) << 16 | uint32_t(bytes[offset + 3]) << 24;
}

// The checksum of the compressed text after the 16-byte header.
uint32_t RtfCrc(const Bytes& bytes) {
    uint32_t crc = 0;
    for (size_t i = 16; i < bytes.size(); ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320u : 0);
    }
    return crc;
}

bool ValidPayload(const std::string& text, size_t limit, bool rtf) {
    if (text.size() > (rtf ? (limit + 2) / 3 * 4 : limit)) return false;
    Bytes bytes;
    if (!Unbase64(text, bytes) || bytes.empty() || bytes.size() > limit || Base64(bytes) != text) return false;
    if (!rtf) return true;
    // MS-OXRTFCP header and compressed payload checksum.
    if (bytes.size() < 16 || RtfWord(bytes, 0) != bytes.size() - 4 || RtfWord(bytes, 4) > maxRawRtf) return false;
    const auto type = RtfWord(bytes, 8);
    if (type == 0x414c454d) return RtfWord(bytes, 4) == bytes.size() - 16;
    if (type != 0x75465a4c || bytes.size() < 19) return false;
    return RtfCrc(bytes) == RtfWord(bytes, 12);
}

// Where one group of eight tokens starts in compressed RTF, and what comes before it in the text.
struct RtfGroup {
    size_t at, written;
};

std::optional<std::string> ExpandRtf(const std::string& encoded, std::vector<RtfGroup>* groups = nullptr) {
    Bytes bytes;
    if (!Unbase64(encoded, bytes)) return {};
    if (RtfWord(bytes, 8) == 0x414c454d) return std::string(bytes.begin() + 16, bytes.end());
    constexpr char seed[] =
        "{\\rtf1\\ansi\\mac\\deff0\\deftab720{\\fonttbl;}{\\f0\\fnil \\froman \\fswiss "
        "\\fmodern \\fscript \\fdecor MS Sans SerifSymbolArialTimes New RomanCourier"
        "{\\colortbl\\red0\\green0\\blue0\r\n\\par \\pard\\plain\\f0\\fs20\\b\\i\\u\\tab\\tx";
    std::array<char, 4096> dict{};
    std::copy_n(seed, sizeof(seed) - 1, dict.begin());
    size_t write = sizeof(seed) - 1;
    const size_t length = RtfWord(bytes, 4);
    std::string text;
    text.reserve(length);
    for (size_t pos = 16; pos < bytes.size();) {
        if (groups) groups->push_back({pos, text.size()});
        const auto flags = bytes[pos++];
        for (unsigned bit = 1; bit < 256 && pos < bytes.size(); bit <<= 1) {
            if (!(flags & bit)) {
                if (text.size() == length) return {};
                dict[write] = bytes[pos++];
                text += dict[write];
                write = (write + 1) & 4095;
                continue;
            }
            if (pos + 1 >= bytes.size()) return {};
            size_t read = (size_t(bytes[pos]) << 4) | (bytes[pos + 1] >> 4);
            const size_t count = (bytes[pos + 1] & 15) + 2;
            pos += 2;
            if (read == write) return text.size() == length && pos == bytes.size() ? std::optional(text) : std::nullopt;
            if (count > length - text.size()) return {};
            for (size_t n = 0; n < count; ++n) {
                dict[write] = dict[read];
                text += dict[write];
                read = (read + 1) & 4095;
                write = (write + 1) & 4095;
            }
        }
    }
    return {};
}

// WM5 ends a note with one more \par each time it takes a rich one, so the last one is left out
// for it to put back. The compressed form is kept up to there, and the rest goes in as it is.
std::string RtfToSend(const std::string& encoded) {
    Bytes bytes;
    std::vector<RtfGroup> groups;
    auto text = ExpandRtf(encoded, &groups);
    if (!text || !Unbase64(encoded, bytes)) return encoded;
    const auto before = [&](size_t end) {
        const auto last = end ? text->find_last_not_of(std::string_view(" \r\n\0", 4), end - 1) : std::string::npos;
        return last == std::string::npos ? 0 : last + 1;
    };
    const auto close = before(text->size());
    if (!close || (*text)[close - 1] != '}') return encoded;
    const auto end = before(close - 1);
    if (end < 5 || text->compare(end - 4, 4, "\\par") != 0 || (*text)[end - 5] == '\\') return encoded;
    text->resize(end - 4);
    *text += '}';
    if (RtfWord(bytes, 8) == 0x414c454d) {
        bytes.resize(16);
        bytes.insert(bytes.end(), text->begin(), text->end());
    } else {
        while (groups.size() > 1 && groups.back().written >= end - 4) groups.pop_back();
        size_t written = groups.back().written;
        bytes.resize(groups.back().at);
        constexpr size_t seed = 207;  // the dictionary is filled this far before the text
        for (bool ended = false; !ended;) {
            const auto flags = bytes.size();
            bytes.push_back(0);
            for (int bit = 0; bit < 8 && !ended; ++bit) {
                if (written < text->size()) {
                    bytes.push_back(uint8_t((*text)[written++]));
                    continue;
                }
                const auto at = (seed + written) & 4095;
                bytes[flags] |= uint8_t(1 << bit);
                bytes.push_back(uint8_t(at >> 4));
                bytes.push_back(uint8_t(at << 4));
                ended = true;
            }
        }
    }
    const auto set = [&](size_t at, size_t value) {
        for (int i = 0; i < 4; ++i) bytes[at + size_t(i)] = uint8_t(value >> (8 * i));
    };
    set(0, bytes.size() - 4);
    set(4, text->size());
    if (RtfWord(bytes, 8) != 0x414c454d) set(12, RtfCrc(bytes));
    const auto out = Base64(bytes);
    return ExpandRtf(out) == text && ValidPayload(out, maxRtf, true) ? out : encoded;
}

bool AppendRtfAnsi(std::string& text, unsigned byte) {
    static constexpr std::array<uint16_t, 32> windows1252{
        0x20ac, 0, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
        0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017d, 0,
        0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
        0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0, 0x017e, 0x0178};
    const unsigned code = byte >= 0x80 && byte <= 0x9f ? windows1252[byte - 0x80] : byte;
    if (code < 32 || code == 127) return false;
    if (code < 0x80) {
        text += char(code);
    } else {
        if (code >= 0x800) text += char(0xe0 | (code >> 12));
        text += char((code >= 0x800 ? 0x80 : 0xc0) | ((code >> 6) & 0x3f));
        text += char(0x80 | (code & 0x3f));
    }
    return text.size() <= maxIncomingBody;
}

// Decode the plain text from the RTF form used by WM5 notes.
std::optional<std::string> PlainRtf(const std::string& encoded) {
    const auto raw = ExpandRtf(encoded);
    if (!raw || raw->compare(0, 6, "{\\rtf1") != 0) return {};
    const auto& rtf = *raw;
    std::string text;
    size_t depth = 0, skipDepth = 0;
    bool inFontTable = false;
    int defaultFont = 0, tableFont = -1;
    std::vector<int> fonts;
    std::set<int> nonAnsiFonts;
    for (size_t pos = 0; pos < rtf.size();) {
        const unsigned char ch = rtf[pos++];
        if (ch == '\r' || ch == '\n') continue;
        if (ch == '{') {
            if (depth == 0 && pos != 1) return {};
            fonts.push_back(fonts.empty() ? defaultFont : fonts.back());
            ++depth;
        } else if (!depth) {
            return {};
        } else if (ch == '}') {
            if (depth == skipDepth) {
                skipDepth = 0;
                inFontTable = false;
            }
            fonts.pop_back();
            --depth;
        } else if (ch != '\\') {
            if (skipDepth) continue;
            if (ch < 32 || ch > 126) return {};
            text += char(ch);
        } else {
            if (pos == rtf.size()) return {};
            const auto start = pos;
            while (pos < rtf.size() && rtf[pos] >= 'a' && rtf[pos] <= 'z') ++pos;
            if (pos == start) {
                const auto symbol = rtf[pos++];
                if (symbol == '\\' || symbol == '{' || symbol == '}') {
                    if (!skipDepth) text += symbol;
                } else if (symbol == '\'' && pos + 2 <= rtf.size() && std::isxdigit((unsigned char)rtf[pos]) &&
                           std::isxdigit((unsigned char)rtf[pos + 1])) {
                    const auto byte = std::strtoul(rtf.substr(pos, 2).c_str(), nullptr, 16);
                    pos += 2;
                    if (skipDepth) continue;
                    if ((byte >= 0x80 && nonAnsiFonts.count(fonts.back())) || !AppendRtfAnsi(text, byte)) return {};
                } else {
                    return {};
                }
                continue;
            }
            const auto word = rtf.substr(start, pos - start);
            const auto argument = pos;
            if (pos < rtf.size() && rtf[pos] == '-') ++pos;
            while (pos < rtf.size() && rtf[pos] >= '0' && rtf[pos] <= '9') ++pos;
            const auto argumentEnd = pos;
            if (pos < rtf.size() && rtf[pos] == ' ') ++pos;
            if (word == "bin") return {};
            if (skipDepth) {
                if (inFontTable && word == "f") tableFont = Number(rtf.substr(argument, argumentEnd - argument), -1);
                if (inFontTable && (word == "fcharset" || word == "cpg")) {
                    const auto value = Number(rtf.substr(argument, argumentEnd - argument), -1);
                    if (tableFont < 0) return {};
                    if (word == "fcharset" ? value != 0 && value != 1 : value != 1252) nonAnsiFonts.insert(tableFont);
                }
                continue;
            }
            if (word == "fonttbl" || word == "colortbl") {
                if (depth < 2 || start < 2 || rtf[start - 2] != '{') return {};
                skipDepth = depth;
                inFontTable = word == "fonttbl";
                tableFont = -1;
            } else if (word == "f" || word == "deff") {
                const auto font = Number(rtf.substr(argument, argumentEnd - argument), -1);
                if (font < 0) return {};
                if (word == "deff") defaultFont = font;
                fonts.back() = font;
            } else if (word == "plain") {
                fonts.back() = defaultFont;
            } else if (word == "ansicpg") {
                if (rtf.compare(argument, argumentEnd - argument, "1252") != 0) return {};
            } else if (word == "par" || word == "line") {
                text += '\n';
            } else if (word == "tab") {
                text += '\t';
            } else {
                static const std::set<std::string> formatting{
                    "rtf", "ansi", "deflang", "deftab", "fs", "b", "i", "ul", "ulnone",
                    "strike", "cf", "highlight", "pard", "ql", "qr", "qc", "qj"};
                if (!formatting.count(word)) return {};
            }
        }
        if (text.size() > maxIncomingBody) return {};
    }
    if (depth || text.size() > maxIncomingBody) return {};
    if (!text.empty() && text.back() == '\n') text.pop_back();
    return text;
}

void StoreField(PimRecord& record, const char* key, const std::string& value) {
    if (value.empty()) record.fields.erase(key);
    else record.fields[key] = value;
}

std::string WithoutLastLineEnds(std::string text) {
    text.erase(text.find_last_not_of("\r\n") + 1);
    return text;
}

// Notes here have a line feed alone at each line end.
std::string PlainLineEnds(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i)
        if (text[i] != '\r' || i + 1 == text.size() || text[i + 1] != '\n') out += text[i];
    return out;
}

// WM5 adds a line end to a note each time it makes it a rich one, so those alone don't count.
void StoreNote(PimRecord& record, const std::string& text) {
    const auto note = PlainLineEnds(text);
    if (note.empty() || WithoutLastLineEnds(note) != WithoutLastLineEnds(PlainLineEnds(Field(record, "note"))))
        StoreField(record, "note", note);
}

void ValidatePayload(const WbxmlNode* node, size_t limit, bool rtf) {
    if (node && (node->opaque || !node->children.empty() || (!node->text.empty() && !ValidPayload(node->text, limit, rtf))))
        throw std::runtime_error("Invalid AirSync binary field");
}

bool Utf8Continuation(unsigned char byte) { return (byte & 0xc0) == 0x80; }

size_t BodyCharacters(const std::string& body) {
    return std::count_if(body.begin(), body.end(), [](char byte) { return !Utf8Continuation(byte); });
}

// WM5 leaves out a line feed that has no carriage return.
std::string CrLf(const std::string& body) {
    std::string out;
    for (size_t i = 0; i < body.size(); ++i) {
        if (body[i] == '\n' && (!i || body[i - 1] != '\r')) out += '\r';
        out += body[i];
    }
    return out;
}

std::string BodyHash(const std::string& body) {
    // Host editors can change CRLF to LF during an unrelated edit.
    const auto normalized = PlainLineEnds(body);
    return Sha256Hex(reinterpret_cast<const uint8_t*>(normalized.data()), normalized.size());
}

// True when an item has only the start of its note.
bool NoteCut(const WbxmlNode& data, const BodyTags& tags) {
    const auto* body = data.Find(tags.page, tags.body);
    const auto* size = tags.size ? data.Find(tags.page, tags.size) : nullptr;
    const auto* truncated = data.Find(tags.page, tags.truncated);
    return (truncated && (truncated->opaque || !truncated->children.empty() || truncated->text != "0")) ||
           (size && (size->opaque || !size->children.empty() || !body ||
                     Number(size->text, -1) != int(BodyCharacters(body->text))));
}

// The note, its rich form and the picture. With replace, what the item leaves out is cleared.
// Otherwise it stays: WM5 leaves them out of a Change that doesn't touch them, and sends an
// empty element to clear one (MS-ASCMD 2.2.3.24).
void ApplyBody(const WbxmlNode& data, PimRecord& record, const SupportedFields& supported, bool replace) {
    const auto tags = LegacyBody(record.kind);
    const auto* body = data.Find(tags.page, tags.body);
    if (body && (body->opaque || !body->children.empty() || body->text.size() > maxIncomingBody))
        throw std::runtime_error("Invalid AirSync body");

    const bool incomplete = NoteCut(data, tags);
    const auto* rtf = data.Find(tags.page, tags.rtf);
    ValidatePayload(rtf, maxRtf, true);
    const bool richOnly = !body && !incomplete && rtf && !rtf->text.empty();
    const bool repeatedRichEdit = richOnly && rtf->text == Field(record, "airsyncRtf");
    if (richOnly && !repeatedRichEdit) {
        const auto plain = PlainRtf(rtf->text);
        if (!plain) throw std::runtime_error("Unsupported AirSync rich note");
        StoreNote(record, *plain);
    }
    // An empty rich form with no plain one clears the note.
    if (!incomplete && (body || (!richOnly && (replace || rtf))))
        StoreNote(record, body ? body->text : std::string());

    // A repeated rich field cannot make a stale rendition current after a host edit.
    if (rtf && !rtf->text.empty() && !incomplete && !repeatedRichEdit) {
        StoreField(record, "airsyncRtf", rtf->text);
        StoreField(record, "airsyncRtfBodyHash", BodyHash(Field(record, "note")));
    } else if ((rtf && rtf->text.empty()) ||
               (!rtf && !incomplete && (replace || (supported && Updates(data, tags.page, tags.rtf, supported))))) {
        StoreField(record, "airsyncRtf", {});
        StoreField(record, "airsyncRtfBodyHash", {});
    }

    if (record.kind == PimKind::contacts) {
        const auto* picture = data.Find(tags.page, ct::Picture);
        ValidatePayload(picture, maxPicture, false);
        if (picture || replace)
            StoreField(record, "airsyncPicture", picture ? picture->text : std::string());
    }
}

// Calendar's body precedes BusyStatus and its RTF precedes DtStamp.
void WriteRtf(WbxmlNode& data, const BodyTags& tags, const std::string& value) {
    const auto at = std::find_if(data.children.begin(), data.children.end(), [](const WbxmlNode& node) {
        return node.page == pageCalendar && (node.tag == cal::DtStamp || node.tag == cal::EndTime);
    });
    data.children.emplace(at, tags.page, tags.rtf, value);
}

void WriteBody(WbxmlNode& data, const PimRecord& record, bool wire, size_t bodyLimit) {
    const auto tags = LegacyBody(record.kind);
    auto body = Field(record, "note");
    const auto rtf = Field(record, "airsyncRtf");
    const auto hash = Field(record, "airsyncRtfBodyHash");
    const bool hasRtf = !rtf.empty() && hash == BodyHash(body) && ValidPayload(rtf, maxRtf, true);
    body = wire ? CrLf(body) : PlainLineEnds(body);
    const auto firstBody = data.children.size();
    const auto characters = body.size() > bodyLimit ? BodyCharacters(body) : body.size();
    if (characters > bodyLimit) {
        size_t end = 0;
        for (size_t count = 0; end < body.size(); ++end) {
            if (!Utf8Continuation(body[end]) && count++ == bodyLimit) break;
        }
        data.Add(tags.page, tags.body, body.substr(0, end));
        if (tags.size) data.Add(tags.page, tags.size, std::to_string(characters));
        data.Add(tags.page, tags.truncated, "1");
    } else if (!body.empty() || hasRtf) {
        data.Add(tags.page, tags.body, body);
    }

    auto position = data.children.begin();
    if (record.kind == PimKind::calendar) position += 2;  // After TimeZone and AllDayEvent.
    if (record.kind != PimKind::contacts)
        std::rotate(position, data.children.begin() + firstBody, data.children.end());

    if (hasRtf) WriteRtf(data, tags, rtf);
    if (record.kind == PimKind::contacts) {
        const auto picture = Field(record, "airsyncPicture");
        if (!picture.empty() && ValidPayload(picture, maxPicture, false)) data.Add(pageContacts, ct::Picture, picture);
    }
}

WbxmlNode ItemData(const PimRecord& r, const Zone& zone, bool wire = true, size_t bodyLimit = std::string::npos) {
    WbxmlNode data;
    switch (r.kind) {
        case PimKind::contacts: data = ContactData(r, zone); break;
        case PimKind::calendar: data = CalendarData(r, zone, wire); break;
        case PimKind::tasks: data = TaskData(r, zone); break;
        default: throw std::runtime_error("Unsupported AirSync item");
    }
    WriteBody(data, r, wire, wire ? bodyLimit : std::string::npos);
    const auto tags = LegacyBody(r.kind);
    if (wire)
        for (auto& node : data.children)
            if (node.page == tags.page && node.tag == tags.rtf) node.text = RtfToSend(node.text);
    return data;
}

void ApplyItemFields(const WbxmlNode& data, PimRecord& r, const Zone& zone, const SupportedFields& supported) {
    switch (r.kind) {
        case PimKind::contacts: ApplyContact(data, r, zone, supported); break;
        case PimKind::calendar: ApplyCalendar(data, r, zone, supported); break;
        case PimKind::tasks: ApplyTask(data, r, zone, supported); break;
        default: throw std::runtime_error("Unsupported AirSync item");
    }
}

void ApplyItem(const WbxmlNode& data, PimRecord& r, const Zone& zone, bool replace = false) {
    ApplyItemFields(data, r, zone, {});
    ApplyBody(data, r, {}, replace);
}

void ApplyChange(const WbxmlNode& data, PimRecord& record, const Zone& zone, const SupportedFields& supported) {
    const auto tags = LegacyBody(record.kind);
    const bool contact = record.kind == PimKind::contacts;
    const auto* rich = data.Find(tags.page, tags.rtf);
    const auto* picture = contact ? data.Find(tags.page, ct::Picture) : nullptr;
    // A legacy attachment-only Change can omit Supported and the rest of the item.
    const bool attachmentOnly = !supported && (rich || picture) &&
        std::all_of(data.children.begin(), data.children.end(), [&](const WbxmlNode& node) {
            return node.page == tags.page &&
                   (node.tag == tags.body || (tags.size && node.tag == tags.size) ||
                    node.tag == tags.truncated || node.tag == tags.rtf || (contact && node.tag == ct::Picture));
        });
    if (!attachmentOnly) ApplyItemFields(data, record, zone, supported);
    ApplyBody(data, record, supported, false);
}

// A whole item from the device over a record it had: what the item leaves out was cleared there.
void ApplyWhole(const WbxmlNode& data, PimRecord& record, const Zone& zone, const SupportedFields& supported) {
    ApplyItemFields(data, record, zone, supported);
    ApplyBody(data, record, supported, true);
}

size_t BodyLimit(const WbxmlNode& request) {
    const auto* options = request.Find(pageAirSync, as::Options);
    const int truncation = options ? Number(options->Text(pageAirSync, as::Truncation), -1) : -1;
    constexpr std::array<size_t, 9> limits{0, 512, 1024, 2048, 5120, 10240, 20480, 51200, 102400};
    return truncation >= 0 && truncation < int(limits.size()) ? limits[truncation] : std::string::npos;
}

// The device's view of a record, or nothing for a record the device can't show, like an event
// with no date.
std::optional<Bytes> ItemView(const PimRecord& r, const Zone& zone) {
    try {
        return EncodeWbxml(ItemData(r, zone, false));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

// The view's hash, to tell whether a client change differs from the profile's.
std::optional<std::string> ItemHash(const PimRecord& r, const Zone& zone) {
    const auto view = ItemView(r, zone);
    if (!view) return std::nullopt;
    return Sha256Hex(view->data(), view->size());
}

// The same without the event UID made from the record's id, to compare with an item that has none.
// WM5 also turns a plain note it was sent into a rich one, at times with one more line end, so
// only the text counts.
std::optional<std::string> UnlinkedHash(PimRecord r, const Zone& zone) {
    r.id = 0;
    if (const auto note = Field(r, "note"); !note.empty()) {
        r.fields.erase("airsyncRtf");
        StoreField(r, "note", WithoutLastLineEnds(note));
    }
    return ItemHash(r, zone);
}

// What an item is called: enough to look for its record, not to say it is the same one.
std::string Name(const PimRecord& r) {
    std::string name;
    const auto add = [&](const char* field) { name += Field(r, field) + '\n'; };
    if (r.kind == PimKind::contacts) {
        for (const char* field : {"firstName", "middleName", "lastName", "suffix", "company"}) add(field);
    } else if (!Field(r, "summary").empty()) {
        add("summary");
        if (r.kind == PimKind::calendar) add("date");
    }
    return name.find_first_not_of('\n') == std::string::npos ? std::string() : name;
}

// True when at least half of what describes two items of one name is the same, and something is.
bool Alike(const PimRecord& a, const PimRecord& b, const Zone& zone) {
    const auto details = [&](PimRecord r) {
        r.id = 0;
        r.fields.erase("airsyncRtf");
        // Names, and what every item has.
        static const std::set<Tag> common{
            T(pageContacts, ct::FirstName), T(pageContacts, ct::MiddleName), T(pageContacts, ct::LastName),
            T(pageContacts, ct::Suffix), T(pageContacts, ct::CompanyName), T(pageContacts, ct::FileAs),
            T(pageCalendar, cal::TimeZone), T(pageCalendar, cal::AllDayEvent), T(pageCalendar, cal::BusyStatus),
            T(pageCalendar, cal::Sensitivity), T(pageCalendar, cal::Subject), T(pageCalendar, cal::UID),
            T(pageCalendar, cal::MeetingStatus), T(pageTasks, tk::Complete), T(pageTasks, tk::Importance),
            T(pageTasks, tk::Sensitivity), T(pageTasks, tk::Subject), T(pageTasks, tk::UtcDueDate)};
        std::map<Tag, Bytes> out;
        for (const auto& node : ItemData(r, zone, false).children)
            if (!common.count(T(node.page, node.tag))) out[T(node.page, node.tag)] = EncodeWbxml(node);
        return out;
    };
    const auto mine = details(a), other = details(b);
    size_t same = 0, all = other.size();
    for (const auto& [tag, value] : mine) {
        const auto it = other.find(tag);
        if (it == other.end()) ++all;
        else same += it->second == value;
    }
    return same && all - same <= same;
}

// Text without what a handheld can change by itself: line ends, and spaces at the end of a line.
std::string Trimmed(const std::string& text) {
    std::string out;
    for (const char c : PlainLineEnds(text)) {
        if (c == '\n') out.erase(out.find_last_not_of(" \t\r") + 1);
        out += c;
    }
    return out.erase(out.find_last_not_of(" \t\r\n") + 1);
}

// True when an item has only the start of a note, and the record doesn't have more of the same one.
bool CutBeyond(const WbxmlNode& data, const PimRecord& record) {
    const auto tags = LegacyBody(record.kind);
    if (!NoteCut(data, tags)) return false;
    const auto note = Trimmed(Field(record, "note")), sent = Trimmed(data.Text(tags.page, tags.body));
    return note.size() <= sent.size() || note.compare(0, sent.size(), sent) != 0;
}

bool RtfCurrent(const PimRecord& r) { return Field(r, "airsyncRtfBodyHash") == BodyHash(Field(r, "note")); }

// Forgets the rich form of a note that was edited here since. Otherwise the device's copy of it
// counts as a repeat, and its note is skipped.
void DropOldRtf(PimRecord& r) {
    if (RtfCurrent(r)) return;
    r.fields.erase("airsyncRtf");
    r.fields.erase("airsyncRtfBodyHash");
}

// Stands for a rich note with no text here but something else in it, like a drawing. Empty for any
// other. How it's packed and the line ends WM5 adds don't count.
std::string RichOnly(const PimRecord& r) {
    const auto rtf = Field(r, "airsyncRtf");
    if (rtf.empty() || !RtfCurrent(r) || !Trimmed(Field(r, "note")).empty()) return {};
    if (const auto plain = PlainRtf(rtf); plain && Trimmed(*plain).empty()) return {};
    auto text = ExpandRtf(rtf).value_or(rtf);
    for (;;) {
        text.erase(text.find_last_not_of(std::string_view(" \r\n\0}", 5)) + 1);
        if (text.size() < 4 || text.compare(text.size() - 4, 4, "\\par") != 0) break;
        text.resize(text.size() - 4);
    }
    // As uncompressed RTF, so it's sent and hashed like the real one.
    const auto hash = Sha256Hex(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    Bytes bytes{uint8_t(hash.size() + 12), 0, 0, 0, uint8_t(hash.size()), 0, 0, 0, 'M', 'E', 'L', 'A', 0, 0, 0, 0};
    bytes.insert(bytes.end(), hash.begin(), hash.end());
    return Base64(bytes);
}

// A record as it is compared with an item from the device. The end date of a repeat stands for its
// count too, and the text of a note for its rich form.
PimRecord Compared(PimRecord r) {
    const auto rich = RichOnly(r);
    for (auto& [name, value] : r.fields) value = Trimmed(value);
    r.category = Trimmed(r.category);
    StoreField(r, "airsyncRtf", rich);
    StoreField(r, "airsyncRtfBodyHash", rich.empty() ? std::string() : BodyHash(Field(r, "note")));
    r.fields.erase("repeatOccurrences");
    if (const auto text = Field(r, "exceptions"); !text.empty()) {
        std::set<std::string> days;
        for (size_t from = 0; from <= text.size();) {
            const auto comma = std::min(text.find(',', from), text.size());
            days.insert(text.substr(from, comma - from));
            from = comma + 1;
        }
        std::string sorted;
        for (const auto& day : days) sorted += (sorted.empty() ? "" : ",") + day;
        r.fields["exceptions"] = sorted;
    }
    return r;
}
std::optional<std::string> ComparedHash(const PimRecord& r, const Zone& zone) { return UnlinkedHash(Compared(r), zone); }

// For matching items that were never linked: by what every device has, and then whether they agree in the rest the
// record says.
std::optional<std::string> BasicsHash(const PimRecord& r, const Zone& zone) { return ComparedHash(PimBasics(r), zone); }
bool Matches(const PimRecord& local, const PimRecord& item, const std::string& basics, const Zone& zone) {
    auto theirs = PimAsSaid(item, local);
    if (Field(theirs, "dueTime").empty()) StoreField(theirs, "dueTime", Field(local, "dueTime"));
    return BasicsHash(local, zone) == basics && ComparedHash(local, zone) == ComparedHash(theirs, zone);
}

using Details = std::map<Tag, WbxmlNode>;
Details DetailsOf(const PimRecord& r, const Zone& zone) {
    Details out;
    for (auto& node : ItemData(Compared(r), zone, false).children)
        if (T(node.page, node.tag) != T(pageContacts, ct::FileAs)) out.emplace(T(node.page, node.tag), node);
    return out;
}

// Whether a has everything b has. A note has another one it starts with. No repeat and no
// exceptions say something too, so those have to be the same. When an event is and whether it's
// private are always there.
bool Covers(const Details& a, const Details& b, PimKind kind) {
    const auto tags = LegacyBody(kind);
    if (kind == PimKind::calendar)
        for (const auto tag : {T(pageCalendar, cal::Recurrence), T(pageCalendar, cal::Exceptions)})
            if (a.count(tag) != b.count(tag)) return false;
    return std::all_of(b.begin(), b.end(), [&](const auto& detail) {
        const auto at = a.find(detail.first);
        if (at == a.end()) return false;
        if (detail.first == T(tags.page, tags.body)) return at->second.text.compare(0, detail.second.text.size(), detail.second.text) == 0;
        return EncodeWbxml(at->second) == EncodeWbxml(detail.second);
    });
}

// True when an item has something a record has no room for or never had: an occurrence that was
// changed, or more phone numbers.
bool HoldsMore(const WbxmlNode& data, const PimRecord& r) {
    if (r.kind == PimKind::calendar && r.extras.count(pimMovedKey)) return false;
    if (const auto* list = r.kind == PimKind::calendar ? data.Find(pageCalendar, cal::Exceptions) : nullptr)
        return std::any_of(list->children.begin(), list->children.end(), [](const WbxmlNode& item) { return item.Text(pageCalendar, cal::Deleted) != "1"; });
    if (r.kind != PimKind::contacts) return false;
    std::set<Tag> places;
    for (const auto& [slot, tag] : PhonePlaces(r)) places.insert(tag);
    for (int label = 0; label < 8; ++label)
        for (const auto tag : PhoneTags(label))
            if (!data.Text(uint8_t(tag >> 8), uint8_t(tag)).empty() && !places.count(tag)) return true;
    return false;
}

// Which side has everything the other has.
enum class Fuller { both, profile, device, neither };

// Compares a whole item from the device with the record it can be. What the device doesn't
// support, and the rest of a note it cut short, count as the same. The start of a note that isn't
// here can't be taken as the whole one, so then neither side is fuller.
Fuller Compare(const WbxmlNode& data, const PimRecord& record, const Zone& zone, const SupportedFields& supported) {
    // Both as the device writes them, which has fewer priorities and reminder times.
    PimRecord ours = record;
    DropOldRtf(ours);
    if (CutBeyond(data, ours)) return Fuller::neither;
    ApplyItemFields(ItemData(record, zone, false), ours, zone, {});
    PimRecord theirs = ours;
    ApplyWhole(data, theirs, zone, supported);
    const auto tags = LegacyBody(record.kind);
    const auto updates = [&](uint8_t tag) { return Updates(data, tags.page, tag, supported); };
    if (!updates(tags.rtf)) {
        for (const char* name : {"airsyncRtf", "airsyncRtfBodyHash"}) StoreField(theirs, name, Field(ours, name));
        if (!updates(tags.body)) StoreField(theirs, "note", Field(ours, "note"));
    }
    if (record.kind == PimKind::contacts && !updates(ct::Picture)) StoreField(theirs, "airsyncPicture", Field(ours, "airsyncPicture"));
    if (record.kind == PimKind::calendar && updates(cal::Exceptions) && !data.Find(pageCalendar, cal::Exceptions))
        theirs.fields.erase("exceptions");
    theirs = PimAsSaid(std::move(theirs), record);
    if (HoldsMore(data, theirs)) return Fuller::neither;
    const auto here = DetailsOf(ours, zone), there = DetailsOf(theirs, zone);
    const bool profile = Covers(here, there, record.kind), device = Covers(there, here, record.kind);
    return profile ? device ? Fuller::both : Fuller::profile : device ? Fuller::device : Fuller::neither;
}

std::string ItemId(const FolderInfo& folder, int64_t recordId) { return std::string(folder.id) + ":" + std::to_string(recordId); }
int64_t RecordIdOf(const FolderInfo& folder, const std::string& serverId) {
    const std::string prefix = std::string(folder.id) + ":";
    if (serverId.compare(0, prefix.size(), prefix) != 0) return 0;
    const auto rest = serverId.substr(prefix.size());
    return Digits(rest) ? std::stoll(rest) : 0;
}

// One transaction; rolled back unless committed. Not nested: AirSyncServer opens one for each
// request, so a request is applied whole or not at all. durable: on the disk once it's committed.
class Change {
   public:
    explicit Change(SyncProfile& profile, bool durable = false) : profile(profile) {
        std::string error;
        if (!profile.BeginPimChange(error, durable)) throw std::runtime_error(error);
    }
    ~Change() {
        if (active) profile.RollBackPimChange();
    }
    void Commit() {
        std::string error;
        if (!profile.CommitPimChange(error)) throw std::runtime_error(error);
        active = false;
    }

   private:
    SyncProfile& profile;
    bool active{true};
};

// Thrown to undo a request whose questions have to be answered first.
struct Unanswered {};

constexpr char heldCodec[] = "airsync-2.5";  // then the Supported list as airsync-supported has it

// A later change over an earlier one of the same item, both as the device sent them. What the later one leaves out
// because it didn't change comes from the earlier.
WbxmlNode Fold(const WbxmlNode& earlier, const WbxmlNode& later, PimKind kind, const SupportedFields& supported) {
    const auto tags = LegacyBody(kind);
    const auto isBody = [&](const WbxmlNode& n) {
        return n.page == tags.page && (n.tag == tags.body || (tags.size && n.tag == tags.size) || n.tag == tags.truncated || n.tag == tags.rtf);
    };
    const auto isPicture = [&](const WbxmlNode& n) { return kind == PimKind::contacts && n.page == tags.page && n.tag == ct::Picture; };
    WbxmlNode out = later;
    // The start of a note says nothing about the rest of it.
    if (NoteCut(later, tags) && std::any_of(earlier.children.begin(), earlier.children.end(), isBody))
        out.children.erase(std::remove_if(out.children.begin(), out.children.end(), isBody), out.children.end());
    const bool body = std::any_of(out.children.begin(), out.children.end(), isBody);
    const bool attachmentOnly = !supported && std::all_of(later.children.begin(), later.children.end(),
                                                          [&](const WbxmlNode& n) { return isBody(n) || isPicture(n); });
    for (const auto& n : earlier.children) {
        if (later.Find(n.page, n.tag) && !isBody(n)) continue;
        const bool exceptions = kind == PimKind::calendar && n.page == pageCalendar && n.tag == cal::Exceptions;
        const bool stays = isBody(n) ? !body : isPicture(n) || attachmentOnly || !Updates(later, n.page, n.tag, supported) ||
                                                   (exceptions && later.Find(pageCalendar, cal::Recurrence));
        if (stays) out.children.push_back(n);
    }
    return out;
}

void Must(bool ok, const std::string& error) {
    if (!ok) throw std::runtime_error(error.empty() ? "Could not update sync profile" : error);
}

// One collection of one Sync request, inside the request's transaction. With an overwrite
// action the side that wins replaces the other, as the Palm PIM sync does: desktop overwrites
// sends every profile record again and removes the device's own adds, device overwrites takes
// every device change and puts the device's last view back over profile edits.
//
// Kept in the profile under the folder's scope, beside the links:
// - airsync-resend: linked records to send again whatever their revision (a time zone change,
//   desktop overwrites). The link revision stays the base the device last saw.
// - airsync-unconfirmed: "<key>:<ids>", records sent as Adds the device hasn't named since, and
//   the SyncKey of the answer that last sent one. After a new partnership the device uploads
//   its own copies of them; a copy matching one is dropped again, as both sides have it.
// - airsync-before: "<key>|...|<answer key>", the SyncKey the last answer was sent for, the state
//   as it was before that answer and the answer's own SyncKey. The links it changed are under
//   "<scope>/before" (revision -1: no link) and the ones the device's own commands made under
//   "<scope>/commanded". The device has the answer once it posts the new key. If it posts the
//   old key again the answer was lost: the state goes back and the request is answered afresh.
//   0.23.0 moves the SyncKey on without this, and then it is dropped with what else is known of
//   lost and confirmed answers.
// - airsync-lost: the SyncKey of the answer that replaced a lost one. "<scope>/lost" has the
//   links those commands made in the lost one, so a command sent again finds the
//   same record (revision -1: a Delete the profile's record won over). The item can have
//   changed on the device since, so a Change or Delete is compared with that link too.
// - airsync-commanded-clients, airsync-lost-clients: "<id>:<ClientId>,..." of the Adds in those.
//   WM5 keeps an item's ClientId until it has the answer.
// - airsync-former: "0|<ids>", while the device starts again from SyncKey 0 and uploads
//   its items. "<scope>/former" has the links from before, so an item that is only old on one
//   side finds its record instead of making a second one; ids are the ones already found.
// - airsync-older: "1" while the device's items may be older than its links or typed in again:
//   it posted an earlier key or folder list key, as an older session does, or got a new
//   partnership after a reset.
// - "<scope>/owed": records with an edit from an uploaded copy the device was told to drop. The
//   item it keeps is older until it has been sent that edit.
// - "<scope>/over": links from before the profile's edits that were sent in this sync. The device
//   sends its own changes after it has fetched those, and one to the same item is a conflict.
// - airsync-held: the last key an estimate request showed the device has.
// - pim_held has the device's changes that wait for a decision. The answer said they were taken, so the device
//   doesn't send them again, and each keeps its ServerId. An add's is the id of a deleted record made for it.
//   A possible match is an edit with base revision 0. If the device has both copies, it's an add with the
//   other record's id in recordId. Nothing about either goes out until the question is settled.
// - airsync-held-away: ids of those the device may not have as they are: it started again from 0, or the
//   answer that took them was lost. It can send them again, so they wait until its upload is over.
// - frondly-held-<id>: from Frondly before changes were kept here: the device changed or deleted this item and that
//   was put off. The device is told to start again from 0, which shows how its items differ, and nothing goes
//   out until every one of these is settled. airsync-marks-checked is "1" once it did.
class CollectionSync {
   public:
    CollectionSync(SyncProfile& profile, const std::string& deviceKey, const FolderInfo& folder, AirSyncCounts& counts,
                   std::string& timeZone, PimAction action, bool& overwriteQueued, AirSyncReview& review)
        : profile(profile), folder(folder), scope("airsync:" + deviceKey + "/" + folder.className),
          zoneKey("airsync:" + deviceKey), counts(counts), timeZone(timeZone), zone(timeZone), action(action),
          overwriteQueued(overwriteQueued), review(review), rule(review.judge->Rule(folder.kind)),
          ruled(rule || review.judge->previewAll) {}

    enum class Outcome { none, confirmed, lost, stale };

    // Fills the response collection. Returns false when there is more to send.
    bool Run(const WbxmlNode& request, WbxmlNode& response, bool durableReply) {
        const auto key = request.Text(pageAirSync, as::SyncKey, "0");
        const auto stored = profile.DeviceValue(scope, "airsync-synckey");
        response.Add(pageAirSync, as::Class, folder.className);
        std::string error;
        LoadState();
        if (key == "0") {
            // WM5 can fetch the profile first. Let it upload its own items before offering any new copies.
            if (review.uploadFirst && action == PimAction::synchronize && !profile.PimRecords(folder.kind).empty()) {
                review.collecting.insert(folder.kind);
                Must(profile.SetDeviceValue(scope, "airsync-collecting", "1", &error), error);
            }
            // A new start: the device keeps no links from earlier syncs in this folder.
            if (profile.DeviceValue(scope, "airsync-held") == stored) {
                ClearLinks("/before", before);
                base.clear();
            }
            // The keys count from 1 again, so this one could be reached a second time.
            Must(profile.SetDeviceValue(scope, "airsync-held", "", &error), error);
            // Without word of the last answer, the device may have the items it added or not.
            const bool sure = base.empty();
            std::vector<PimLink> added;
            for (const auto& [id, link] : before)
                if (const auto it = links.find(id); link.revision < 0 && it != links.end()) added.push_back(it->second);
            if (!sure) RollBack();
            for (const auto& link : added) links.emplace(link.recordId, link);
            ClearLost();
            ClearLinks("/owed", owed);
            ClearLinks("/over", over);
            // An item not found yet keeps the link from the first start: the device has that version.
            for (const auto& [id, link] : links) {
                if (!former.count(id) || found.count(id)) {
                    SaveLink("/former", link);
                    former[id] = link;
                    found.erase(id);
                }
                Must(profile.RemovePimLink(scope, link.guestId, error), error);
            }
            links.clear();
            resend.clear();
            unconfirmed.clear();
            unconfirmedKey = lostKey = 0;
            Must(profile.SetDeviceValue(scope, "airsync-synckey", "1", &error), error);
            std::string fields;
            // A prefix distinguishes an explicitly empty Supported list from omission.
            if (const auto* list = request.Find(pageAirSync, as::Supported)) {
                std::set<int64_t> tags;
                for (const auto& child : list->children) tags.insert(T(child.page, child.tag));
                fields = ":" + FormatIds(tags);
            }
            Must(profile.SetDeviceValue(scope, "airsync-supported", fields, &error), error);
            for (auto& [id, row] : held) {
                away.insert(id);
                row.syncKey.clear();
                Must(profile.SaveHeldChange(scope, row, error), error);
            }
            if (!marks.empty()) Must(profile.SetDeviceValue(scope, "airsync-marks-checked", "1", &error), error);
            SaveState();
            response.Add(pageAirSync, as::SyncKey, "1");
            response.Add(pageAirSync, as::CollectionId, folder.id);
            response.Add(pageAirSync, as::Status, "1");
            return false;
        }
        if (!Current(key, stored) || Unchecked()) {
            // An empty, garbled or stale key, or none stored: the device starts again from 0.
            outcome = Outcome::stale;
            NoteOlder(key, stored);
            response.Add(pageAirSync, as::SyncKey, "0");
            response.Add(pageAirSync, as::CollectionId, folder.id);
            response.Add(pageAirSync, as::Status, "3");
            return false;
        }
        const int64_t current = std::stoll(key);
        // Always a new key, so a late copy of a lost answer can't pass for this one.
        next = std::stoll(stored) + 1;
        if (key == stored) {
            if (!base.empty()) outcome = Outcome::confirmed;
            for (auto it = owed.begin(); it != owed.end();) {
                const auto id = (it++)->first;
                if (!Owed(id, links, resend)) ForgetOwed(id);
            }
        } else {
            outcome = Outcome::lost;
            RollBack();
            lostKey = next;
        }
        Snapshot(key);
        requestKey = key;
        response.Add(pageAirSync, as::SyncKey, std::to_string(next));
        response.Add(pageAirSync, as::CollectionId, folder.id);
        response.Add(pageAirSync, as::Status, "1");

        const auto fields = profile.DeviceValue(scope, "airsync-supported");
        supported = SupportedOf(fields);
        codec = heldCodec + fields;
        QueueOverwrite();

        const auto* commands = request.Find(pageAirSync, as::Commands);
        bool adds = false;
        if (commands)
            for (const auto& command : commands->children)
                if (command.tag == as::Add) {
                    adds = true;
                    clientIds.insert(command.Text(pageAirSync, as::ClientId));
                }
        const bool uploaded = !adds && current > std::max(unconfirmedKey, lostKey) && current > 2;
        // A request with no adds after the one that followed the last server Adds: the device's
        // first upload is over.
        if (!adds && current > std::max(unconfirmedKey, lostKey)) {
            unconfirmed.clear();
            // The device can start its upload with either of the first two keys.
            if (current > 2) Must(profile.SetDeviceValue(scope, "airsync-older", "", &error), error);
        }
        // The same for commands the device could still send again.
        if (!commands && current > lostKey) ClearLost();

        WbxmlNode replies(pageAirSync, as::Responses);
        if (commands && (clientIds.size() > 1 || !former.empty() || !away.empty())) CountNames(*commands);
        AskRemovals(commands, uploaded);
        if (commands)
            for (const auto& command : commands->children) {
                Client(command, replies);
                said.insert(RecordIdOf(folder, command.Text(pageAirSync, as::ServerId)));
            }
        if (uploaded) CheckMarks();
        ReviewHeld(uploaded);
        if (uploaded) {
            ClearMarks();
            // Held changes were still read with these.
            ClearLinks("/former", former);
            found.clear();
        }

        bool more = false;
        WbxmlNode out(pageAirSync, as::Commands);
        for (const auto& serverId : dropped) {
            out.Add(pageAirSync, as::Delete).Add(pageAirSync, as::ServerId, serverId);
            ++sent.deleted;
        }
        const bool getChanges = request.Find(pageAirSync, as::GetChanges) != nullptr;
        if (getChanges) {
            const int window = std::clamp(Number(request.Text(pageAirSync, as::WindowSize), 100), 1, 512);
            more = Server(out, window, BodyLimit(request), durableReply);
        }
        // The device gets everything here before it sends its own commands again.
        if (more && (!lost.empty() || !away.empty())) lostKey = next;
        Must(profile.SetDeviceValue(scope, "airsync-synckey", std::to_string(next), &error), error);
        SaveState();
        if (!replies.children.empty()) response.children.push_back(std::move(replies));
        // Ahead of Commands, the order MS-ASCMD lists the elements in.
        if (more) response.Add(pageAirSync, as::MoreAvailable);
        if (!out.children.empty()) response.children.push_back(std::move(out));
        return !more && getChanges;
    }

    // What became of the answer before this request, and what this one sends the device.
    Outcome Before() const { return outcome; }
    const AirSyncCounts& Sent() const { return sent; }
    // For the receipts, once the request is committed: what was done to the profile, and what's in this answer.
    const SyncReceipt& Done() const { return done; }
    const std::set<int64_t>& Crossed() const { return crossed; }
    const std::vector<SyncReceipt::Touched>& Given() const { return given; }

    // What would go to the device and what's held, for a plan. The transaction isn't kept.
    void Plan() {
        LoadState();
        next = 1;
        supported = SupportedOf(profile.DeviceValue(scope, "airsync-supported"));
        QueueOverwrite();
        AskRemovals(nullptr, false);
        ReviewHeld(false);
        WbxmlNode out(pageAirSync, as::Commands);
        Server(out, INT_MAX, std::string::npos, false);
    }

    // Server changes waiting for a device with this SyncKey.
    int Pending(const std::string& key) {
        LoadState();
        QueueOverwrite();
        SaveState();
        const auto stored = profile.DeviceValue(scope, "airsync-synckey");
        // Without anything to get, WM5 wouldn't send the Sync that tells it to start again.
        const bool restart = Digits(key) && key != "0" && (!Current(key, stored) || Unchecked());
        outcome = restart ? Outcome::stale : key == stored ? Outcome::confirmed : key == base ? Outcome::lost : Outcome::none;
        if (restart) NoteOlder(key, stored);
        std::string error;
        if (outcome == Outcome::confirmed && !base.empty())
            Must(profile.SetDeviceValue(scope, "airsync-held", key, &error), error);
        const bool again = outcome == Outcome::lost;
        int count = 0;
        // Those that weren't asked about in this connection need a Sync to come up in.
        for (const auto& [id, row] : held)
            if (const auto local = profile.FindPimRecord(id)) count += !review.answers.count(KeyOf(row, *local));
        for (const auto id : marks) count += !held.count(id);
        if (action == PimAction::handheldOverwrites) {
            for (const auto& [id, link] : owed) count += Owed(id, again && before.count(id) ? before : links, again ? beforeResend : resend);
            return restart ? std::max(count, 1) : count;
        }
        for (const auto& record : profile.PimRecords(folder.kind, true)) {
            int64_t revision = -1;
            if (const auto link = links.find(record.id); link != links.end()) revision = link->second.revision;
            if (const auto link = before.find(record.id); again && link != before.end()) revision = link->second.revision;
            const bool gone = record.deleted || record.archived;
            if (Paused(record.id) || KeptBack(record, gone, revision)) continue;
            if (revision < 0) count += !gone && ItemView(record, zone).has_value();
            else count += record.revision != revision || (again ? beforeResend : resend).count(record.id);
        }
        return restart ? std::max(count, 1) : count;
    }

   private:
    // The device has this folder's state as of the last answer, or of the one before if that was lost.
    bool Current(const std::string& key, const std::string& stored) const {
        return Digits(key) && Digits(stored) && (key == stored || key == base);
    }

    // Frondly put changes off here and the device hasn't started again since.
    bool Unchecked() { return !marks.empty() && profile.DeviceValue(scope, "airsync-marks-checked").empty(); }

    void NoteOlder(const std::string& key, const std::string& stored) {
        std::string error;
        if (Digits(key) && Digits(stored) && std::stoll(key) < std::stoll(stored))
            Must(profile.SetDeviceValue(scope, "airsync-older", "1", &error), error);
    }

    static std::pair<int64_t, std::set<int64_t>> ParseKeyed(const std::string& text) {
        const auto colon = text.find(':');
        if (colon == std::string::npos || !Digits(text.substr(0, colon))) return {};
        return {std::stoll(text.substr(0, colon)), ParseIds(text.substr(colon + 1))};
    }
    static std::string FormatKeyed(int64_t key, const std::set<int64_t>& ids) {
        return ids.empty() ? std::string() : std::to_string(key) + ":" + FormatIds(ids);
    }

    std::map<int64_t, PimLink> ReadLinks(const std::string& part) {
        std::string error;
        std::map<int64_t, PimLink> out;
        for (auto& link : profile.PimLinks(scope + part, error)) out.emplace(link.recordId, link);
        Must(error.empty(), error);
        return out;
    }
    void SaveLink(const std::string& part, const PimLink& link) {
        std::string error;
        Must(profile.SavePimLink(scope + part, link, error), error);
    }
    void ClearLinks(const std::string& part, std::map<int64_t, PimLink>& from) {
        std::string error;
        for (const auto& [id, link] : from) Must(profile.RemovePimLink(scope + part, link.guestId, error), error);
        from.clear();
    }

    void ClearLost() {
        ClearLinks("/lost", lost);
        lostClients.clear();
    }
    void ForgetLost(int64_t id) {
        std::string error;
        if (lost.erase(id)) Must(profile.RemovePimLink(scope + "/lost", uint32_t(id), error), error);
        lostClients.erase(id);
    }

    // True while the device has an older version of a record than the one it uploaded, or lacks
    // the note or picture kept here.
    bool Owed(int64_t id, const std::map<int64_t, PimLink>& from, const std::set<int64_t>& queued) const {
        const auto version = owed.find(id);
        const auto link = from.find(id);
        return version != owed.end() && link != from.end() && link->second.revision < version->second.revision + int(queued.count(id));
    }
    void SendBack(const PimRecord& record) {
        resend.insert(record.id);
        SetOwed(LinkTo(record));
    }
    void SetOwed(const PimLink& link) {
        SaveLink("/owed", link);
        owed[link.recordId] = link;
    }
    void ForgetOwed(int64_t id) {
        std::string error;
        if (owed.erase(id)) Must(profile.RemovePimLink(scope + "/owed", uint32_t(id), error), error);
    }

    static std::map<int64_t, std::string> ParseClients(const std::string& text) {
        std::map<int64_t, std::string> out;
        for (size_t from = 0; from < text.size();) {
            const auto end = std::min(text.find(',', from), text.size());
            const auto colon = text.find(':', from);
            if (colon < end && Digits(text.substr(from, colon - from)))
                out[std::stoll(text.substr(from, colon - from))] = text.substr(colon + 1, end - colon - 1);
            from = end + 1;
        }
        return out;
    }
    static std::string FormatClients(const std::map<int64_t, std::string>& clients) {
        std::string out;
        for (const auto& [id, client] : clients) out += (out.empty() ? "" : ",") + std::to_string(id) + ":" + client;
        return out;
    }

    void LoadState() {
        links = ReadLinks("");
        before = ReadLinks("/before");
        lost = ReadLinks("/lost");
        former = ReadLinks("/former");
        owed = ReadLinks("/owed");
        over = ReadLinks("/over");
        std::string failed;
        for (auto& row : profile.HeldChanges(scope, failed)) {
            for (auto candidate : CandidatesOf(row)) candidates.insert(candidate);
            held.emplace(row.guestId, std::move(row));
        }
        for (const auto id : ParseIds(profile.DeviceValue(scope, "airsync-held-away")))
            if (held.count(id)) away.insert(id);
        constexpr char mark[] = "frondly-held-";
        for (const auto& name : profile.DeviceValueNames(scope, mark, failed))
            if (const auto id = name.substr(sizeof(mark) - 1); Digits(id)) marks.insert(std::stoll(id));
        Must(failed.empty(), failed);
        const auto start = profile.DeviceValue(scope, "airsync-former");
        found = start.size() > 2 ? ParseIds(start.substr(2)) : std::set<int64_t>();
        commanded = ReadLinks("/commanded");
        commandedClients = ParseClients(profile.DeviceValue(scope, "airsync-commanded-clients"));
        lostClients = ParseClients(profile.DeviceValue(scope, "airsync-lost-clients"));
        resend = ParseIds(profile.DeviceValue(scope, "airsync-resend"));
        std::tie(unconfirmedKey, unconfirmed) = ParseKeyed(profile.DeviceValue(scope, "airsync-unconfirmed"));
        const auto key = profile.DeviceValue(scope, "airsync-lost");
        lostKey = Digits(key) ? std::stoll(key) : 0;
        std::vector<std::string> parts;
        const auto text = profile.DeviceValue(scope, "airsync-before");
        for (size_t from = 0; from <= text.size();) {
            const auto bar = std::min(text.find('|', from), text.size());
            parts.push_back(text.substr(from, bar - from));
            from = bar + 1;
        }
        const auto stored = profile.DeviceValue(scope, "airsync-synckey");
        if ((parts.size() == 5 ? parts[4] : std::string()) != stored) {
            ClearLinks("/before", before);
            ClearLinks("/commanded", commanded);
            commandedClients.clear();
            ClearLost();
            ClearLinks("/owed", owed);
            lostKey = 0;
            std::string error;
            Must(profile.SetDeviceValue(scope, "airsync-held", "", &error), error);
        } else if (parts.size() == 5 && Digits(parts[0])) {
            base = parts[0];
            beforeResend = ParseIds(parts[1]);
            std::tie(beforeUnconfirmedKey, beforeUnconfirmed) = ParseKeyed(parts[2]);
            beforeFound = ParseIds(parts[3]);
        }
    }

    void SaveState() {
        std::string error;
        const auto set = [&](const char* name, const std::string& value) {
            Must(profile.SetDeviceValue(scope, name, value, &error), error);
        };
        set("airsync-resend", FormatIds(resend));
        set("airsync-unconfirmed", FormatKeyed(unconfirmedKey, unconfirmed));
        set("airsync-commanded-clients", FormatClients(commandedClients));
        set("airsync-lost-clients", FormatClients(lostClients));
        set("airsync-lost", lostKey ? std::to_string(lostKey) : std::string());
        // The answer's key is stored before this.
        set("airsync-before", base + "|" + FormatIds(beforeResend) + "|" + FormatKeyed(beforeUnconfirmedKey, beforeUnconfirmed) +
                                  "|" + FormatIds(beforeFound) + "|" + profile.DeviceValue(scope, "airsync-synckey"));
        set("airsync-held-away", FormatIds(away));
        set("airsync-former", former.empty() ? std::string() : "0|" + FormatIds(found));
    }

    // Starts the record of what this answer changes.
    void Snapshot(const std::string& key) {
        ClearLinks("/before", before);
        base = key;
        beforeResend = resend;
        beforeFound = found;
        beforeUnconfirmed = unconfirmed;
        beforeUnconfirmedKey = unconfirmedKey;
        ClearLinks("/commanded", commanded);
        commandedClients.clear();
    }

    // Puts the state back to before the last answer.
    void RollBack() {
        std::string error;
        // The device hasn't heard what became of these, so it sends them again.
        for (const auto& [id, row] : held)
            if (row.syncKey == base) away.insert(id);
        for (const auto& [id, link] : commanded) {
            SaveLink("/lost", link);
            lost[id] = link;
            lostClients.erase(id);
        }
        for (const auto& [id, client] : commandedClients) lostClients[id] = client;
        ClearLinks("/commanded", commanded);
        commandedClients.clear();
        for (const auto& [id, link] : before) {
            if (link.revision < 0) {
                Must(profile.RemovePimLink(scope, uint32_t(id), error), error);
                links.erase(id);
            } else {
                SaveLink("", link);
                links[id] = link;
            }
        }
        resend = beforeResend;
        found = beforeFound;
        unconfirmed = beforeUnconfirmed;
        unconfirmedKey = beforeUnconfirmedKey;
        ClearLinks("/before", before);
        beforeResend.clear();
        beforeFound.clear();
        beforeUnconfirmed.clear();
        base.clear();
    }

    // Keeps a link as it was before this answer.
    void Keep(int64_t id) {
        if (before.count(id)) return;
        const auto link = links.find(id);
        const auto entry = link != links.end() ? link->second : PimLink{uint32_t(id), id, -1, {}};
        SaveLink("/before", entry);
        before[id] = entry;
    }

    void SetLink(const PimLink& link) {
        Keep(link.recordId);
        ForgetOver(link.recordId);
        SaveLink("", link);
        links[link.recordId] = link;
        resend.erase(link.recordId);
    }

    void Resend(int64_t id) {
        resend.insert(id);
        beforeResend.insert(id);
    }

    // A record one of the device's commands settled, with its link right after it.
    void Commanded(int64_t id, const std::string& clientId = {}) {
        const auto link = links.find(id);
        const auto entry = link != links.end() ? link->second : PimLink{uint32_t(id), id, -1, {}};
        SaveLink("/commanded", entry);
        commanded[id] = entry;
        if (Digits(clientId)) commandedClients[id] = clientId;
        ForgetLost(id);
        // An item that is back on the device isn't deleted there.
        if (const auto row = held.find(id); !clientId.empty() && row != held.end() && row->second.op == PimHeld::Op::remove) DropHeld(id);
    }

    // Desktop overwrites: every linked record goes to the device again, once per connection.
    void QueueOverwrite() {
        if (action != PimAction::desktopOverwrites || overwriteQueued) return;
        for (const auto& [id, link] : links) Resend(id);
        overwriteQueued = true;
    }

    // A calendar item carries the device's time zone; keep the latest for later conversions.
    const Zone& Learn(const WbxmlNode& data) {
        const auto text = data.Text(pageCalendar, cal::TimeZone);
        if (text.empty() || text == timeZone || !Zone(text).Valid() || Zone(text).SameRules(zone)) return zone;
        timeZone = text;
        zone = Zone(text);
        if (!formerViews.empty()) ReadFormer();
        std::string error;
        Must(profile.SetDeviceValue(zoneKey, "airsync-timezone", text, &error), error);
        // Items sent with the earlier zone go again with the right times. This is only needed
        // when the zone couldn't be read from the device's registry at connect.
        for (const auto& [id, link] : links) Resend(id);
        return zone;
    }

    void Reply(WbxmlNode& replies, uint8_t command, const std::string& clientId, const std::string& serverId,
               const char* status) {
        auto& reply = replies.Add(pageAirSync, command);
        if (!clientId.empty()) reply.Add(pageAirSync, as::ClientId, clientId);
        if (!serverId.empty()) reply.Add(pageAirSync, as::ServerId, serverId);
        reply.Add(pageAirSync, as::Status, status);
    }

    // The link keeps the device's view of the record (its ApplicationData as WBXML in base64),
    // so a device overwrite can put it back after profile edits.
    void Remember(const PimRecord& record) {
        SetLink(LinkTo(record));
    }

    void ForgetOver(int64_t id) {
        std::string error;
        if (over.erase(id)) Must(profile.RemovePimLink(scope + "/over", uint32_t(id), error), error);
    }
    void Forget(int64_t recordId, std::string& error) {
        Keep(recordId);
        ForgetOver(recordId);
        Must(profile.RemovePimLink(scope, uint32_t(recordId), error), error);
        links.erase(recordId);
        resend.erase(recordId);
        unconfirmed.erase(recordId);
    }

    bool ReadView(const PimLink& link, WbxmlNode& view) {
        Bytes bytes;
        std::string error;
        return !link.guestHash.empty() && Unbase64(link.guestHash, bytes) &&
               DecodeWbxml(bytes.data(), bytes.size(), view, error);
    }

    bool RecoverPhones(PimRecord& record, const PimLink& link) {
        WbxmlNode view;
        return record.kind == PimKind::contacts && ReadView(link, view) && RecoverPhoneTags(record, view);
    }

    // An empty element clears a field that was present in the device's last view.
    void ClearRemovedFields(WbxmlNode& data, const PimLink& link) {
        WbxmlNode view;
        if (!ReadView(link, view)) return;
        const auto tags = LegacyBody(folder.kind);
        const auto removed = [&](uint8_t tag) { return view.Find(tags.page, tag) && !data.Find(tags.page, tag); };
        if (removed(tags.body)) {
            auto at = data.children.end();
            if (folder.kind == PimKind::calendar) at = data.children.begin() + 2;
            if (folder.kind == PimKind::tasks) at = data.children.begin();
            data.children.emplace(at, tags.page, tags.body);
        }
        if (removed(tags.rtf)) WriteRtf(data, tags, {});
        if (folder.kind == PimKind::contacts) {
            for (const auto& map : contactText)
                if (IsDate(map) && removed(map.tag)) data.Add(map.page, map.tag);
            if (removed(ct::Picture)) data.Add(tags.page, ct::Picture);
            for (int label = 0; label < 8; ++label)
                for (const auto tag : PhoneTags(label)) {
                    const auto page = uint8_t(tag >> 8), token = uint8_t(tag);
                    if (view.Find(page, token) && !data.Find(page, token)) data.Add(page, token);
                }
        }
    }

    // The record a view describes, for comparing with what the device sends.
    std::optional<PimRecord> ViewRecord(const PimLink& link) {
        WbxmlNode view;
        if (link.revision < 0 || !ReadView(link, view)) return std::nullopt;
        PimRecord record;
        record.id = link.recordId;
        record.kind = folder.kind;
        try {
            ApplyItem(view, record, zone, true);
        } catch (const std::exception&) {
            return std::nullopt;
        }
        return record;
    }

    // True when a Change says only what the device already had at this link.
    bool Repeats(const WbxmlNode& data, const PimLink& link) {
        const auto had = ViewRecord(link);
        if (!had) return false;
        PimRecord now = *had;
        try {
            ApplyChange(data, now, zone, supported);
        } catch (const std::exception&) {
            return false;
        }
        const auto hash = ItemHash(now, zone);
        return hash && hash == ItemHash(*had, zone);
    }

    // The record an Add in a lost answer made from this item.
    std::optional<int64_t> LostAdd(const std::string& clientId, const std::string& hash) {
        std::optional<int64_t> same;
        for (const auto& [id, link] : lost) {
            const auto client = lostClients.find(id);
            const bool own = client != lostClients.end() && client->second == clientId;
            // Its own can be linked: the item it was dropped for.
            if (!own && (links.count(id) || same)) continue;
            // Another item in this request is the one that made it.
            if (!own && client != lostClients.end() && clientIds.count(client->second)) continue;
            const auto had = ViewRecord(link);
            if (had && ComparedHash(*had, zone) == hash) same = id;
        }
        return same;
    }

    // The same for an item that has changed on the device since. An older session put back can
    // use the ClientId for something else, so the item has to look like the one it was.
    std::optional<int64_t> EditedLostAdd(const std::string& clientId, const PimRecord& item) {
        for (const auto& [id, client] : lostClients) {
            const auto link = lost.find(id);
            if (client != clientId || link == lost.end()) continue;
            const auto had = ViewRecord(link->second);
            if (had && ((!Name(item).empty() && Name(*had) == Name(item)) || Alike(*had, item, zone))) return id;
        }
        return std::nullopt;
    }

    // The device's own command for this record in a lost answer is what it last had. An Add dropped
    // for the record was another item there.
    PimLink Base(int64_t id) const {
        const auto again = lost.find(id);
        if (again != lost.end() && again->second.revision >= 0 && !lostClients.count(id)) return again->second;
        const auto was = over.find(id);
        return was != over.end() ? was->second : links.at(id);
    }

    PimLink LinkTo(const PimRecord& record) const {
        const auto view = ItemView(record, zone);
        return {uint32_t(record.id), record.id, record.revision, view ? Base64(*view) : std::string()};
    }

    // Drops an uploaded copy of a record the device was already sent, once the record has what
    // the copy had. The link to that record version finds it if the copy comes again.
    void DropCopy(const PimLink& link, const std::string& clientId, const std::string& droppedId) {
        const auto id = link.recordId;
        unconfirmed.erase(id);
        Found(id);
        dropped.push_back(droppedId);
        ForgetLost(id);
        SaveLink("/commanded", link);
        commanded[id] = link;
        if (Digits(clientId)) commandedClients[id] = clientId;
        SetOwed(link);
    }

    // Puts a whole uploaded item over its record. What the item leaves out was removed on the
    // device, unless it is an older copy or was typed in again. Then a note or picture stays here,
    // and the result is true: it has to go back.
    bool ApplyUpload(const WbxmlNode& data, PimRecord& record) {
        auto whole = record;
        ApplyWhole(data, whole, zone, supported);
        if (profile.DeviceValue(scope, "airsync-older").empty()) record = whole;
        else ApplyChange(data, record, zone, supported);
        return ItemHash(record, zone) != ItemHash(whole, zone);
    }

    // Links an item from the device to the record it was. When that hasn't changed since but its
    // times differ, they were sent before the device's zone was known, so it goes again.
    void Relink(const PimLink& link, const std::string& hash) {
        SetLink(link);
        const auto local = profile.FindPimRecord(link.recordId);
        if (local && !local->deleted && local->revision == link.revision && ComparedHash(*local, zone) != hash) Resend(link.recordId);
    }

    // Drops the device's copy of a record it was sent, when the copy has the start of a note and the
    // record none: that text is kept. False when it can't be.
    bool TakeCutNote(const WbxmlNode& data, PimRecord& record, const std::string& clientId, const std::string& droppedId) {
        const auto tags = LegacyBody(record.kind);
        const auto sent = data.Text(tags.page, tags.body);
        if (Trimmed(sent).empty() || !Trimmed(Field(record, "note")).empty()) return false;
        std::string error;
        const auto was = record;
        StoreField(record, "note", PlainLineEnds(sent));
        if (AskIn(Row(PimHeld::Op::edit, was.id, was.revision, &data), &was, &record, false) != SyncDecision::apply) return record = was, false;
        const auto before = record.revision;
        Must(profile.SavePimRecord(record, error), error);
        Took(before, record);
        DropCopy(LinkTo(record), clientId, droppedId);
        return true;
    }

    void Found(int64_t id) {
        if (former.count(id)) found.insert(id);
    }

    void ReadFormer() {
        formerViews.clear();
        for (const auto& [id, link] : former)
            if (const auto had = ViewRecord(link))
                if (const auto hash = BasicsHash(*had, zone)) formerViews[id] = {*hash, *had};
    }

    bool WasThere(const PimRecord& item, const std::string& basics) const {
        return std::any_of(formerViews.begin(), formerViews.end(), [&](const auto& view) {
            return view.second.first == basics && Matches(view.second.second, item, basics, zone);
        });
    }

    // Takes what the device says of an item both sides have and the record never said. False when it may not: then the
    // record is as it was.
    // holds: whether the caller keeps the change until then.
    bool TakeUnsaid(const PimHeld& row, const PimRecord& item, PimRecord& record, bool holds) {
        if (Dead(record)) return true;
        const auto was = record;
        if (!AddUnsaidPim(item, record)) return true;
        if (AskIn(row, &was, &record, false) != SyncDecision::apply) {
            if (!holds) review.waiting.erase(NameOf(row));
            return record = was, false;
        }
        std::string error;
        Must(profile.SavePimRecord(record, error), error);
        Took(was.revision, record);
        return true;
    }

    // How many of the Adds in this request that aren't an old view have each name.
    void CountNames(const WbxmlNode& commands) {
        ReadFormer();
        for (const auto& command : commands.children) {
            const auto* data = command.tag == as::Add ? command.Find(pageAirSync, as::ApplicationData) : nullptr;
            if (!data) continue;
            PimRecord record;
            record.kind = folder.kind;
            try {
                ApplyItem(*data, record, Learn(*data));
            } catch (const std::exception&) {
                continue;
            }
            const auto basics = BasicsHash(record, zone).value_or("");
            if (!WasThere(record, basics)) ++names[Name(Compared(record))];
            if (clientIds.size() > 1 && !basics.empty()) uploads.emplace(basics, std::move(record));
        }
    }

    // A later upload can be an exact match for this record or its last view.
    bool Reserved(const PimRecord& local) const {
        if (uploads.empty()) return false;
        const auto matches = [&](const PimRecord& record, const std::string& basics) {
            const auto [begin, end] = uploads.equal_range(basics);
            return std::any_of(begin, end, [&](const auto& other) { return Matches(record, other.second, basics, zone); });
        };
        if (matches(local, BasicsHash(local, zone).value_or(""))) return true;
        const auto old = formerViews.find(local.id);
        return old != formerViews.end() && matches(old->second.second, old->second.first);
    }

    // Joins an uploaded item to the record it was linked to before the device started again.
    // Returns the ServerId to answer with, or nothing for an item that becomes a record of its own.
    // That's a conflict when both sides have something the other hasn't.
    std::optional<std::string> Rejoin(const WbxmlNode& data, const PimRecord& item, const std::string& hash, const std::string& basics,
                                      const std::string& clientId, const std::string& droppedId, bool& conflict) {
        std::string error;
        // The device was already sent the record, or it's gone here: the device's own copy goes.
        const auto drop = [&](int64_t id) {
            unconfirmed.erase(id);
            Found(id);
            dropped.push_back(droppedId);
            return droppedId;
        };
        for (const auto& [id, link] : former) {
            const auto view = formerViews.find(id);
            if (found.count(id) || Paused(id) || view == formerViews.end() || view->second.first != basics || !Matches(view->second.second, item, basics, zone)) continue;
            // Unchanged on the device since, so whatever the profile did to it stands.
            auto local = profile.FindPimRecord(id);
            if (!local || ((local->deleted || local->archived) && !ruled)) return drop(id);
            const auto unsaid = Row(PimHeld::Op::edit, id, local->revision, &data, clientId);
            if (links.count(id)) {
                if (!CutBeyond(data, *local)) {
                    const auto revision = local->revision;
                    if (TakeUnsaid(unsaid, item, *local, false) && local->revision != revision) return DropCopy(LinkTo(*local), clientId, droppedId), droppedId;
                    return drop(id);
                }
                if (TakeCutNote(data, *local, clientId, droppedId)) return droppedId;
                conflict = true;
                return std::nullopt;
            }
            // Deleted here: with its link back the deletion goes out as any other.
            const bool same = local->revision == link.revision;
            if (auto held = unsaid; !TakeUnsaid(held, item, *local, true)) {
                held.baseRevision = link.revision;
                SetLink(link);
                Found(id);
                Hold(held);
                return ItemId(folder, id);
            }
            if (same && local->revision != link.revision) Remember(*local);
            else Relink(link, hash);
            Commanded(id, clientId);
            Found(id);
            return ItemId(folder, id);
        }
        // Another version, and which of the two is newer can't be told: the device can have an older
        // session or backup put back. Only when no other item or record of its name could be meant.
        const auto name = Name(Compared(item));
        if (name.empty() || names[name] != 1) return std::nullopt;
        std::optional<PimRecord> match;
        for (const auto& local : profile.PimRecords(folder.kind)) {
            if (local.archived || Name(Compared(local)) != name) continue;
            if (match) return std::nullopt;
            match = local;
        }
        if (!match) return std::nullopt;
        const auto id = match->id;
        const auto was = former.find(id);
        if (was == former.end() || found.count(id) || Paused(id) || Reserved(*match)) return std::nullopt;
        auto fuller = Fuller::neither;
        try {
            fuller = Compare(data, *match, zone, supported);
        } catch (const std::exception&) {
            return std::nullopt;
        }
        // The device never had what was edited here since, so that isn't replaced.
        if (fuller == Fuller::device && was->second.revision != match->revision) fuller = Fuller::neither;
        if (fuller != Fuller::both && marks.count(id)) fuller = Fuller::neither;
        if (fuller == Fuller::neither) {
            conflict = true;
            return Possible(Candidates(item, id), data, item, clientId, droppedId);
        }
        if (fuller == Fuller::device) {
            auto applied = *match;
            DropOldRtf(applied);
            ApplyChange(data, applied, zone, supported);
            auto row = Row(PimHeld::Op::edit, id, match->revision, &data, clientId);
            if (AskIn(row, &*match, &applied, false) != SyncDecision::apply) {
                if (links.count(id)) return std::nullopt;
                SetLink(was->second);
                Found(id);
                Hold(row);
                return ItemId(folder, id);
            }
            const auto before = match->revision;
            *match = applied;
            Must(profile.SavePimRecord(*match, error), error);
            Took(before, *match);
            // When it was already sent, the older version there gets this one as a Change.
            if (links.count(id)) {
                DropCopy(LinkTo(*match), clientId, droppedId);
                return droppedId;
            }
        } else {
            const auto before = match->revision;
            TakeUnsaid(Row(PimHeld::Op::edit, id, before, &data, clientId), item, *match, false);
            if (links.count(id)) {
                if (match->revision == before) return drop(id);
                DropCopy(LinkTo(*match), clientId, droppedId);
                return droppedId;
            }
        }
        if (fuller == Fuller::profile) {
            // No revision is 0, so the profile's goes to the device.
            auto theirs = item;
            theirs.id = id;
            const auto view = ItemView(theirs, zone);
            SetLink({uint32_t(id), id, 0, view ? Base64(*view) : std::string()});
        } else {
            Remember(*match);
        }
        Commanded(id, clientId);
        Found(id);
        return ItemId(folder, id);
    }

    // Puts a view back over a profile record. False when the link has none.
    bool PutBack(PimRecord& record, const PimLink& link, std::string& error) {
        WbxmlNode view;
        if (!ReadView(link, view)) return false;
        PimRecord restored = record;
        try {
            ApplyItem(view, restored, zone, true);
        } catch (const std::exception&) {
            return false;
        }
        restored.deleted = false;
        restored.archived = false;
        const auto before = record.revision;
        Must(profile.SavePimRecord(restored, error), error);
        record = restored;
        Took(before, record);
        return true;
    }

    // Puts the device's last view back over a profile record.
    bool Restore(PimRecord& record, const PimLink& link, std::string& error) {
        if (!PutBack(record, link, error)) return false;
        Remember(record);
        return true;
    }

    // A live profile record with this view that the device may already have: unlinked, as after
    // a new partnership, or just sent as an Add the device hasn't confirmed.
    std::optional<PimRecord> Same(const PimRecord& item, const std::string& basics, bool sent) {
        if (sent) {
            auto ids = unconfirmed;
            ids.insert(found.begin(), found.end());
            for (const auto id : ids) {
                const auto local = profile.FindPimRecord(id);
                if (local && !local->deleted && !local->archived && links.count(id) && Matches(*local, item, basics, zone))
                    return local;
            }
            return std::nullopt;
        }
        for (const auto& local : profile.PimRecords(folder.kind))
            if (!local.archived && !Paused(local.id) && !links.count(local.id) && Matches(local, item, basics, zone)) return local;
        return std::nullopt;
    }

    // A record the device may have kept through a restart or a change of profile.
    // Never use the same candidate for two uploads.
    std::set<int64_t> Candidates(const PimRecord& item, int64_t known = 0) {
        std::set<int64_t> ids;
        if (known) ids.insert(known);
        for (const auto& local : profile.PimRecords(folder.kind)) {
            const auto id = local.id;
            if (Dead(local) || used.count(id) || found.count(id) || Paused(id) || (links.count(id) && !unconfirmed.count(id))) continue;
            if (PossiblePimMatch(local, item) && !Reserved(local)) ids.insert(id);
        }
        return ids;
    }

    // An Add has no base view. Keep the remaining candidate ids in its place.
    static std::set<int64_t> CandidatesOf(const PimHeld& row) {
        if (row.op != PimHeld::Op::add || !row.recordId) return {};
        auto ids = ParseIds(row.baseHash.substr(0, row.baseHash.find('|')));
        ids.insert(row.recordId);
        return ids;
    }

    static void KeepCandidates(PimHeld& row, std::set<int64_t> ids, const std::set<int64_t>& separate) {
        row.recordId = *ids.begin();
        ids.erase(ids.begin());
        row.baseHash = FormatIds(ids) + "|" + FormatIds(separate);
    }

    void Separate(int64_t id, const std::set<int64_t>& others) {
        std::string error;
        for (const auto other : others)
            if (id != other) Must(profile.KeepSeparate(id, other, error), error);
    }

    bool Paused(int64_t id) const { return held.count(id) || candidates.count(id); }

    SyncDecision AskMatch(const PimHeld& row, const PimRecord& local, const PimRecord& item) {
        auto change = PossibleChange(local, item, uint32_t(row.guestId));
        change.held = held.count(row.guestId);
        change.id += ":" + row.hash;
        const auto key = change.id + "\nmatch:" + row.clientId;
        const auto id = change.id;
        const auto answer = review.Ask(std::move(change), SyncDecision::defer, key);
        // Use the same receipt entry as any other held change.
        if (const auto it = review.waiting.find(id); it != review.waiting.end()) {
            review.waiting[NameOf(row)] = it->second;
            review.waiting.erase(it);
        }
        return answer;
    }

    // The device can receive the profile's copy before it uploads its own.
    // In that case the two already have different ids on the device.
    std::optional<std::string> Possible(std::set<int64_t> ids, const WbxmlNode& data, const PimRecord& item,
                                        const std::string& clientId, const std::string& droppedId) {
        auto row = Row(PimHeld::Op::add, 0, 0, &data, clientId);
        while (!ids.empty()) {
            const auto id = *ids.begin();
            const auto local = profile.FindPimRecord(id).value();
            if (ids.size() == 1 && separate.empty() && !links.count(id))
                return Clash(local, 0, data, item, clientId);
            const auto answer = AskMatch(row, local, item);
            if (answer == SyncDecision::defer) {
                KeepCandidates(row, ids, separate);
                Hold(row);
                return ItemId(folder, row.guestId);
            }
            if (answer == SyncDecision::both) {
                separate.insert(id);
                ids.erase(id);
                continue;
            }
            Separate(id, separate);
            if (!links.count(id)) return Clash(local, 0, data, item, clientId, answer);
            Found(id);
            used.insert(id);
            if (answer == SyncDecision::computer) {
                unconfirmed.erase(id);
                dropped.push_back(droppedId);
                return droppedId;
            }
            auto next = local;
            ApplyUpload(data, next);
            std::string error;
            Must(profile.SavePimRecord(next, error), error);
            Took(local.revision, next);
            Agree(id, next.revision);
            DropCopy(LinkTo(next), clientId, droppedId);
            return droppedId;
        }
        clashed = true;
        return std::nullopt;
    }

    void Client(const WbxmlNode& command, WbxmlNode& replies) {
        std::string error;
        const auto* data = command.Find(pageAirSync, as::ApplicationData);
        const auto serverId = command.Text(pageAirSync, as::ServerId);
        const auto* picture = data && folder.kind == PimKind::contacts ? data->Find(pageContacts, ct::Picture) : nullptr;
        if (picture && picture->text.size() > maxPicture && (command.tag == as::Add || command.tag == as::Change))
            return Reply(replies, command.tag, command.Text(pageAirSync, as::ClientId), serverId, "6");
        if (command.tag == as::Add) {
            separate.clear();
            const auto clientId = command.Text(pageAirSync, as::ClientId);
            if (!data) return Reply(replies, as::Add, clientId, {}, "6");
            const auto droppedId = std::string(folder.id) + ":new" + clientId;
            PimRecord record;
            record.kind = folder.kind;
            std::optional<std::string> hash;
            try {
                ApplyItem(*data, record, Learn(*data));
                hash = ComparedHash(record, zone);
            } catch (const std::exception&) {
            }
            if (action == PimAction::desktopOverwrites) {
                // Not in the profile, so it goes: take it, then delete it in the same answer.
                auto row = Row(PimHeld::Op::add, 0, 0, data, clientId);
                if (hash && AskOverwrite(row, nullptr, &record) != SyncDecision::apply) {
                    Hold(row);
                    return Reply(replies, as::Add, clientId, ItemId(folder, row.guestId), "1");
                }
                dropped.push_back(droppedId);
                return Reply(replies, as::Add, clientId, droppedId, "1");
            }
            if (!hash) {
                ++done.unsupported;
                return Reply(replies, as::Add, clientId, {}, "6");
            }
            if (const auto id = HeldAgain(*data, record, *hash, clientId)) return Reply(replies, as::Add, clientId, ItemId(folder, *id), "1");
            // Sent again after a lost answer: the record it made then, edited here since or not.
            if (const auto id = LostAdd(clientId, *hash)) {
                if (links.count(*id)) {
                    DropCopy(PimLink(lost.at(*id)), clientId, droppedId);
                    return Reply(replies, as::Add, clientId, droppedId, "1");
                }
                Relink(PimLink(lost.at(*id)), *hash);
                Commanded(*id, clientId);
                return Reply(replies, as::Add, clientId, ItemId(folder, *id), "1");
            }
            bool conflict = false, agreed = false;
            if (const auto id = EditedLostAdd(clientId, record)) {
                auto local = profile.FindPimRecord(*id);
                const bool live = local && !local->deleted && !local->archived;
                const auto last = PimLink(lost.at(*id));
                bool taken = live && (action == PimAction::handheldOverwrites || local->revision == last.revision);
                bool more = false;
                if (taken) {
                    const auto was = *local;
                    more = ApplyUpload(*data, *local);
                    // It can differ only in what the device doesn't support or cut short.
                    if (ItemHash(*local, zone) != ItemHash(was, zone)) {
                        auto row = Row(PimHeld::Op::edit, *id, last.revision, data, clientId);
                        if (AskIn(row, &was, &*local, false) == SyncDecision::apply) {
                            Must(profile.SavePimRecord(*local, error), error);
                            Took(was.revision, *local);
                        } else if (links.count(*id)) {
                            taken = false;
                        } else {
                            SetLink(last);
                            Hold(row);
                            return Reply(replies, as::Add, clientId, ItemId(folder, *id), "1");
                        }
                    }
                }
                if (taken) {
                    if (links.count(*id)) {
                        DropCopy(LinkTo(*local), clientId, droppedId);
                        return Reply(replies, as::Add, clientId, droppedId, "1");
                    }
                    Remember(*local);
                    if (more) SendBack(*local);
                    Commanded(*id, clientId);
                    return Reply(replies, as::Add, clientId, ItemId(folder, *id), "1");
                }
                // Changed here too: each version becomes an item of its own.
                conflict = live;
                ForgetLost(*id);
                if (live && !links.count(*id)) {
                    if (const auto reply = Clash(*profile.FindPimRecord(*id), last.revision, *data, record, clientId))
                        return Reply(replies, as::Add, clientId, *reply, "1");
                    agreed = true;
                }
            }
            // An item both sides already have is linked, not copied.
            const auto basics = BasicsHash(record, zone).value_or("");
            if (auto same = Same(record, basics, false)) {
                auto row = Row(PimHeld::Op::edit, same->id, same->revision, data, clientId);
                const bool all = TakeUnsaid(row, record, *same, true);
                Remember(*same);
                if (!all) {
                    Found(same->id);
                    Hold(row);
                    return Reply(replies, as::Add, clientId, ItemId(folder, same->id), "1");
                }
                Commanded(same->id, clientId);
                Found(same->id);
                return Reply(replies, as::Add, clientId, ItemId(folder, same->id), "1");
            }
            // The device's own copy of an item it was just sent: the sent one stays.
            if (auto same = Same(record, basics, true)) {
                const bool cut = CutBeyond(*data, *same);
                const auto revision = same->revision;
                if (!cut && TakeUnsaid(Row(PimHeld::Op::edit, same->id, revision, data, clientId), record, *same, false) && same->revision != revision) {
                    DropCopy(LinkTo(*same), clientId, droppedId);
                } else if (!cut) {
                    unconfirmed.erase(same->id);
                    Found(same->id);
                    dropped.push_back(droppedId);
                }
                if (!cut || TakeCutNote(*data, *same, clientId, droppedId)) return Reply(replies, as::Add, clientId, droppedId, "1");
            }
            if (action == PimAction::synchronize && !former.empty())
                if (const auto reply = Rejoin(*data, record, *hash, basics, clientId, droppedId, conflict))
                    return Reply(replies, as::Add, clientId, *reply, "1");
            if (action == PimAction::synchronize && !agreed && !clashed) {
                if (auto ids = Candidates(record); !ids.empty()) {
                    conflict = true;
                    if (const auto reply = Possible(std::move(ids), *data, record, clientId, droppedId))
                        return Reply(replies, as::Add, clientId, *reply, "1");
                }
            }
            auto row = Row(PimHeld::Op::add, 0, 0, data, clientId);
            if (!agreed && !clashed && AskIn(row, nullptr, &record, false) != SyncDecision::apply) {
                Hold(row);
                return Reply(replies, as::Add, clientId, ItemId(folder, row.guestId), "1");
            }
            clashed = false;
            Must(profile.SavePimRecord(record, error), error);
            Remember(record);
            Commanded(record.id, clientId);
            Separate(record.id, separate);
            if (conflict) Copied(record);
            else Took(0, record);
            TellCut(*data, record);
            return Reply(replies, as::Add, clientId, ItemId(folder, record.id), "1");
        }
        const auto id = RecordIdOf(folder, serverId);
        unconfirmed.erase(id);
        // What the device does to its own item since takes the place of the copy it uploaded.
        if (command.tag != as::Fetch && action != PimAction::desktopOverwrites) ForgetOwed(id);
        auto link = links.find(id);
        auto local = link == links.end() ? std::nullopt : profile.FindPimRecord(id);
        if (const auto row = held.find(id); row != held.end() && command.tag != as::Fetch)
            return Again(PimHeld(row->second), command.tag, data, serverId, replies);
        if (command.tag == as::Fetch) {
            // Not what waits, may not go out or hasn't been asked about.
            const bool open = local && !held.count(id) && !(ruled && local->revision != link->second.revision) &&
                              !KeptBack(*local, false, link->second.revision);
            const auto item = open && !local->deleted ? ItemView(*local, zone) : std::nullopt;
            if (!item) return Reply(replies, as::Fetch, {}, serverId, "8");
            auto& reply = replies.Add(pageAirSync, as::Fetch);
            reply.Add(pageAirSync, as::ServerId, serverId);
            reply.Add(pageAirSync, as::Status, "1");
            reply.children.push_back(ItemData(*local, zone));
            return;
        }
        if (command.tag == as::Delete) {
            // With DeletesAsMoves the device moves the item to its Deleted Items; here it's a delete.
            if (!local) return;
            const bool live = !local->deleted && !local->archived;
            const auto again = lost.find(id);
            const bool kept = again != lost.end() && again->second.revision < 0;
            if (live && !kept) {
                auto row = Row(PimHeld::Op::remove, id, Base(id).revision, nullptr);
                const auto answer = action == PimAction::desktopOverwrites ? AskOverwrite(row, &*local, nullptr) : AskIn(row, &*local, nullptr);
                if (answer == SyncDecision::defer) {
                    if (again != lost.end() && !lostClients.count(id)) SetLink(PimLink(again->second));
                    else if (over.count(id)) SetLink(Base(id));
                    return Hold(row);
                }
                if (action != PimAction::desktopOverwrites && answer != SyncDecision::computer) RemoveHere(*local);
                else Agree(id, local->revision);
            }
            // Otherwise the profile's record wins and goes back as an add.
            Forget(id, error);
            if (!profile.FindPimRecord(id)->deleted) Commanded(id);
            return;
        }
        if (command.tag != as::Change) return;
        if (!local || !data) return Reply(replies, as::Change, {}, serverId, "8");
        if (action == PimAction::desktopOverwrites) {
            // The profile's version goes back over the device's change.
            Learn(*data);
            auto row = Row(PimHeld::Op::edit, id, links.at(id).revision, data);
            const auto item = ItemOf(row);
            if (AskOverwrite(row, &*local, item ? &*item : nullptr) != SyncDecision::apply) return Hold(row);
            Agree(id, local->revision);
            Resend(id);
            return;
        }
        const auto base = Base(id);
        RecoverPhones(*local, base);
        PimRecord applied = *local;
        try {
            Learn(*data);
            if (action == PimAction::synchronize) {
                // Sent again after a lost answer, or nothing new: the profile's edits since stay.
                if (Repeats(*data, base)) {
                    if (!lost.count(id) || lostClients.count(id)) return;
                    SetLink(base);
                    return Commanded(id);
                }
            }
            ApplyChange(*data, applied, zone, supported);
        } catch (const std::exception&) {
            ++done.unsupported;
            return Reply(replies, as::Change, {}, serverId, "6");
        }
        const bool localChanged = local->revision != base.revision;
        const bool live = !local->deleted && !local->archived;
        const auto mine = ItemHash(*local, zone);
        if (action == PimAction::synchronize && live && (localChanged || ruled) && mine && ItemHash(applied, zone) == mine) {
            if (review.judge->Protects(*local)) return;
            Remember(*local);
            return Commanded(id);
        }
        auto row = Row(PimHeld::Op::edit, id, base.revision, data);
        switch (AskIn(row, &*local, &applied)) {
            case SyncDecision::defer:
                if ((lost.count(id) && !lostClients.count(id)) || over.count(id)) SetLink(base);
                return Hold(row);
            case SyncDecision::both: {
                // Keep the device's version as a new record and send the profile's version back to
                // the device, so each side ends with both.
                PimRecord copy = applied;
                copy.id = 0;
                copy.revision = 0;
                Must(profile.SavePimRecord(copy, error), error);
                if (!row.baseRevision) Must(profile.KeepSeparate(id, copy.id, error), error);
                Copied(copy);
                Agree(copy.id, copy.revision);
                [[fallthrough]];
            }
            case SyncDecision::computer: {
                const auto view = ItemView(applied, zone);
                SetLink({uint32_t(id), id, base.revision, view ? Base64(*view) : std::string()});
                Agree(id, local->revision);
                return Commanded(id);
            }
            default:
                applied.deleted = false;
                applied.archived = false;
                Must(profile.SavePimRecord(applied, error), error);
                Remember(applied);
                Commanded(id);
                Took(local->revision, applied);
        }
    }

    // ---- Changes that wait

    static SupportedFields SupportedOf(const std::string& fields) {
        if (fields.empty()) return std::nullopt;
        const auto ids = ParseIds(fields.substr(1));
        return std::set<Tag>(ids.begin(), ids.end());
    }
    static std::string HashOf(const Bytes& bytes) { return Sha256Hex(bytes.data(), bytes.size()); }
    static bool Dead(const PimRecord& r) { return r.deleted || r.archived; }

    // One of the device's changes, not saved yet. A whole item says what it leaves out, so it reads as a Change.
    PimHeld Row(PimHeld::Op op, int64_t id, int64_t base, const WbxmlNode* data, const std::string& clientId = {}) {
        PimHeld row;
        row.kind = folder.kind;
        row.op = op;
        row.guestId = row.recordId = id;
        row.baseRevision = base;
        row.clientId = clientId;
        row.codec = codec;
        if (data) {
            WbxmlNode item = *data;
            const auto tags = LegacyBody(folder.kind);
            if (op == PimHeld::Op::edit && !clientId.empty() && !NoteCut(item, tags) &&
                profile.DeviceValue(scope, "airsync-older").empty()) {
                const auto* rtf = item.Find(tags.page, tags.rtf);
                if (!item.Find(tags.page, tags.body) && (!rtf || rtf->text.empty())) item.Add(tags.page, tags.body);
                if (!rtf) item.Add(tags.page, tags.rtf);
                if (folder.kind == PimKind::contacts && !item.Find(tags.page, ct::Picture)) item.Add(tags.page, ct::Picture);
            }
            row.payload = EncodeWbxml(item);
        }
        row.hash = HashOf(row.payload);
        return row;
    }

    // The item as the device has it. Nothing when it can't be read.
    std::optional<PimRecord> ItemOf(const PimHeld& row, const PimRecord* over = nullptr) {
        PimRecord item;
        item.kind = folder.kind;
        if (over) item = *over;
        else if (const auto link = links.find(row.guestId); row.op == PimHeld::Op::edit && link != links.end())
            item = ViewRecord(link->second).value_or(item);
        else if (const auto was = former.find(row.guestId); row.op == PimHeld::Op::edit && was != former.end())
            item = ViewRecord(was->second).value_or(item);
        else if (row.op == PimHeld::Op::edit)
            // The device's own version isn't known any more.
            if (const auto local = profile.FindPimRecord(row.guestId)) item = *local;
        WbxmlNode data;
        std::string error;
        if (!DecodeWbxml(row.payload.data(), row.payload.size(), data, error)) return std::nullopt;
        const Zone its(data.Text(pageCalendar, cal::TimeZone));
        try {
            const auto& used = its.Valid() ? its : zone;
            if (row.op == PimHeld::Op::add) ApplyItem(data, item, used);
            else ApplyChange(data, item, used, SupportedOf(row.codec.substr(std::min(row.codec.size(), sizeof(heldCodec) - 1))));
        } catch (const std::exception&) {
            return std::nullopt;
        }
        return item;
    }

    // Stands for a held change and the record it's for in the answers of this connection.
    std::string KeyOf(const PimHeld& row, const PimRecord& local) const {
        return NameOf(row) + "\n" + std::to_string(int(row.op)) + row.hash + ":" + std::to_string(row.baseRevision) + ":" + std::to_string(local.revision);
    }
    std::string NameOf(const PimHeld& row) const {
        return std::string(PimKindName(folder.kind)) + (row.op != PimHeld::Op::add ? ":c" + std::to_string(row.guestId) :
                                                        row.guestId ? ":d" + std::to_string(row.guestId) : ":a" + row.clientId);
    }
    SyncDecision Ask(SyncChange::What what, SyncSide to, const PimHeld& row, const PimRecord* local, const PimRecord* item,
                     bool overwrites, SyncDecision usual) {
        SyncChange c;
        c.id = NameOf(row);
        c.kind = folder.kind;
        c.what = what;
        c.to = to;
        c.overwrites = overwrites;
        // Whoever chose to overwrite has said yes already.
        c.held = held.count(row.guestId) && action == PimAction::synchronize;
        if (local && row.op != PimHeld::Op::add) c.computer = *local;
        if (item) {
            c.device = *item;
            c.device->id = c.device->revision = 0;
            c.device->deleted = c.device->archived = false;
        }
        static const PimRecord none;
        return review.Ask(std::move(c), usual, KeyOf(row, local ? *local : none));
    }
    // What to do with a change from the device. sure is false for one that has to be looked at when nobody can be asked.
    SyncDecision AskIn(const PimHeld& row, const PimRecord* local, const PimRecord* item, std::optional<bool> clash = {}, bool sure = true) {
        using What = SyncChange::What;
        const bool add = row.op == PimHeld::Op::add, remove = row.op == PimHeld::Op::remove;
        const bool dead = !add && Dead(*local), changed = !add && local->revision != row.baseRevision;
        const bool all = action == PimAction::handheldOverwrites;
        // What Frondly put off isn't settled without anyone looking.
        if (marks.count(row.guestId) && !review.judge->decide && !review.judge->decisions.count(NameOf(row))) sure = false, clash = true;
        const bool conflict = clash.value_or(!all && (changed || dead));
        if (row.op == PimHeld::Op::edit && !row.baseRevision && !dead && action == PimAction::synchronize &&
            (!row.clientId.empty() || held.count(row.guestId)))
            return AskMatch(row, *local, *item);
        if (conflict && over.count(row.guestId)) crossed.insert(row.guestId);
        if (conflict)
            return Ask(What::conflict, SyncSide::computer, row, local, item, false,
                       !sure ? SyncDecision::defer : remove ? SyncDecision::computer : dead ? SyncDecision::handheld : SyncDecision::both);
        auto what = add ? What::add : remove ? What::remove : What::edit;
        if (what == What::edit && !dead) {
            auto same = *item;
            same.category = local->category;
            if (item->category != local->category && ItemHash(same, zone) == ItemHash(*local, zone)) what = What::category;
        }
        return Ask(what, SyncSide::computer, row, local, item, all && changed, SyncDecision::apply);
    }
    // The other way, when the computer overwrites: the device's change is undone there.
    SyncDecision AskOverwrite(const PimHeld& row, const PimRecord* local, const PimRecord* item) {
        const auto what = row.op == PimHeld::Op::add ? SyncChange::What::remove : row.op == PimHeld::Op::edit ? SyncChange::What::edit : SyncChange::What::add;
        return Ask(what, SyncSide::device, row, local, item, true, SyncDecision::apply);
    }

    // Saves a change that was put off. It's asked about again in the next connection.
    void Hold(PimHeld& row) {
        std::string error;
        PimRecord local;
        if (!row.guestId) {
            Must(profile.ReservePimRecord(folder.kind, local, error), error);
            const auto asked = NameOf(row);
            row.guestId = local.id;
            // It goes by its id from now on.
            if (const auto it = review.waiting.find(asked); it != review.waiting.end()) {
                review.waiting[NameOf(row)] = it->second;
                review.waiting.erase(it);
            }
        } else if (const auto found = profile.FindPimRecord(row.guestId)) {
            local = *found;
        }
        if (row.op != PimHeld::Op::add)
            if (const auto link = links.find(row.guestId); link != links.end())
                row.baseHash = Sha256Hex(reinterpret_cast<const uint8_t*>(link->second.guestHash.data()), link->second.guestHash.size());
        row.syncKey = requestKey;
        row.received = NowSeconds();
        Must(profile.SaveHeldChange(scope, row, error), error);
        for (auto candidate : CandidatesOf(row)) candidates.insert(candidate);
        held[row.guestId] = row;
        away.erase(row.guestId);
        if (!row.clientId.empty()) fresh.insert(row.guestId);
        ForgetLost(row.guestId);
        review.answers[KeyOf(row, local)] = SyncDecision::defer;
    }
    void DropHeld(int64_t id) {
        std::string error;
        Must(profile.RemoveHeldChange(scope, id, error), error);
        if (auto it = held.find(id); it != held.end())
            for (auto candidate : CandidatesOf(it->second)) candidates.erase(candidate);
        held.erase(id);
        away.erase(id);
    }

    // The device's next word on an item that is held.
    void Again(PimHeld row, uint8_t command, const WbxmlNode* data, const std::string& serverId, WbxmlNode& replies) {
        std::string error;
        const auto id = row.guestId;
        if (command == as::Delete) {
            // An add never was in the profile. For an edit the item it was made to goes.
            if (row.op == PimHeld::Op::add) return DropHeld(id);
            if (!row.baseRevision && row.op == PimHeld::Op::edit) {
                LinkGone(id);
                return DropHeld(id);
            }
            row.op = PimHeld::Op::remove;
            row.payload.clear();
        } else {
            WbxmlNode earlier;
            if (row.op == PimHeld::Op::remove || !data) return Reply(replies, as::Change, {}, serverId, "8");
            if (!DecodeWbxml(row.payload.data(), row.payload.size(), earlier, error)) throw std::runtime_error("Couldn't read a held change");
            Learn(*data);
            auto next = row;
            next.payload = EncodeWbxml(Fold(earlier, *data, folder.kind, supported));
            next.codec = codec;
            if (!ItemOf(next)) return ++done.unsupported, Reply(replies, as::Change, {}, serverId, "6");
            row = next;
        }
        // The device has it by this id.
        away.erase(id);
        row.clientId.clear();
        row.hash = HashOf(row.payload);
        row.syncKey = requestKey;
        row.received = NowSeconds();
        Must(profile.SaveHeldChange(scope, row, error), error);
        held[id] = row;
        // Changed back to what it was.
        if (const auto link = links.find(id); row.op == PimHeld::Op::edit && row.baseRevision && link != links.end()) {
            const auto had = ViewRecord(link->second), now = ItemOf(row);
            if (had && now && link->second.revision == row.baseRevision && ItemHash(*had, zone) == ItemHash(*now, zone)) DropHeld(id);
        }
    }

    // A held item the device sends as an Add again, after a lost answer or a new start: it keeps its id.
    std::optional<int64_t> HeldAgain(const WbxmlNode& data, const PimRecord& item, const std::string& hash, const std::string& clientId) {
        std::optional<int64_t> same, named;
        bool exact = false, several = false;
        for (const auto& [id, row] : held) {
            if (!away.count(id) || row.op == PimHeld::Op::remove) continue;
            const auto had = ItemOf(row);
            if (!had) continue;
            const bool own = row.clientId == clientId && !row.syncKey.empty();  // from a lost answer
            if (ComparedHash(*had, zone) == hash) {
                if (!exact || own) same = id;
                exact = true;
            } else if (!exact && own && ((!Name(item).empty() && Name(*had) == Name(item)) || Alike(*had, item, zone))) {
                same = id;
            } else if (row.syncKey.empty() && !Name(Compared(item)).empty() && Name(Compared(*had)) == Name(Compared(item))) {
                several |= named.has_value();
                named = id;
            }
        }
        // Edited since: only when no other item of its name could be meant.
        const auto count = names.find(Name(Compared(item)));
        const bool known = WasThere(item, BasicsHash(item, zone).value_or(""));
        if (!same && named && !several && !known && count != names.end() && count->second == 1) same = named;
        if (!same) return std::nullopt;
        auto row = held.at(*same);
        const auto id = row.guestId;
        if (row.op == PimHeld::Op::edit) {
            const auto was = former.find(id);
            const auto view = ItemView(item, zone);
            if (!links.count(id))
                SetLink(was != former.end() ? was->second : PimLink{uint32_t(id), id, row.baseRevision, view ? Base64(*view) : std::string()});
            Found(id);
        }
        if (!exact) {
            const auto now = Row(row.op, id, row.baseRevision, &data, clientId);
            row.payload = now.payload;
            row.hash = now.hash;
            row.codec = now.codec;
            row.received = NowSeconds();
        }
        row.clientId = clientId;
        row.syncKey = requestKey;
        std::string error;
        Must(profile.SaveHeldChange(scope, row, error), error);
        held[id] = row;
        away.erase(id);
        fresh.insert(id);
        return id;
    }

    // An uploaded item that isn't what the record it belongs to says. Returns the ServerId for one that stays with its
    // record, or nothing when both are kept.
    std::optional<std::string> Clash(PimRecord local, int64_t base, const WbxmlNode& data, const PimRecord& item,
                                     const std::string& clientId, std::optional<SyncDecision> chosen = {}) {
        const auto id = local.id;
        // The device has the record and this item too.
        if (links.count(id)) return std::nullopt;
        auto row = Row(PimHeld::Op::edit, id, base, &data, clientId);
        const auto applied = ItemOf(row, &local);
        if (!applied) return std::nullopt;
        const auto view = ItemView(item, zone);
        const auto stay = [&](int64_t revision) {
            SetLink({uint32_t(id), id, revision, view ? Base64(*view) : std::string()});
            Found(id);
        };
        switch (chosen ? *chosen : AskIn(row, &local, &item, true)) {
            case SyncDecision::both:
                if (!base) separate.insert(id);
                Agree(id, local.revision);
                clashed = true;
                return std::nullopt;
            case SyncDecision::handheld: {
                PimRecord next = *applied;
                std::string error;
                Must(profile.SavePimRecord(next, error), error);
                Took(local.revision, next);
                Remember(next);
                Found(id);
                break;
            }
            case SyncDecision::computer:
                stay(0);
                Agree(id, local.revision);
                break;
            default:
                stay(base);
                Hold(row);
                return ItemId(folder, id);
        }
        Commanded(id, clientId);
        return ItemId(folder, id);
    }

    // A link that's true whether the device gets this answer or not.
    void LinkNow(const PimLink& link) {
        SaveLink("", link);
        links[link.recordId] = link;
        if (!before.count(link.recordId)) return;
        SaveLink("/before", link);
        before[link.recordId] = link;
    }
    void LinkGone(int64_t id) {
        std::string error;
        Must(profile.RemovePimLink(scope, uint32_t(id), error), error);
        links.erase(id);
        resend.erase(id);
        unconfirmed.erase(id);
        if (!before.count(id)) return;
        before[id] = {uint32_t(id), id, -1, {}};
        SaveLink("/before", before[id]);
    }

    // Asks about each held change again and does what was decided: record, link and the end of the held one in this
    // transaction. Those the device may still send again wait.
    void ReviewHeld(bool uploaded) {
        const auto rows = held;
        for (const auto& [id, row] : rows) {
            const bool waits = away.count(id);
            if (waits && !uploaded) continue;
            // A Change it sent has an id it knows.
            const bool lacks = waits && (row.syncKey.empty() || !row.clientId.empty());
            const auto local = profile.FindPimRecord(id);
            if (!local) continue;
            const auto cached = review.answers.find(KeyOf(row, *local));
            if (cached != review.answers.end() && cached->second == SyncDecision::defer) continue;
            Settle(row, *local, lacks);
        }
    }
    void Settle(const PimHeld& row, const PimRecord& local, bool lacks) {
        std::string error;
        const auto id = row.guestId;
        const bool add = row.op == PimHeld::Op::add, remove = row.op == PimHeld::Op::remove;
        const auto item = remove ? std::nullopt : ItemOf(row);
        if (!remove && !item) return Unread(row);
        const auto view = item ? ItemView(*item, zone) : std::nullopt;
        // For a record that goes to the device next: it has another version, or none.
        const auto theirs = [&](int64_t revision) {
            if (!lacks) Link(row, {uint32_t(id), id, revision, view ? Base64(*view) : std::string()});
        };
        if (action == PimAction::desktopOverwrites) {
            if (AskOverwrite(row, &local, item ? &*item : nullptr) != SyncDecision::apply) return;
            Agree(id, local.revision);
            if (remove) LinkGone(id);
            else theirs(0);
            return DropHeld(id);
        }
        if (remove) {
            if (!Dead(local)) {
                const auto answer = AskIn(row, &local, nullptr);
                if (answer == SyncDecision::defer) return;
                if (answer == SyncDecision::computer) Agree(id, local.revision);
                else RemoveHere(local);
            }
            LinkGone(id);
            return DropHeld(id);
        }
        if (add) {
            // A held upload can have a second copy already sent from the profile.
            auto ids = CandidatesOf(row);
            const auto split = row.baseHash.find('|');
            auto apart = split == std::string::npos ? std::set<int64_t>() : ParseIds(row.baseHash.substr(split + 1));
            bool possible = false;
            while (!ids.empty() && action == PimAction::synchronize) {
                const auto candidate = profile.FindPimRecord(*ids.begin());
                if (!candidate || Dead(*candidate)) {
                    ids.erase(ids.begin());
                    continue;
                }
                possible = true;
                const auto answer = AskMatch(row, *candidate, *item);
                if (answer == SyncDecision::defer) {
                    if (row.recordId != *ids.begin()) {
                        auto next = row;
                        KeepCandidates(next, ids, apart);
                        Must(profile.SaveHeldChange(scope, next, error), error);
                        for (auto other : CandidatesOf(row)) if (!ids.count(other)) candidates.erase(other);
                        held[id] = next;
                    }
                    review.answers[KeyOf(row, local)] = answer;
                    return;
                }
                if (answer == SyncDecision::both) {
                    apart.insert(candidate->id);
                    ids.erase(ids.begin());
                    continue;
                }
                auto next = *candidate;
                if (answer == SyncDecision::handheld) {
                    WbxmlNode data;
                    if (!DecodeWbxml(row.payload.data(), row.payload.size(), data, error)) return Unread(row);
                    ApplyUpload(data, next);
                    Must(profile.SavePimRecord(next, error), error);
                    Took(candidate->revision, next);
                }
                Separate(next.id, apart);
                Agree(next.id, next.revision);
                Agree(id, local.revision);
                theirs(0);
                return DropHeld(id);
            }
            if (!possible && AskIn(row, &local, &*item) != SyncDecision::apply) return;
            // One that came here another way meanwhile takes its place on the device, which has two of them otherwise.
            const auto hash = ComparedHash(*item, zone);
            const auto same = hash && !lacks && !KeptBack(local, true, 0) ? Same(*item, BasicsHash(*item, zone).value_or(""), false) : std::nullopt;
            if (auto all = same; !possible && same && !AddUnsaidPim(*item, *all) && !KeptBack(*same, false, -1)) {
                Agree(id, local.revision);
                Agree(same->id, same->revision);
                theirs(0);
                return DropHeld(id);
            }
            PimRecord record = *item;
            record.id = id;
            record.revision = local.revision;
            Must(profile.SavePimRecord(record, error), error);
            Separate(record.id, apart);
            if (possible) Copied(record);
            else Took(0, record);
            if (lacks) Return(record);
            else Link(row, LinkTo(record));
            WbxmlNode data;
            if (DecodeWbxml(row.payload.data(), row.payload.size(), data, error)) TellCut(data, record);
            return DropHeld(id);
        }
        PimRecord base = local;
        if (const auto link = links.find(id); link != links.end()) RecoverPhones(base, link->second);
        const auto applied = ItemOf(row, &base);
        if (!applied) return Unread(row);
        if (!Dead(local) && !review.judge->Protects(local) && ItemHash(*applied, zone) == ItemHash(local, zone)) {
            // Both sides say the same by now.
            if (!lacks) Link(row, LinkTo(local));
            return DropHeld(id);
        }
        switch (AskIn(row, &local, local.revision == row.baseRevision ? &*applied : &*item)) {
            case SyncDecision::defer:
                review.answers[KeyOf(row, local)] = SyncDecision::defer;
                return;
            case SyncDecision::both: {
                PimRecord copy = row.baseRevision ? *applied : *item;
                copy.id = copy.revision = 0;
                Must(profile.SavePimRecord(copy, error), error);
                if (!row.baseRevision) Must(profile.KeepSeparate(id, copy.id, error), error);
                Copied(copy);
                Agree(copy.id, copy.revision);
                [[fallthrough]];
            }
            case SyncDecision::computer:
                Agree(id, local.revision);
                theirs(0);
                break;
            default: {
                PimRecord next = *applied;
                next.deleted = next.archived = false;
                Must(profile.SavePimRecord(next, error), error);
                Took(local.revision, next);
                if (lacks) Return(next);
                else Link(row, LinkTo(next));
            }
        }
        DropHeld(id);
    }
    // A held change that can't be read stays, and the receipt counts it.
    void Unread(const PimHeld& row) { review.waiting[NameOf(row)] = {folder.kind, SyncChange::Why::unsupported}; }
    // The link of a held item that was settled. One the device named in this request it only knows once it has the
    // answer, and it can send that Add again.
    void Link(const PimHeld& row, const PimLink& link) {
        if (!fresh.count(row.guestId)) return LinkNow(link);
        SetLink(link);
        Commanded(row.guestId, row.clientId);
    }

    // How many deletions each side is in for, asked about before any of them.
    void AskRemovals(const WbxmlNode* commands, bool uploaded) {
        unsigned here = 0, there = 0;
        std::string hereIds, thereIds;
        bool sentNow = false, waited = false;
        const auto shown = [&](const PimRecord& r) { return !review.judge->Protects(r); };
        const auto count = [&](int64_t id, int64_t base) {
            const auto local = profile.FindPimRecord(id);
            if (!local || Dead(*local) || !shown(*local) || (action != PimAction::handheldOverwrites && local->revision != base)) return false;
            ++here;
            hereIds += "," + std::to_string(id);
            return true;
        };
        if (action != PimAction::desktopOverwrites) {
            if (commands)
                for (const auto& command : commands->children) {
                    if (command.tag != as::Delete) continue;
                    const auto id = RecordIdOf(folder, command.Text(pageAirSync, as::ServerId));
                    const auto row = held.find(id);
                    if (row != held.end() ? row->second.op == PimHeld::Op::edit : links.count(id) != 0)
                        sentNow |= count(id, row != held.end() ? row->second.baseRevision : Base(id).revision);
                }
            for (const auto& [id, row] : held)
                if (const auto local = profile.FindPimRecord(id); row.op == PimHeld::Op::remove && (uploaded || !away.count(id)) &&
                                                                  local && !review.answers.count(KeyOf(row, *local)))
                    waited |= count(id, row.baseRevision);
        } else if (commands) {
            for (const auto& command : commands->children)
                if (command.tag == as::Add) ++there, thereIds += "+" + command.Text(pageAirSync, as::ClientId);
        }
        if (action == PimAction::desktopOverwrites)
            for (const auto& [id, row] : held)
                if (row.op == PimHeld::Op::add && (uploaded || !away.count(id))) ++there, thereIds += "," + std::to_string(id);
        for (const auto& record : profile.PimRecords(folder.kind, true)) {
            const auto link = links.find(record.id);
            if (Paused(record.id) || !shown(record)) continue;
            if (action == PimAction::handheldOverwrites) {
                if (link == links.end() && !Dead(record)) count(record.id, 0);
            } else if (link != links.end() && Dead(record) && record.revision != link->second.revision && marks.empty()) {
                ++there;
                thereIds += "," + std::to_string(record.id);
            }
        }
        // The device sends its deletions a request at a time and doesn't say whether more follow.
        review.Removals(folder.kind, SyncSide::computer, here, unsigned(links.size()), !sentNow, waited, hereIds);
        review.Removals(folder.kind, SyncSide::device, there, unsigned(links.size()), true, false, thereIds);
    }

    // The items Frondly put changes off for that the device didn't send with the rest: it deleted them.
    void CheckMarks() {
        for (const auto id : marks) {
            const auto local = profile.FindPimRecord(id);
            if (Paused(id) || links.count(id) || !local || Dead(*local) || local->kind != folder.kind) continue;
            auto row = Row(PimHeld::Op::remove, id, 0, nullptr);
            const auto answer = AskIn(row, &*local, nullptr, true);
            if (answer == SyncDecision::defer) Hold(row);
            else if (answer == SyncDecision::handheld) RemoveHere(*local);
            else Agree(id, local->revision);
        }
    }
    void ClearMarks() {
        std::string error;
        for (auto it = marks.begin(); it != marks.end();) {
            if (held.count(*it)) {
                ++it;
                continue;
            }
            Must(profile.SetDeviceValue(scope, "frondly-held-" + std::to_string(*it), "", &error), error);
            it = marks.erase(it);
        }
        if (marks.empty()) Must(profile.SetDeviceValue(scope, "airsync-marks-checked", "", &error), error);
    }

    // ---- What was done, for the counts and receipts

    void Took(int64_t before, const PimRecord& r) {
        ++counts.fromDevice;
        ++done.fromDevice;
        done.touched.push_back({r.id, before, r.revision, uint32_t(r.id), SyncSide::computer});
    }
    void Copied(const PimRecord& r) {
        ++counts.conflicts;
        ++done.conflicts;
        ++done.fromDevice;
        done.touched.push_back({r.id, 0, r.revision, 0, SyncSide::computer});
    }
    void RemoveHere(const PimRecord& r) {
        std::string error;
        Must(profile.DeletePimRecord(r.id, r.revision, error), error);
        ++counts.deleted;
        ++done.deleted;
        done.touched.push_back({r.id, r.revision, r.revision + 1, uint32_t(r.id), SyncSide::computer});
    }
    void Gave(const PimRecord& r) { given.push_back({r.id, r.revision, r.revision, uint32_t(r.id), SyncSide::device}); }
    // A record that goes to the device as part of what was decided already.
    std::string AgreedKey(int64_t id, int64_t revision) const { return ItemId(folder, id) + "@" + std::to_string(revision); }
    void Agree(int64_t id, int64_t revision) { review.agreed.insert(AgreedKey(id, revision)); }

    // One the device lacks goes back to it, if its rule lets it.
    void Return(const PimRecord& r) {
        if (!KeptBack(r, false, -1)) Agree(r.id, r.revision);
    }

    // The start of a note isn't stored, as an edit here would then replace the whole one there.
    void TellCut(const WbxmlNode& data, const PimRecord& record) {
        if (!NoteCut(data, LegacyBody(folder.kind))) return;
        profile.Log(scope.substr(8, scope.rfind('/') - 8), "ActiveSync: Pocket Outlook: " + std::string(PimKindName(folder.kind)) + " item " +
                                                               std::to_string(record.id) + " came without its note, as only part of it was sent. The note is still on the handheld.");
    }

    std::string OutKey(const PimRecord& record, int64_t linked) const {
        return std::string(PimKindName(folder.kind)) + ":c" + std::to_string(record.id) + "\nout" + std::to_string(record.revision) + ":" + std::to_string(linked);
    }
    // Whether a record can't go to the device now, by its rule or what was answered in this connection.
    bool KeptBack(const PimRecord& record, bool gone, int64_t linked) const {
        if (!marks.empty()) return true;
        if (rule && (!rule->To(SyncSide::device) || review.judge->Protects(record) || (gone && !rule->deletes))) return true;
        const auto answer = review.answers.find(OutKey(record, linked));
        return answer != review.answers.end() && answer->second == SyncDecision::defer;
    }
    SyncDecision AskOut(SyncChange::What what, const PimRecord& record, int64_t linked, const PimRecord* item, SyncSide to = SyncSide::device) {
        SyncChange c;
        c.id = std::string(PimKindName(folder.kind)) + ":c" + std::to_string(record.id);
        c.kind = folder.kind;
        c.what = what;
        c.to = to;
        c.overwrites = action != PimAction::synchronize && (to == SyncSide::computer || resend.count(record.id));
        c.computer = record;
        if (item) c.device = *item, c.device->id = 0;
        if (item && what == SyncChange::What::edit) {
            auto same = *item;
            same.category = record.category;
            if (item->category != record.category && ComparedHash(same, zone) == ComparedHash(record, zone)) c.what = SyncChange::What::category;
        }
        return review.Ask(std::move(c), SyncDecision::apply, OutKey(record, linked));
    }

    // Returns true when the window is full and more is waiting.
    bool Server(WbxmlNode& out, int window, size_t bodyLimit, bool durableReply) {
        std::string error;
        if (!marks.empty() || review.collecting.count(folder.kind)) return false;
        int items = 0;
        // Leave room for the collection and Sync envelope.
        size_t remaining = maxReplayResponse - 256;
        auto records = profile.PimRecords(folder.kind, true);
        for (auto& record : records) {
            auto link = links.find(record.id);
            bool gone = record.deleted || record.archived;
            if (link == links.end() ? gone : record.revision == link->second.revision && !resend.count(record.id))
                continue;
            if (Paused(record.id)) continue;
            // The device's own Add or Change from a lost answer: it is about to send it again.
            if (const auto again = lost.find(record.id); again != lost.end() && again->second.revision >= 0 &&
                                                         (link == links.end() || again->second.revision == record.revision))
                continue;
            if (action == PimAction::handheldOverwrites) {
                if (link == links.end()) {
                    // Only in the profile, so it goes.
                    if (AskOut(SyncChange::What::remove, record, -1, nullptr, SyncSide::computer) == SyncDecision::apply) RemoveHere(record);
                    continue;
                }
                if (const auto had = ViewRecord(link->second);
                    record.revision != link->second.revision && had &&
                    AskOut(SyncChange::What::edit, record, link->second.revision, &*had, SyncSide::computer) != SyncDecision::apply)
                    continue;
                if (Owed(record.id, links, resend)) {
                    // The device has this edit only in the copy it dropped, so it gets it back.
                    const auto version = owed.at(record.id);
                    if (record.revision != version.revision && PutBack(record, version, error)) {
                        SetOwed(LinkTo(record));
                        gone = false;
                    }
                } else if (Restore(record, link->second, error)) {
                    continue;
                }
                // A link from before views were kept: send the profile's version as a sync would.
            }
            if (items == window) return true;
            const bool added = link == links.end();
            const bool recovered = !gone && !added && RecoverPhones(record, link->second);
            WbxmlNode item(pageAirSync, added ? as::Add : gone ? as::Delete : as::Change);
            item.Add(pageAirSync, as::ServerId, ItemId(folder, record.id));
            if (!gone) {
                WbxmlNode data;
                try {
                    data = ItemData(record, zone, true, bodyLimit);
                } catch (const std::exception&) {
                    review.unfit.insert({folder.kind, record.id});
                    continue;  // A record the device can't show, like an event with no date.
                }
                if (!added) ClearRemovedFields(data, link->second);
                item.children.push_back(std::move(data));
            }
            const auto had = added ? std::nullopt : ViewRecord(link->second);
            if (!review.agreed.count(AgreedKey(record.id, record.revision)) &&
                AskOut(gone ? SyncChange::What::remove : added ? SyncChange::What::add : SyncChange::What::edit, record,
                       added ? -1 : link->second.revision, had ? &*had : nullptr) != SyncDecision::apply)
                continue;
            if (durableReply) {
                const auto size = EncodeWbxml(item).size();
                if (size > remaining) {
                    if (items) return true;
                    throw std::runtime_error("AirSync item exceeds the durable reply limit");
                }
                remaining -= size;
            }
            ++items;
            out.children.push_back(std::move(item));
            if (added || gone) Gave(record);
            if (added) {
                Remember(record);
                unconfirmed.insert(record.id);
                unconfirmedKey = next;
                ++sent.toDevice;
            } else if (gone) {
                Forget(record.id, error);
                ++sent.deleted;
            } else {
                if (recovered) Must(profile.SavePimRecord(record, error), error);
                Gave(record);
                const PimLink was = Base(record.id);
                Remember(record);
                if (!said.count(record.id)) SaveLink("/over", over[record.id] = was);
                ++sent.toDevice;
            }
        }
        return false;
    }

    SyncProfile& profile;
    const FolderInfo& folder;
    const std::string scope, zoneKey;
    AirSyncCounts& counts;
    std::string& timeZone;
    Zone zone;
    const PimAction action;
    bool& overwriteQueued;  // per folder for the connection
    AirSyncReview& review;
    const SyncRule* const rule;
    const bool ruled;                 // the caller wants to hear of each change
    std::map<int64_t, PimHeld> held;  // by the number in their ServerIds
    std::set<int64_t> away, marks, crossed, candidates;
    std::set<int64_t> said;           // items the device sent a change for in this request
    std::set<int64_t> separate;       // keep both for these records and the incoming Add
    std::set<int64_t> used;           // possible matches already considered in this request
    std::set<int64_t> fresh;          // held items the device sent as Adds in this request
    bool clashed{false};              // the item in hand was asked about as a conflict, and becomes a record too
    std::string requestKey, codec;
    SyncReceipt done;
    std::vector<SyncReceipt::Touched> given;
    SupportedFields supported;
    std::map<int64_t, PimLink> links, before, lost, former, owed, over;  // by record
    std::set<int64_t> resend, unconfirmed, beforeResend, beforeUnconfirmed, found, beforeFound;
    std::map<int64_t, std::string> commandedClients, lostClients;  // ClientIds of the device's Adds
    std::set<std::string> clientIds;                               // in this request
    std::map<int64_t, PimLink> commanded;  // links as the device's commands in this answer left them
    std::string base;             // the key the last answer was sent for
    int64_t beforeUnconfirmedKey{0}, lostKey{0};
    std::map<int64_t, std::pair<std::string, PimRecord>> formerViews;  // with their BasicsHash, read for a request with commands
    std::multimap<std::string, PimRecord> uploads;  // by BasicsHash
    std::map<std::string, int> names;            // of this request's Adds
    Outcome outcome{Outcome::none};
    AirSyncCounts sent;  // in this answer
    int64_t unconfirmedKey{0}, next{0};  // next: the SyncKey of this answer
    std::vector<std::string> dropped;  // device adds deleted again in the same answer
};

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

std::string QueryValue(const std::string& target, const std::string& name) {
    const auto query = target.find('?');
    if (query == std::string::npos) return {};
    size_t at = query + 1;
    while (at < target.size()) {
        const auto amp = std::min(target.find('&', at), target.size());
        const auto pair = target.substr(at, amp - at);
        const auto equals = pair.find('=');
        if (equals != std::string::npos && Lower(pair.substr(0, equals)) == Lower(name)) return pair.substr(equals + 1);
        at = amp + 1;
    }
    return {};
}

Bytes Text(const std::string& text) { return Bytes(text.begin(), text.end()); }

std::string Hex(const Bytes& data) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (const auto b : data) out += digits[b >> 4], out += digits[b & 15];
    return out;
}

}  // namespace

std::string AirSyncFolderId(PimKind kind) {
    for (const auto& folder : folderInfo)
        if (folder.kind == kind) return folder.id;
    return {};
}

namespace {
// The key of the folder list. The list never changes, so the key only does for a new partnership.
constexpr char folderListKey[] = "airsync-folders";

std::string FolderListKey(SyncProfile& profile, const std::string& deviceKey) {
    const auto key = profile.DeviceValue("airsync:" + deviceKey, folderListKey);
    return Digits(key) && key != "0" ? key : "1";
}
}  // namespace

bool AirSyncNewFolderList(SyncProfile& profile, const std::string& deviceKey, std::string& error) {
    const auto next = std::stoll(FolderListKey(profile, deviceKey)) + 1;
    return profile.SetDeviceValue("airsync:" + deviceKey, folderListKey, std::to_string(next), &error);
}

// In the order of ContactPhone.
namespace {
constexpr Tag contactPhoneTags[]{
    T(pageContacts, ct::BusinessPhone), T(pageContacts, ct::Business2Phone), T(pageContacts, ct::HomePhone),
    T(pageContacts, ct::Home2Phone), T(pageContacts, ct::BusinessFax), T(pageContacts, ct::HomeFax),
    T(pageContacts, ct::RadioPhone), T(pageContacts, ct::CarPhone), T(pageContacts, ct::Email1),
    T(pageContacts, ct::Email2), T(pageContacts, ct::Email3), T(pageContacts2, ct::CompanyMainPhone),
    T(pageContacts, ct::Pager), T(pageContacts, ct::MobilePhone)};
}  // namespace

void ApplyContactPhones(const std::map<ContactPhone, std::string>& phones, const std::set<ContactPhone>& known,
                        PimRecord& record) {
    WbxmlNode data(pageAirSync, as::ApplicationData);
    std::set<Tag> supported;
    for (const auto phone : known) supported.insert(contactPhoneTags[size_t(phone)]);
    for (const auto& [phone, text] : phones)
        AddText(data, uint8_t(contactPhoneTags[size_t(phone)] >> 8), uint8_t(contactPhoneTags[size_t(phone)]), text);
    ApplyContact(data, record, Zone(), supported);
}

std::map<ContactPhone, std::string> ContactPhones(const PimRecord& record) {
    std::map<ContactPhone, std::string> out;
    for (const auto& [slot, tag] : PhonePlaces(record))
        for (size_t i = 0; i < std::size(contactPhoneTags); ++i)
            if (contactPhoneTags[i] == tag) out[ContactPhone(i)] = Field(record, "phone" + std::to_string(slot));
    return out;
}

std::string PimOccurrence(int type, int interval, int on, const std::string& start, int n) {
    Civil from;
    const auto day = ParseDate(start, from) ? NthOccurrence(type, interval, on, from, n) : -1;
    return day < 0 ? std::string() : FormatDate(CivilFromSeconds(day * 86400));
}
int64_t PimZoneToUtc(const std::string& zone, int64_t wall) { return Zone(zone).ToUtc(CivilFromSeconds(wall)); }
int64_t PimZoneToWall(const std::string& zone, int64_t utc) { return UtcSeconds(Zone(zone).ToLocal(utc)); }
std::string PimItemHash(const PimRecord& item) { return UnlinkedHash(item, Zone()).value_or(std::string()); }
std::string PimItemName(const PimRecord& item) { return Name(item); }
bool PimItemsAlike(const PimRecord& a, const PimRecord& b) { return Alike(a, b, Zone()); }

bool AirSyncNewPartnership(SyncProfile& profile, const std::string& deviceKey, std::string& error) {
    for (const auto& folder : folderInfo)
        if (!profile.SetDeviceValue("airsync:" + deviceKey + "/" + folder.className, "airsync-older", "1", &error)) return false;
    return true;
}

SyncDecision AirSyncReview::AskNow(SyncChange change, SyncDecision usual, const std::string& key) {
    const auto id = change.id;
    const auto kind = change.kind;
    if (seen && !seen->changes.count(key)) judge->decisions.erase(id);
    const auto answer = judge->Ask(std::move(change), usual);
    if (answer == SyncDecision::defer) {
        const auto& asked = judge->changes.back();
        waiting[id] = {kind, asked.allowed.size() == 1 ? asked.why : SyncChange::Why::none};
    } else {
        waiting.erase(id);
    }
    return answers[key] = answer;
}

SyncDecision AirSyncReview::Ask(SyncChange change, SyncDecision usual, const std::string& key) {
    if (const auto known = answers.find(key); known != answers.end()) return known->second;
    if (!Later() && !(change.possibleMatch && judge->decideMatch && !judge->planOnly))
        return AskNow(std::move(change), usual, key);
    questions.push_back({key, std::move(change), usual});
    return SyncDecision::defer;
}

void AirSyncReview::Removals(PimKind kind, SyncSide from, unsigned count, unsigned linked, bool complete, bool held,
                            const std::string& ids) {
    const auto name = std::string(PimKindName(kind)) + (from == SyncSide::device ? ":device" : ":computer");
    if (!count || batches[name] == ids) return;
    const Batch batch{name, ids, kind, from, count, linked, complete, held};
    if (Later()) removals.push_back(batch);
    else DecideBatch(batch);
}

void AirSyncReview::DecideBatch(const Batch& b) {
    if (seen)
        if (const auto same = seen->batches.find(b.name); same == seen->batches.end() || same->second != b.ids)
            judge->decisions.erase(SyncRemovalsId(b.kind, b.from));
    judge->Removals(b.kind, b.from, b.count, b.linked, b.complete, b.held);
    batches[b.name] = b.ids;
}

void AirSyncReview::AskOpen() {
    const auto batchesNow = std::move(removals);
    const auto now = std::move(questions);
    removals.clear();
    questions.clear();
    for (const auto& b : batchesNow) DecideBatch(b);
    for (const auto& q : now)
        if (!answers.count(q.key)) AskNow(q.change, q.usual, q.key);
}

AirSyncServer::AirSyncServer(SyncProfile& profile, std::string deviceKey, std::vector<PimKind> kinds,
                             const GuestClock* clock)
    : profile(profile), deviceKey(std::move(deviceKey)), kinds(std::move(kinds)), clock(clock), last(Now()) {
    timeZone = profile.DeviceValue("airsync:" + this->deviceKey, "airsync-timezone");
    review.judge = &ownJudge;
    std::string error;
    for (const auto& folder : folderInfo) {
        const auto scope = "airsync:" + this->deviceKey + "/" + folder.className;
        durable |= !profile.HeldChanges(scope, error).empty() || !profile.DeviceValueNames(scope, "frondly-held-", error).empty();
    }
}

void AirSyncServer::SetJudge(SyncJudge& judge) {
    std::lock_guard lock(mutex);
    review.judge = &judge;
    durable = true;
    kinds.erase(std::remove_if(kinds.begin(), kinds.end(),
                               [&](PimKind kind) { return judge.Action(kind, PimAction::synchronize) == PimAction::skip; }),
                kinds.end());
}

std::string AirSyncServer::Plan(SyncJudge& plan) {
    std::lock_guard one(handling);
    std::lock_guard lock(mutex);
    plan.planOnly = true;
    AirSyncReview planned;
    planned.judge = &plan;
    Change change(profile);  // never committed
    std::string all = deviceKey + "\n" + plan.Text(), error;
    for (const auto& folder : folderInfo) {
        const auto action = plan.Action(folder.kind, profile.GetPimAction(deviceKey, folder.kind));
        const auto scope = "airsync:" + deviceKey + "/" + folder.className;
        all += "\n" + std::to_string(int(action)) + ":" + profile.DeviceValue(scope, "airsync-synckey");
        for (const auto& r : profile.PimRecords(folder.kind, true))
            all += ";" + std::to_string(r.id) + "." + std::to_string(r.revision) + (r.deleted ? "d" : "");
        for (const auto& l : profile.PimLinks(scope, error))
            all += ";l" + std::to_string(l.recordId) + "." + std::to_string(l.revision) + "." + l.guestHash;
        for (const auto& h : profile.HeldChanges(scope, error))
            all += ";h" + std::to_string(h.guestId) + "." + std::to_string(int(h.op)) + "." + std::to_string(h.baseRevision) + "." + h.hash +
                   "." + std::to_string(h.recordId) + "." + h.baseHash;
        for (const auto& mark : profile.DeviceValueNames(scope, "frondly-held-", error)) all += ";" + mark;
        Must(error.empty(), error);
        if (std::find(kinds.begin(), kinds.end(), folder.kind) == kinds.end() || action == PimAction::skip) continue;
        AirSyncCounts none;
        auto zone = timeZone;
        bool queued = false;
        CollectionSync(profile, deviceKey, folder, none, zone, action, queued, planned).Plan();
    }
    review.seen.emplace();
    for (const auto& [key, unused] : planned.answers) review.seen->changes.insert(key);
    review.seen->batches = planned.batches;
    return Sha256Hex(reinterpret_cast<const uint8_t*>(all.data()), all.size());
}

// The last answer of a folder got there.
void AirSyncServer::Give(PimKind kind) {
    auto& receipt = review.judge->Receipt(kind);
    receipt.toDevice += sent[kind].toDevice;
    receipt.deleted += sent[kind].deleted;
    for (const auto& touched : given[kind]) receipt.touched.push_back(touched);
    given.erase(kind);
}

void AirSyncServer::FinishReceipts() {
    std::lock_guard one(handling);
    std::lock_guard lock(mutex);
    using Why = SyncChange::Why;
    for (const auto kind : kinds) {
        if (!given.count(kind) && !settled.count(kind) && !estimatedEmpty.count(kind)) continue;
        auto& receipt = review.judge->Receipt(kind);
        if (given.count(kind)) {
            if (taken.count(kind)) Give(kind);
            else receipt.unconfirmed += unsigned(given[kind].size());
        }
        // Held ones that didn't come up, as the device may still send them again.
        std::string ignored;
        for (const auto& row : profile.HeldChanges("airsync:" + deviceKey + "/" + FindFolder(AirSyncFolderId(kind), {})->className, ignored))
            review.waiting.insert({std::string(PimKindName(kind)) + (row.op == PimHeld::Op::add ? ":d" : ":c") + std::to_string(row.guestId), {kind, Why::none}});
        receipt.deferred = receipt.privates = receipt.skipped = 0;
        for (const auto& [id, waits] : review.waiting) {
            if (waits.kind != kind) continue;
            if (waits.why == Why::privateRecord) ++receipt.privates;
            else if (waits.why == Why::direction || waits.why == Why::deletes) ++receipt.skipped;
            else ++receipt.deferred;
        }
        for (const auto& unfit : review.unfit) receipt.unsupported += unfit.first == kind;
        // The device went on after the folder's last answer, also when the sync didn't finish.
        if (const auto done = settled.find(kind); done != settled.end() && done->second && taken.count(kind)) ForgetOver(kind, ignored);
    }
    given.clear();
}

void AirSyncServer::SetDeviceTimeZone(const std::string& base64) {
    std::lock_guard lock(mutex);
    if (base64.empty() || base64 == timeZone || !Zone(base64).Valid()) return;
    timeZone = base64;
    profile.SetDeviceValue("airsync:" + deviceKey, "airsync-timezone", base64);
}

PimAction AirSyncServer::Action(PimKind kind) {
    auto it = actions.find(kind);
    if (it == actions.end())
        it = actions.emplace(kind, review.judge->Action(kind, profile.GetPimAction(deviceKey, kind))).first;
    return it->second;
}

// Edits sent in a folder that is done. A later change from the device was made with them.
bool AirSyncServer::ForgetOver(PimKind kind, std::string& error) {
    const auto scope = "airsync:" + deviceKey + "/" + FindFolder(AirSyncFolderId(kind), {})->className + "/over";
    for (const auto& link : profile.PimLinks(scope, error))
        if (!profile.RemovePimLink(scope, link.guestId, error)) return false;
    return error.empty();
}

bool AirSyncServer::FinishActions(std::string& error) {
    std::lock_guard lock(mutex);
    for (const auto& folder : folderInfo) {
        const auto done = settled.find(folder.kind);
        if (done == settled.end() || !done->second) continue;
        if (!ForgetOver(folder.kind, error)) return false;
    }
    for (const auto& [kind, action] : actions) {
        if (review.judge->Rule(kind)) continue;
        // An overwrite isn't done while part of it waits.
        if (std::any_of(review.waiting.begin(), review.waiting.end(), [k = kind](const auto& w) { return w.second.kind == k; })) continue;
        auto done = settled.find(kind);
        if (done != settled.end() && done->second && !profile.FinishPimAction(deviceKey, kind, action, error)) return false;
    }
    return true;
}

void AirSyncServer::Trace(const std::string& text) {
    if (!trace) return;
    std::fprintf(trace, "%s\n", text.c_str());
    std::fflush(trace);
}

AirSyncResponse AirSyncServer::Handle(const AirSyncRequest& request) {
    std::lock_guard one(handling);
    std::unique_lock lock(mutex);
    last = Now();
    const auto number = ++requests;
    Trace("> " + request.method + " " + request.target + " " + Hex(request.body));
    AirSyncResponse response;
    try {
        for (;;) {
            try {
                response = HandleLocked(request);
                break;
            } catch (const Unanswered&) {
            }
            asking = true;
            lock.unlock();
            std::string failed;
            try {
                review.AskOpen();
            } catch (const std::exception& error) {
                failed = error.what();
            }
            lock.lock();
            asking = false;
            last = Now();
            Must(failed.empty(), failed);
        }
    } catch (const std::exception& error) {
        lastError = error.what();
        response = {};
        response.status = 500;
    }
    response.request = number;
    Trace("< " + std::to_string(response.status) + " " + Hex(response.body));
    return response;
}

AirSyncResponse AirSyncServer::HandleLocked(const AirSyncRequest& request) {
    AirSyncResponse response;
    response.headers.emplace_back("MS-Server-ActiveSync", "6.5.7638.1");
    response.headers.emplace_back("Cache-Control", "private");
    const auto path = request.target.substr(0, request.target.find('?'));
    if (Lower(path) == "/microsoft-server-activesync/syncstat.dll") {
        // Progress from the guest's sync engine, which needs only a success answer.
        const std::string text(request.body.begin(), request.body.end());
        if (text.find("<SyncEnd") != std::string::npos) syncEnd = true;
        return response;
    }
    if (Lower(path) != "/microsoft-server-activesync") {
        response.status = 404;
        return response;
    }
    if (request.method == "OPTIONS") {
        response.headers.emplace_back("MS-ASProtocolVersions", "1.0,2.0,2.1,2.5");
        response.headers.emplace_back("MS-ASProtocolCommands",
                                      "Sync,SendMail,SmartForward,SmartReply,GetAttachment,GetHierarchy,CreateCollection,"
                                      "DeleteCollection,MoveCollection,FolderSync,FolderCreate,FolderDelete,FolderUpdate,"
                                      "MoveItems,GetItemEstimate,MeetingResponse,ResolveRecipients,ValidateCert,Provision,"
                                      "Search,Ping");
        response.headers.emplace_back("Public", "OPTIONS,POST");
        response.headers.emplace_back("Allow", "OPTIONS,POST");
        return response;
    }
    if (request.method != "POST") {
        response.status = 405;
        return response;
    }
    const auto command = QueryValue(request.target, "Cmd");
    int status = 200;
    if (command == "FolderSync") response.body = FolderSync(request.body, status);
    else if (command == "Sync") response.body = Sync(request, status);
    else if (command == "GetItemEstimate") response.body = Estimate(request.body, status);
    else status = 501;
    response.status = status;
    if (!response.body.empty()) response.headers.emplace_back("Content-Type", "application/vnd.ms-sync.wbxml");
    return response;
}

Bytes AirSyncServer::FolderSync(const Bytes& body, int& status) {
    WbxmlNode request;
    std::string error;
    if (!DecodeWbxml(body.data(), body.size(), request, error) || request.page != pageFolders || request.tag != fh::FolderSync) {
        status = 400;
        return {};
    }
    const auto key = request.Text(pageFolders, fh::SyncKey, "0");
    WbxmlNode out(pageFolders, fh::FolderSync);
    out.Add(pageFolders, fh::Status, "1");
    const auto current = FolderListKey(profile, deviceKey);
    out.Add(pageFolders, fh::SyncKey, current);
    foldersStale = key != "0" && key != current;
    if (key == "0") {
        auto& changes = out.Add(pageFolders, fh::Changes);
        std::vector<const FolderInfo*> offered;
        for (const auto& folder : folderInfo)
            if (std::find(kinds.begin(), kinds.end(), folder.kind) != kinds.end()) offered.push_back(&folder);
        changes.Add(pageFolders, fh::Count, std::to_string(offered.size()));
        for (const auto* folder : offered) {
            auto& add = changes.Add(pageFolders, fh::Add);
            add.Add(pageFolders, fh::ServerId, folder->id);
            add.Add(pageFolders, fh::ParentId, "0");
            add.Add(pageFolders, fh::DisplayName, folder->name);
            add.Add(pageFolders, fh::Type, folder->type);
        }
    } else if (foldersStale) {
        // It may be an older session, and it goes on to start every folder from 0 without posting its old keys.
        if (!AirSyncNewPartnership(profile, deviceKey, error)) {
            status = 500;
            return {};
        }
        out.children.clear();
        out.Add(pageFolders, fh::Status, "9");  // invalid sync key: start again from 0
    }
    return EncodeWbxml(out);
}

Bytes AirSyncServer::Sync(const AirSyncRequest& frame, int& status) {
    const auto& body = frame.body;
    if (!lastSyncRequest.empty() && body == lastSyncRequest && frame.target == lastSyncTarget) {
        // The guest never took the answer.
        for (const auto kind : lastSyncKinds) taken.erase(kind), Refused(kind);
        return lastSyncResponse;
    }
    WbxmlNode request;
    std::string error;
    if (!DecodeWbxml(body.data(), body.size(), request, error) || request.page != pageAirSync || request.tag != as::Sync) {
        status = 400;
        return {};
    }
    // WM5 retries a single Delete with the old key if its response is lost.
    constexpr auto replayKey = "airsync-delete-reply";
    const auto* list = request.Find(pageAirSync, as::Collections);
    const auto* single = list && list->children.size() == 1 ? &list->children.front() : nullptr;
    const auto* commands = single ? single->Find(pageAirSync, as::Commands) : nullptr;
    const bool replayable = commands && commands->children.size() == 1 &&
                            commands->children.front().page == pageAirSync &&
                            commands->children.front().tag == as::Delete;
    const auto digest = replayable ?
        Sha256Hex(reinterpret_cast<const uint8_t*>(frame.target.data()), frame.target.size()) +
        Sha256Hex(body.data(), body.size()) : std::string();

    WbxmlNode out(pageAirSync, as::Sync);
    auto& collections = out.Add(pageAirSync, as::Collections);
    // All or nothing: a request that fails leaves the profile and the keys as they were, so
    // the device's retry is applied once.
    const auto saved = std::make_tuple(timeZone, settled, overwriteQueued, counts, actions, sent, taken, stale, given);
    review.questions.clear();
    review.removals.clear();
    const auto reviewed = review;
    std::map<PimKind, SyncReceipt> done;
    std::vector<PimKind> confirmed, refused;
    std::map<PimKind, std::set<int64_t>> crossed;
    std::map<PimKind, std::pair<AirSyncCounts, std::vector<SyncReceipt::Touched>>> latest;
    Bytes response;
    std::set<PimKind> asked;
    try {
        Change change(profile, durable);
        std::string replayScope, replayPrefix;
        // The guest goes on to another folder once it has taken an answer.
        for (const auto& [kind, unused] : sent) taken.insert(kind);
        if (list) {
            for (const auto& collection : list->children) {
                if (collection.tag != as::Collection) continue;
                const auto id = collection.Text(pageAirSync, as::CollectionId);
                const auto* folder = OfferedFolder(id, collection.Text(pageAirSync, as::Class), kinds);
                auto& result = collections.Add(pageAirSync, as::Collection);
                if (!folder) {
                    result.Add(pageAirSync, as::Class, collection.Text(pageAirSync, as::Class));
                    result.Add(pageAirSync, as::SyncKey, collection.Text(pageAirSync, as::SyncKey, "0"));
                    result.Add(pageAirSync, as::CollectionId, id);
                    result.Add(pageAirSync, as::Status, "8");
                    continue;
                }
                const auto scope = "airsync:" + deviceKey + "/" + folder->className;
                const auto prior = profile.DeviceValue(scope, replayKey);
                const auto key = collection.Text(pageAirSync, as::SyncKey, "0");
                const auto action = Action(folder->kind);
                const char actionCode = '0' + int(action);
                // The reply only holds under the rules it was made with. Under others the request is worked through.
                std::string identity;
                if (replayable) {
                    SyncJudge policy;
                    policy.previewAll = review.judge->previewAll;
                    policy.askAllRemovals = review.judge->askAllRemovals;
                    if (const auto* rule = review.judge->Rule(folder->kind)) policy.rules[folder->kind] = *rule;
                    identity = digest + ":" + policy.Text() + ";";
                }
                if (replayable && Digits(key) && key != "0" && prior.compare(0, identity.size(), identity) == 0 &&
                    prior.size() > identity.size() + 3 && prior.size() <= identity.size() + 3 + maxReplayResponse &&
                    profile.DeviceValue(scope, "airsync-synckey") == std::to_string(std::stoll(key) + 1)) {
                    taken.erase(folder->kind);
                    stale.erase(folder->kind);
                    const auto offset = identity.size();
                    response.assign(prior.begin() + offset + 3, prior.end());
                    estimatedEmpty.erase(folder->kind);
                    if (prior[offset] == actionCode) {
                        settled[folder->kind] = prior[offset + 1] == '1';
                        overwriteQueued[folder->kind] = prior[offset + 2] == '1';
                    }
                    change.Commit();
                    lastSyncKinds = {folder->kind};
                    lastSyncTarget = frame.target;
                    lastSyncRequest = body;
                    lastSyncResponse = response;
                    return response;
                }
                asked.insert(folder->kind);
                CollectionSync sync(profile, deviceKey, *folder, counts, timeZone, action,
                                    overwriteQueued[folder->kind], review);
                estimatedEmpty.erase(folder->kind);
                settled[folder->kind] = sync.Run(collection, result, replayable);
                if (sync.Before() == CollectionSync::Outcome::confirmed) {
                    Count(sent[folder->kind]);
                    confirmed.push_back(folder->kind);
                } else if (sync.Before() == CollectionSync::Outcome::lost) {
                    refused.push_back(folder->kind);
                }
                if (sync.Before() == CollectionSync::Outcome::stale) stale.insert(folder->kind);
                else stale.erase(folder->kind);
                done[folder->kind] = sync.Done();
                crossed[folder->kind] = sync.Crossed();
                latest[folder->kind] = {sync.Sent(), sync.Given()};
                taken.erase(folder->kind);
                if (result.Text(pageAirSync, as::Status) != "1") continue;
                if (!prior.empty()) Must(profile.SetDeviceValue(scope, replayKey, "", &error), error);
                if (replayable && key != "0") {
                    replayScope = scope;
                    replayPrefix = identity + actionCode + (settled[folder->kind] ? '1' : '0') +
                                   (overwriteQueued[folder->kind] ? '1' : '0');
                }
            }
        }
        response = EncodeWbxml(out);
        if (!replayScope.empty()) {
            if (response.size() > maxReplayResponse) throw std::runtime_error("AirSync durable reply exceeds its limit");
            replayPrefix.append(response.begin(), response.end());
            Must(profile.SetDeviceValue(replayScope, replayKey, replayPrefix, &error), error);
        }
        if (review.Open()) throw Unanswered();
        change.Commit();
    } catch (...) {
        std::tie(timeZone, settled, overwriteQueued, counts, actions, sent, taken, stale, given) = saved;
        // What is open stays for Handle to ask about.
        const auto questions = std::move(review.questions);
        const auto removals = std::move(review.removals);
        review = reviewed;
        review.questions = questions;
        review.removals = removals;
        throw;
    }
    for (const auto kind : confirmed) Give(kind), refusals.erase(kind);
    // Not for a request that is worked through again.
    for (const auto kind : refused) Refused(kind);
    // The device kept its own version of these over the edit it was sent.
    for (const auto& [kind, ids] : crossed) {
        auto& receipt = review.judge->Receipt(kind);
        auto& all = receipt.touched;
        const auto from = std::remove_if(all.begin(), all.end(), [&](const auto& t) { return t.to == SyncSide::device && ids.count(t.record); });
        receipt.toDevice -= std::min(receipt.toDevice, unsigned(all.end() - from));
        all.erase(from, all.end());
    }
    for (auto& [kind, answer] : latest) {
        sent[kind] = answer.first;
        given[kind] = std::move(answer.second);
    }
    for (auto& [kind, more] : done) {
        auto& receipt = review.judge->Receipt(kind);
        receipt.fromDevice += more.fromDevice;
        receipt.deleted += more.deleted;
        receipt.conflicts += more.conflicts;
        receipt.unsupported += more.unsupported;
        for (const auto& touched : more.touched) receipt.touched.push_back(touched);
    }
    lastSyncKinds = std::move(asked);
    lastSyncTarget = frame.target;
    lastSyncRequest = body;
    lastSyncResponse = std::move(response);
    return lastSyncResponse;
}

Bytes AirSyncServer::Estimate(const Bytes& body, int& status) {
    WbxmlNode request;
    std::string error;
    if (!DecodeWbxml(body.data(), body.size(), request, error) || request.page != pageEstimate ||
        request.tag != ge::GetItemEstimate) {
        status = 400;
        return {};
    }
    WbxmlNode out(pageEstimate, ge::GetItemEstimate);
    const auto saved = overwriteQueued;
    try {
        Change change(profile);
        if (const auto* list = request.Find(pageEstimate, ge::Collections)) {
            for (const auto& collection : list->children) {
                const auto id = collection.Text(pageEstimate, ge::CollectionId);
                // A folder that isn't offered is an invalid collection, as Sync refuses it.
                const auto* folder = OfferedFolder(id, collection.Text(pageEstimate, ge::Class), kinds);
                auto& response = out.Add(pageEstimate, ge::Response);
                response.Add(pageEstimate, ge::Status, folder ? "1" : "2");
                auto& item = response.Add(pageEstimate, ge::Collection);
                if (!folder) {
                    item.Add(pageEstimate, ge::CollectionId, id);
                    continue;
                }
                item.Add(pageEstimate, ge::Class, folder->className);
                item.Add(pageEstimate, ge::CollectionId, folder->id);
                CollectionSync sync(profile, deviceKey, *folder, counts, timeZone, Action(folder->kind),
                                    overwriteQueued[folder->kind], review);
                const auto pending = sync.Pending(collection.Text(pageAirSync, as::SyncKey));
                if (sync.Before() == CollectionSync::Outcome::confirmed) taken.insert(folder->kind);
                else taken.erase(folder->kind);
                item.Add(pageEstimate, ge::Estimate, std::to_string(pending));
                // With nothing to send and no changes of its own, WM5 sends no Sync for the folder
                // after this, so the estimate is its last word on it.
                const auto key = profile.DeviceValue("airsync:" + deviceKey + "/" + folder->className, "airsync-synckey");
                if (!pending && !key.empty() && key != "0") estimatedEmpty.insert(folder->kind);
                else estimatedEmpty.erase(folder->kind);
            }
        }
        change.Commit();
    } catch (...) {
        overwriteQueued = saved;
        throw;
    }
    return EncodeWbxml(out);
}

void AirSyncServer::Active() {
    std::lock_guard lock(mutex);
    last = Now();
}

void AirSyncServer::Serve(SyncStream& stream) {
    Bytes buffer;
    uint8_t chunk[4096];
    unsigned answered = 0;  // the last request answered here
    struct Receiving {
        AirSyncServer& server;
        bool on{false};
        void Set(bool now) {
            if (now == on) return;
            std::lock_guard lock(server.mutex);
            on = now;
            if (on) ++server.receiving;
            else --server.receiving;
        }
        ~Receiving() { Set(false); }
    } receiving{*this};
    for (;;) {
        {
            std::lock_guard lock(mutex);
            if (stopping) return;
        }
        static const char separator[] = "\r\n\r\n";
        auto headerEnd = std::search(buffer.begin(), buffer.end(), separator, separator + 4);
        if (headerEnd == buffer.end()) {
            if (buffer.size() > 65536) return;
            const long count = stream.Read(chunk, sizeof(chunk), 500);
            if (count < 0) {
                // The guest closes the connection itself after the last answer. An older one can
                // close while a newer answer is still on its way.
                std::lock_guard lock(mutex);
                if (!stopping && answered && answered == requests && stream.Drained())
                    for (const auto& [kind, unused] : sent) taken.insert(kind);
                return;
            }
            buffer.insert(buffer.end(), chunk, chunk + count);
            if (count) Active();
            receiving.Set(!buffer.empty());
            continue;
        }
        const std::string head(buffer.begin(), headerEnd);
        AirSyncRequest request;
        size_t lineEnd = head.find("\r\n");
        const auto line = head.substr(0, lineEnd);
        const auto space1 = line.find(' '), space2 = line.find(' ', space1 + 1);
        if (space1 == std::string::npos || space2 == std::string::npos) return;
        request.method = line.substr(0, space1);
        request.target = line.substr(space1 + 1, space2 - space1 - 1);
        while (lineEnd != std::string::npos && lineEnd < head.size()) {
            const auto start = lineEnd + 2;
            lineEnd = head.find("\r\n", start);
            const auto header = head.substr(start, lineEnd == std::string::npos ? std::string::npos : lineEnd - start);
            const auto colon = header.find(':');
            if (colon == std::string::npos) continue;
            auto value = header.substr(colon + 1);
            value.erase(0, value.find_first_not_of(" \t"));
            request.headers[Lower(header.substr(0, colon))] = value;
        }
        // A Content-Length that isn't a plain number up to 8 MB closes the connection.
        const auto lengthText = request.headers["content-length"];
        if (!lengthText.empty() && !Digits(lengthText)) return;
        const size_t length = lengthText.empty() ? 0 : size_t(std::stoll(lengthText));
        if (length > (8u << 20)) return;
        const size_t bodyStart = size_t(headerEnd - buffer.begin()) + 4;
        while (buffer.size() < bodyStart + length) {
            const long count = stream.Read(chunk, sizeof(chunk), 500);
            if (count < 0) return;
            buffer.insert(buffer.end(), chunk, chunk + count);
            if (count) Active();
            std::lock_guard lock(mutex);
            if (stopping) return;
        }
        request.body.assign(buffer.begin() + long(bodyStart), buffer.begin() + long(bodyStart + length));
        buffer.erase(buffer.begin(), buffer.begin() + long(bodyStart + length));

        const auto response = Handle(request);
        receiving.Set(!buffer.empty());
        const char* reason = response.status == 200 ? "OK" : response.status == 404 ? "Not Found"
                             : response.status == 400 ? "Bad Request" : response.status == 501 ? "Not Implemented"
                                                                                                : "Error";
        std::string out = "HTTP/1.1 " + std::to_string(response.status) + " " + reason + "\r\n";
        for (const auto& [name, value] : response.headers) out += name + ": " + value + "\r\n";
        out += "Content-Length: " + std::to_string(response.body.size()) + "\r\n\r\n";
        Bytes bytes = Text(out);
        bytes.insert(bytes.end(), response.body.begin(), response.body.end());
        if (!stream.Write(bytes.data(), bytes.size())) return;
        Active();
        answered = response.request;
    }
}

void AirSyncServer::Stop() {
    std::lock_guard lock(mutex);
    stopping = true;
}

void AirSyncServer::UploadFirst() {
    std::lock_guard lock(mutex);
    review.uploadFirst = true;
    for (const auto kind : kinds) {
        const auto scope = "airsync:" + deviceKey + "/" + FindFolder(AirSyncFolderId(kind), {})->className;
        if (Action(kind) == PimAction::synchronize && !profile.DeviceValue(scope, "airsync-collecting").empty())
            review.collecting.insert(kind);
    }
}

bool AirSyncServer::Finished() const {
    std::lock_guard lock(mutex);
    return review.collecting.empty() && RoundFinished();
}

bool AirSyncServer::RoundFinished() const {
    if (!stale.empty() || foldersStale || receiving || asking) return false;
    if (syncEnd) return true;
    // A folder whose estimate was empty is done once the guest has stayed quiet a while longer,
    // in case its own changes are still on the way.
    const bool quiet = Now() - last > emptyEstimateQuiet;
    for (const auto kind : kinds) {
        auto it = settled.find(kind);
        if ((it == settled.end() || !it->second) && !(quiet && estimatedEmpty.count(kind))) return false;
    }
    return !kinds.empty();
}

std::chrono::steady_clock::duration AirSyncServer::Idle() const {
    std::lock_guard lock(mutex);
    return asking ? std::chrono::steady_clock::duration::zero() : Now() - last;
}

unsigned AirSyncServer::Requests() const {
    std::lock_guard lock(mutex);
    return requests;
}

void AirSyncServer::Refused(PimKind kind) {
    // The first answer and four more.
    if (++refusals[kind] < 4 || !failure.empty()) return;
    const auto* folder = FindFolder(AirSyncFolderId(kind), {});
    failure = std::string("The device keeps refusing the ") + folder->name + " answer. Nothing was lost.";
}

bool AirSyncServer::StartAgain(bool ended) {
    std::lock_guard lock(mutex);
    bool fresh = foldersStale && !foldersRestarted;
    foldersRestarted |= foldersStale;
    for (const auto kind : stale) fresh |= restarted.insert(kind).second;
    if (ended && !review.collecting.empty() && RoundFinished()) {
        // An interrupted round leaves the marker on disk so a reconnect still waits for the upload.
        std::string error;
        for (auto kind : review.collecting) {
            const auto scope = "airsync:" + deviceKey + "/" + FindFolder(AirSyncFolderId(kind), {})->className;
            Must(profile.SetDeviceValue(scope, "airsync-collecting", "", &error), error);
            settled.erase(kind);
            estimatedEmpty.erase(kind);
        }
        review.collecting.clear();
        fresh = true;
    }
    if (fresh) syncEnd = false, last = Now();
    return fresh;
}

std::string AirSyncServer::Failure() const {
    std::lock_guard lock(mutex);
    return failure;
}

void AirSyncServer::Count(const AirSyncCounts& more) {
    counts.toDevice += more.toDevice;
    counts.deleted += more.deleted;
}

AirSyncCounts AirSyncServer::Counts() const {
    std::lock_guard lock(mutex);
    auto total = counts;
    for (const auto& [kind, more] : sent) total.toDevice += more.toDevice, total.deleted += more.deleted;
    return total;
}

unsigned AirSyncServer::Waiting() const {
    std::lock_guard lock(mutex);
    return unsigned(review.waiting.size());
}

AirSyncCounts AirSyncServer::Unconfirmed() const {
    std::lock_guard lock(mutex);
    AirSyncCounts total;
    for (const auto& [kind, more] : sent)
        if (!taken.count(kind)) total.toDevice += more.toDevice, total.deleted += more.deleted;
    return total;
}

std::string AirSyncServer::LastError() const {
    std::lock_guard lock(mutex);
    return lastError;
}

}  // namespace frondSync
