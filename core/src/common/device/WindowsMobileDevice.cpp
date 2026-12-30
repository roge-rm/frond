#include "WindowsMobileDevice.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include "../Wipe.h"
#include "../sync/ActiveSyncWire.h"
#include "../sync/Sha256.h"
#include "../sync/SynceRapi.h"
#include "PocketOutlookPim.h"
#include "WindowsMobilePim.h"

namespace frondDevice {

namespace {

using Wide = std::vector<uint16_t>;  // zero-terminated
using Route = WindowsMobileOptions::Route;

enum : uint32_t { attrReadOnly = 1, attrHidden = 2, attrSystem = 4, attrFolder = 0x10, attrArchive = 0x20, attrNormal = 0x80,
                  attrStorage = 0x100 /* on a folder: another storage's root */ };
enum : uint32_t { errFileNotFound = 2, errPathNotFound = 3, errFileExists = 80, errAlreadyExists = 183 };
constexpr uint32_t noHandle = UINT32_MAX;
constexpr size_t maxPath = 259, sinkPart = 4096;
constexpr char forbiddenInNames[] = "\\/:*?\"<>|";
constexpr char internalId[] = "\\";
constexpr uint32_t pingWord = 0x12345678;
constexpr uint64_t pingNs = 5000000000, pingAnswerNs = 20000000000;

bool Taken(uint32_t error) { return error == errFileExists || error == errAlreadyExists; }
bool Missing(uint32_t error) { return error == errFileNotFound || error == errPathNotFound; }

ErrorCode CodeFor(uint32_t error) {
    switch (error) {
        case 0: return ErrorCode::none;
        case errFileNotFound: case errPathNotFound: case 18: return ErrorCode::notFound;
        case 5: case 19: case 145: case 123: case 161: case 206: return ErrorCode::refused;
        case 32: case 33: case 170: return ErrorCode::busy;
        case errFileExists: case errAlreadyExists: return ErrorCode::alreadyExists;
        case 39: case 112: return ErrorCode::noSpace;
        case 50: case 120: return ErrorCode::unsupported;
        default: return ErrorCode::failed;
    }
}

std::string TextFor(uint32_t error) {
    switch (error) {
        case 145: return "The folder isn't empty.";
        case 19: return "The card is write-protected.";
        case 123: case 161: case 206: return "The handheld can't use that name.";
        default: break;
    }
    switch (CodeFor(error)) {
        case ErrorCode::notFound: return "It isn't on the handheld.";
        case ErrorCode::refused: return "The handheld doesn't allow that.";
        case ErrorCode::busy: return "It's in use on the handheld.";
        case ErrorCode::alreadyExists: return "That name is already taken.";
        case ErrorCode::noSpace: return "The handheld is full.";
        case ErrorCode::unsupported: return "The handheld can't do that.";
        default: return "The handheld answered with error " + std::to_string(error) + ".";
    }
}

// Strict: false for bytes that aren't UTF-8.
bool ToWide(const std::string& text, Wide& out) {
    out.clear();
    for (size_t i = 0; i < text.size();) {
        const auto lead = uint8_t(text[i]);
        const size_t more = lead < 0x80 ? 0 : (lead & 0xe0) == 0xc0 ? 1 : (lead & 0xf0) == 0xe0 ? 2 : (lead & 0xf8) == 0xf0 ? 3 : 4;
        if (more == 4 || text.size() - i <= more) return false;
        uint32_t c = more ? lead & (0x3f >> more) : lead;
        for (size_t j = 1; j <= more; ++j) {
            const auto next = uint8_t(text[i + j]);
            if ((next & 0xc0) != 0x80) return false;
            c = c << 6 | (next & 0x3f);
        }
        constexpr uint32_t least[] = {0, 0x80, 0x800, 0x10000};
        if (c < least[more] || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) return false;
        if (c >= 0x10000) {
            out.push_back(uint16_t(0xd800 + ((c - 0x10000) >> 10)));
            c = 0xdc00 + ((c - 0x10000) & 0x3ff);
        }
        out.push_back(uint16_t(c));
        i += more + 1;
    }
    out.push_back(0);
    return true;
}

std::string ToUtf8(const uint16_t* text, size_t length) {
    std::string out;
    for (size_t i = 0; i < length && text[i]; ++i) {
        uint32_t c = text[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < length && text[i + 1] >= 0xdc00 && text[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (text[++i] - 0xdc00);
        else if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
        if (c < 0x80) {
            out += char(c);
            continue;
        }
        const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        constexpr uint8_t leads[] = {0, 0xc0, 0xe0, 0xf0};
        out += char(leads[more] | c >> (6 * more));
        for (int j = more - 1; j >= 0; --j) out += char(0x80 | (c >> (6 * j) & 0x3f));
    }
    return out;
}
std::string ToUtf8(const Wide& text) { return ToUtf8(text.data(), text.size()); }

Wide With(const Wide& path, const std::string& ascii) {
    Wide out(path.begin(), path.end() - 1);
    out.insert(out.end(), ascii.begin(), ascii.end());
    out.push_back(0);
    return out;
}

bool SameFolded(const std::string& a, const std::string& b) {
    const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return fold(x) == fold(y); });
}

std::string ParentOf(const std::string& path) { return path.substr(0, path.rfind('/')); }

// FILETIME counts 100 ns from 1601.
constexpr int64_t epochMicros = 11644473600000000;
std::optional<int64_t> FromFileTime(uint64_t time) {
    if (!time || time > uint64_t(INT64_MAX)) return std::nullopt;
    return int64_t(time / 10) - epochMicros;
}
std::optional<uint64_t> ToFileTime(int64_t micros) {
    if (micros <= -epochMicros || micros > INT64_MAX / 10 - epochMicros) return std::nullopt;
    return uint64_t(micros + epochMicros) * 10;
}

struct Listed {
    Wide name;  // zero-terminated
    uint32_t attributes;
    uint64_t size, written;
};

struct Failure {
    Error error;
};

class MobileSession final : public Session {
   public:
    MobileSession(NetworkLink& network, const WindowsMobileOptions& options)
        : Session(options.access), network(&network), options(options) {}
    MobileSession(FrondRapi* client, uint32_t partSize, NetworkLink* network)
        : Session(Access::readWrite), network(network), options(Older(network)), partSize(std::max(partSize, 1u)), client(client), borrowed(true) {
        info.family = Family::windowsMobile;
        Allow();
    }
    MobileSession(FrondRapi* client, const ActiveSyncInHand& hand) : Session(Access::readWrite), options(Older(hand.outlook)), client(client), borrowed(true), inHand(&hand) {
        info.family = Family::windowsMobile;
        guid = hand.guid;
        Allow();
    }
    ~MobileSession() override {
        replication.reset();
        if (borrowed) return;
        // The handheld's last answer is taken in, so its connection closes with nothing on the way.
        if (!lost && client && waiting) {
            for (const uint64_t end = NowNs() + 300000000; waiting && !lost;) {
                const uint64_t now = NowNs();
                if (now >= end || !TakeControl(int((end - now) / 1000000) + 1)) break;
            }
        }
        FrondRapiClose(client);
        CloseLinks();
    }

    Error Open() {
        info.family = Family::windowsMobile;
        try {
            Connect();
        } catch (const Failure& failure) {
            return failure.error;
        } catch (const std::exception& failure) {
            const ErrorCode code = lost ? lostWhy : ErrorCode::badData;
            return {code, {}, 0, true, failure.what()};
        }
        Allow();
        return {};
    }

   protected:
    void DoWake() override {
        if (control) control->Wake();
        if (rapi) rapi->Wake();
    }

    Error DoIdle(int ms) override {
        if (borrowed) return Lost() ? LostError({}) : Error{};
        const uint64_t end = NowNs() + Ms(ms);
        while (!Cancelled()) {
            if (!Service()) break;
            const uint64_t now = NowNs();
            if (now >= end) break;
            uint8_t extra;
            const long n = rapi->Read(&extra, 1, Slice(now, end));
            if (n < 0) MarkLost(ErrorCode::disconnected);
            if (n > 0) MarkLost(ErrorCode::badData);  // nothing was asked
        }
        if (lost) return LostError({});
        return Cancelled() ? Error{ErrorCode::cancelled, {}, 0, true, "Cancelled."} : Error{};
    }

    Result<std::vector<Volume>> DoVolumes() override {
        Result<std::vector<Volume>> r;
        std::vector<Listed> root;
        if (!(r.error = ListFolder({'\\', '*', 0}, "/", root)).ok()) return r;
        const auto add = [&](const std::string& id, const std::string& label) {
            Volume v;
            v.id = id;
            v.label = label;
            v.removable = id != internalId;
            v.can.list = v.can.read = true;
            v.can.write = v.can.makeFolder = v.can.rename = v.can.remove = v.can.attributes = v.can.times = !ReadOnly();
            v.maxPath = maxPath - (v.removable ? id.size() : 0);
            v.maxName = 255;
            v.forbidden = forbiddenInNames;
            v.caseSensitive = false;
            Space(v);
            r.value.push_back(std::move(v));
        };
        add(internalId, {});
        for (const auto& e : root)
            if (IsStorage(e.attributes)) add("\\" + ToUtf8(e.name), ToUtf8(e.name));
        if (Lost()) return {LostError({}), {}};
        if (Cancelled()) return {Cancel({}), {}};
        return r;
    }

    Result<std::vector<Entry>> DoList(const Path& folder) override {
        Result<std::vector<Entry>> r;
        Wide path;
        if (!(r.error = Check(folder, path)).ok()) return r;
        std::vector<Listed> entries;
        r.error = ListFolder(With(path, path.size() == 2 ? "*" : "\\*"), folder.path, entries);
        // The storages at the root are volumes of their own.
        const bool top = folder.volume == internalId && folder.path == "/";
        for (const auto& e : entries)
            if (!top || !IsStorage(e.attributes)) r.value.push_back(ToEntry(e));
        if (r.ok() && Cancelled()) r.error = Cancel(folder.path);
        return r;
    }

    Result<Entry> DoStat(const Path& path) override {
        Result<Entry> r;
        Wide wide;
        if (!(r.error = Check(path, wide)).ok()) return r;
        if (path.path == "/") {
            r.value.folder = true;
            return r;
        }
        Listed found;
        if ((r.error = Find(wide, path.path, found)).ok()) r.value = ToEntry(found);
        return r;
    }

    Result<uint64_t> DoRead(const Path& file, const Sink& sink) override {
        Result<uint64_t> r;
        Wide path;
        if (!(r.error = Check(file, path)).ok()) return r;
        const uint32_t handle = FrondRapiOpenFile(client, path.data());
        if (handle == noHandle) return r.error = MakeError(file.path), r;
        std::vector<uint8_t> data(partSize);
        for (;;) {
            if (Cancelled()) {
                r.error = Cancel(file.path);
                break;
            }
            uint32_t count = 0;
            if (!FrondRapiRead(client, handle, data.data(), partSize, &count)) {
                r.error = MakeError(file.path);
                break;
            }
            if (!count) break;
            for (uint32_t at = 0; at < count && r.ok();) {
                if (Cancelled()) {
                    r.error = Cancel(file.path);
                    break;
                }
                const size_t part = std::min<size_t>(sinkPart, count - at);
                if (sink(data.data() + at, part)) r.value += part;
                else r.error = {ErrorCode::cancelled, file.path, 0, true, "Stopped."};
                at += uint32_t(part);
            }
            if (!r.ok()) break;
        }
        if (!Lost()) FrondRapiCloseFile(client, handle);
        return r;
    }

    Result<uint64_t> DoWrite(const Path& file, WriteMode mode, const Source& source) override {
        Result<uint64_t> r;
        Wide path;
        if (!(r.error = Check(file, path)).ok()) return r;
        if (file.path == "/") return {{ErrorCode::refused, "/", 0, true, "That's a folder."}, 0};
        if (mode == WriteMode::replace) {
            Listed old;
            const Error e = Find(path, file.path, old);
            if (e.ok()) return Replace(path, file.path, old, source);
            if (e.code != ErrorCode::notFound) return {e, 0};
        }
        return Create(path, file.path, source);
    }

    Error DoMakeFolder(const Path& folder) override {
        Wide path;
        Error e = Check(folder, path);
        if (!e.ok()) return e;
        Listed found;
        if (folder.path == "/" || (e = Find(path, folder.path, found)).ok())
            return {ErrorCode::alreadyExists, folder.path, 0, true, TextFor(errAlreadyExists)};
        if (e.code != ErrorCode::notFound) return e;
        // The volume's own folder is never made: without its card that would be a plain one.
        const size_t root = path.size() - ToWideSize(folder.path);
        bool made = false;
        for (size_t i = root + 1; i < path.size(); ++i) {
            if (path[i] && path[i] != '\\') continue;
            Wide part(path.begin(), path.begin() + long(i));
            part.push_back(0);
            const bool ok = FrondRapiMakeDirectory(client, part.data());
            if (!ok) {
                e = MakeError(folder.path, true);
                if (made && e.code != ErrorCode::uncertain) {
                    e.code = ErrorCode::incomplete;
                    e.message += " Some of the folders above it were made.";
                }
                return e;
            }
            const bool existed = Taken(FrondRapiError(client));
            if (existed && !path[i]) return {ErrorCode::alreadyExists, folder.path, 0, true, TextFor(errAlreadyExists)};
            made |= !existed;
        }
        return {};
    }

    Error DoRename(const Path& from, const Path& to) override {
        Wide source, target;
        Error e = Check(from, source);
        if (e.ok()) e = Check(to, target);
        if (!e.ok()) return e;
        Listed old, found;
        if (!(e = Find(source, from.path, old)).ok()) return e;
        if (!SameFolded(from.path, to.path)) {
            e = Find(target, to.path, found);
            // The handheld folds the case of other letters too. One folder has a name only once, so the same stored
            // name is the same file.
            const bool same = e.ok() && found.name == old.name && SameFolded(ParentOf(from.path), ParentOf(to.path));
            if (e.ok() && !same) return {ErrorCode::alreadyExists, to.path, 0, true, TextFor(errAlreadyExists)};
            if (!same && e.code != ErrorCode::notFound) return e;
        }
        if (FrondRapiMove(client, source.data(), target.data())) return {};
        e = MakeError(from.path, true, false);
        if (e.code == ErrorCode::alreadyExists) e.path = to.path;
        if (e.code == ErrorCode::uncertain) e.message += " It's whole as " + from.path + " or " + to.path + ".";
        return e;
    }

    Error DoRemove(const Path& path) override {
        Wide wide;
        Error e = Check(path, wide);
        if (!e.ok()) return e;
        Listed found;
        if (!(e = Find(wide, path.path, found)).ok()) return e;
        const bool ok = found.attributes & attrFolder ? FrondRapiRemoveDirectory(client, wide.data())
                                                      : FrondRapiRemove(client, wide.data());
        return ok ? Error{} : MakeError(path.path, true);
    }

    Error DoSetAttributes(const Path& path, uint32_t set, uint32_t clear) override {
        Wide wide;
        Error e = Check(path, wide);
        if (!e.ok()) return e;
        if (path.path == "/") return {ErrorCode::refused, "/", 0, true, "A volume's root has none."};
        uint32_t now = 0;
        if (!FrondRapiGetAttributes(client, wide.data(), &now)) return MakeError(path.path);
        // Only these can be set, and none of them is said with a bit of its own.
        const uint32_t next = ((now & (attrReadOnly | attrHidden | attrSystem | attrArchive)) | Native(set)) & ~Native(clear);
        return FrondRapiSetAttributes(client, wide.data(), next ? next : uint32_t(attrNormal)) ? Error{} : MakeError(path.path, true);
    }

    Error DoSetModified(const Path& path, int64_t modified) override {
        Wide wide;
        Error e = Check(path, wide);
        if (!e.ok()) return e;
        const auto time = ToFileTime(modified);
        if (!time) return {ErrorCode::refused, path.path, 0, true, "The handheld can't hold that time."};
        const uint32_t handle = FrondRapiOpenForTimes(client, wide.data());
        if (handle == noHandle) return MakeError(path.path, true);
        if (!FrondRapiSetWriteTime(client, handle, *time)) e = MakeError(path.path, true);
        if (!Lost() && !FrondRapiCloseFile(client, handle) && e.ok()) e = MakeError(path.path, true);
        return e;
    }

    // Puts it with the user's documents, or on the card, where File Explorer opens it.
    Result<StagedPackage> DoStage(const Package& package, const JobControl& job) override {
        Result<StagedPackage> r;
        if (!(r.error = CheckPackage(package)).ok()) return r;
        r.value.volume = package.volume.empty() ? internalId : package.volume;
        std::string folder;
        if (r.value.volume == internalId) {
            std::array<uint16_t, maxPath + 1> documents{};
            constexpr uint32_t personal = 5;  // CSIDL_PERSONAL
            if (!FrondRapiSpecialFolder(client, personal, documents.data(), documents.size())) return r.error = MakeError({}), r;
            folder = ToUtf8(documents.data(), documents.size());
            std::replace(folder.begin(), folder.end(), '\\', '/');
        }
        r.value.path = folder + "/" + package.name;
        Wide path;
        if (package.name.find('/') != std::string::npos)
            r.error = {ErrorCode::refused, package.name, 0, true, TextFor(123)};
        else if ((r.error = Check({r.value.volume, r.value.path, {}}, path)).ok())
            r.error = Send(path, r.value.path, package, job);
        return r;
    }

    // Copies it to \Temp and starts the handheld's own installer, which asks its questions there and removes the
    // copy. RAPI doesn't say how the installer got on.
    Result<JobReport> DoInstall(const Package& package, const JobControl& job) override {
        Result<JobReport> r;
        if (!(r.error = CheckPackage(package)).ok()) return r;
        const std::string name = "/Temp/Frond-" + frondSync::Sha256Hex(package.data.data(), package.data.size()).substr(0, 24) + ".cab";
        Wide path, installer, arguments;
        cardRoot.clear();
        ToWide(name, path);
        std::replace(path.begin(), path.end(), uint16_t('/'), uint16_t('\\'));
        ToWide("\\Windows\\wceload.exe", installer);
        ToWide("\"" + ToUtf8(path) + "\"", arguments);
        r.error = Send(path, name, package, job, true);
        if (!r.ok()) return Settle(r);
        r.value.changed = true;
        if (job.progress) job.progress({Progress::Stage::finishing, package.name, package.data.size(), package.data.size()});
        if (Cancelled()) return r.error = TakeAway(path, name, Cancel(package.name)), Settle(r);
        shielded = true;
        const bool started = FrondRapiRun(client, installer.data(), arguments.data());
        shielded = false;
        if (started) {
            r.value.message = "The handheld is installing it. Check its screen, it may ask something.";
            return r;
        }
        r.error = MakeError(package.name, true, false);
        if (r.error.code == ErrorCode::uncertain) {
            r.error.message = "The handheld's answer was lost while its installer started. It may be installing " + package.name +
                              ", or the copy may still be there as " + name + ".";
            return r;
        }
        r.error = TakeAway(path, name, r.error);
        return Settle(r);
    }

    Result<JobReport> DoPreviewSync(const SyncRequest& request, const JobControl& job) override { return RunSync(request, job, true); }
    Result<JobReport> DoSync(const SyncRequest& request, const JobControl& job) override { return RunSync(request, job, false); }

   private:
    using Bytes = std::vector<uint8_t>;

    static WindowsMobileOptions Older(bool replicates) {
        WindowsMobileOptions options;
        if (replicates) options.route = WindowsMobileOptions::Route::legacy;
        return options;
    }

    void Allow() {
        const bool writes = !ReadOnly();
        capabilities.files = true;
        // RAPI has no backup of its own, and copied files aren't one.
        capabilities.stagePackages = capabilities.installPackages = writes;
        if (writes) capabilities.packageTypes = {"cab"};
        // Pocket Outlook connects over the network.
        if ((network || inHand) && options.route == Route::modern)
            for (const auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks}) capabilities.pim.push_back({kind, writes, writes});
        // Replication, which lists everything first.
        if ((network || inHand) && options.route == Route::legacy)
            for (const auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos})
                capabilities.pim.push_back({kind, writes, writes, true});
    }

    Result<JobReport> RunSync(const SyncRequest& request, const JobControl& job, bool preview) {
        if (capabilities.pim.empty()) return {{ErrorCode::unsupported, {}, 0, true, "The handheld can't sync its organiser over this link."}, {}};
        if (options.route == Route::legacy) return Replicate(request, job, preview);
        MobilePimSession session{network, inHand, client, guid, [this](int ms) { return DoIdle(ms).ok(); }, [this] { return Cancelled(); },
                                 meanwhile, SyncKinds(request)};
        auto r = SyncMobilePim(session, request, job, JudgeFor(request, job), preview);
        if (lost && !r.ok() && r.error.code != ErrorCode::uncertain) r.error = LostError({});
        return r;
    }
    Result<JobReport> Replicate(const SyncRequest& request, const JobControl& job, bool preview) {
        std::string id = info.stableId.value_or("");
        if (inHand) id = guid;
        else if (borrowed) try {
            id = frondSync::ReadActiveSyncGuid(client);
        } catch (const std::exception&) {
            if (Lost()) return {LostError({}), {}};  // else it has none
        }
        OutlookPimSession session{network, inHand ? inHand->outlook : nullptr, client, replication, id, SyncKinds(request),
                                  [this] { return borrowed ? !Lost() && (!inHand || !inHand->ended()) : Service(); },
                                  [this] {
                                      if (!Cancelled() || shielded) return drain.reset(), false;
                                      if (!drain) drain = NowNs();
                                      return NowNs() - *drain >= Ms(options.cancelMs);
                                  },
                                  [this](int ms) {
                                      if (borrowed && ms && !Lost()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                                      return DoIdle(ms).ok();
                                  },
                                  [this] { return Cancelled(); }, [this](bool on) { shielded = on; }};
        auto r = SyncPocketOutlook(session, request, job, JudgeFor(request, job), preview);
        if (lost && !r.ok() && r.error.code != ErrorCode::uncertain) r.error = LostError({});
        return r;
    }
    uint64_t NowNs() const { return network ? network->NowNs() : std::chrono::steady_clock::now().time_since_epoch() / std::chrono::nanoseconds(1); }
    // A borrowed client's link ends without a word.
    bool Lost() {
        if (borrowed && !lost && !FrondRapiConnected(client)) MarkLost(ErrorCode::disconnected);
        return lost;
    }

    // ---- Files

    static bool IsStorage(uint32_t attributes) { return (attributes & attrFolder) && (attributes & attrStorage); }
    static size_t ToWideSize(const std::string& text) {
        Wide out;
        ToWide(text, out);
        return out.size();
    }
    static uint32_t Native(uint32_t a) {
        return (a & Attribute::readOnly ? attrReadOnly : 0u) | (a & Attribute::hidden ? attrHidden : 0u) |
               (a & Attribute::system ? attrSystem : 0u) | (a & Attribute::archive ? attrArchive : 0u);
    }
    static Entry ToEntry(const Listed& f) {
        Entry e;
        e.name = ToUtf8(f.name);
        e.folder = f.attributes & attrFolder;
        if (!e.folder) e.size = f.size;
        e.modified = FromFileTime(f.written);
        e.attributes = (f.attributes & attrReadOnly ? Attribute::readOnly : 0u) | (f.attributes & attrHidden ? Attribute::hidden : 0u) |
                       (f.attributes & attrSystem ? Attribute::system : 0u) | (f.attributes & attrArchive ? Attribute::archive : 0u);
        return e;
    }

    void Space(Volume& v) {
        uint64_t total = 0, available = 0;
        if (!FrondRapiIsLegacy(client)) {
            Wide folder;
            ToWide(v.id, folder);
            if (!FrondRapiGetDiskSpace(client, folder.data(), &total, &available)) return;
        } else {
            // RAPI 1 only knows the internal storage.
            uint32_t size = 0, left = 0;
            if (v.id != internalId || !FrondRapiGetStore(client, &size, &left)) return;
            total = size;
            available = left;
        }
        if (available > total) return;
        v.size = total;
        v.free = available;
    }

    // The handheld's path, once its volume is known to be there.
    Error Check(const Path& path, Wide& out) {
        const Error bad{ErrorCode::refused, path.path, 0, true, TextFor(123)};
        const bool internal = path.volume == internalId;
        std::string text = internal ? path.path : path.volume + (path.path == "/" ? "" : path.path);
        if (path.volume[0] != '\\' || path.volume.find('/') != std::string::npos || (!internal && path.volume.find('\\', 1) != std::string::npos))
            return {ErrorCode::notFound, path.path, 0, true, "There's no such storage."};
        for (size_t i = internal ? 0 : 1; i < text.size(); ++i)
            if (uint8_t(text[i]) < 32 || (text[i] != '/' && std::strchr(forbiddenInNames, text[i]))) return bad;
        std::replace(text.begin(), text.end(), '/', '\\');
        if (!ToWide(text, out) || out.size() - 1 > maxPath) return bad;
        if (!path.media.empty()) return {ErrorCode::changed, path.path, 0, false, "The handheld can't tell which card is in."};
        cardRoot.clear();
        if (internal && path.path == "/") return {};
        // The first folder says which storage it is.
        Wide first(out.begin(), std::find(out.begin() + 1, out.end() - 1, uint16_t('\\')));
        first.push_back(0);
        uint32_t attributes = 0;
        const bool there = FrondRapiGetAttributes(client, first.data(), &attributes);
        if (!there && !Missing(FrondRapiError(client))) return MakeError(path.path);
        const bool storage = there && IsStorage(attributes);
        if (internal && storage) return {ErrorCode::refused, path.path, 0, true, "That's a storage of its own, a volume by its name."};
        if (!internal && !storage) return {ErrorCode::notFound, path.path, 0, true, "That card isn't in the handheld."};
        if (!internal) cardRoot = std::move(first);
        return {};
    }

    static bool TakeEntry(void* context, const uint16_t* name, size_t length, uint32_t attributes, uint64_t size, uint64_t written) {
        Wide text(name, name + length);
        text.push_back(0);
        static_cast<std::vector<Listed>*>(context)->push_back({std::move(text), attributes, size, written});
        return true;
    }
    // Everything that matches, or an error with what did come.
    Error ListFolder(const Wide& pattern, const std::string& path, std::vector<Listed>& out) {
        if (FrondRapiListTimes(client, pattern.data(), TakeEntry, &out)) return {};
        if (!Lost() && !FrondRapiError(client))
            return {ErrorCode::incomplete, path, 0, true, "The handheld's list didn't come through whole."};
        return MakeError(path);
    }
    // One file or folder by its full path.
    Error Find(const Wide& path, const std::string& name, Listed& out) {
        std::vector<Listed> found;
        Error e = ListFolder(path, name, found);
        if (e.code == ErrorCode::incomplete) e.code = ErrorCode::badData;
        if (!e.ok()) return e;
        if (found.empty()) return {ErrorCode::notFound, name, 0, true, TextFor(errFileNotFound)};
        if (found.size() > 1) return {ErrorCode::badData, name, 0, true, "The handheld's answer made no sense."};
        out = std::move(found[0]);
        return {};
    }

    // Writes all of source and closes the file, which is there in the end only if this answers none.
    Error Fill(uint32_t handle, const Wide& path, const std::string& made, const std::string& name, const Source& source,
               uint64_t& total) {
        Error e;
        Bytes data(partSize);
        while (e.ok()) {
            if (Cancelled()) {
                e = Cancel(name);
                break;
            }
            const long n = source(data.data(), data.size());
            if (n < 0) e = {ErrorCode::cancelled, name, 0, true, "Stopped."};
            if (n <= 0) break;
            const uint32_t size = uint32_t(std::min<size_t>(size_t(n), data.size()));
            for (uint32_t at = 0, count = 0; at < size && e.ok(); at += count) {
                count = 0;
                if (!FrondRapiWritePart(client, handle, data.data() + at, size - at, &count)) e = MakeError(name, true, false);
                else if (!count) e = {ErrorCode::noSpace, name, 0, true, TextFor(112)};
                total += count;
            }
        }
        if (!Lost() && !FrondRapiCloseFile(client, handle) && e.ok()) e = MakeError(name, true, false);
        Listed written;
        if (e.ok() && (e = Find(path, name, written)).ok() && written.size != total)
            e = {ErrorCode::failed, name, 0, true, "The handheld didn't keep all of the file."};
        if (e.ok() && Cancelled()) e = Cancel(name);
        return e.ok() ? e : TakeAway(path, made, e);
    }

    // Removes a file. One that isn't there counts, unless it's the card that isn't.
    bool Gone(const Wide& path) {
        if (Lost()) return false;
        if (FrondRapiRemove(client, path.data())) return true;
        if (!Missing(FrondRapiError(client))) return false;
        uint32_t attributes = 0;
        return cardRoot.empty() || (FrondRapiGetAttributes(client, cardRoot.data(), &attributes) && IsStorage(attributes));
    }

    // Removes a file this session made and couldn't finish, and says in e when it may still be there.
    Error TakeAway(const Wide& path, const std::string& made, Error e) {
        const std::string left = " Part of the file may still be on the handheld as " + made + ".";
        const bool gone = Gone(path);
        if (gone) {
            if (e.code == ErrorCode::uncertain) {
                e.code = ErrorCode::failed;  // it's known after all: nothing of it is there
                e.message = "The handheld's answer made no sense, so the file wasn't written.";
            }
            e.retrySafe = true;
            return e;
        }
        e.code = Lost() || !FrondRapiError(client) ? ErrorCode::uncertain : ErrorCode::incomplete;
        e.retrySafe = false;
        e.message += left;
        return e;
    }

    // A file that isn't there yet.
    Result<uint64_t> Create(const Wide& path, const std::string& name, const Source& source) {
        Result<uint64_t> r;
        const uint32_t handle = FrondRapiCreate(client, path.data());
        if (handle == noHandle) {
            r.error = MakeError(name, true, false);
            // A folder of that name is refused with another error.
            Listed found;
            if (r.error.code == ErrorCode::refused && Find(path, name, found).ok())
                r.error = {ErrorCode::alreadyExists, name, r.error.native, true, TextFor(errAlreadyExists)};
            return r;
        }
        r.error = Fill(handle, path, name, name, source, r.value);
        return r;
    }

    // Writes beside the old file, then swaps: at every point one whole copy is there, and an error says where.
    Result<uint64_t> Replace(const Wide& path, const std::string& name, const Listed& old, const Source& source) {
        Result<uint64_t> r;
        if (old.attributes & attrFolder) return {{ErrorCode::refused, name, 0, true, "That's a folder."}, 0};
        if (old.attributes & attrReadOnly) return {{ErrorCode::refused, name, 0, true, "The file is read-only."}, 0};
        Wide beside;
        uint32_t handle = noHandle;
        for (int i = 0; i < 10 && handle == noHandle; ++i) {
            beside = With(path, ".frond" + (i ? std::to_string(i) : ""));
            if (beside.size() - 1 > maxPath) return {{ErrorCode::refused, name, 0, true, "The path is too long to replace the file safely."}, 0};
            handle = FrondRapiCreate(client, beside.data());
            if (handle == noHandle && !Taken(FrondRapiError(client))) break;
        }
        const std::string made = Beside(name, path, beside);
        if (handle == noHandle) {
            r.error = MakeError(name, true, false);
            if (r.error.code == ErrorCode::uncertain) r.error.message += " The old file is as it was. " + made + " may be there, empty.";
            if (r.error.code == ErrorCode::alreadyExists) r.error.message = "Files from earlier are in the way, such as " + made + ".";
            return r;
        }
        r.error = Fill(handle, beside, made, name, source, r.value);
        if (r.ok()) {
            shielded = true;
            Hide(beside, old.attributes & (attrHidden | attrSystem));
            r.error = SwapIn(beside, made, path, name);
            shielded = false;
        } else if (r.error.code == ErrorCode::uncertain || r.error.code == ErrorCode::incomplete) {
            r.error.message += " " + name + " is as it was before.";
        }
        return r;
    }

    // Gives a new file the old one's hidden and system attributes, as far as the handheld lets it. Windows Mobile 5
    // refuses system.
    void Hide(const Wide& path, uint32_t attributes) {
        for (const uint32_t set : {attributes, attributes & attrHidden})
            if (set && !Lost() && FrondRapiSetAttributes(client, path.data(), set | attrArchive)) return;
    }

    // The name next to name that wide is, in the caller's path.
    static std::string Beside(const std::string& name, const Wide& path, const Wide& wide) {
        return name + ToUtf8(wide.data() + path.size() - 1, wide.size() - path.size());
    }

    // The old file is moved aside and only removed once the new one has its name.
    Error SwapIn(const Wide& from, const std::string& made, const Wide& path, const std::string& name) {
        Wide aside;
        std::string kept;
        bool moved = false;
        for (int i = 0; i < 10 && !moved; ++i) {
            aside = With(path, ".frond-old" + (i ? std::to_string(i) : ""));
            kept = Beside(name, path, aside);
            if (aside.size() - 1 > maxPath) return TakeAway(from, made, {ErrorCode::refused, name, 0, true, "The path is too long to replace the file safely."});
            moved = FrondRapiMove(client, path.data(), aside.data());
            if (!moved && !Taken(FrondRapiError(client))) break;
        }
        const auto unsure = [&](const std::string& what) {
            Error e = MakeError(name, true, false);
            e.message = "The handheld's answer was lost while the new file took the old one's place. " + what;
            return e;
        };
        if (!moved) {
            const Error e = MakeError(name, true, false);
            if (e.code == ErrorCode::uncertain)
                return unsure("The new one is whole as " + made + ". The old one is whole, under its own name or as " + kept + ".");
            // The old file went by itself in the meantime.
            if (e.code != ErrorCode::notFound) return TakeAway(from, made, e);
        }
        if (!FrondRapiMove(client, from.data(), path.data())) {
            const std::string old = moved ? " The old one is whole as " + kept + "." : "";
            Error e = MakeError(name, true, false);
            if (e.code == ErrorCode::uncertain) return unsure("The new one is whole, under its own name or as " + made + "." + old);
            if (moved && !FrondRapiMove(client, aside.data(), path.data())) {
                const Error back = MakeError(name, true, false);
                e.code = back.code == ErrorCode::uncertain ? ErrorCode::uncertain : ErrorCode::incomplete;
                e.retrySafe = false;
                e.message = "The new file is whole as " + made + ". The old one is whole as " + kept +
                            (e.code == ErrorCode::uncertain ? " or under its own name." : ".");
                return e;
            }
            return TakeAway(from, made, e);
        }
        if (!moved || Gone(aside)) return {};
        Error e = MakeError(name, true, false);
        if (e.code != ErrorCode::uncertain) e.code = ErrorCode::incomplete;
        e.retrySafe = false;
        e.message = "The new file is in place. The old one may still be there as " + kept + ".";
        return e;
    }

    // ---- Packages

    static Error CheckPackage(const Package& p) {
        if (p.data.size() < 4 || std::memcmp(p.data.data(), "MSCF", 4))
            return {ErrorCode::badData, p.name, 0, true, "That isn't a CAB file."};
        const size_t dot = p.name.rfind('.');
        if (dot == std::string::npos || !SameFolded(p.name.substr(dot), ".cab"))
            return {ErrorCode::refused, p.name, 0, true, "The handheld only takes files ending in .cab."};
        return {};
    }
    // ours: a copy left at that name is from this program, and is written again.
    Error Send(const Wide& path, const std::string& name, const Package& package, const JobControl& job, bool ours = false) {
        if (job.beforeFirstWrite && !job.beforeFirstWrite(nullptr))
            return {ErrorCode::cancelled, package.name, 0, true, "Stopped before the first write."};
        const uint64_t deadline = job.deadlineMs ? NowNs() + job.deadlineMs * 1000000 : 0;
        bool late = false;
        size_t at = 0;
        const Source source = [&](uint8_t* out, size_t max) -> long {
            if (deadline && NowNs() >= deadline) return late = true, -1;
            if (job.progress) job.progress({Progress::Stage::writing, package.name, at, package.data.size()});
            const size_t n = std::min(max, package.data.size() - at);
            std::copy_n(package.data.begin() + long(at), n, out);
            at += n;
            return long(n);
        };
        if (ours && !FrondRapiRemove(client, path.data()) && !Missing(FrondRapiError(client))) return MakeError(name, true, false);
        Result<uint64_t> r = Create(path, name, source);
        if (late && r.error.code == ErrorCode::cancelled) {
            r.error.code = ErrorCode::timedOut;
            r.error.message = "The job took too long.";
        }
        return r.error;
    }
    // After the copy was taken away again, or not.
    static Result<JobReport> Settle(Result<JobReport> r) {
        r.value.changed = r.error.code == ErrorCode::uncertain || r.error.code == ErrorCode::incomplete;
        if (r.value.changed) r.value.rollback = JobReport::Rollback::notPossible;
        return r;
    }

    // ---- Errors

    static Error Cancel(const std::string& path) { return {ErrorCode::cancelled, path, 0, true, "Cancelled."}; }
    Error LostError(const std::string& path) const {
        const char* why = lostWhy == ErrorCode::timedOut    ? "The handheld stopped answering."
                          : lostWhy == ErrorCode::cancelled ? "Cancelled. The handheld didn't answer in time, so the link was closed."
                          : lostWhy == ErrorCode::badData   ? "The handheld's answer made no sense, so the link was closed."
                                                            : "The link to the handheld is gone.";
        return {lostWhy, path, 0, true, why};
    }
    // Why the last RAPI call failed. again is for a change that comes to the same when it's repeated.
    Error MakeError(const std::string& path, bool changing = false, bool again = true) {
        const uint32_t native = Lost() ? 0 : FrondRapiError(client);
        if (native) return {CodeFor(native), path, int32_t(native), true, TextFor(native)};
        if (changing)
            return {ErrorCode::uncertain, path, 0, again, "The handheld's answer was lost, so this may or may not have been done."};
        return lost ? LostError(path) : Error{ErrorCode::badData, path, 0, true, "The handheld's answer made no sense."};
    }

    // ---- The links

    static uint64_t Ms(int ms) { return uint64_t(std::max(ms, 0)) * 1000000; }

    void CloseLinks() {
        if (control) control->Close();
        if (rapi) rapi->Close();
    }
    void MarkLost(ErrorCode why) {
        if (lost) return;
        lost = true;
        lostWhy = why;
        SetUnusable();
        CloseLinks();
    }

    // How long to wait before the control connection wants a look.
    int Slice(uint64_t now, uint64_t end) const {
        uint64_t wait = std::min<uint64_t>(end > now ? end - now : 0, meanwhile ? 10000000 : 250000000);
        if (options.route == Route::legacy) wait = std::min(wait, nextPing > now ? nextPing - now : 0);
        return int((wait + 999999) / 1000000);
    }

    // Takes in what the control connection has. False once the link is gone.
    bool TakeControl(int waitMs) {
        for (uint8_t in[256];; waitMs = 0) {
            const long n = control->Read(in, sizeof in, waitMs);
            if (n < 0) return MarkLost(ErrorCode::disconnected), false;
            if (!n) return true;
            if (options.route != Route::legacy) continue;
            for (long i = 0; i < n; ++i) {
                if (skip) {
                    --skip;
                    continue;
                }
                word = word >> 8 | uint32_t(in[i]) << 24;
                if (++have < 4) continue;
                have = 0;
                if (word == pingWord) waiting = false;
                else if (word < 512) skip = word;  // an empty packet, or its information again
                else return MarkLost(ErrorCode::badData), false;
            }
        }
    }

    // The control connection's part between bytes of a call and in Idle. Asks an older handheld if it's there.
    bool Service() {
        if (lost || !TakeControl(0)) return false;
        if (meanwhile) meanwhile();
        if (options.route != Route::legacy) return true;
        const uint64_t now = NowNs();
        // A caller that was away for long gives the answer its time again.
        if (now - serviced > 1000000000) asked = now;
        serviced = now;
        if (waiting && now - std::max(asked, progress) > pingAnswerNs) return MarkLost(ErrorCode::timedOut), false;
        if (now < nextPing) return true;
        const uint8_t question[]{uint8_t(pingWord), uint8_t(pingWord >> 8), uint8_t(pingWord >> 16), uint8_t(pingWord >> 24)};
        if (!waiting) asked = now;
        waiting = true;
        nextPing = now + pingNs;
        return Put(*control, question, sizeof question);
    }

    // When a call's wait ends: idleMs after its last progress, or cancelMs after a cancel.
    uint64_t CallEnd(uint64_t last, uint64_t now) {
        if (Cancelled() && !shielded && !drain) drain = now;
        return std::min(last + Ms(options.idleMs), drain ? *drain + Ms(options.cancelMs) : UINT64_MAX);
    }

    bool Put(ByteLink& to, const uint8_t* data, size_t size) {
        for (uint64_t last = NowNs(); size && !lost;) {
            const uint64_t now = NowNs(), end = CallEnd(last, now);
            if (now >= end) return MarkLost(drain ? ErrorCode::cancelled : ErrorCode::timedOut), false;
            const long n = to.Write(data, size, int(std::min<uint64_t>((end - now) / 1000000 + 1, 1000)));
            if (n < 0) return MarkLost(ErrorCode::disconnected), false;
            if (!n) continue;
            data += n;
            size -= size_t(n);
            last = NowNs();
        }
        return !lost;
    }

    bool Get(uint8_t* out, size_t size) {
        for (uint64_t last = NowNs(); size && !lost;) {
            const uint64_t now = NowNs(), end = CallEnd(last, now);
            if (now >= end) return MarkLost(drain ? ErrorCode::cancelled : ErrorCode::timedOut), false;
            const long n = rapi->Read(out, size, Slice(now, end));
            if (n < 0) return MarkLost(ErrorCode::disconnected), false;
            if (n > 0) {
                out += n;
                size -= size_t(n);
                last = progress = NowNs();
            }
            // The control connection can end first with the whole answer already here.
            if (size && !Service()) return false;
        }
        return !lost;
    }

    FrondRapiStream Stream() {
        return {this,
                [](void* self, void* data, size_t size, int) {
                    return static_cast<MobileSession*>(self)->Get(static_cast<uint8_t*>(data), size);
                },
                [](void* self, const void* data, size_t size) {
                    auto& s = *static_cast<MobileSession*>(self);
                    s.drain.reset();
                    if (!s.Service()) return false;
                    return s.Put(*s.rapi, static_cast<const uint8_t*>(data), size);
                },
                [](void* self) { static_cast<MobileSession*>(self)->MarkLost(ErrorCode::badData); }};
    }

    // ---- Opening

    // A connection as the shared handshake code reads it. open gets the connection the first time it's needed.
    class Shaking final : public frondSync::SyncStream {
       public:
        Shaking(MobileSession& s, std::unique_ptr<ByteLink>& link, std::function<void()> open = {})
            : s(s), link(link), open(std::move(open)) {}
        std::chrono::steady_clock::time_point Now() const override {
            return std::chrono::steady_clock::time_point(
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(s.NowNs())));
        }
        long Read(uint8_t* out, size_t max, int timeoutMs) override {
            if (!link) open();
            const uint64_t end = s.NowNs() + Ms(timeoutMs);
            for (;;) {
                const uint64_t now = s.NowNs();
                const long n = link->Read(out, max, now < end ? int((end - now + 999999) / 1000000) : 0);
                if (n > 0) return n;
                if (n < 0) return s.MarkLost(ErrorCode::disconnected), -1;
                if (now >= end) return s.MarkLost(ErrorCode::timedOut), 0;
            }
        }
        bool Write(const uint8_t* data, size_t size) override { return s.Put(*link, data, size); }
        void Flush() override {
            uint8_t in[64];
            while (link->Read(in, sizeof in, 0) > 0) {}
        }
        void Abort() override { link->Close(); }

       private:
        MobileSession& s;
        std::unique_ptr<ByteLink>& link;
        const std::function<void()> open;
    };

    std::unique_ptr<ByteLink> Accept(NetworkLink::Listener& listener, int ms, const char* late) {
        int early = 0;
        for (const uint64_t end = NowNs() + Ms(ms);;) {
            const uint64_t now = NowNs();
            const int wait = now < end ? int((end - now + 999999) / 1000000) : 0;
            if (auto made = listener.Accept(wait)) return made;
            if (!wait) throw Failure{{ErrorCode::timedOut, {}, 0, true, late}};
            // A wake ends a wait early once, a closed listener ends every one.
            if (NowNs() - now < Ms(wait) / 2 && ++early > 3)
                throw Failure{{ErrorCode::disconnected, {}, 0, true, "The connection was closed before the handheld answered."}};
        }
    }

    // Sends it once. The reply is zero for a wrong one.
    bool SendPassword(Shaking& stream, const std::u16string& text, uint8_t key, size_t replySize) {
        struct OnLink {
            const std::function<void(bool)>& tell;
            explicit OnLink(const std::function<void(bool)>& tell) : tell(tell) { if (tell) tell(true); }
            ~OnLink() { if (tell) tell(false); }
        } onLink(options.passwordOnLink);
        frondSync::ActiveSyncPassword bytes(text, key);
        stream.Flush();
        if (!stream.Write(bytes.bytes.data(), bytes.size)) throw std::runtime_error("The link to the handheld is gone.");
        bytes.Clear();
        uint8_t reply[2]{};
        // Windows Mobile 5 takes longer after each wrong one, up to a minute.
        for (size_t got = 0; got < replySize;) {
            const long n = stream.Read(reply + got, replySize - got, 120000);
            if (n <= 0) throw std::runtime_error("The handheld didn't answer the password. Connect it again.");
            got += size_t(n);
        }
        return reply[0] || reply[1];
    }

    struct Password {
        std::u16string text;
        ~Password() {
            text.resize(text.capacity());
            Wipe(text.data(), text.size() * sizeof(char16_t));
        }
    };
    std::unique_ptr<Password> AskPassword(Shaking& stream, uint8_t key, size_t longest) {
        if (!options.askPassword)
            throw Failure{{ErrorCode::locked, {}, 0, true, "The handheld has a password. Turn it off there, then connect again."}};
        for (int wrong = 0;;) {
            auto answer = options.askPassword(info, wrong);
            if (!answer) throw Failure{{ErrorCode::cancelled, {}, 0, true, "The password wasn't entered."}};
            auto password = std::make_unique<Password>();
            password->text.swap(*answer);
            // A short text is copied by the swap.
            answer->resize(answer->capacity());
            Wipe(answer->data(), answer->size() * sizeof(char16_t));
            const auto& text = password->text;
            if (text.empty() || text.size() > longest || text.find(u'\0') != text.npos) continue;
            if (SendPassword(stream, text, key, 2)) return password;
            ++wrong;
        }
    }

    // Windows Mobile 6 shows its unlock screen for 8. Windows Mobile 5 does by itself, and would take an 8 for the
    // answer. 12 lets Windows Mobile 6 go on after it.
    void WaitForUnlock(Shaking& stream, bool asks) {
        const auto send = [&](std::initializer_list<uint32_t> words) {
            Bytes out;
            for (const uint32_t w : words)
                for (int shift = 0; shift < 32; shift += 8) out.push_back(uint8_t(w >> shift));
            if (!stream.Write(out.data(), out.size())) throw std::runtime_error("The link to the handheld is gone.");
        };
        if (asks) send({8});
        struct Waiting {
            const std::function<void(bool)>& tell;
            explicit Waiting(const std::function<void(bool)>& tell) : tell(tell) { if (tell) tell(true); }
            ~Waiting() { if (tell) tell(false); }
        };
        uint32_t answer = 0;
        {
            const Waiting now(options.unlockWait);
            uint8_t reply[4];
            for (size_t got = 0; got < sizeof reply;) {
                const long n = stream.Read(reply + got, sizeof reply - got, options.unlockMs);
                if (!n) throw Failure{{ErrorCode::locked, {}, 0, true, "The handheld wasn't unlocked. Connect it again."}};
                if (n < 0) throw std::runtime_error("The link to the handheld is gone.");
                got += size_t(n);
            }
            answer = uint32_t(reply[0]) | uint32_t(reply[1]) << 8 | uint32_t(reply[2]) << 16 | uint32_t(reply[3]) << 24;
        }
        if (answer == UINT32_MAX) throw Failure{{ErrorCode::locked, {}, 0, true, "The handheld wasn't unlocked. Connect it again."}};
        if (answer) throw std::runtime_error("Unexpected ActiveSync control message.");
        if (asks) send({0, 12});
        else send({0});
    }

    void Take(const frondSync::ActiveSyncInfo& found) {
        info.name = ToUtf8(found.name);
        info.model = ToUtf8(found.model);
        guid = found.guid;
        if (!found.guid.empty() && found.guid.find_first_not_of('0') != std::string::npos) info.stableId = found.guid;
    }

    void Connect() {
        const bool legacy = options.route == Route::legacy;
        const uint16_t port = legacy ? 5679 : 990;
        auto listener = network->Listen(port);
        if (!listener)
            throw Failure{{ErrorCode::busy, {}, 0, true, "Port " + std::to_string(port) + " is in use, or needs more rights."}};
        control = Accept(*listener, options.openMs, "The handheld didn't connect.");
        Shaking controlStream(*this, control);
        if (legacy) {
            std::optional<uint8_t> key;
            Take(frondSync::ConnectLegacyActiveSync(controlStream, key));
            std::unique_ptr<Password> password;
            if (key) password = AskPassword(controlStream, *key, frondSync::ActiveSyncPassword::longest);
            serviced = NowNs();
            DialRapi();
            Shaking rapiStream(*this, rapi);
            if (password && !SendPassword(rapiStream, password->text, *key, 1))
                throw Failure{{ErrorCode::locked, {}, 0, true, "The handheld didn't take the password again. Connect it again."}};
        } else {
            Shaking rapiStream(*this, rapi, [&] { rapi = Accept(*listener, options.idleMs, "The handheld didn't open its RAPI connection."); });
            Take(frondSync::ConnectActiveSync(controlStream, rapiStream, [&](const frondSync::ActiveSyncInfo& found, uint32_t major, uint32_t minor, uint32_t state) {
                Take(found);
                info.osVersion = std::to_string(major) + "." + std::to_string(minor);
                if (state != UINT32_MAX) AskPassword(controlStream, uint8_t(state), frondSync::ActiveSyncPassword::longestWm5);
                else WaitForUnlock(controlStream, major > 5 || (major == 5 && minor >= 2));
            }));
        }
        progress = NowNs();
        client = legacy ? FrondRapiOpenLegacy(Stream()) : FrondRapiOpen(Stream());
        if (!client) throw std::runtime_error("Out of memory.");
        if (ReadOnly()) FrondRapiSetReadOnly(client);
        FrondRapiVersion version{};
        if (!FrondRapiGetVersion(client, &version)) throw std::runtime_error("The handheld didn't answer RAPI.");
        info.osVersion = std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.build);
        if (!legacy) return;
        try {
            info.stableId = frondSync::ReadActiveSyncGuid(client);
        } catch (const std::exception&) {
            if (lost) throw;  // else it has none, and works without
        }
    }

    // The handheld opens its port a little after the control connection, and refuses until then.
    void DialRapi() {
        for (const uint64_t end = NowNs() + Ms(options.rapiMs); !rapi;) {
            const uint64_t now = NowNs();
            if (now >= end) throw Failure{{ErrorCode::timedOut, {}, 0, true, "The handheld isn't ready yet. Connect again."}};
            rapi = network->Connect(990, int(std::min<uint64_t>((end - now) / 1000000 + 1, 5000)));
            if (rapi) return;
            // The answer to a question ends this wait early, no harm in that.
            if (!Service() || !TakeControl(200)) throw std::runtime_error("Windows Mobile disconnected.");
        }
    }

    NetworkLink* const network{nullptr};
    const WindowsMobileOptions options;
    const uint32_t partSize{16384};
    std::unique_ptr<ByteLink> control, rapi;
    FrondRapi* client{nullptr};
    const bool borrowed{false};
    const ActiveSyncInHand* const inHand{nullptr};
    std::string guid;
    std::unique_ptr<OutlookReplication> replication;
    std::function<void()> meanwhile;  // what a sync does between bytes of a call and in Idle
    Wide cardRoot;  // the card the last checked path is on, empty for the internal storage
    bool lost{false};
    ErrorCode lostWhy{ErrorCode::disconnected};
    std::optional<uint64_t> drain;  // when the call in hand was cancelled
    bool shielded{false};           // a cancel waits until the swap is over
    // The questions to a legacy handheld.
    uint64_t nextPing{0}, asked{0}, progress{0}, serviced{0};
    bool waiting{false};
    uint32_t word{0}, skip{0};
    int have{0};
};

}  // namespace

Result<std::unique_ptr<Session>> OpenWindowsMobile(NetworkLink& network, const WindowsMobileOptions& options) {
    Result<std::unique_ptr<Session>> r;
    auto session = std::make_unique<MobileSession>(network, options);
    r.error = session->Open();
    if (r.ok()) r.value = std::move(session);
    return r;
}

std::unique_ptr<Session> BorrowWindowsMobile(FrondRapi* client, uint32_t partSize, NetworkLink* replication) {
    return std::make_unique<MobileSession>(client, partSize, replication);
}
std::unique_ptr<Session> BorrowWindowsMobile(FrondRapi* client, const ActiveSyncInHand& session) {
    return std::make_unique<MobileSession>(client, session);
}

}  // namespace frondDevice
