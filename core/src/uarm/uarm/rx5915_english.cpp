#include "rx5915_english.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <string_view>
#include <utility>

#include "ce_lzx.h"

namespace rx5915English {
namespace {
    constexpr uint32_t french = 0x040c, english = 0x0409, canada = 0x1009;
    constexpr size_t sectorBytes = 512, chunkBytes = 4096;
    // ROMHDR, then 32 bytes a module and 28 a file.
    constexpr size_t romHeaderBytes = 0x54, moduleBytes = 32, fileBytes = 28;
    // IMGFS: its directory is a chain of blocks of entries, and a file's index has 8 bytes a chunk.
    constexpr uint32_t directoryMagic = 0x2f5314ce, fileMagic = 0xfffff6fe, nameMagic = 0xfffffefb;
    constexpr size_t entryBytes = 0x34;
    constexpr uint32_t maxHiveBytes = 4u << 20;
    constexpr char recordMagic[8] = {'F', 'r', 'o', 'n', 'd', 'E', 'n', 'g'};
    constexpr unsigned maxRecords = 16, recordBytes = 12;  // the index entry's offset, then its 8 bytes

    uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
    uint32_t le32(const uint8_t* p) { return le16(p) | uint32_t(le16(p + 2)) << 16; }
    void put32(uint8_t* p, uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i));
    }
    bool holds(size_t size, uint64_t offset, uint64_t length) { return offset <= size && length <= size - offset; }

    std::u16string utf16(const uint8_t* p, size_t units) {
        std::u16string s(units, 0);
        for (size_t i = 0; i < units; ++i) s[i] = char16_t(le16(p + 2 * i));
        return s;
    }
    bool sameName(const std::u16string& a, std::u16string_view b) {
        const auto lower = [](char16_t c) { return c >= u'A' && c <= u'Z' ? char16_t(c + 32) : c; };
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [&](char16_t x, char16_t y) { return lower(x) == lower(y); });
    }

    // A file of the XIP's own list: where its bytes and its sizes are.
    struct XipFile {
        size_t data = 0, size = 0, entry = 0;
    };
    bool findXipFile(const std::vector<uint8_t>& xip, std::string_view name, XipFile& out) {
        if (xip.size() < 0x4c || std::memcmp(xip.data() + 0x40, "ECEC", 4) != 0) return false;
        const uint32_t header = le32(xip.data() + 0x48);
        if (!holds(xip.size(), header, romHeaderBytes)) return false;
        const uint32_t base = le32(xip.data() + header + 8);
        const uint64_t modules = le32(xip.data() + header + 16), files = le32(xip.data() + header + 48);
        const uint64_t first = header + romHeaderBytes + modules * moduleBytes;
        if (!holds(xip.size(), first, files * fileBytes)) return false;
        for (uint64_t i = 0; i < files; ++i) {
            const size_t entry = size_t(first + i * fileBytes);
            const uint32_t size = le32(xip.data() + entry + 12), packed = le32(xip.data() + entry + 16);
            const uint32_t at = le32(xip.data() + entry + 20) - base, data = le32(xip.data() + entry + 24) - base;
            if (!holds(xip.size(), at, name.size() + 1) || xip[at + name.size()] ||
                std::memcmp(xip.data() + at, name.data(), name.size()) != 0)
                continue;
            // A compressed file has no room for a change.
            if (size != packed || !holds(xip.size(), data, size)) return false;
            out = {data, size, entry};
            return true;
        }
        return false;
    }

    // A registry hive file: records of keys and values, each with a number the others link it by.
    class Hive {
       public:
        explicit Hive(std::vector<uint8_t>& bytes) : bytes(bytes) {
            if (bytes.size() < 0x2000 || std::memcmp(bytes.data() + 8, "EKIM", 4) != 0) return;
            for (size_t at = 0x2000; at + 24 < bytes.size(); at += 4) {
                const uint32_t magic = le32(bytes.data() + at), kind = magic >> 28;
                size_t size = magic & 0x0fffffff;
                if (kind < 11 || kind > 13 || size < 8 || size > 0x10000 || size % 4 || !holds(bytes.size(), at, size))
                    continue;
                size += 12;
                const uint32_t id = le32(bytes.data() + at + 8);
                if (id >= 0x10000 || !holds(bytes.size(), at, size)) continue;
                if (kind == 13) {
                    values[id] = {at, size};
                } else {
                    keys[id] = {at, size};
                    if (kind == 11) root = id;
                }
            }
        }

        // The data of a value, under hive 'M' (HKLM) or 'U' (HKCU). Null unless it's there with that type and size.
        uint8_t* value(char hive, std::u16string_view path, std::u16string_view name, unsigned type, size_t length) {
            const auto start = keys.find(root);
            if (start == keys.end()) return nullptr;
            uint32_t id = le32(bytes.data() + start->second.at + (hive == 'M' ? 20 : 16)) & 0xffff;
            const Record* key = nullptr;
            for (size_t from = 0; from <= path.size();) {
                const size_t to = std::min(path.find(u'\\', from), path.size());
                key = findKey(id, path.substr(from, to - from));
                if (!key) return nullptr;
                id = le32(bytes.data() + key->at + 16) & 0xffff;
                from = to + 1;
            }
            uint32_t next = le32(bytes.data() + key->at + 20) & 0xffff;
            for (size_t step = 0; step <= values.size(); ++step) {
                const auto found = values.find(next);
                if (found == values.end()) break;
                const auto [at, size] = found->second;
                const unsigned valueType = le16(bytes.data() + at + 16);
                const size_t dataLength = le16(bytes.data() + at + 18), nameLength = le16(bytes.data() + at + 20);
                if (22 + 2 * nameLength + dataLength <= size && holds(bytes.size(), at, size) &&
                    sameName(utf16(bytes.data() + at + 22, nameLength), name))
                    return valueType == type && dataLength == length ? bytes.data() + at + 22 + 2 * nameLength : nullptr;
                next = le32(bytes.data() + at + 12) & 0xffff;
            }
            return nullptr;
        }

       private:
        struct Record {
            size_t at, size;
        };
        const Record* findKey(uint32_t id, std::u16string_view name) const {
            for (size_t step = 0; step <= keys.size(); ++step) {
                const auto found = keys.find(id);
                if (found == keys.end()) break;
                const auto& record = found->second;
                if (record.size >= 28) {
                    const size_t length = le16(bytes.data() + record.at + 24);
                    if (28 + 2 * length <= record.size && sameName(utf16(bytes.data() + record.at + 28, length), name))
                        return &record;
                }
                id = le32(bytes.data() + record.at + 12) & 0xffff;
            }
            return nullptr;
        }

        std::vector<uint8_t>& bytes;
        std::map<uint32_t, Record> keys, values;
        uint32_t root = UINT32_MAX;
    };

    struct Value {
        char hive;
        const char16_t* path;
        const char16_t* name;
        uint32_t number;
        const char16_t* text = nullptr;  // a string of the same length as the old one
    };

    bool setValues(std::vector<uint8_t>& bytes, const std::vector<Value>& list, const char* file, std::string& why) {
        Hive hive(bytes);
        for (const auto& v : list) {
            const size_t length = v.text ? 2 * std::u16string_view(v.text).size() + 2 : 4;
            uint8_t* data = hive.value(v.hive, v.path, v.name, v.text ? 1 : 4, length);
            if (!data) {
                why = std::string(file) + " doesn't have the registry values of the French ROM";
                return false;
            }
            if (v.text) {
                for (size_t i = 0; i < length / 2 - 1; ++i) {
                    data[2 * i] = uint8_t(v.text[i]);
                    data[2 * i + 1] = 0;
                }
            } else {
                // Only a French value is changed to another language. A locale may be Canadian already.
                const uint32_t old = le32(data);
                if (old != french && old != v.number) {
                    why = std::string(file) + " isn't French";
                    return false;
                }
                put32(data, v.number);
            }
        }
        return true;
    }

    const std::vector<Value> bootValues{{'M', u"MUI", u"SysLang", english}, {'U', u"MUI", u"CurLang", english}};
    const std::vector<Value> defaultValues{{'M', u"MUI", u"SysLang", english},
                                           {'M', u"nls", u"DefaultLCID", canada},
                                           {'M', u"nls", u"SystemLCID", canada},
                                           {'M', u"Software\\Microsoft\\International", u"LCID", english}};
    const std::vector<Value> userValues{
        {'U', u"MUI", u"CurLang", english},
        {'U', u"Software\\Microsoft\\Terminal Server Client", u"Keyboard Layout", 0, u"00000409"}};

    struct Rename {
        const char16_t* from;
        const char16_t* to;
    };
    // Folders, wherever initflashfiles.dat names them.
    constexpr Rename folders[] = {
        {u"Menu D\u00e9marrer", u"Start Menu"}, {u"Programmes", u"Programs"},  {u"Param\u00e8tres", u"Settings"},
        {u"D\u00e9marrage", u"StartUp"},        {u"Favoris", u"Favorites"},    {u"Polices", u"Fonts"},
        {u"Jeux", u"Games"},                    {u"Mes images", u"My Pictures"},
        {u"Mod\u00e8les", u"Templates"},        {u"Ma musique", u"My Music"},  {u"Personnel", u"Personal"},
        {u"Bureau", u"Business"},
    };
    // Shortcuts, in the Start menu only: the button ones are named by others.
    constexpr Rename shortcuts[] = {
        {u"Aide.lnk", u"Help.lnk"},
        {u"Recherche.lnk", u"Search.lnk"},
        {u"T\u00e9l\u00e9phone.lnk", u"Phone.lnk"},
        {u"T\u00e2ches.lnk", u"Tasks.lnk"},
        {u"Calendrier.lnk", u"Calendar.lnk"},
        {u"Messagerie.lnk", u"Messaging.lnk"},
        {u"Images et vid\u00e9os.lnk", u"Pictures & Videos.lnk"},
        {u"Agent de t\u00e9l\u00e9chargement.lnk", u"Download Agent.lnk"},
        {u"Calculatrice.lnk", u"Calculator.lnk"},
        {u"Explorateur de fichiers.lnk", u"File Explorer.lnk"},
        {u"Client Terminal Services.lnk", u"Terminal Services Client.lnk"},
        {u"Aide et support HP.lnk", u"HP Help and Support.lnk"},
    };
    // shell32 runs the setup wizard's StartUp shortcut by this name, and only until setup is done.
    constexpr Rename setup = {u"Bienvenue.lnk", u"welcome.lnk"};
    // The folders the shell reads in English. A ROM without one of them isn't one this knows.
    constexpr const char16_t* needed[] = {u"Start Menu", u"Programs", u"Settings", u"StartUp"};

    // One line of initflashfiles.dat: Directory("path"):-File("name","source") and the like.
    std::u16string translateLine(const std::u16string& line, unsigned& found) {
        const size_t split = line.find(u":-");
        if (split == line.npos) return line;
        std::u16string out;
        bool startMenu = false, startUp = false;
        size_t done = 0;
        unsigned after = 0;  // strings past the ":-"
        for (size_t open = line.find(u'"'); open != line.npos; open = line.find(u'"', done)) {
            const size_t close = line.find(u'"', open + 1);
            if (close == line.npos) break;
            const std::u16string text = line.substr(open + 1, close - open - 1);
            const bool name = open > split;
            const bool source = name && after++ > 0;
            std::u16string changed;
            for (size_t from = 0; !source && from <= text.size();) {
                const size_t to = std::min(text.find(u'\\', from), text.size());
                std::u16string part = text.substr(from, to - from);
                const bool file = name && line.compare(split + 2, 5, u"File(") == 0;
                if (file) {
                    for (const auto& r : shortcuts)
                        if (startMenu && part == r.from) part = r.to;
                    if (startUp && part == setup.from) part = setup.to;
                } else {
                    for (const auto& r : folders)
                        if (part == r.from) part = r.to;
                    for (unsigned i = 0; i < std::size(needed); ++i)
                        if (part == needed[i]) found |= 1u << i;
                    startMenu = startMenu || part == u"Start Menu";
                    startUp = startUp || part == u"StartUp";
                }
                changed += part;
                if (to == text.size()) break;
                changed += u'\\';
                from = to + 1;
            }
            out += line.substr(done, open + 1 - done);
            out += source ? text : changed;
            out += u'"';
            done = close + 1;
        }
        return out + line.substr(done);
    }

    // The new list in the old one's room: comments and blank lines go, and line ends fill what's left.
    bool translateFiles(uint8_t* data, size_t size) {
        if (size % 2) return false;
        const std::u16string old = utf16(data, size / 2);
        std::u16string out;
        unsigned found = 0;
        for (size_t from = 0; from < old.size();) {
            size_t to = old.find(u'\n', from);
            if (to == old.npos) to = old.size();
            std::u16string line = old.substr(from, to - from);
            from = to + 1;
            while (!line.empty() && (line.back() == u'\r' || line.back() == 0)) line.pop_back();
            const size_t first = line.find_first_not_of(u" \t");
            if (first == line.npos || line[first] == u';') continue;
            out += translateLine(line, found) + u"\r\n";
        }
        if (found != (1u << std::size(needed)) - 1 || out.size() > size / 2) return false;
        while (out.size() + 2 <= size / 2) out += u"\r\n";
        if (out.size() < size / 2) out += u' ';
        for (size_t i = 0; i < out.size(); ++i) {
            data[2 * i] = uint8_t(out[i]);
            data[2 * i + 1] = uint8_t(out[i] >> 8);
        }
        return true;
    }

    // The IMGFS partition of a disk.
    bool imgfsPartition(const uint8_t* mbr, uint32_t& first, uint32_t& count) {
        if (mbr[510] != 0x55 || mbr[511] != 0xaa) return false;
        for (unsigned i = 0; i < 4; ++i) {
            const uint8_t* entry = mbr + 0x1be + 16 * i;
            if (entry[4] != 0x25) continue;
            first = le32(entry + 8);
            count = le32(entry + 12);
            return first && count > 1 && count < 1u << 22;
        }
        return false;
    }

    struct Imgfs {
        uint8_t* data = nullptr;
        size_t size = 0;

        // Where the entry of a file is, 0 when there's none.
        size_t find(std::u16string_view name) const {
            if (size < 0x28) return 0;
            const uint32_t block = le32(data + 0x24);
            if (block < sectorBytes || block > 0x10000) return 0;
            size_t at = block;
            for (size_t step = 0; step < size / block && holds(size, at, block); ++step) {
                if (le32(data + at) != directoryMagic) break;
                for (size_t entry = at + 8; entry + entryBytes <= at + block; entry += entryBytes) {
                    if (le32(data + entry) != fileMagic || le16(data + entry + 12) != name.size()) continue;
                    if (nameOf(entry, name.size()) == name) return entry;
                }
                at = le32(data + at + 4);
                if (!at) break;
            }
            return 0;
        }

        // A short name is in the entry. A long one is in the data area, plain or in a chain of name entries.
        std::u16string nameOf(size_t entry, size_t length) const {
            if (length <= 4) return utf16(data + entry + 16, length);
            size_t at = le32(data + entry + 20);
            if (!holds(size, at, 4)) return {};
            if (le32(data + at) != nameMagic)
                return holds(size, at, 2 * length) ? utf16(data + at, length) : std::u16string{};
            std::u16string name;
            while (name.size() < length && holds(size, at, entryBytes)) {
                name += utf16(data + at + 4, (entryBytes - 4) / 2);
                at += entryBytes;
            }
            if (name.size() < length) return {};
            name.resize(length);
            return name;
        }
    };

    struct Chunk {
        size_t index;  // its 8 bytes in the file's index
        size_t at;     // where it is in the file
        std::vector<uint8_t> bytes;
    };

    // A file unpacked, with where each of its chunks is listed.
    bool readFile(const Imgfs& fs, size_t entry, std::vector<uint8_t>& out, std::vector<Chunk>& chunks) {
        const uint32_t size = le32(fs.data + entry + 24), index = le32(fs.data + entry + 44),
                       indexBytes = le32(fs.data + entry + 48);
        if (!size || size > maxHiveBytes || !holds(fs.size, index, indexBytes)) return false;
        out.clear();
        for (size_t at = index; at + 8 <= size_t(index) + indexBytes && out.size() < size; at += 8) {
            const uint32_t sizes = le32(fs.data + at), packed = sizes & 0xffff, full = sizes >> 16,
                           data = le32(fs.data + at + 4);
            if (!packed && !full) continue;
            if (!full || full > chunkBytes || full > size - out.size() || !holds(fs.size, data, packed)) return false;
            std::vector<uint8_t> bytes(full);
            if (packed == full)
                std::memcpy(bytes.data(), fs.data + data, full);
            else if (!ceLzxDecode(fs.data + data, packed, bytes.data(), full))
                return false;
            chunks.push_back({at, out.size(), bytes});
            out.insert(out.end(), bytes.begin(), bytes.end());
        }
        return out.size() == size;
    }
}

bool PatchXip(std::vector<uint8_t>& xip, std::string& why) {
    XipFile list, boot;
    if (!findXipFile(xip, "initflashfiles.dat", list) || !findXipFile(xip, "boot.hv", boot)) {
        why = "the kernel region doesn't have initflashfiles.dat and boot.hv as they're known";
        return false;
    }
    std::vector<uint8_t> out = xip;
    if (!translateFiles(out.data() + list.data, list.size)) {
        why = "initflashfiles.dat doesn't make the French ROM's folders";
        return false;
    }
    std::vector<uint8_t> hive(out.begin() + boot.data, out.begin() + boot.data + boot.size);
    if (!setValues(hive, bootValues, "boot.hv", why)) return false;
    std::copy(hive.begin(), hive.end(), out.begin() + boot.data);
    xip = std::move(out);
    return true;
}

uint32_t RecordSector(const uint8_t* mbr) {
    uint32_t first, count;
    return imgfsPartition(mbr, first, count) ? first + count - 1 : 0;
}

bool IsRecord(const uint8_t* sector) { return std::memcmp(sector, recordMagic, sizeof recordMagic) == 0; }

bool PatchDisk(std::vector<uint8_t>& disk, std::string& why) {
    uint32_t first, count;
    if (disk.size() < sectorBytes || !imgfsPartition(disk.data(), first, count) ||
        (uint64_t(first) + count) * sectorBytes > disk.size()) {
        why = "the OS disk has no IMGFS partition";
        return false;
    }
    Imgfs fs{disk.data() + size_t(first) * sectorBytes, size_t(count) * sectorBytes};
    if (IsRecord(fs.data + fs.size - sectorBytes)) return true;

    const struct {
        const char16_t* name;
        const char* shown;
        const std::vector<Value>& values;
    } hives[] = {{u"default.hv", "default.hv", defaultValues}, {u"user.hv", "user.hv", userValues}};
    std::vector<Chunk> changed;
    for (const auto& h : hives) {
        const size_t entry = fs.find(h.name);
        std::vector<uint8_t> file;
        std::vector<Chunk> chunks;
        if (!entry || !readFile(fs, entry, file, chunks)) {
            why = std::string("IMGFS has no readable ") + h.shown;
            return false;
        }
        if (!setValues(file, h.values, h.shown, why)) return false;
        for (auto& chunk : chunks) {
            if (std::equal(chunk.bytes.begin(), chunk.bytes.end(), file.begin() + chunk.at)) continue;
            chunk.bytes.assign(file.begin() + chunk.at, file.begin() + chunk.at + chunk.bytes.size());
            changed.push_back(std::move(chunk));
        }
    }

    // The new chunks go just below the record, in flash nothing uses.
    const size_t record = fs.size - sectorBytes, room = changed.size() * chunkBytes;
    if (changed.empty() || changed.size() > maxRecords || room >= record ||
        !std::all_of(fs.data + record - room, fs.data + fs.size, [](uint8_t b) { return b == 0xff; })) {
        why = "IMGFS has no room for the changed registry";
        return false;
    }
    uint8_t* out = fs.data + record;
    std::memset(out, 0, sectorBytes);
    std::memcpy(out, recordMagic, sizeof recordMagic);
    put32(out + 8, uint32_t(changed.size()));
    for (size_t i = 0; i < changed.size(); ++i) {
        const auto& chunk = changed[i];
        const size_t at = record - room + i * chunkBytes, length = chunk.bytes.size();
        put32(out + 12 + i * recordBytes, uint32_t(chunk.index));
        std::memcpy(out + 16 + i * recordBytes, fs.data + chunk.index, 8);
        std::memcpy(fs.data + at, chunk.bytes.data(), length);
        // Stored as it is: the packed size is the full one.
        put32(fs.data + chunk.index, uint32_t(length << 16 | length));
        put32(fs.data + chunk.index + 4, uint32_t(at));
    }
    return true;
}

bool RestoreDisk(std::vector<uint8_t>& disk) {
    uint32_t first, count;
    if (disk.size() < sectorBytes || !imgfsPartition(disk.data(), first, count) ||
        (uint64_t(first) + count) * sectorBytes > disk.size())
        return false;
    uint8_t* data = disk.data() + size_t(first) * sectorBytes;
    const size_t size = size_t(count) * sectorBytes, record = size - sectorBytes;
    if (!IsRecord(data + record)) return false;
    const uint32_t n = le32(data + record + 8);
    if (!n || n > maxRecords || n * chunkBytes >= record) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (!holds(record, le32(data + record + 12 + i * recordBytes), 8)) return false;
    for (uint32_t i = 0; i < n; ++i)
        std::memcpy(data + le32(data + record + 12 + i * recordBytes), data + record + 16 + i * recordBytes, 8);
    std::memset(data + record - n * chunkBytes, 0xff, n * chunkBytes + sectorBytes);
    return true;
}

}  // namespace rx5915English
