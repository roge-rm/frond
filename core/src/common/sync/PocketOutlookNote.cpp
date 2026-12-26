#include "PocketOutlookNote.h"

#include <algorithm>

#include "PocketOutlookRecord.h"
#include "PwiNote.h"
#include "Sha256.h"

namespace frondSync {
namespace {

// Never sent as properties, so any number that isn't one of Pocket Outlook's will do.
constexpr uint16_t pathId = 0xfff2, attributesId = 0xfff3, textId = 0xfff4, keptId = 0xfff5;
constexpr uint16_t textType = 31, numberType = 19, blobType = 65;
constexpr char extension[] = ".pwi";
constexpr size_t extensionSize = 4;
// Of a new file: archive and compressed, as Notes makes them.
constexpr uint8_t newAttributes[]{0x20, 0x08, 0, 0};
// How much of the first line becomes the name. Notes lists less.
constexpr size_t nameLetters = 40;

const RraValue* Find(const RraRecord& record, uint16_t id) {
    const auto at = std::find_if(record.values.begin(), record.values.end(), [&](const RraValue& value) { return value.id == id; });
    return at == record.values.end() ? nullptr : &*at;
}
std::string Text(const RraRecord& record, uint16_t id) {
    const auto* value = Find(record, id);
    return value ? RraText(*value) : std::string();
}
void Set(RraRecord& record, uint16_t id, uint16_t type, Bytes data) {
    record.values.erase(std::remove_if(record.values.begin(), record.values.end(), [&](const RraValue& value) { return value.id == id; }), record.values.end());
    record.values.push_back({id, type, std::move(data)});
}
void SetText(RraRecord& record, uint16_t id, const std::string& text) { Set(record, id, textType, text.empty() ? Bytes{0, 0} : RraTextData(text)); }

std::string Lower(std::string text) {
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] >= 'A' && text[i] <= 'Z') text[i] += 'a' - 'A';
        // The capitals of Latin-1, which a note can have.
        else if (uint8_t(text[i]) == 0xc3 && i + 1 < text.size() && uint8_t(text[i + 1]) >= 0x80 && uint8_t(text[i + 1]) <= 0x9e && uint8_t(text[i + 1]) != 0x97) text[++i] += 0x20;
    }
    return text;
}
bool SameName(const std::string& a, const std::string& b) { return Lower(a) == Lower(b); }

size_t NameStart(const std::string& path) { return path.rfind('\\') + 1; }  // 0 without a folder
bool IsNote(const std::string& path) {
    return path.size() - NameStart(path) > extensionSize && SameName(path.substr(path.size() - extensionSize), extension);
}
// Those in a folder of that folder belong to the first.
std::string Category(const std::string& path) {
    const auto end = path.find('\\');
    auto out = end == path.npos ? std::string() : path.substr(0, end);
    std::replace(out.begin(), out.end(), ',', ' ');  // a comma would make two of it
    return out;
}
void SetPath(RraRecord& note, const std::string& path) {
    SetText(note, pathId, path);
    note.values.erase(std::remove_if(note.values.begin(), note.values.end(), [](const RraValue& value) { return value.id == rraCategoriesId; }), note.values.end());
    if (const auto category = Category(path); !category.empty()) SetText(note, rraCategoriesId, category);
}

bool Illegal(char c) { return uint8_t(c) < 0x20 || c == 0x7f || std::string("\\/:*?\"<>|").find(c) != std::string::npos; }
// The folder for a category, or nothing when it can't be one.
std::string Folder(const std::string& category) {
    if (category.empty() || category.size() > 64 || std::any_of(category.begin(), category.end(), Illegal) || category.find(',') != category.npos ||
        category.front() == ' ' || category.back() == ' ' || category.back() == '.') return {};
    for (const char* other : {"Templates", "Frond Sync", "WM5 Notes"})
        if (SameName(category, other)) return {};
    return category;
}

std::string Field(const PimRecord& memo) {
    const auto at = memo.fields.find("text");
    std::string out;
    if (at == memo.fields.end()) return out;
    for (size_t i = 0; i < at->second.size(); ++i) {
        if (at->second[i] != '\r') out += at->second[i];
        else if (i + 1 == at->second.size() || at->second[i + 1] != '\n') out += '\n';
    }
    return out;
}

// The first line with something in it, as a file can be called.
std::string NameFor(const std::string& text) {
    const auto from = text.find_first_not_of(" \t\n");
    std::string out;
    size_t letters = 0;
    for (size_t i = from; from != text.npos && i < text.size() && text[i] != '\n'; ++i) {
        if ((uint8_t(text[i]) & 0xc0) != 0x80 && ++letters > nameLetters) break;
        out += text[i] == '\t' ? ' ' : Illegal(text[i]) ? '-' : text[i];
    }
    const auto first = out.find_first_not_of(" -."), last = out.find_last_not_of(" -.");
    return first == out.npos ? "Note" : out.substr(first, last + 1 - first);
}
// Whether the name is that one, with a number or without.
bool IsNamed(const std::string& name, const std::string& wanted) {
    if (!SameName(name.substr(0, wanted.size()), wanted)) return false;
    const auto rest = name.substr(wanted.size());
    return rest.empty() || (rest.size() > 3 && rest.compare(0, 2, " (") == 0 && rest.back() == ')' &&
                            std::all_of(rest.begin() + 2, rest.end() - 1, [](char c) { return c >= '0' && c <= '9'; }));
}

}  // namespace

std::optional<RraRecord> ReadRraNote(const RraObject& object, bool& unknown) {
    unknown = false;
    const auto& data = object.data;
    size_t end = 4;
    while (end + 2 <= data.size() && (data[end] || data[end + 1])) end += 2;
    if (end + 2 > data.size() || end == 4) return std::nullopt;
    RraRecord out;
    out.values.push_back({attributesId, numberType, Bytes(data.begin(), data.begin() + 4)});
    RraValue name{pathId, textType, Bytes(data.begin() + 4, data.begin() + long(end) + 2)};
    const auto path = RraText(name);
    SetPath(out, path);
    bool kept = object.cut || RraTextData(path) != name.data;  // a name that can't be written back
    size_t start = end + 2;
    if (IsNote(path)) {
        // Before the file comes whether there's more than typing in it.
        std::optional<TypedPwiNote> typed;
        if (data.size() - start >= 2 && !object.cut) typed = ReadTypedPwiNote({data.begin() + long(start) + 2, data.end()});
        kept |= !typed || !typed->plain;
        unknown = !typed;
        if (typed && (!kept || !typed->text.empty())) SetText(out, textId, typed->text);
    } else kept = true;
    if (kept) {
        const auto sum = Sha256Hex(data.data() + start, data.size() - start);
        out.values.push_back({keptId, blobType, Bytes(sum.begin(), sum.end())});
    }
    return out;
}

std::optional<Bytes> WriteRraNote(const RraRecord& note, std::string& why) {
    const auto text = Text(note, textId);
    const auto file = WritePwiNote(text, true);
    if (!file) {
        why = text.empty() ? "is empty" : text.size() > 0xffff ? "is too long for the handheld" : "has letters Notes can't have";
        return std::nullopt;
    }
    const auto* attributes = Find(note, attributesId);
    Bytes out = attributes ? attributes->data : Bytes(std::begin(newAttributes), std::end(newAttributes));
    for (const auto& part : {RraTextData(RraNotePath(note)), *file}) out.insert(out.end(), part.begin(), part.end());
    if (RraClient::Fits(out.size())) return out;
    why = "is too long for the handheld";
    return std::nullopt;
}

void ApplyRraNote(const RraRecord& in, PimRecord& memo, const RraRecord* had) {
    if (RraNoteHasText(in) && (!had || Text(in, textId) != Text(*had, textId))) memo.fields["text"] = Text(in, textId);
    const auto category = Text(in, rraCategoriesId);
    if (had && SameName(category, Text(*had, rraCategoriesId))) return;
    if (category.empty() ? !Folder(memo.category).empty() : !SameName(category, memo.category)) memo.category = category;
}

void EditRraNote(RraRecord& note, const PimRecord& memo) {
    if (RraNoteIsKept(note)) return;
    const auto text = Field(memo);
    if (!RraNoteHasText(note) || Text(note, textId) != text) SetText(note, textId, text);
    if (Find(note, pathId) && !RraNoteMoves(note, memo)) return;
    const auto path = RraNotePath(note), folder = Folder(memo.category);
    SetPath(note, (folder.empty() ? "" : folder + "\\") + path.substr(NameStart(path)));
}

bool RraNoteMoves(const RraRecord& note, const PimRecord& memo) {
    const auto in = Category(RraNotePath(note));
    return !SameName(memo.category, in) && !SameName(Folder(memo.category), in);
}

bool RraNoteHasText(const RraRecord& note) { return Find(note, textId); }
bool RraNoteIsKept(const RraRecord& note) { return Find(note, keptId); }
bool RraNoteContentsDiffer(const RraRecord& a, const RraRecord& b) {
    const auto *one = Find(a, keptId), *other = Find(b, keptId);
    return !one != !other || (one && one->data != other->data);
}
void KeepRraNoteText(RraRecord& note, const RraRecord& was) { SetText(note, textId, Text(was, textId)); }
std::string RraNotePath(const RraRecord& note) { return Text(note, pathId); }
bool RraNoteIsFile(const std::string& path) { return SameName(Category(path), "Frond Sync"); }
bool RraNoteIsShown(const std::string& path) { return IsNote(path) && !RraNoteIsFile(path) && !SameName(Category(path), "Templates"); }
std::string RraNoteFile(const std::string& path) { return Lower(path.substr(path.find('\\') + 1)); }
std::string RraNoteKey(const std::string& path) { return Lower(path); }

void NameRraNote(RraRecord& note, const RraRecord& had, const std::function<bool(const std::string&)>& taken, bool another) {
    const auto path = RraNotePath(note), folder = path.substr(0, NameStart(path));
    auto name = path.substr(NameStart(path));
    if (IsNote(path)) name.resize(name.size() - extensionSize);
    const auto was = NameFor(Text(had, textId)), now = NameFor(Text(note, textId));
    if (name.empty() || (was != now && IsNamed(name, was))) name = now;
    const auto whole = [&](const std::string& each) { return folder + each + extension; };
    if (!another && (whole(name) == RraNotePath(had) || !taken(RraNoteKey(whole(name))))) return SetPath(note, whole(name));
    for (int number = 2;; ++number)
        if (const auto next = whole(name + " (" + std::to_string(number) + ")"); !taken(RraNoteKey(next))) return SetPath(note, next);
}

}  // namespace frondSync
