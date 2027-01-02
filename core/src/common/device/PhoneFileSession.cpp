#include "PhoneFileSession.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <set>

#include "../net/MRouterFileSession.h"
#include "../net/MRouterInstall.h"
#include "../sync/SyncMlDoc.h"
#include "../sync/SyncStore.h"

namespace frondDevice {
namespace mr = frondNet::mRouterFiles;
namespace fat = frondStorage::fat;
using frondSync::Known;
using frondSync::MRouterClient;
using frondSync::ObexClient;
using frondSync::ObexLink;
using frondSync::ObexLinkError;
using frondSync::ObexRefusal;
using Code = ErrorCode;

namespace {

constexpr size_t largestListing = 16384;  // entries
constexpr size_t longestPath = 255;       // UTF-16 units with the drive, as Symbian has it
constexpr size_t longestText = 4000;      // of a question, in bytes
constexpr unsigned mostToggles = 1000;
constexpr const char* notInNames = "/\\:*?\"<>|";

// A valid path taken apart.
struct Place {
    std::string volume;
    std::vector<std::string> parts;

    Place Parent() const { return {volume, {parts.begin(), parts.end() - 1}}; }
    std::string Shown() const {
        std::string out;
        for (const auto& p : parts) out += "/" + p;
        return out.empty() ? "/" : out;
    }
    std::string Native() const {
        std::string out = volume;
        for (const auto& p : parts) out += "\\" + p;
        return parts.empty() ? out + "\\" : out;
    }
};

Error Refused(const std::string& path, const std::string& why) { return {Code::refused, path, 0, true, why}; }

bool Readable(const std::string& name) {
    return !name.empty() && fat::utf8(fat::utf16(name)) == name &&
           std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

// With fresh, the last name is a new one. Symbian drops a dot or space at its end, which could make it another file's.
Place Take(const Path& path, bool fresh = false) {
    if (!path.media.empty()) throw Error{Code::changed, path.path, 0, true, "The phone doesn't say which card is in."};
    if (!Readable(path.volume) || path.volume.size() > 64 || path.volume == "." || path.volume == ".." ||
        path.volume.find_first_of("/\\") != std::string::npos)
        throw Refused(path.path, "That isn't a drive of the phone.");
    Place out{path.volume, {}};
    if (path.path.size() > 4 * longestPath) throw Refused(path.path, "The path is too long for the phone.");
    for (size_t i = 1; i < path.path.size();) {
        const auto end = std::min(path.path.find('/', i), path.path.size());
        out.parts.push_back(path.path.substr(i, end - i));
        const auto& name = out.parts.back();
        if (!Readable(name) || name.find_first_of(notInNames) != std::string::npos)
            throw Refused(path.path, "The phone can't have that name.");
        i = end + 1;
    }
    if (fresh && !out.parts.empty() && (out.parts.back().back() == '.' || out.parts.back().back() == ' '))
        throw Refused(path.path, "The phone can't have a name that ends in a dot or a space.");
    if (fat::utf16(out.Native()).size() > longestPath) throw Refused(path.path, "The path is too long for the phone.");
    return out;
}

// Uploads have names of their own in System\Temp, where old ones are deleted.
bool KeptForUploads(const Place& place) {
    const auto is = [&](size_t i, const char* name) {
        const auto& part = place.parts[i];
        return fat::sameName(part.substr(0, part.find_last_not_of(". ") + 1), name);
    };
    return place.parts.size() > 2 && is(0, "System") && is(1, "Temp") && mr::IsUploadStageName(place.parts[2]);
}

struct Listing {
    std::vector<Entry> entries;
    bool whole{true};

    const Entry* Find(const std::string& name) const {
        for (const auto& e : entries)
            if (e.name == name) return &e;
        for (const auto& e : entries)
            if (fat::sameName(e.name, name)) return &e;
        return nullptr;
    }
};

bool Same(const Entry* a, const Entry* b) {
    return !a || !b ? a == b : a->folder == b->folder && a->size == b->size && a->modified == b->modified;
}

Error FromSymbian(const mr::GuestError& e) {
    const auto made = [&](Code code, const char* text) { return Error{code, {}, e.code, true, text}; };
    switch (e.code) {
        case -1: case -12: return made(Code::notFound, "The phone doesn't have that file or folder.");
        case -11: return made(Code::alreadyExists, "That name is already taken.");
        case -14: return made(Code::busy, "The file is in use on the phone.");
        case -18: return made(Code::notFound, "There's no card in that drive.");
        case -20: return made(Code::badData, "The phone can't read it. It may be damaged, or there's no card.");
        case -21: return made(Code::refused, "The phone doesn't allow that.");
        case -22: return made(Code::locked, "The card or file is locked.");
        case -26: return made(Code::noSpace, "There isn't enough room on the phone.");
        case -28: return made(Code::refused, "The phone can't have that name.");
        default: return made(Code::failed, e.what());
    }
}

Error FromObex(const ObexRefusal& e) {
    const auto made = [&](Code code, const char* text) { return Error{code, {}, e.status, true, text}; };
    switch (e.status) {
        case 0xc1: case 0xc3: case 0xcc: return made(Code::refused, "The phone doesn't allow that.");
        case 0xc4: return made(Code::notFound, "The phone doesn't have that file or folder.");
        case 0xc9: case 0xd3: return made(Code::busy, "The phone is busy.");
        case 0xcd: case 0xe0: return made(Code::noSpace, "There isn't enough room on the phone.");
        case 0xe1: return made(Code::locked, "The phone's files are locked.");
        case 0xc5: case 0xcf: case 0xd1: return made(Code::unsupported, "The phone can't do that.");
        default: return made(Code::failed, e.what());
    }
}

Error FromLink(const ObexLinkError& e) {
    return {e.status == ObexLink::Status::cancelled  ? Code::cancelled
            : e.status == ObexLink::Status::timeout ? Code::timedOut
                                                     : Code::disconnected, {}, 0, true, e.what()};
}

// What ended a request without the phone's answer to it.
Error FromTrouble(const std::exception& e) {
    if (const auto* link = dynamic_cast<const ObexLinkError*>(&e)) return FromLink(*link);
    const auto code = dynamic_cast<const mr::BadReply*>(&e)   ? Code::badData
                      : dynamic_cast<const mr::NoAnswer*>(&e) ? Code::timedOut
                                                              : Code::failed;
    return {code, {}, 0, true, e.what()};
}

// Days from 1970 to a date.
int64_t Days(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const auto year = unsigned(y - era * 400);
    const auto day = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return era * 146097 + int64_t(year * 365 + year / 4 - year / 100 + day) - 719468;
}

// 20060101T090004Z in microseconds. Without the Z it's in the phone's own zone, which it doesn't say.
std::optional<int64_t> UtcTime(const std::string& s) {
    if (s.size() != 16 || s[8] != 'T' || s[15] != 'Z') return {};
    for (size_t i = 0; i < 15; ++i)
        if (i != 8 && (s[i] < '0' || s[i] > '9')) return {};
    const auto at = [&](size_t from, size_t count) { return unsigned(std::stoul(s.substr(from, count))); };
    const unsigned m = at(4, 2), d = at(6, 2);
    if (m < 1 || m > 12 || d < 1 || d > 31 || at(9, 2) > 23 || at(11, 2) > 59 || at(13, 2) > 60) return {};
    return (Days(at(0, 4), m, d) * 86400 + at(9, 2) * 3600 + at(11, 2) * 60 + at(13, 2)) * 1000000;
}

std::string UtcNow() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char text[24];
    return {text, std::strftime(text, sizeof(text), "%Y%m%dT%H%M%SZ", &utc)};
}

std::optional<uint64_t> Number(const std::string& s) {
    if (s.empty() || s.size() > 18 || s.find_first_not_of("0123456789") != std::string::npos) return {};
    return std::stoull(s);
}

// False for an entity that isn't known.
bool Unescape(const std::string& in, std::string& out) {
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] != '&') {
            out += in[i];
            continue;
        }
        const auto end = in.find(';', i);
        if (end == std::string::npos || end - i > 9) return false;
        const auto name = in.substr(i + 1, end - i - 1);
        if (name == "amp") out += '&';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "quot") out += '"';
        else if (name == "apos") out += '\'';
        else if (name.size() > 1 && name[0] == '#') {
            const bool hex = name[1] == 'x';
            const auto digits = name.substr(hex ? 2 : 1);
            if (digits.empty() || digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789") != std::string::npos) return false;
            const auto c = std::stoul(digits, nullptr, hex ? 16 : 10);
            if (!c || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) return false;
            out += fat::utf8(c < 0x10000 ? std::u16string(1, char16_t(c))
                                         : std::u16string{char16_t(0xd800 + ((c - 0x10000) >> 10)), char16_t(0xdc00 + (c & 0x3ff))});
        } else return false;
        i = end;
    }
    return true;
}

using Attributes = std::map<std::string, std::string>;

// An OBEX folder listing. see gets each file and folder with its name. False if something was left out.
bool ReadListing(const ObexClient::Packet& bytes, const std::function<void(bool folder, const std::string& name, const Attributes&)>& see) {
    const std::string xml(bytes.begin(), bytes.end());
    // Before it is a DTD, which has no element of this name.
    auto at = xml.find("<folder-listing");
    if (at == std::string::npos) throw mr::BadReply("The phone sent a folder listing Frond can't read.");
    bool whole = true;
    size_t entries = 0;
    while ((at = xml.find('<', at)) != std::string::npos) {
        if (xml.compare(at, 4, "<!--") == 0) {
            const auto end = xml.find("-->", at + 4);
            if (end == std::string::npos) return false;
            at = end + 3;
            continue;
        }
        size_t i = xml.find_first_of(" \t\r\n/>", at + 2);
        if (i == std::string::npos) return false;
        const auto tag = xml.substr(at + 1, i - at - 1);
        if (tag == "/folder-listing") return whole;
        Attributes found;
        bool good = true, closed = false;
        for (;;) {
            i = xml.find_first_not_of(" \t\r\n", i);
            if (i == std::string::npos) return false;
            if (xml[i] == '>') break;
            if (xml[i] == '/') {
                closed = true;
                ++i;
                continue;
            }
            const auto equals = xml.find_first_of("=>", i);
            if (equals == std::string::npos) return false;
            if (xml[equals] == '>') {
                good = false;
                i = equals;
                break;
            }
            auto name = xml.substr(i, equals - i);
            name.erase(name.find_last_not_of(" \t\r\n") + 1);
            const auto quote = xml.find_first_not_of(" \t\r\n", equals + 1);
            if (quote == std::string::npos || (xml[quote] != '"' && xml[quote] != '\'')) return false;
            const auto end = xml.find(xml[quote], quote + 1);
            if (end == std::string::npos) return false;
            std::string value;
            if (!Unescape(xml.substr(quote + 1, end - quote - 1), value)) good = false;
            if (found.size() < 32) found[name] = value;
            i = end + 1;
        }
        at = i + 1;
        if (tag == "folder-listing" && closed) return whole;
        if (tag != "folder" && tag != "file") continue;
        if (++entries > largestListing) return false;
        const auto& name = found["name"];
        if (!good || name.size() > 1024 || !Readable(name) || name == "." || name == ".." || name.find_first_of("/\\") != std::string::npos) {
            whole = false;
            continue;
        }
        see(tag == "folder", name, found);
    }
    return false;
}

std::string Short(std::string text) {
    if (text.size() <= longestText) return text;
    size_t n = longestText;
    while (n && (uint8_t(text[n]) & 0xc0) == 0x80) --n;
    return text.substr(0, n) + "...";
}

}  // namespace

// What a phone's file service can do. Failures throw.
class PhoneFileSession::Service {
   public:
    explicit Service(std::function<bool()> stopped) : stopped(std::move(stopped)) {}
    virtual ~Service() = default;

    virtual bool Alive() const = 0;
    virtual bool CanRename() const { return false; }
    virtual void Idle(int) {}
    virtual std::vector<Volume> Volumes() = 0;
    virtual Listing List(const Place& folder) = 0;
    virtual void Read(const Place& file, const std::function<void(const uint8_t*, size_t)>& take) = 0;
    // folder is what its folder had before. Returns once the file is whole.
    virtual void Write(const Place& file, bool replace, const Listing& folder, const std::function<long(uint8_t*, size_t)>& give,
                       const uint64_t& size) = 0;
    virtual void MakeFolder(const Place& folder) = 0;  // the ones above it are there
    virtual void Rename(const Place&, const Place&) { throw Error{Code::unsupported, {}, 0, true, "The phone can't rename files over this link."}; }
    virtual void Remove(const Place& path, bool folder) = 0;
    virtual std::string Install(const Package&, const mr::InstallClient::Ask&, const mr::InstallClient::Progress&) {
        throw Error{Code::unsupported};
    }

    void Check() const {
        if (stopped() && !finishing) throw Error{Code::cancelled, {}, 0, true, "Cancelled."};
    }

    // The phone was asked to change something and hasn't answered.
    bool asked{false};
    // Cleans up, or finishes an install, in spite of a cancel.
    bool finishing{false};

   protected:
    struct Finish {
        bool& flag;
        const bool before;
        explicit Finish(bool& flag) : flag(flag), before(std::exchange(flag, true)) {}
        ~Finish() { flag = before; }
    };
    const std::function<bool()> stopped;
};

namespace {

class ObexFiles final : public PhoneFileSession::Service {
   public:
    ObexFiles(ObexClient& client, bool readOnly, std::function<bool()> stopped) : Service(std::move(stopped)), client(client) {
        client.Connect(frondSync::obexFilesTarget);
        client.SetReadOnly(readOnly);
    }
    ~ObexFiles() override {
        client.Finish();
        client.SetReadOnly(false);
    }
    bool Alive() const override { return client.Reusable(); }

    std::vector<Volume> Volumes() override {
        Root();
        std::vector<Volume> out;
        const bool whole = ReadListing(client.Get("x-obex/folder-listing"), [&](bool folder, const std::string& name, const Attributes& has) {
            if (!folder || name.size() > 64) return;
            Volume v;
            v.id = name;
            if (const auto label = has.find("label"); label != has.end() && Readable(label->second)) v.label = label->second;
            const auto perm = has.find("user-perm");
            const auto may = [&](char c) { return perm != has.end() && perm->second.find(c) != std::string::npos; };
            v.can.list = true;
            v.can.read = may('R');
            v.can.write = v.can.makeFolder = v.can.remove = may('W');
            v.removesUnlisted = true;
            // The listing has no word for whether case counts, so names that only differ in that count as one.
            v.caseSensitive = false;
            v.maxName = longestPath;
            v.forbidden = notInNames;
            out.push_back(std::move(v));
        });
        Room(out);
        if (!whole) throw Incomplete{std::move(out)};
        return out;
    }
    struct Incomplete {
        std::vector<Volume> volumes;
    };

    Listing List(const Place& folder) override {
        Enter(folder);
        return ListHere();
    }

    void Read(const Place& file, const std::function<void(const uint8_t*, size_t)>& take) override {
        Enter(file.Parent());
        Check();
        // The phone has to hear that it's over before anything is thrown.
        std::optional<Error> stop;
        client.GetFile(fat::utf16(file.parts.back()), [&](const uint8_t* data, size_t size) {
            try {
                Check();
                take(data, size);
            } catch (const Error& e) {
                stop = e;
            }
            return !stop;
        });
        if (stop) throw *stop;
    }

    void Write(const Place& file, bool, const Listing& folder, const std::function<long(uint8_t*, size_t)>& give, const uint64_t& size) override {
        const auto& name = file.parts.back();
        const auto* before = folder.Find(name);
        Enter(file.Parent());
        if (!before) CheckUnlisted(fat::utf16(name));
        bool begun = false;
        std::optional<Error> stop;
        try {
            client.PutFile(fat::utf16(name), [&](uint8_t* data, size_t most) {
                long n = -1;
                try {
                    Check();
                    n = give(data, most);
                    Check();
                } catch (const Error& e) {
                    stop = e;
                    return -1l;
                }
                // The first part is on its way after this.
                begun = true;
                return n;
            }, [&] { asked = true; }, UtcNow());
            asked = false;
        } catch (const ObexRefusal& e) {
            asked = false;
            stop = FromObex(e);
        } catch (const std::exception& e) {
            // The caller says uncertain if it had all of it.
            if (asked) throw;
            stop = FromTrouble(e);
        }
        if (stop && !begun) throw *stop;
        const Finish all(finishing);
        if (!Alive()) {
            if (!stop) throw Error{Code::uncertain, file.Shown(), 0, false, "The phone took the file and went away before it could be checked."};
            throw Error{Code::incomplete, file.Shown(), 0, true,
                        stop->message + (before ? " The phone should still have the old file. Check it." : " Part of the file may be on the phone.")};
        }
        std::string what = "The phone took the file but doesn't list it.";
        try {
            auto after = ListHere();
            const auto* now = after.Find(name);
            if (!stop) {
                if (now && !now->folder && (!now->size || *now->size == size)) return;
                if (now) what = "The file on the phone doesn't have the right size.";
            } else {
                if (Same(before, now) && (now || after.whole)) throw *stop;
                if (!before && now && !now->folder && folder.whole) {
                    // Nothing of that name was there, so it's from this upload.
                    client.Delete(fat::utf16(now->name));
                    after = ListHere();
                    if (!after.Find(name) && after.whole) throw *stop;
                }
                what = before ? "The upload stopped and the old file isn't as it was." : "The upload stopped and part of the file may be on the phone.";
            }
        } catch (const std::runtime_error&) {
            what = stop ? stop->message + " The phone couldn't be checked after that." : "The phone took the file and couldn't be checked after that.";
        }
        throw Error{stop ? Code::incomplete : Code::uncertain, file.Shown(), stop ? stop->native : 0, false, what};
    }

    void MakeFolder(const Place& folder) override {
        Enter(folder.Parent());
        Check();
        const auto name = fat::utf16(folder.parts.back());
        // The phone also says yes to making one that's there, which its listing may not have.
        bool there = true;
        try {
            client.Go(ObexClient::Folder::into, name);
        } catch (const ObexRefusal& e) {
            if (e.status != notFound) throw;
            there = false;
        }
        if (there) throw Error{Code::alreadyExists, {}, 0, true, "That name is already taken."};
        Check();
        client.Go(ObexClient::Folder::make, name, [&] { asked = true; });
        asked = false;
    }

    void Remove(const Place& path, bool) override {
        Enter(path.Parent());
        Check();
        client.Delete(fat::utf16(path.parts.back()), [&] { asked = true; });
        asked = false;
    }

   private:
    static constexpr uint8_t notFound = 0xc4, forbidden = 0xc3;
    ObexClient& client;
    std::optional<bool> forbidsMissing;  // the phone answers forbidden for a file that isn't there

    // The phone's answer to a request for a file of the current folder, 0 if it has one.
    uint8_t Ask(const std::u16string& name) {
        Check();
        try {
            client.GetFile(name, [](const uint8_t*, size_t) { return false; });
            return 0;
        } catch (const ObexRefusal& e) {
            // Not to the request, but to ending it.
            if (!Alive()) throw;
            return e.status;
        }
    }
    // Throws unless the phone says it has no file of that name. It may have one it doesn't list, and an upload could
    // replace that without a word.
    void CheckUnlisted(const std::u16string& name) {
        const auto answer = Ask(name);
        if (answer == notFound) return;
        if (!answer) throw Error{Code::alreadyExists, {}, 0, true, "The phone has a file of that name that it doesn't list."};
        // The Nokia 9300 says that for a missing file. It lets a hidden one be read.
        if (answer == forbidden) {
            if (!forbidsMissing) {
                const auto now = std::chrono::system_clock::now().time_since_epoch().count();
                forbidsMissing = Ask(fat::utf16("Frond-" + std::to_string(uint64_t(now)) + ".none")) == forbidden;
            }
            if (*forbidsMissing) return;
        }
        throw Error{Code::refused, {}, answer, true, "The phone doesn't say whether it has a file of that name."};
    }

    void Root() {
        Check();
        client.Go(ObexClient::Folder::root);
    }
    void Enter(const Place& folder) {
        Root();
        Check();
        client.Go(ObexClient::Folder::into, fat::utf16(folder.volume));
        for (const auto& part : folder.parts) {
            Check();
            client.Go(ObexClient::Folder::into, fat::utf16(part));
        }
    }
    Listing ListHere() {
        Check();
        Listing out;
        out.whole = ReadListing(client.Get("x-obex/folder-listing"), [&](bool folder, const std::string& name, const Attributes& has) {
            const auto text = [&](const char* key) {
                const auto i = has.find(key);
                return i == has.end() ? std::string() : i->second;
            };
            Entry e;
            e.name = name;
            e.folder = folder;
            if (!folder) e.size = Number(text("size"));
            e.modified = UtcTime(text("modified"));
            out.entries.push_back(std::move(e));
        });
        return out;
    }

    // Sizes from the phone's capability object, if it has them.
    void Room(std::vector<Volume>& volumes) {
        Check();
        std::string xml, error;
        try {
            const auto bytes = client.Get("x-obex/capability");
            xml.assign(bytes.begin(), bytes.end());
        } catch (const ObexRefusal&) {
            return;
        }
        if (const auto from = xml.find("<!DOCTYPE"); from != std::string::npos) {
            const auto to = xml.find_first_of("[>", from);
            if (to == std::string::npos || xml[to] != '>') return;
            xml.erase(from, to + 1 - from);
        }
        frondSync::SyncMlNode root;
        if (!frondSync::ParseSyncMlXml(xml, root, error)) return;
        const auto* general = root.Find("General");
        if (!general) return;
        for (const auto& memory : general->children) {
            if (memory.name != "Memory") continue;
            auto place = memory.Text("Location");
            while (!place.empty() && (place.back() == '\\' || place.back() == '/')) place.pop_back();
            for (auto& v : volumes) {
                if (!fat::sameName(v.id, place)) continue;
                v.free = Number(memory.Text("Free"));
                if (const auto most = Number(memory.Text("FileNLen")); most && *most && *most < v.maxName) v.maxName = size_t(*most);
                if (const auto used = Number(memory.Text("Used")); used && v.free) v.size = *v.free + *used;
            }
        }
    }
};

class MRouterFiles final : public PhoneFileSession::Service {
   public:
    MRouterFiles(MRouterClient& client, bool readOnly, std::function<bool()> stopped)
        : Service(std::move(stopped)), client(client), readOnly(readOnly) {}
    bool Alive() const override { return client.Connected(); }
    bool CanRename() const override { return true; }
    void Idle(int ms) override {
        for (; ms > 0 && !stopped(); ms -= 50) client.Serve(unsigned(std::min(ms, 50)));
    }

    std::vector<Volume> Volumes() override {
        std::vector<Volume> out;
        Connection phone(*this);
        for (const auto& drive : phone.files.Drives()) {
            Volume v;
            v.id = drive.name;
            v.caseSensitive = false;
            v.localTimes = true;
            v.maxName = longestPath;
            v.forbidden = notInNames;
            // The phone also lists a slot without a card.
            try {
                phone.files.ListSome(v.id);
            } catch (const mr::GuestError& e) {
                v.present = false;
                v.locked = e.code == -22;
            }
            v.can.list = v.can.read = v.present;
            // Z: is the ROM of every Symbian phone.
            v.can.write = v.can.makeFolder = v.can.rename = v.can.remove = v.present && v.id != "Z:";
            out.push_back(std::move(v));
        }
        return out;
    }

    Listing List(const Place& folder) override {
        Drive(folder);
        Connection phone(*this);
        auto found = phone.files.ListSome(folder.Native());
        Listing out;
        out.whole = found.whole;
        for (auto& item : found.entries) {
            Entry e;
            e.name = std::move(item.name);
            e.folder = item.folder;
            if (!e.folder) e.size = item.size;
            if (item.modified >= year1970 && item.modified < 2 * year1970) e.modified = int64_t(item.modified - year1970);
            e.attributes = (item.attributes & 7) | (item.attributes & 0x20 ? uint32_t(Attribute::archive) : 0);
            out.entries.push_back(std::move(e));
        }
        return out;
    }

    void Read(const Place& file, const std::function<void(const uint8_t*, size_t)>& take) override {
        Drive(file);
        Connection phone(*this);
        phone.files.Download(file.Native(), [&](const mr::Bytes& bytes) { take(bytes.data(), bytes.size()); });
    }

    void Write(const Place& file, bool replace, const Listing&, const std::function<long(uint8_t*, size_t)>& give, const uint64_t&) override {
        Drive(file);
        const auto folder = file.volume + "\\System\\Temp";
        const auto now = std::chrono::system_clock::now().time_since_epoch().count();
        const auto temporary = "Frond-" + std::to_string(uint64_t(now)) + ".part";
        begun = false;
        std::optional<Error> stop;
        try {
            if (!cleaned.count(file.volume)) Clean(file.volume, folder);
            Connection phone(*this);
            try {
                phone.files.Mkdir(folder);
            } catch (const mr::GuestError& e) {
                asked = false;
                if (e.code != mr::alreadyExists) throw;
            }
            asked = false;
            phone.files.Upload(file.Native(), folder + "\\" + temporary, [&](uint8_t* data, size_t most) {
                Check();
                const long n = give(data, most);
                Check();
                return size_t(n);
            }, replace);
            asked = false;
            return;
        } catch (const mr::GuestError& e) {
            asked = false;
            if (e.operation == mr::createFile) begun = false;
            stop = FromSymbian(e);
        } catch (const Error& e) {
            stop = e;
        } catch (const std::exception& e) {
            if (asked && begun) {
                // The copy may still be there.
                cleaned.erase(file.volume);
                throw;
            }
            stop = FromTrouble(e);
        }
        asked = false;
        if (!begun) throw *stop;
        const Finish all(finishing);
        try {
            // The phone closes the copy along with its old connection.
            Connection phone(*this);
            phone.files.RemoveUpload(folder + "\\" + temporary);
            asked = false;
        } catch (const std::exception&) {
            asked = false;
            cleaned.erase(file.volume);
            throw Error{Code::incomplete, "/System/Temp/" + temporary, stop->native, true,
                        stop->message + " The file itself wasn't touched. The unfinished copy may still be on the phone, and the next upload removes it."};
        }
        throw *stop;
    }

    void MakeFolder(const Place& folder) override {
        Drive(folder);
        Connection phone(*this);
        phone.files.Mkdir(folder.Native());
        asked = false;
    }
    void Rename(const Place& from, const Place& to) override {
        Drive(from);
        Connection phone(*this);
        phone.files.Rename(from.Native(), to.Native());
        asked = false;
    }
    void Remove(const Place& path, bool folder) override {
        Drive(path);
        Connection phone(*this);
        phone.files.Delete(path.Native(), folder);
        asked = false;
    }

    // Whether the phone's installer answers.
    Known Installer() {
        try {
            Stream stream(*this);
            mr::InstallClient phone(stream);
            return Known::yes;
        } catch (const mr::GuestError& e) {
            return e.code == -1 || e.code == -12 || e.code == -5 ? Known::no : Known::unknown;
        }
    }
    std::string Install(const Package& package, const mr::InstallClient::Ask& ask, const mr::InstallClient::Progress& progress) override {
        Stream stream(*this);
        mr::InstallClient phone(stream);
        Check();
        return phone.Install(package.name, package.data, ask, progress);
    }

    // The file service answers.
    void Open() { Connection phone(*this); }

   private:
    static constexpr uint64_t year1970 = 62168256000000000;  // in the phone's microseconds
    MRouterClient& client;
    const bool readOnly;
    bool begun{false};             // the phone was asked to make the copy
    std::set<std::string> cleaned;  // drives looked through for old copies

    // Removes copies that earlier uploads left. What the phone refuses waits for the next upload.
    void Clean(const std::string& volume, const std::string& folder) {
        try {
            Connection phone(*this);
            if (phone.files.TryRemoveStaleUploads(folder)) cleaned.insert(volume);
        } catch (const mr::GuestError&) {
        } catch (const mr::BadReply&) {
        }
        asked = false;
    }

    // One connection, which ends with it.
    class Stream : public mr::Stream {
       public:
        explicit Stream(MRouterFiles& owner)
            : owner(owner), link(owner.client.Network(), owner.client.Network().Files(), "file",
                                 [this] {
                                     this->owner.client.Pump();
                                     if (!this->owner.asked) this->owner.Check();
                                 }, std::chrono::seconds(12), [this] { return this->owner.client.Now(); }) {}
        void Send(const uint8_t* data, size_t count) override {
            owner.Check();
            link.Send(data, count);
        }
        void Receive(uint8_t* data, size_t count) override { link.Receive(data, count); }

       protected:
        MRouterFiles& owner;

       private:
        mr::Session link;
    };
    // To the file service. Each request comes in one piece.
    class FileStream final : public Stream {
       public:
        using Stream::Stream;
        void Send(const uint8_t* data, size_t count) override {
            const auto operation = open && count >= 8 ? mr::Read16(data + 4) : 0;
            const bool reads = operation == 0 || operation == 1 || operation == 0x10 || operation == 0x12 || operation == 0x13 ||
                               operation == 0x16 || operation == 0x18;
            if (owner.readOnly && !reads) throw std::logic_error("The phone is open for reading only.");
            open = true;
            Stream::Send(data, count);
            if (operation == mr::createFile) owner.begun = true;
            if (operation == mr::renameFile || operation == mr::replaceFile || operation == mr::makeFolder ||
                operation == mr::removeFolder || operation == mr::deleteFile)
                owner.asked = true;
        }

       private:
        bool open{false};  // the first is for the service itself
    };
    struct Connection {
        FileStream stream;
        mr::Client files;
        explicit Connection(MRouterFiles& owner) : stream(owner), files(stream) {}
    };

    static void Drive(const Place& place) {
        if (place.volume.size() != 2 || place.volume[1] != ':' || place.volume[0] < 'A' || place.volume[0] > 'Z')
            throw Refused(place.Shown(), "That isn't a drive of the phone.");
    }
};

}  // namespace

PhoneFileSession::PhoneFileSession(ObexClient& client, Access access, const frondSync::PhoneIdentity& from) : Session(access), phone(from) {
    try {
        service = std::make_unique<ObexFiles>(client, ReadOnly(), [this] { return Cancelled(); });
        // A service that accepts any target may be something else.
        if (client.TargetNamed()) phone.can.files = Known::yes;
        else opened = {Code::unsupported, {}, 0, true, "The phone doesn't say that this is its file service."};
    } catch (const ObexRefusal& e) {
        client.Finish();
        opened = FromObex(e);
        if (opened.code == Code::notFound || e.status == 0xc6) opened.code = Code::unsupported;
        opened.message = "The phone doesn't offer its files on this link.";
    } catch (const ObexLinkError& e) {
        opened = FromLink(e);
    } catch (const std::exception& e) {
        opened = {Code::failed, {}, 0, true, e.what()};
    }
    Describe();
}

PhoneFileSession::PhoneFileSession(MRouterClient& client, Access access, const frondSync::PhoneIdentity& from) : Session(access), phone(from) {
    auto files = std::make_unique<MRouterFiles>(client, ReadOnly(), [this] { return Cancelled(); });
    try {
        files->Open();
        phone.can.files = Known::yes;
        if (!ReadOnly()) phone.can.installer = files->Installer();
    } catch (const mr::GuestError& e) {
        opened = FromSymbian(e);
    } catch (const ObexLinkError& e) {
        opened = FromLink(e);
    } catch (const std::exception& e) {
        // The files still work if only the installer didn't answer.
        const auto stream = client.Network().Files().lock();
        if (!client.Connected()) opened = {Code::disconnected, {}, 0, true, e.what()};
        else if (phone.can.files != Known::yes && stream && stream->Refused())
            opened = {Code::unsupported, {}, 0, true, "The phone doesn't offer its files on this link."};
        else if (phone.can.files != Known::yes) opened = {Code::failed, {}, 0, true, e.what()};
    }
    service = std::move(files);
    Describe();
}

PhoneFileSession::~PhoneFileSession() = default;

void PhoneFileSession::Describe() {
    info.maker = phone.maker;
    info.model = phone.model;
    info.osVersion = phone.software;
    if (!opened.ok()) {
        service.reset();
        SetUnusable();
        return;
    }
    capabilities.files = true;
    capabilities.installPackages = !ReadOnly() && phone.can.installer == Known::yes;
    if (capabilities.installPackages) capabilities.packageTypes = {"sis"};
}

template <class T, class Work>
Result<T> PhoneFileSession::Job(const Path& about, Work work) {
    Result<T> out;
    service->asked = service->finishing = false;
    bool answered = false;  // what the phone said settles it
    try {
        service->Check();
        work(out.value);
    } catch (const Error& e) {
        out.error = e;
        answered = true;
    } catch (const mr::GuestError& e) {
        out.error = FromSymbian(e);
        answered = true;
    } catch (const ObexRefusal& e) {
        out.error = FromObex(e);
        answered = true;
    } catch (const std::exception& e) {
        out.error = FromTrouble(e);
    }
    if (!service->Alive()) {
        SetUnusable();
        if (out.error.code == Code::failed) out.error.code = Code::disconnected;
    }
    if (!out.ok() && !answered && service->asked) {
        out.error.code = Code::uncertain;
        out.error.retrySafe = false;
        out.error.message += " The phone may have done it all the same. Look before trying again.";
    }
    if (!out.ok() && out.error.path.empty()) out.error.path = about.path;
    service->asked = service->finishing = false;
    return out;
}

Error PhoneFileSession::DoIdle(int ms) {
    return Job<int>({}, [&](int&) {
        service->Idle(ms);
        if (!service->Alive()) throw Error{Code::disconnected, {}, 0, true, "The phone was disconnected."};
    }).error;
}

Result<std::vector<Volume>> PhoneFileSession::DoVolumes() {
    return Job<std::vector<Volume>>({}, [&](auto& out) {
        bool whole = true;
        try {
            out = service->Volumes();
        } catch (ObexFiles::Incomplete& some) {
            out = std::move(some.volumes);
            whole = false;
        }
        if (ReadOnly())
            for (auto& v : out) v.can.write = v.can.makeFolder = v.can.rename = v.can.remove = false;
        if (!whole) throw Error{Code::incomplete, {}, 0, true, "Some of the phone's drives couldn't be read."};
    });
}

Result<std::vector<Entry>> PhoneFileSession::DoList(const Path& folder) {
    return Job<std::vector<Entry>>(folder, [&](auto& out) {
        auto found = service->List(Take(folder));
        out = std::move(found.entries);
        if (!found.whole) throw Error{Code::incomplete, {}, 0, true, "Some names couldn't be read, or there were too many."};
    });
}

namespace {
// The entry a path names, from its folder's listing.
Entry Look(PhoneFileSession::Service& service, const Place& place) {
    if (place.parts.empty()) {
        service.List(place);
        Entry root;
        root.folder = true;
        return root;
    }
    const auto folder = service.List(place.Parent());
    if (const auto* e = folder.Find(place.parts.back())) return *e;
    if (!folder.whole) throw Error{Code::incomplete, {}, 0, true, "The folder couldn't be listed whole, and the name isn't in what was read."};
    throw Error{Code::notFound, {}, 0, true, "The phone doesn't have that file or folder."};
}
}  // namespace

Result<Entry> PhoneFileSession::DoStat(const Path& path) {
    return Job<Entry>(path, [&](Entry& out) { out = Look(*service, Take(path)); });
}

Result<uint64_t> PhoneFileSession::DoRead(const Path& file, const Sink& sink) {
    return Job<uint64_t>(file, [&](uint64_t& got) {
        const auto place = Take(file);
        if (!sink || place.parts.empty()) throw Refused(file.path, "That isn't a file.");
        const auto entry = Look(*service, place);
        if (entry.folder) throw Refused(file.path, "That's a folder.");
        const Error changed{Code::changed, {}, 0, true, "The file changed while it was read."};
        service->Read(place, [&](const uint8_t* data, size_t size) {
            // Also ends a file that never does. Without a size there's the largest one Symbian can have.
            if (size > entry.size.value_or(INT32_MAX) - got) throw changed;
            for (size_t at = 0; at < size;) {
                const auto part = std::min<size_t>(size - at, 4096);
                if (!sink(data + at, part)) throw Error{Code::cancelled, {}, 0, true, "Cancelled."};
                at += part;
                got += part;
            }
        });
        if (entry.size && got != *entry.size) throw changed;
    });
}

Result<uint64_t> PhoneFileSession::DoWrite(const Path& file, WriteMode mode, const Source& source) {
    return Job<uint64_t>(file, [&](uint64_t& sent) {
        const auto place = Take(file, true);
        if (!source || place.parts.empty()) throw Refused(file.path, "That isn't a file.");
        if (KeptForUploads(place)) throw Refused(file.path, "That name is kept for uploads.");
        const bool replace = mode == WriteMode::replace;
        const auto folder = service->List(place.Parent());
        const auto* old = folder.Find(place.parts.back());
        if (old && old->folder) throw Error{Code::alreadyExists, {}, 0, true, "There's a folder of that name."};
        if (old && !replace) throw Error{Code::alreadyExists, {}, 0, true, "That name is already taken."};
        // A service without a rename would replace it without a word.
        if (!old && !folder.whole && !service->CanRename() && !replace)
            throw Refused(file.path, "The folder has names that can't be read, so the file might replace one.");
        // With the name as it is on the phone, which may differ in case.
        auto target = place;
        if (old) target.parts.back() = old->name;
        service->Write(target, replace, folder, [&](uint8_t* data, size_t most) {
            const long n = source(data, most);
            if (n < 0 || size_t(n) > most) throw Error{Code::cancelled, {}, 0, true, "Cancelled."};
            sent += uint64_t(n);
            return n;
        }, sent);
    });
}

Error PhoneFileSession::DoMakeFolder(const Path& folder) {
    return Job<int>(folder, [&](int&) {
        const auto place = Take(folder, true);
        const Error taken{Code::alreadyExists, {}, 0, true, "That name is already taken."};
        if (place.parts.empty()) throw taken;
        if (KeptForUploads(place)) throw Refused(folder.path, "That name is kept for uploads.");
        // Down to the first that's missing.
        Place at{place.volume, {}};
        Listing found = service->List(at);
        size_t have = 0;
        for (; have < place.parts.size(); ++have) {
            const auto* e = found.Find(place.parts[have]);
            if (!e) break;
            if (have + 1 == place.parts.size() || !e->folder) throw taken;
            at.parts.push_back(place.parts[have]);
            found = service->List(at);
        }
        bool made = false;
        for (size_t i = have; i < place.parts.size(); ++i) {
            at.parts.push_back(place.parts[i]);
            // Once folders above it were made.
            const auto partly = [&](const Error& e) {
                return Error{Code::incomplete, at.Shown(), e.native, e.retrySafe, e.message + " Only the folders above it were made."};
            };
            try {
                service->MakeFolder(at);
                made = true;
            } catch (const Error& e) {
                // One that the phone doesn't list.
                if (e.code == Code::alreadyExists && i + 1 < place.parts.size()) continue;
                throw made ? partly(e) : e;
            } catch (const mr::GuestError& e) {
                throw made ? partly(FromSymbian(e)) : FromSymbian(e);
            } catch (const ObexRefusal& e) {
                throw made ? partly(FromObex(e)) : FromObex(e);
            } catch (const std::exception& e) {
                if (!made) throw;
                if (!service->asked) throw partly(FromTrouble(e));
                throw Error{Code::uncertain, at.Shown(), 0, false, std::string(e.what()) + " The phone may have made it all the same."};
            }
        }
    }).error;
}

Error PhoneFileSession::DoRename(const Path& from, const Path& to) {
    return Job<int>(from, [&](int&) {
        const auto source = Take(from), target = Take(to, true);
        const Error taken{Code::alreadyExists, to.path, 0, true, "That name is already taken."};
        if (!service->CanRename()) return service->Rename(source, target);
        if (KeptForUploads(target)) throw Refused(to.path, "That name is kept for uploads.");
        if (source.Shown() == target.Shown()) throw taken;
        Look(*service, source);
        // Only the case may differ.
        if (!fat::sameName(source.Shown(), target.Shown()) && service->List(target.Parent()).Find(target.parts.back())) throw taken;
        service->Rename(source, target);
    }).error;
}

Error PhoneFileSession::DoRemove(const Path& path) {
    return Job<int>(path, [&](int&) {
        const auto place = Take(path);
        const auto entry = Look(*service, place);
        if (entry.folder) {
            const auto inside = service->List(place);
            if (!inside.entries.empty() || !inside.whole) throw Refused(path.path, "The folder isn't empty.");
        }
        service->Remove(place, entry.folder);
    }).error;
}

Result<JobReport> PhoneFileSession::DoInstall(const Package& package, const JobControl& control) {
    const auto refuse = [](Code code, const std::string& why) { return Result<JobReport>{{code, {}, 0, true, why}, {}}; };
    if (!Can().installPackages) return refuse(Code::unsupported, "The phone has no installer Frond can use over this link.");
    if (!package.volume.empty()) return refuse(Code::unsupported, "The phone's installer asks for the drive.");
    if (!Readable(package.name) || package.name.size() > 200 || package.name.find_first_of("/\\:*?\"<>|") != std::string::npos ||
        !frondSync::IsSisFileName(package.name))
        return refuse(Code::badData, "Choose a .sis file.");
    // Some phones' installers crash on a damaged one.
    if (const auto problem = frondSync::SisProblem(package.data); !problem.empty()) return refuse(Code::badData, problem);
    if (control.deadlineMs) return refuse(Code::unsupported, "An install can't have a time limit.");
    if (!control.prompt) return refuse(Code::refused, "The phone's installer has questions, and there's nobody to ask.");

    bool agreed = false;  // the installer may change the phone
    auto result = Job<JobReport>({}, [&](JobReport& report) {
        if (control.beforeFirstWrite && !control.beforeFirstWrite(nullptr)) throw Error{Code::cancelled, {}, 0, true, "Cancelled."};
        const auto choose = [&](const std::string& text, std::vector<std::string> choices) {
            for (auto& c : choices) c = Short(c);
            if (control.progress) control.progress({Progress::Stage::waitingForUser, package.name, 0, {}});
            const int picked = control.prompt({Short(text), choices});
            return picked < 0 || size_t(picked) >= choices.size() ? -1 : picked;
        };
        const auto ask = [&](const mr::InstallQuestion& q) {
            using Kind = mr::InstallQuestion::Kind;
            constexpr uint16_t aboutToInstall = 2;
            mr::InstallAnswer answer;
            // No ends the installer by its own way.
            if (Cancelled()) return answer;
            if (q.kind == Kind::notice) {
                choose(q.text, {"OK"});
                answer.yes = true;
            } else if (q.kind == Kind::confirm) {
                answer.yes = choose(q.text, {"Yes", "No"}) == 0;
            } else if (q.kind == Kind::choose) {
                const int picked = choose(q.text, q.items);
                answer.yes = picked >= 0;
                answer.choice = unsigned(std::max(picked, 0));
            } else {
                answer.on = q.on;
                for (unsigned i = 0; i < mostToggles; ++i) {
                    std::vector<std::string> choices{"Install"};
                    for (size_t n = 0; n < q.items.size(); ++n) choices.push_back((answer.on[n] ? "On: " : "Off: ") + q.items[n]);
                    const int picked = choose(q.text, choices);
                    if (picked <= 0) {
                        answer.yes = picked == 0;
                        break;
                    }
                    answer.on[size_t(picked) - 1] = !answer.on[size_t(picked) - 1];
                }
            }
            if (Cancelled()) answer.yes = false;
            if (q.message == aboutToInstall && answer.yes) agreed = service->finishing = true;
            return answer;
        };
        try {
            report.message = service->Install(package, ask, [&](size_t done, size_t total) {
                if (control.progress) control.progress({Progress::Stage::writing, package.name, done, total});
            });
            report.changed = true;
        } catch (const mr::InstallStopped& e) {
            // Once it has begun it doesn't say what it took back. A P900 that heard yes to replacing an app and no to the
            // next question has removed the old one.
            agreed = e.began;
            throw Error{e.refused ? Code::cancelled : Code::failed, {}, 0, true, e.what()};
        }
    });
    if (!result.ok() && agreed) {
        result.error.code = Code::uncertain;
        result.error.retrySafe = false;
        result.error.message += " The app or part of it may be on the phone, and an older version may be gone. Look there before trying again.";
        result.value.changed = true;
        result.value.rollback = JobReport::Rollback::notPossible;
    }
    return result;
}

}  // namespace frondDevice
