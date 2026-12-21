#include "PimRecords.h"

#include <algorithm>
#include <charconv>
#include <codecvt>
#include <ctime>
#include <locale>
#include <stdexcept>

namespace frondNewton {
using frondSync::PimRecord;
using Kind = Nsof::Kind;
using Id = Nsof::Id;

constexpr int64_t unixEpoch = 2082844800;

static void require(bool ok, const std::string& error) {
    if (!ok) throw std::runtime_error(error.empty() ? "Could not sync the Newton." : error);
}

static std::string field(const PimRecord& record, const char* key) {
    const auto found = record.fields.find(key);
    return found == record.fields.end() ? std::string{} : found->second;
}

static int number(std::string_view value, int fallback = 0) {
    int result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    return parsed.ec == std::errc() && parsed.ptr == value.data() + value.size() ? result : fallback;
}

static Bytes unicode(const std::string& text) {
    std::wstring_convert<std::codecvt_utf8_utf16<char16_t>, char16_t> utf;
    Bytes bytes;
    for (auto c : utf.from_bytes(text)) {
        bytes.push_back(uint8_t(c >> 8));
        bytes.push_back(uint8_t(c));
    }
    bytes.insert(bytes.end(), {0, 0});
    return bytes;
}

Id symbol(Nsof& graph, const std::string& text) {
    Nsof::Node node;
    node.kind = Kind::symbol;
    node.text = text;
    return graph.Add(std::move(node));
}

static Id string(Nsof& graph, const std::string& text) {
    Nsof::Node node;
    node.kind = Kind::string;
    node.text = text;
    node.bytes = unicode(text);
    return graph.Add(std::move(node));
}

Id integer(Nsof& graph, int value) {
    require(value >= -(1 << 29) && value < (1 << 29), "A Newton record value is out of range.");
    Nsof::Node node;
    node.kind = Kind::immediate;
    node.immediate = uint32_t(value) << 2;
    return graph.Add(std::move(node));
}

Id container(Nsof& graph, Kind kind) {
    Nsof::Node node;
    node.kind = kind;
    return graph.Add(std::move(node));
}

static bool sameSymbol(std::string_view a, std::string_view b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [&](char first, char second) { return lower(first) == lower(second); });
}

void set(Nsof& graph, Id frame, const char* key, Id value) {
    if (auto* node = graph.Get(frame); node && node->kind == Kind::frame) {
        for (size_t i = 0; i < node->keys.size(); ++i) {
            if (!sameSymbol(graph.Text(node->keys[i]), key)) continue;
            node->values[i] = value;
            return;
        }
        const Id tag = symbol(graph, key);
        graph.Get(frame)->keys.push_back(tag);
        graph.Get(frame)->values.push_back(value);
    }
}

void remove(Nsof& graph, Id frame, const char* key) {
    auto* node = graph.Get(frame);
    for (size_t i = 0; i < node->keys.size(); ++i) {
        if (!sameSymbol(graph.Text(node->keys[i]), key)) continue;
        node->keys.erase(node->keys.begin() + i);
        node->values.erase(node->values.begin() + i);
        return;
    }
}

static std::string text(const Nsof& graph, Id frame, const char* tag) {
    const auto id = graph.Slot(frame, tag);
    const auto* node = graph.Get(id);
    return node && node->kind == Kind::binary ? Utf16(node->bytes) : graph.Text(id);
}

static void replaceText(Nsof& graph, Id frame, const char* tag, const std::string& value) {
    if (text(graph, frame, tag) == value) return;
    const auto* old = graph.Get(graph.Slot(frame, tag));
    if (old && old->kind == Kind::binary) {
        auto updated = *old;
        updated.bytes = unicode(value);
        set(graph, frame, tag, graph.Add(std::move(updated)));
    } else {
        set(graph, frame, tag, string(graph, value));
    }
}

static std::string date(int minutes) {
    const std::time_t seconds = int64_t(minutes) * 60 - unixEpoch;
    std::tm d{};
#ifdef _WIN32
    if (gmtime_s(&d, &seconds) != 0) return {};
#else
    if (!gmtime_r(&seconds, &d)) return {};
#endif
    char s[32];
    return std::strftime(s, sizeof(s), "%Y-%m-%d", &d) ? s : std::string{};
}

static std::string timeText(int minutes) {
    char s[16];
    std::snprintf(s, sizeof(s), "%02d:%02d", minutes / 60 % 24, minutes % 60);
    return s;
}

static int stamp(const std::string& day, const std::string& time = {}) {
    require(day.size() == 10 && day[4] == '-' && day[7] == '-', "Choose a date for the Newton record.");
    const int year = number(std::string_view(day).substr(0, 4));
    const int month = number(std::string_view(day).substr(5, 2));
    const int dateNumber = number(std::string_view(day).substr(8, 2));
    require(year >= 1904 && year <= 3000 && month >= 1 && month <= 12 && dateNumber >= 1 && dateNumber <= 31,
            "Invalid Newton record date.");
    const auto leap = [](int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); };
    const int monthDays[]{31, 28 + leap(year), 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    require(dateNumber <= monthDays[month - 1], "Invalid Newton record date.");
    int64_t days = dateNumber - 1;
    for (int y = 1904; y < year; ++y) days += 365 + leap(y);
    for (int m = 1; m < month; ++m) days += monthDays[m - 1];
    int h = 0, m = 0;
    if (!time.empty()) {
        require(time.size() == 5 && time[2] == ':', "Invalid Newton record time.");
        h = number(std::string_view(time).substr(0, 2), -1);
        m = number(std::string_view(time).substr(3, 2), -1);
        require(h >= 0 && h < 24 && m >= 0 && m < 60, "Invalid Newton record time.");
    }
    const auto total = days * 1440 + h * 60 + m;
    require(total >= 0 && total < (1 << 29), "The date is outside the Newton calendar.");
    return int(total);
}

std::optional<Soup> soupFor(const std::string& name) {
    if (name == "Names") return Soup{name, PimKind::contacts};
    if (name == "Notes") return Soup{name, PimKind::memos};
    if (name == "To do" || name == "To Do" || name == "To Do List") return Soup{name, PimKind::tasks};
    if (name == "Calendar" || name == "Dates") return Soup{name, PimKind::calendar};
    if (name == "Calendar Notes") return Soup{name, PimKind::calendar, true};
    if (name == "Repeat Meetings") return Soup{name, PimKind::calendar, false, true};
    if (name == "Repeat Notes") return Soup{name, PimKind::calendar, true, true};
    return std::nullopt;
}

constexpr std::pair<const char*, const char*> contacts[] = {
    {"company", "company"}, {"title", "title"}, {"street", "address"}, {"city", "city"},
    {"state", "region"}, {"postalCode", "postal_code"}, {"country", "country"}, {"note", "notes"},
    {"email", "email"}
};

static void readText(const Nsof& graph, Id frame, const char* key, PimRecord& out, const char* dest) {
    if (auto value = text(graph, frame, key); !value.empty()) out.fields[dest] = std::move(value);
}

static void noteParts(const Nsof& graph, Id id, std::vector<Id>& parts, unsigned depth, size_t& budget) {
    if (depth > 4 || !budget) return;
    --budget;
    const auto* node = graph.Get(id);
    if (!node) return;
    if (node->kind == Kind::string) {
        parts.push_back(id);
    } else if (node->kind == Kind::frame) {
        noteParts(graph, graph.Slot(id, "text"), parts, depth + 1, budget);
        noteParts(graph, graph.Slot(id, "data"), parts, depth + 1, budget);
    } else if (node->kind == Kind::array || node->kind == Kind::plainArray) {
        for (const auto child : node->values) noteParts(graph, child, parts, depth + 1, budget);
    }
}

static std::vector<Id> noteParts(const Nsof& graph, Id root) {
    std::vector<Id> parts;
    size_t budget = 65536;
    noteParts(graph, root, parts, 0, budget);
    return parts;
}

static std::string readPaper(const Nsof& graph, Id root) {
    std::string body;
    for (const auto part : noteParts(graph, root)) {
        if (!body.empty()) body += '\n';
        body += graph.Text(part);
    }
    return body;
}

static void writePaper(Nsof& graph, Id root, const std::string& body) {
    const auto parts = noteParts(graph, root);
    if (parts.empty()) {
        auto data = graph.Slot(root, "data");
        if (!graph.Get(data) || graph.Get(data)->kind != Kind::plainArray) {
            data = container(graph, Kind::plainArray);
            set(graph, root, "data", data);
        }
        const auto paragraph = container(graph, Kind::frame);
        set(graph, paragraph, "viewStationery", symbol(graph, "para"));
        set(graph, paragraph, "viewFont", integer(graph, 12290));
        Nsof::Node bounds;
        bounds.kind = Kind::rectangle;
        bounds.bytes = {0, 0, 16, 204};
        set(graph, paragraph, "viewBounds", graph.Add(std::move(bounds)));
        set(graph, paragraph, "text", string(graph, body));
        graph.Get(data)->values.push_back(paragraph);
    } else {
        // Keep the surrounding frames, strokes and references when replacing just the text.
        for (size_t i = 0; i < parts.size(); ++i) {
            auto* node = graph.Get(parts[i]);
            node->text = i == 0 ? body : "";
            node->bytes = unicode(node->text);
        }
    }
}

Id boolean(Nsof& graph, bool value) {
    if (!value) return graph.Add({});
    Nsof::Node node;
    node.kind = Kind::immediate;
    node.immediate = 0x1a;
    return graph.Add(std::move(node));
}

static void readRepeat(const Nsof& graph, Id root, PimRecord& out) {
    const int mode = graph.Integer(graph.Slot(root, "repeatType")).value_or(5);
    const unsigned raw = unsigned(graph.Integer(graph.Slot(root, "mtgInfo")).value_or(0)) & 0x00ffffff;
    int type = 0, interval = 1, on = 0;
    if (mode == 0 && (raw & 31) == 31) {
        for (int day = 0; day < 7; ++day)
            if (raw & (0x800 >> day)) on |= 1 << day;
        if (on) type = on == 127 ? 1 : 2;
    } else if (mode == 1) {
        for (int week = 0; week < 5; ++week)
            for (int day = 0; day < 7; ++day)
                if (raw == ((0x800u >> day) | (16u >> week))) type = 3, on = week * 7 + day;
    } else if (mode == 2) {
        type = 4;
    } else if (mode == 3) {
        type = 5;
    } else if (mode == 4 && (raw & 255)) {
        type = 1;
        interval = int(raw & 255);
    }
    if (!type) return;
    out.fields["repeatType"] = std::to_string(type);
    out.fields["repeatInterval"] = std::to_string(interval);
    if (type == 2 || type == 3) out.fields["repeatOn"] = std::to_string(on);
    if (const auto stop = graph.Integer(graph.Slot(root, "mtgStopDate")); stop && *stop > 0)
        out.fields["repeatUntil"] = date(*stop);
}

static void writeRepeat(Nsof& graph, Id root, const PimRecord& record, int start) {
    const int type = number(field(record, "repeatType"));
    if (!type) return;
    const int interval = number(field(record, "repeatInterval"), 1);
    const int on = number(field(record, "repeatOn"));
    const auto calendarDate = date(start);
    int mode = 0, details = 0;
    switch (type) {
        case 1:
            require(interval > 0 && interval <= 255, "The Newton repeat interval is out of range.");
            if (interval == 1) details = 0xfff;
            else mode = 4, details = ((start / 1440) << 8) | interval;
            break;
        case 2:
            require(interval == 1 || (interval <= 36 && on && !(on & (on - 1))),
                    "The Newton cannot represent this weekly repeat.");
            require(on > 0 && on <= 127, "Choose the days of the Newton weekly repeat.");
            if (interval == 1) {
                details = 31;
                for (int day = 0; day < 7; ++day)
                    if (on & (1 << day)) details |= 0x800 >> day;
            } else mode = 4, details = ((start / 1440) << 8) | (interval * 7);
            break;
        case 3:
            require(interval == 1 && on >= 0 && on < 35, "The Newton cannot represent this monthly repeat.");
            mode = 1;
            details = (0x800 >> (on % 7)) | (16 >> (on / 7));
            break;
        case 4:
        case 5:
            require(interval == 1, "The Newton cannot represent this calendar repeat interval.");
            mode = type == 4 ? 2 : 3;
            details = number(std::string_view(calendarDate).substr(8, 2));
            if (type == 5) details |= number(std::string_view(calendarDate).substr(5, 2)) << 8;
            break;
        default: throw std::runtime_error("The Newton cannot represent this calendar repeat.");
    }
    const int reserved = graph.Integer(graph.Slot(root, "mtgInfo")).value_or(0) & ~0x00ffffff;
    set(graph, root, "repeatType", integer(graph, mode));
    set(graph, root, "mtgInfo", integer(graph, reserved | (details & 0x00ffffff)));
    const auto until = field(record, "repeatUntil");
    if (!until.empty()) set(graph, root, "mtgStopDate", integer(graph, stamp(until)));
    else remove(graph, root, "mtgStopDate");
}

bool decode(const Soup& soup, const Bytes& raw, PimRecord& out) {
    Nsof graph;
    Id root;
    size_t offset = 0;
    require(graph.Read(raw, offset, root) && offset == raw.size() && graph.Get(root)->kind == Kind::frame,
            "Could not read a Newton " + soup.name + " record.");
    out.kind = soup.kind;
    out.extras[rawKey] = raw;
    out.extras[soupKey] = Bytes(soup.name.begin(), soup.name.end());
    out.category = text(graph, root, "labels");
    if (out.category.empty()) out.category = text(graph, root, "folder");
    if (soup.kind == PimKind::contacts) {
        const auto person = graph.Slot(root, "name");
        readText(graph, person, "first", out, "firstName");
        readText(graph, person, "last", out, "lastName");
        for (const auto& [host, wire] : contacts) readText(graph, root, wire, out, host);
        const auto* phones = graph.Get(graph.Slot(root, "phones"));
        if (phones) {
            for (size_t i = 0; i < std::min<size_t>(phones->values.size(), 6); ++i) {
                const auto* entry = graph.Get(phones->values[i]);
                if (!entry) continue;
                const auto value = entry->kind == Kind::binary ? Utf16(entry->bytes) : graph.Text(phones->values[i]);
                if (!value.empty()) out.fields["phone" + std::to_string(i + 1)] = value;
            }
        }
    } else if (soup.kind == PimKind::calendar) {
        const auto start = graph.Integer(graph.Slot(root, "mtgStartDate"));
        if (!start || *start < 0) return false;  // A note attached to one recurrence is part of that meeting.
        readText(graph, root, "mtgText", out, "summary");
        out.fields["date"] = date(*start);
        if (!soup.allDay) {
            out.fields["startTime"] = timeText(*start);
            const int duration = graph.Integer(graph.Slot(root, "mtgDuration")).value_or(0);
            if (duration > 0) out.fields["endTime"] = timeText(*start + duration);
        }
        if (soup.repeat) readRepeat(graph, root, out);
        if (const auto alarm = graph.Integer(graph.Slot(root, "mtgAlarm")); alarm && *alarm >= 0) {
            out.fields["alarmAdvance"] = std::to_string(soup.repeat ? *alarm : std::max(0, *start - *alarm));
            out.fields["alarmUnit"] = "0";
        }
    } else if (soup.kind == PimKind::tasks) {
        const auto body = soup.legacy ? readPaper(graph, root) : text(graph, root, "text");
        if (!body.empty()) out.fields["summary"] = body;
        const auto* done = graph.Get(graph.Slot(root, "mtgDone"));
        if (done && done->kind != Kind::nil) out.fields["complete"] = "1";
        const char* dueSlot = soup.legacy ? "mtgStartDate" : "date";
        if (const auto due = graph.Integer(graph.Slot(root, dueSlot)); due && *due > 0)
            out.fields["dueDate"] = date(*due);
        if (const auto priority = graph.Integer(graph.Slot(root, "mtgPriority")); priority && *priority <= 2)
            out.fields["priority"] = std::to_string(*priority + 1);
    } else {
        auto body = readPaper(graph, root);
        if (!body.empty()) out.fields["text"] = std::move(body);
        else return false;  // Keep ink-only notes and stock blank paper outside the conduit.
    }
    return true;
}

Bytes encode(const Soup& soup, const PimRecord& record, const Bytes* base, int guestTime) {
    Nsof graph;
    Id root;
    size_t offset = 0;
    if (!base) {
        const auto old = record.extras.find(rawKey);
        if (old != record.extras.end()) base = &old->second;
    }
    if (base) {
        require(graph.Read(*base, offset, root) && offset == base->size() && graph.Get(root)->kind == Kind::frame,
                "Could not recover a Newton record's original fields.");
    } else {
        root = container(graph, Kind::frame);
    }
    if (record.category != (graph.Slot(root, "labels") != Nsof::missing ? text(graph, root, "labels") : text(graph, root, "folder")))
        set(graph, root, "labels", record.category.empty() ? graph.Add({}) : symbol(graph, record.category));
    if (soup.kind == PimKind::contacts) {
        auto person = graph.Slot(root, "name");
        if (!graph.Get(person) || graph.Get(person)->kind != Kind::frame) {
            person = container(graph, Kind::frame);
            set(graph, root, "name", person);
        }
        if (!base) {
            set(graph, root, "cardType", integer(graph, 0));
            set(graph, person, "class", symbol(graph, "person"));
        }
        replaceText(graph, person, "first", field(record, "firstName"));
        replaceText(graph, person, "last", field(record, "lastName"));
        for (const auto& [host, wire] : contacts) replaceText(graph, root, wire, field(record, host));
        const auto cardType = graph.Integer(graph.Slot(root, "cardType")).value_or(0);
        const auto sorting = cardType == 2 || cardType == 3 || field(record, "lastName").empty() ?
                             field(record, "company") : field(record, "lastName");
        replaceText(graph, root, "sortOn", sorting);
        const auto* original = graph.Get(graph.Slot(root, "phones"));
        const auto old = original ? original->values : std::vector<Id>{};
        auto phones = graph.Slot(root, "phones");
        if (!old.empty() || !field(record, "phone1").empty()) {
            if (!original) {
                phones = container(graph, Kind::plainArray);
                set(graph, root, "phones", phones);
            }
            std::vector<Id> edited;
            for (size_t i = 0; i < std::max<size_t>(old.size(), 6); ++i) {
                if (i >= 6) {
                    edited.push_back(old[i]);
                    continue;
                }
                const auto value = field(record, ("phone" + std::to_string(i + 1)).c_str());
                if (value.empty()) continue;
                if (i < old.size() && graph.Get(old[i])->kind == Kind::binary) {
                    auto phone = *graph.Get(old[i]);
                    if (Utf16(phone.bytes) == value) edited.push_back(old[i]);
                    else {
                        phone.bytes = unicode(value);
                        edited.push_back(graph.Add(std::move(phone)));
                    }
                } else {
                    Nsof::Node phone;
                    phone.kind = Kind::binary;
                    phone.type = symbol(graph, "homePhone");
                    phone.bytes = unicode(value);
                    edited.push_back(graph.Add(std::move(phone)));
                }
            }
            graph.Get(phones)->values = std::move(edited);
        }
    } else if (soup.kind == PimKind::calendar) {
        const auto day = field(record, "date");
        const auto start = stamp(day, field(record, "startTime"));
        replaceText(graph, root, "mtgText", field(record, "summary"));
        set(graph, root, "mtgStartDate", integer(graph, start));
        if (soup.repeat) writeRepeat(graph, root, record, start);
        if (!base) {
            set(graph, root, "viewStationery", symbol(graph, soup.allDay ? "CribNote" : soup.repeat ? "repeatingMeeting" : "Meeting"));
            if (!soup.legacy) set(graph, root, "version", integer(graph, 2));
        }
        if (soup.allDay) {
            set(graph, root, "mtgDuration", integer(graph, 0));
        } else {
            const auto endText = field(record, "endTime");
            int duration = endText.empty() ? 30 : stamp(day, endText) - start;
            if (duration < 0) duration += 1440;
            set(graph, root, "mtgDuration", integer(graph, duration));
        }
        const auto alarm = field(record, "alarmAdvance");
        if (alarm.empty()) remove(graph, root, "mtgAlarm");
        else {
            const int unit = number(field(record, "alarmUnit"));
            const int64_t amount = int64_t(number(alarm)) * (unit == 1 ? 60 : unit == 2 ? 1440 : 1);
            require(amount >= 0 && amount < (1 << 29), "The Newton alarm advance is out of range.");
            require(soup.repeat || amount <= start, "The alarm precedes the Newton calendar.");
            set(graph, root, "mtgAlarm", integer(graph, soup.repeat ? int(amount) : start - int(amount)));
        }
    } else if (soup.kind == PimKind::tasks) {
        if (soup.legacy) {
            writePaper(graph, root, field(record, "summary"));
            if (!base) {
                set(graph, root, "viewStationery", symbol(graph, "ToDoItem"));
                set(graph, root, "height", integer(graph, 32));
            }
            if (const auto due = field(record, "dueDate"); !due.empty()) {
                const auto old = graph.Integer(graph.Slot(root, "mtgStartDate"));
                const int start = stamp(due);
                if (!old || *old / 1440 != start / 1440) set(graph, root, "mtgStartDate", integer(graph, start + 2));
            } else set(graph, root, "mtgStartDate", integer(graph, 0));
        } else {
            replaceText(graph, root, "text", field(record, "summary"));
            if (const auto due = field(record, "dueDate"); !due.empty()) set(graph, root, "date", integer(graph, stamp(due)));
            else set(graph, root, "date", integer(graph, 0));
        }
        set(graph, root, "mtgDone", boolean(graph, field(record, "complete") == "1"));
        const int priority = number(field(record, "priority"), 4);
        set(graph, root, "mtgPriority", integer(graph, std::clamp(priority - 1, 0, 3)));
    } else {
        writePaper(graph, root, field(record, "text"));
        if (!base) {
            set(graph, root, "viewStationery", symbol(graph, "paperRoll"));
            if (!soup.legacy) set(graph, root, "class", symbol(graph, "paperRoll"));
            set(graph, root, "height", integer(graph, 380));
            set(graph, root, "timeStamp", integer(graph, guestTime));
        }
    }
    Bytes encoded;
    require(graph.Write(root, encoded, graph.Version() ? graph.Version() : 2), "Could not encode the Newton record.");
    return encoded;
}

bool selectedFor(const Soup& soup, const PimRecord& record) {
    if (soup.kind != PimKind::calendar) return true;
    const bool allDay = field(record, "startTime").empty();
    const bool repeat = !field(record, "repeatType").empty();
    const auto origin = record.extras.find(soupKey);
    if (origin != record.extras.end()) {
        if (const auto original = soupFor(std::string(origin->second.begin(), origin->second.end())); original)
            return original->allDay == soup.allDay && original->repeat == soup.repeat;
    }
    return allDay == soup.allDay && repeat == soup.repeat;
}

std::vector<std::string> conduitFields(PimKind kind) {
    switch (kind) {
        case PimKind::contacts: {
            std::vector<std::string> fields{"firstName", "lastName", "phone1", "phone2", "phone3", "phone4", "phone5", "phone6"};
            for (const auto& [name, unused] : contacts) fields.emplace_back(name);
            return fields;
        }
        case PimKind::calendar: return {"date", "startTime", "endTime", "summary", "alarmAdvance", "alarmUnit", "repeatType",
                                        "repeatInterval", "repeatOn", "repeatUntil"};
        case PimKind::tasks: return {"summary", "dueDate", "complete", "priority"};
        case PimKind::memos: return {"text"};
    }
    return {};
}


}  // namespace frondNewton
