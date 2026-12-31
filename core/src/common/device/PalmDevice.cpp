#include "PalmDevice.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <sstream>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "../sync/DlpVfs.h"
#include "../sync/Link.h"
#include "../sync/PalmDb.h"
#include "../sync/PimRecord.h"
#include "../sync/Sha256.h"
#include "PalmPim.h"

namespace frondDevice {

namespace {

namespace fs = std::filesystem;
using namespace frondSync;
using Route = PalmOptions::Route;
using Rollback = JobReport::Rollback;

constexpr char memoryId[] = "RAM";
constexpr char forbiddenInNames[] = "\\/:*?\"<>|";
constexpr size_t maxDbName = 31, maxPath = 255, sinkPart = 4096;
constexpr uint32_t filePart = 8192, listBytes = 4000, listMost = 65000, blockPart = 0xf000;
constexpr size_t maxEntries = 50000, maxDatabaseBytes = size_t(256) << 20, maxManifestBytes = 16 << 20;
// A whole request has to fit in this. The T|X doesn't refuse a longer one, it stops answering. A DLP 1.4 handheld takes
// more, in a way that isn't known.
constexpr uint32_t largestMessage = dlpLargestRequest;
// PADP takes about half a minute for this much, so a longer copy is only counted before it replaces the old one.
constexpr uint64_t slowCheckMost = 128 << 10;
constexpr uint8_t dbModeRead = 0x80, dbModeWrite = 0x40, dbModeSecret = 0x10;
constexpr uint16_t cardNotPresent = 0x2903, enumerationEmpty = 0x290d;
constexpr uint64_t pingNs = 5000000000, questionPingNs = 3000000000;
constexpr char manifestName[] = "backup.txt", manifestHead[] = "frond-palm-backup 1", partialName[] = ".frond-partial";

ErrorCode CodeFor(int rc) {
    switch (rc) {
        case dlpErrNone: return ErrorCode::none;
        case dlpErrIllegalReq: case dlpErrNotSupp: case dlpErrLimit: case vfsErrUnimplemented: case vfsErrNoFileSystem:
            return ErrorCode::unsupported;
        case dlpErrMemory: case dlpErrSpace: case vfsErrVolumeFull: return ErrorCode::noSpace;
        case dlpErrNotFound: case cardNotPresent: case vfsErrFileNotFound: case vfsErrBadVolume: case vfsErrDirectoryNotFound:
            return ErrorCode::notFound;
        case dlpErrAlreadyOpen: case dlpErrTooManyOpen: case dlpErrOpen: case dlpErrBusy: case vfsErrFileStillOpen:
            return ErrorCode::busy;
        case dlpErrAlreadyExists: case vfsErrFileAlreadyExists: return ErrorCode::alreadyExists;
        case dlpErrParam: case dlpErrReadOnly: case vfsErrFilePermissionDenied: case vfsErrDirNotEmpty: case vfsErrBadName:
        case vfsErrNotADirectory: case vfsErrIsADirectory: case vfsErrNameShortened:
            return ErrorCode::refused;
        case dlpErrSync: return ErrorCode::cancelled;
        case dlpErrSize: return ErrorCode::badData;
        default: return ErrorCode::failed;
    }
}

std::string TextFor(int rc) {
    switch (rc) {
        case dlpErrLimit: return "It's larger than the handheld can send or take.";
        case dlpErrSync: return "Cancelled on the handheld.";
        case vfsErrDirNotEmpty: return "The folder isn't empty.";
        case vfsErrBadName: case vfsErrNameShortened: return "The handheld can't use that name.";
        case cardNotPresent: case vfsErrBadVolume: return "That card isn't in the handheld.";
        case vfsErrVolumeFull: return "The card is full.";
        case vfsErrIsADirectory: return "That's a folder.";
        case vfsErrNotADirectory: return "That isn't a folder.";
        default: break;
    }
    switch (CodeFor(rc)) {
        case ErrorCode::notFound: return "It isn't on the handheld.";
        case ErrorCode::refused: return "The handheld doesn't allow that.";
        case ErrorCode::busy: return "It's in use on the handheld.";
        case ErrorCode::alreadyExists: return "That name is already taken.";
        case ErrorCode::noSpace: return "The handheld's memory is full.";
        case ErrorCode::unsupported: return "The handheld can't do that.";
        case ErrorCode::badData: return "The handheld's answer made no sense.";
        default: return "The handheld answered with error " + std::to_string(rc) + ".";
    }
}

std::string Utf8(const std::string& native) { return PalmPimText(Bytes(native.begin(), native.end())); }
bool Native(const std::string& utf8, std::string& out) {
    Bytes bytes;
    if (!EncodePalmPimText(utf8, bytes)) return false;
    out.assign(bytes.begin(), bytes.end());
    return true;
}

int64_t Micros(uint32_t palm) { return (int64_t(palm) - int64_t(palmEpochOffset)) * 1000000; }
std::optional<int64_t> Time(uint32_t palm) {
    if (!palm) return std::nullopt;
    return Micros(palm);
}

uint64_t Ms(int ms) { return uint64_t(std::max(ms, 0)) * 1000000; }

std::string Hex(const std::string& s) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (const char c : s) out += digits[uint8_t(c) >> 4], out += digits[uint8_t(c) & 15];
    return out;
}
bool Unhex(const std::string& s, std::string& out) {
    if (s.size() % 2) return false;
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    out.clear();
    for (size_t i = 0; i < s.size(); i += 2) {
        const int high = digit(s[i]), low = digit(s[i + 1]);
        if (high < 0 || low < 0) return false;
        out += char(high << 4 | low);
    }
    return true;
}

// A database's name as a plain host file name.
std::string HostName(const std::string& native) {
    std::string out;
    for (const char c : native)
        out += (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ? c : '_';
    return out;
}

// Whole and on the disk, or false with nothing left at path.
bool WriteHostFile(const fs::path& path, const Bytes& data) {
#ifdef _WIN32
    std::FILE* f = _wfopen(path.c_str(), L"wb");
#else
    std::FILE* f = std::fopen(path.c_str(), "wb");
#endif
    bool ok = f && std::fwrite(data.data(), 1, data.size(), f) == data.size() && !std::fflush(f);
#ifndef _WIN32
    ok = ok && !fsync(fileno(f));
#endif
    if (f) ok = !std::fclose(f) && ok;
    std::error_code e;
    if (!ok) fs::remove(path, e);
    return ok;
}
bool ReadHostFile(const fs::path& path, size_t most, Bytes& out) {
    std::error_code e;
    if (!fs::is_regular_file(fs::symlink_status(path, e))) return false;
    const auto size = fs::file_size(path, e);
    if (e || size > most) return false;
    out.resize(size_t(size));
    std::ifstream in(path, std::ios::binary);
    in.read(reinterpret_cast<char*>(out.data()), std::streamsize(out.size()));
    return in.gcount() == std::streamsize(out.size()) && in.peek() == std::char_traits<char>::eof();
}

// Whether a read-only session may send this. Everything that leaves passes here, and what isn't on the list doesn't.
bool OnlyReads(const Bytes& message) {
    uint8_t function = 0;
    std::vector<DlpArg> args;
    if (!DlpParseRequest(message, function, args)) return false;
    const auto byte = [&](size_t at) { return !args.empty() && args[0].data.size() > at ? int(args[0].data[at]) : -1; };
    switch (function) {
        case dlpReadUserInfo: case dlpReadSysInfo: case dlpGetSysDateTime: case dlpReadStorageInfo: case dlpReadDBList:
        case dlpReadAppBlock: case dlpReadSortBlock: case dlpReadRecord: case dlpReadResource: case dlpReadOpenDBInfo:
        case dlpOpenConduit: case dlpReadFeature: case dlpFindDB: case dlpReadResourceEx:
        case dlpExpSlotEnumerate: case dlpExpCardPresent: case dlpExpCardInfo:
        case dlpVfsFileClose: case dlpVfsFileRead: case dlpVfsFileGetAttributes: case dlpVfsFileGetDate:
        case dlpVfsDirEntryEnumerate: case dlpVfsVolumeEnumerate: case dlpVfsVolumeInfo: case dlpVfsVolumeGetLabel:
        case dlpVfsVolumeSize: case dlpVfsFileSize:
            return true;
        case dlpOpenDB: return byte(1) >= 0 && !(byte(1) & dbModeWrite);
        case dlpCloseDB: return args.size() == 1 && args[0].id == 0x20;  // the longer form sets dates
        case dlpVfsFileOpen: return byte(2) == 0 && byte(3) == vfsModeRead;
        case dlpEndOfSync: return byte(0) == 0 && byte(1) == dlpTermUserCancel;  // others count as a sync
        default: return false;
    }
}

// Stands in for the line of a borrowed client, whose own link does the reading: only waits and wakes.
class NoLine final : public ByteLink {
   public:
    long Read(uint8_t*, size_t, int ms) override {
        std::unique_lock lock(mutex);
        changed.wait_until(lock, std::chrono::steady_clock::now() + std::chrono::milliseconds(ms), [&] { return woken; });
        woken = false;
        return 0;
    }
    long Write(const uint8_t*, size_t, int) override { return -1; }
    void Wake() override {
        std::lock_guard lock(mutex);
        woken = true;
        changed.notify_all();
    }
    void Close() override {}

   private:
    std::mutex mutex;
    std::condition_variable changed;
    bool woken{false};
};

class Palm final : public PalmSession {
   public:
    Palm(ByteLink& link, SerialLink* port, const PalmOptions& options, std::unique_ptr<ByteLink> own = {})
        : PalmSession(options.access), own(std::move(own)), link(link), port(port), options(options), line(*this), gate(*this) {}
    ~Palm() override {
        shielded = false;
        drain.reset();
        if (client && !lost) CloseAll();
        if (!lost && handheld) {
            const bool stopped = Cancelled() || ReadOnly();
            ending = true;
            if (dlp->EndOfSync(stopped ? dlpTermUserCancel : broken ? dlpTermOther : dlpTermNormal) >= 0) handheld->Finish();
        }
        handheld.reset();
        if (own) own->Close();
    }

    Error Open() {
        info.family = Family::palm;
        if (port && !SetSpeed(SerialRate::startRate))
            return {ErrorCode::unsupported, {}, 0, true, "The serial port can't be set to 9600 8N1."};
        const Transport transport = options.route == Route::usb        ? Transport::usb
                                    : options.route == Route::network  ? Transport::network
                                    : options.route == Route::infrared ? Transport::infrared
                                                                       : Transport::serial;
        if (port) {
            rate.maxRate = options.maxSpeed;
            rate.agreed = [this](uint32_t speed) { return SetSpeed(speed); };
            rate.ended = [this] { SetSpeed(SerialRate::startRate); };
        }
        std::string why;
        openEnd = link.NowNs() + Ms(options.openMs);
        progress = link.NowNs();
        handheld = AcceptHandheld(line, transport, line.stop, why, port ? &rate : nullptr);
        if (!handheld) {
            if (lost && lostWhy == ErrorCode::disconnected) return LostError({});
            if (lost || line.stop) return {ErrorCode::timedOut, {}, 0, true, "The handheld didn't start a HotSync."};
            return {ErrorCode::failed, {}, 0, true, why};
        }
        openEnd = 0;
        packets = handheld.get();
        // PADP acknowledges and renews its own time from the furthest byte of a reply. NetSync's is the line's.
        const bool padp = handheld->Name() == "serial";
        const int wait = padp ? std::max(options.idleMs, 1) : INT_MAX / 4;
        return Start(wait);
    }
    Error Borrow(DlpClient& from) {
        info.family = Family::palm;
        client = &from;
        packets = &from.Link();
        return Start(from.TimeoutMs());
    }

   protected:
    void DoWake() override { link.Wake(); }

    Error DoIdle(int ms) override {
        const uint64_t end = link.NowNs() + Ms(ms);
        while (!Cancelled() && !Dead()) {
            const uint64_t now = link.NowNs();
            if (now - asked >= pingNs) {
                uint32_t time = 0;
                const int rc = dlp->GetSysDateTime(time);
                if (rc) return Failed(rc, {});
                continue;
            }
            if (now >= end) break;
            line.Listen(int((std::min(end - now, pingNs - (now - asked)) + 999999) / 1000000));
        }
        if (Dead()) return LostError({});
        return Cancelled() ? Stop({}) : Error{};
    }

    // ---- Cards

    Result<std::vector<Volume>> DoVolumes() override {
        Result<std::vector<Volume>> r;
        Volume memory;
        memory.id = memoryId;
        memory.localTimes = true;
        DlpCardInfo now;
        if (const int rc = vfs->Memory(0, now)) {
            const Error e = Failed(rc, {});
            if (Dead() || rc == dlpErrSync) return r.error = e, r;
        } else {
            memory.free = now.freeRam;
            // The T|X's free memory is that of its flash store, more than the RAM it says it has.
            if (now.ramSize >= now.freeRam) memory.size = now.ramSize;
        }
        r.value.push_back(std::move(memory));
        if (!palm.cards) return r;
        std::vector<Card> cards;
        if (!(r.error = Cards(cards)).ok()) return r;
        std::vector<uint16_t> slots;
        if (const int bad = vfs->Slots(slots); bad && (Dead() || bad < 0)) return r.error = Failed(bad, {}), r;
        for (const auto& c : cards) {
            Volume v;
            v.id = c.id;
            v.removable = true;  // nothing tells a built-in drive from a card
            v.media = c.media;
            if (!c.media.empty()) v.stableId = c.media;
            std::string label;
            int bad = vfs->Label(c.volume, label);
            if (!bad) v.label = Utf8(label);
            uint32_t used = 0, total = 0;
            if (!Dead() && !(bad = vfs->Size(c.volume, used, total)) && used <= total) v.size = total, v.free = total - used;
            if (Dead()) return r.error = LostError({}), r;
            v.can.list = v.can.read = true;
            v.can.write = v.can.makeFolder = v.can.rename = v.can.remove = v.can.attributes = v.can.times =
                !ReadOnly() && !c.readOnly;
            v.maxPath = maxPath;
            v.maxName = maxPath;
            v.forbidden = forbiddenInNames;
            v.caseSensitive = false;
            v.localTimes = true;
            r.value.push_back(std::move(v));
        }
        for (const uint16_t slot : slots) {
            const std::string id = SlotId(slot, 0);
            if (std::any_of(r.value.begin(), r.value.end(), [&](const Volume& v) { return v.id == id; })) continue;
            Volume v;
            v.id = id;
            v.present = false;
            v.removable = true;
            r.value.push_back(std::move(v));
        }
        if (Cancelled()) r.error = Stop({});
        return r;
    }

    Result<std::vector<Entry>> DoList(const Path& folder) override {
        Result<std::vector<Entry>> r;
        std::string path;
        if (!(r.error = Check(folder, path)).ok()) return r;
        uint32_t file = 0;
        int rc = vfs->Open(card.volume, vfsModeRead, path, file);
        if (rc) return r.error = Failed(rc, folder.path), r;
        uint32_t attributes = 0;
        if (path != "/" && !(rc = vfs->Attributes(file, attributes)) && !(attributes & vfsAttrFolder)) rc = vfsErrNotADirectory;
        std::vector<VfsEntry> found;
        if (rc) r.error = Failed(rc, folder.path);
        const auto cut = [&](int32_t native) {
            r.error = {ErrorCode::incomplete, folder.path, native, true, "The handheld's list didn't come through whole."};
        };
        uint32_t bytes = listBytes;
        for (uint32_t at = vfsIteratorStart; r.ok() && at != vfsIteratorStop;) {
            if (Cancelled()) {
                r.error = Stop(folder.path);
                break;
            }
            const uint32_t before = at;
            const size_t had = found.size();
            rc = vfs->List(file, at, bytes, found);
            if (rc == dlpErrParam && before != vfsIteratorStart && bytes != listMost) {
                // The T|X refuses to go on from a cursor, so it's all of the folder in one reply or none.
                bytes = listMost, at = vfsIteratorStart;
                found.clear();
                continue;
            }
            if (rc == enumerationEmpty && before == vfsIteratorStart) break;  // an empty folder
            if (rc) {
                if (lost || rc == dlpErrSync) r.error = Failed(rc, folder.path);
                else Failed(rc, folder.path), cut(std::max(rc, 0));
            } else if (at != vfsIteratorStop && (at == before || found.size() == had || found.size() > maxEntries)) {
                cut(0);
            }
        }
        if (!Dead()) vfs->Close(file);
        const std::string base = path == "/" ? path : path + "/";
        for (const auto& f : found) {
            if (f.name == "." || f.name == ".." || (f.attributes & vfsAttrLabel)) continue;
            Entry e;
            e.name = Utf8(f.name);
            e.folder = f.attributes & vfsAttrFolder;
            e.attributes = Shared(f.attributes);
            if (options.listDetails && r.ok()) {
                Found details;
                const Error bad = Look(base + f.name, folder.path, details);
                if (bad.ok()) e.size = details.entry.size, e.modified = details.entry.modified;
                else if (Dead() || bad.code == ErrorCode::cancelled) r.error = bad;
                else if (!SameCard()) r.error = Dead() ? LostError(folder.path) : Swapped(folder.path);
                if (r.ok() && Cancelled()) r.error = Stop(folder.path);
            }
            r.value.push_back(std::move(e));
        }
        return r;
    }

    Result<Entry> DoStat(const Path& path) override {
        Result<Entry> r;
        std::string native;
        if (!(r.error = Check(path, native)).ok()) return r;
        if (path.path == "/") return r.value.folder = true, r;
        Found found;
        if ((r.error = Look(native, path.path, found)).ok()) r.value = std::move(found.entry);
        return r;
    }

    Result<uint64_t> DoRead(const Path& file, const Sink& sink) override {
        Result<uint64_t> r;
        std::string path;
        if (!(r.error = Check(file, path)).ok()) return r;
        if (file.path == "/") return r.error = {ErrorCode::refused, "/", 0, true, TextFor(vfsErrIsADirectory)}, r;
        uint32_t handle = 0, attributes = 0, size = 0;
        int rc = vfs->Open(card.volume, vfsModeRead, path, handle);
        if (rc) return r.error = Failed(rc, file.path), r;
        if (!(rc = vfs->Attributes(handle, attributes)) && (attributes & vfsAttrFolder)) rc = vfsErrIsADirectory;
        if (!rc) rc = vfs->FileSize(handle, size);
        if (rc) r.error = Failed(rc, file.path);
        while (r.ok() && r.value < size) {
            if (Cancelled()) {
                r.error = Stop(file.path);
                break;
            }
            Bytes data;
            rc = vfs->Read(handle, std::min<uint32_t>(filePart, size - uint32_t(r.value)), data);
            if (rc < 0) Broken();  // some of it may still be on its way
            if (rc) r.error = Failed(rc, file.path);
            else if (data.empty()) r.error = {ErrorCode::badData, file.path, 0, true, "The file ended before its size."};
            for (size_t at = 0; at < data.size() && r.ok();) {
                if (Cancelled()) {
                    r.error = Stop(file.path);
                    break;
                }
                const size_t part = std::min(sinkPart, data.size() - at);
                if (sink(data.data() + at, part)) r.value += part;
                else r.error = {ErrorCode::cancelled, file.path, 0, true, "Stopped."};
                at += part;
            }
        }
        if (!Dead()) vfs->Close(handle);
        return r;
    }

    Result<uint64_t> DoWrite(const Path& file, WriteMode mode, const Source& source) override {
        Result<uint64_t> r;
        std::string path;
        if (!(r.error = CheckWrite(file, path)).ok()) return r;
        if (file.path == "/") return r.error = {ErrorCode::refused, "/", 0, true, TextFor(vfsErrIsADirectory)}, r;
        if (mode == WriteMode::replace) {
            Found old;
            const Error e = Look(path, file.path, old);
            if (e.ok()) return Replace(path, file.path, old, source);
            if (e.code != ErrorCode::notFound) return r.error = e, r;
        }
        return Create(path, file.path, source);
    }

    Error DoMakeFolder(const Path& folder) override {
        std::string path;
        Error e = CheckWrite(folder, path);
        if (!e.ok()) return e;
        Found found;
        if (folder.path == "/" || (e = Look(path, folder.path, found)).ok())
            return {ErrorCode::alreadyExists, folder.path, 0, true, TextFor(vfsErrFileAlreadyExists)};
        if (e.code != ErrorCode::notFound) return e;
        bool made = false;
        for (size_t end = 0; end != std::string::npos;) {
            end = path.find('/', end + 1);
            const int rc = Cancelled() ? int(dlpErrSync) : vfs->MakeFolder(card.volume, path.substr(0, end));
            if (!rc) made = true;
            if (!rc || (rc == vfsErrFileAlreadyExists && end != std::string::npos)) continue;
            e = Cancelled() && !Dead() && rc == dlpErrSync ? Stop(folder.path) : Failed(rc, folder.path, true);
            if (made && e.code != ErrorCode::uncertain) {
                e.code = ErrorCode::incomplete;
                e.message += " Some of the folders above it were made.";
            }
            return e;
        }
        return {};
    }

    Error DoRename(const Path& from, const Path& to) override {
        std::string source, target;
        Error e = CheckWrite(from, source);
        if (e.ok()) e = NativePath(to, target);
        if (!e.ok()) return e;
        const size_t name = target.rfind('/') + 1;
        if (source.substr(0, source.rfind('/') + 1) != target.substr(0, name))
            return {ErrorCode::unsupported, from.path, 0, true, "A Palm can't move a file to another folder."};
        if (source == target) return {ErrorCode::alreadyExists, to.path, 0, true, TextFor(vfsErrFileAlreadyExists)};
        const int rc = vfs->Rename(card.volume, source, target.substr(name));
        if (!rc) return {};
        e = Failed(rc, from.path, true, false);
        if (e.code == ErrorCode::alreadyExists) e.path = to.path;
        if (e.code == ErrorCode::uncertain) e.message += " It's whole as " + from.path + " or " + to.path + ".";
        return e;
    }

    Error DoRemove(const Path& path) override {
        std::string native;
        const Error e = CheckWrite(path, native);
        if (!e.ok()) return e;
        const int rc = vfs->Delete(card.volume, native);
        return rc ? Failed(rc, path.path, true) : Error{};
    }

    Error DoSetAttributes(const Path& path, uint32_t set, uint32_t clear) override {
        return Change(path, [&](uint32_t file) {
            uint32_t now = 0;
            const int rc = vfs->Attributes(file, now);
            if (rc) return rc;
            constexpr uint32_t all = vfsAttrReadOnly | vfsAttrHidden | vfsAttrSystem | vfsAttrArchive;
            return vfs->SetAttributes(file, ((now & all) | Theirs(set)) & ~Theirs(clear));
        });
    }

    Error DoSetModified(const Path& path, int64_t modified) override {
        const int64_t seconds = (modified >= 0 ? modified : modified - 999999) / 1000000 + int64_t(palmEpochOffset);
        if (seconds <= 0 || seconds > int64_t(UINT32_MAX))
            return {ErrorCode::refused, path.path, 0, true, "The handheld can't hold that time."};
        return Change(path, [&](uint32_t file) { return vfs->SetDate(file, vfsDateModified, uint32_t(seconds)); });
    }

    // ---- Databases

    Result<std::vector<Database>> DoDatabases() override {
        Result<std::vector<Database>> r;
        std::vector<DbInfo> found;
        r.error = ListDbs(false, found);
        if (r.ok()) r.error = ListDbs(true, found);
        for (const auto& db : found) r.value.push_back(ToDatabase(db));
        return r;
    }

    Result<Database> DoFindDatabase(const std::string& name, bool rom) override {
        Result<Database> r;
        std::string native;
        if (!(r.error = NativeName(name, native)).ok()) return r;
        if (renames) {
            DlpFindInfo found;
            const int rc = dlp->FindByName(0x40, 0, native, found);
            if (!rc && InRom(found.db) == rom) {
                r.value = ToDatabase(found.db);
                r.value.size = found.totalBytes;
                r.value.entries = found.records;
                return r;
            }
            if (rc && rc != dlpErrNotFound) return r.error = Failed(rc, name), r;
        }
        DbInfo db;
        if ((r.error = FindInList(native, rom, db)).ok()) r.value = ToDatabase(db);
        return r;
    }

    Result<uint64_t> DoExportDatabase(const std::string& name, bool rom, const Sink& sink) override {
        Result<uint64_t> r;
        std::string native;
        DbInfo found;
        if (!(r.error = NativeName(name, native)).ok() || !(r.error = FindInList(native, rom, found)).ok()) return r;
        PalmDb db;
        size_t missing = 0;
        if (!(r.error = ReadDb(found, db, [&](const std::string&, uint64_t) { return Cancelled() ? Stop(name) : Error{}; }, &missing)).ok())
            return r;
        Bytes file;
        std::string why;
        if (!db.Write(file, &why)) return r.error = {ErrorCode::badData, name, 0, true, why}, r;
        while (r.ok() && r.value < file.size()) {
            const size_t part = std::min(sinkPart, file.size() - size_t(r.value));
            if (Cancelled()) r.error = Stop(name);
            else if (!sink(file.data() + r.value, part)) r.error = {ErrorCode::cancelled, name, 0, true, "Stopped."};
            else r.value += part;
        }
        if (r.ok() && missing)
            r.error = {ErrorCode::incomplete, name, dlpErrNotFound, true, std::to_string(missing) + " of its records couldn't be read."};
        return r;
    }

    Result<JobReport> DoInstallDatabase(const DatabaseInstall& install, const JobControl& control) override {
        Result<JobReport> r;
        PalmDb db;
        std::string why;
        if (!PalmDb::Read(install.data, db, why)) return r.error = {ErrorCode::badData, {}, 0, true, why}, r;
        if (const std::string name = Utf8(db.name); OnlyEmptyResources(db))
            return r.error = {ErrorCode::unsupported, name, 0, true, name + " has only empty resources, which the handheld doesn't take."}, r;
        Job job(*this, control);
        std::vector<DbInfo> list;
        if ((r.error = ListDbs(false, list)).ok()) r.error = Install(db, list, install.mode, install.keepDates, job, r.value);
        if (r.ok() && (db.attributes & dbResetAfterInstall)) Restart(r.value);
        if (!r.ok()) r.error.path = Utf8(db.name);
        return r;
    }

    Error DoRemoveDatabase(const std::string& name) override {
        std::string native;
        DbInfo db;
        Error e = NativeName(name, native);
        if (e.ok()) e = FindInList(native, false, db);
        if (e.code == ErrorCode::notFound) {
            const Error rom = FindInList(native, true, db);
            if (rom.ok()) return {ErrorCode::refused, name, 0, true, "It's built into the handheld."};
            if (rom.code != ErrorCode::notFound) return rom;
        }
        if (!e.ok()) return e;
        if (db.attributes & dbOpen) return {ErrorCode::busy, name, 0, true, TextFor(dlpErrBusy)};
        const int rc = dlp->DeleteDB(0, native);
        return rc ? Failed(rc, name, true) : Error{};
    }

    Result<JobReport> DoInstall(const Package& package, const JobControl& control) override {
        Result<JobReport> r;
        const size_t dot = package.name.rfind('.');
        std::string type = dot == std::string::npos ? std::string() : package.name.substr(dot + 1);
        for (char& c : type) c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
        if (type != "prc" && type != "pdb" && type != "pqa")
            r.error = {ErrorCode::refused, package.name, 0, true, "The handheld only takes PRC and PDB files."};
        else if (!package.volume.empty() && package.volume != memoryId)
            r.error = {ErrorCode::unsupported, package.name, 0, true, "It can only be installed in the handheld's memory."};
        else if (!capabilities.installPackages)
            r.error = {ErrorCode::unsupported, package.name, 0, true, NoReplace()};
        if (!r.ok()) return r;
        r = DoInstallDatabase({package.data, WriteMode::replace, false}, control);
        return r;
    }

    Result<JobReport> DoBackup(const BackupRequest& request, const JobControl& control) override;
    Result<JobReport> DoRestore(const RestoreRequest& request, const JobControl& control) override;
    Result<JobReport> DoPreviewSync(const SyncRequest& request, const JobControl& control) override { return RunSync(request, control, true); }
    Result<JobReport> DoSync(const SyncRequest& request, const JobControl& control) override { return RunSync(request, control, false); }

   private:
    // ---- The link

    // The line below PADP and NetSync. It ends the wait after idleMs without a new byte, or cancelMs after a cancel.
    class Line final : public SyncStream {
       public:
        explicit Line(Palm& s) : s(s) {}
        long Read(uint8_t* out, size_t max, int timeoutMs) override {
            if (!early.empty()) {
                const size_t n = std::min(max, early.size());
                std::copy_n(early.begin(), n, out);
                early.erase(early.begin(), early.begin() + long(n));
                return long(n);
            }
            if (s.lost) return -1;
            const uint64_t now = s.link.NowNs(), end = s.CallEnd(now);
            if (now >= end) return s.TimeUp(), -1;
            const long n = s.link.Read(out, max, int(std::min<uint64_t>(uint64_t(std::max(timeoutMs, 0)), (end - now) / 1000000 + 1)));
            if (n < 0) return s.MarkLost(ErrorCode::disconnected), -1;
            if (n > 0) s.progress = s.link.NowNs();
            return n;
        }
        bool Write(const uint8_t* data, size_t size) override {
            for (uint64_t last = s.link.NowNs(); size;) {
                if (s.lost) return false;
                const uint64_t now = s.link.NowNs(), end = std::min(s.CallEnd(now), last + Ms(s.options.idleMs));
                if (now >= end) return s.TimeUp(), false;
                const long n = s.link.Write(data, size, int(std::min<uint64_t>((end - now) / 1000000 + 1, 1000)));
                if (n < 0) return s.MarkLost(ErrorCode::disconnected), false;
                if (n > 0) data += n, size -= size_t(n), last = s.progress = s.link.NowNs();
            }
            return true;
        }
        bool WriteWithHeader(const uint8_t* data, size_t size, size_t header) override {
            return Write(data, header) && Write(data + header, size - header);
        }
        void Abort() override { s.link.Close(); }
        // Waits with nothing asked. What does come is kept for the next read.
        void Listen(int ms) {
            uint8_t in[256];
            const long n = s.link.Read(in, sizeof in, ms);
            if (n < 0) s.MarkLost(ErrorCode::disconnected);
            if (n > 0 && early.size() < 4096) early.insert(early.end(), in, in + n);
        }
        std::atomic<bool> stop{false};  // ends AcceptHandheld

       private:
        Palm& s;
        Bytes early;
    };

    // The one way out for requests, where a read-only session's changes stop.
    class Gate final : public PacketLink {
       public:
        explicit Gate(Palm& s) : s(s) {}
        std::string Name() const override { return s.packets->Name(); }
        bool Send(const Bytes& message) override {
            if (s.lost || (s.broken && !s.ending)) return error = "The link is gone.", false;
            if (s.ReadOnly() && !OnlyReads(message)) {
                s.held = true;
                return error = "This session is read-only.", false;
            }
            s.drain.reset();
            s.asked = s.progress = s.link.NowNs();
            if (s.client) request = !message.empty() && Opens(message[0]) ? message : Bytes{};
            return Passed(s.packets->Send(message));
        }
        bool Receive(Bytes& message, int timeoutMs) override {
            if (!Passed(s.packets->Receive(message, timeoutMs))) return false;
            if (!request.empty()) Note(message);
            return true;
        }
        // The requests that close what's open on a borrowed client.
        std::vector<Bytes> closers;

       private:
        static bool Opens(uint8_t function) {
            return function == dlpOpenDB || function == dlpCreateDB || function == dlpCloseDB || function == dlpVfsFileOpen || function == dlpVfsFileClose;
        }
        void Note(const Bytes& answer) {
            uint16_t code = 0;
            std::vector<DlpArg> args;
            const Bytes asked = std::move(request);
            request.clear();
            if (!DlpParseResponse(answer, asked[0], code, args)) return;
            if (asked[0] == dlpCloseDB || asked[0] == dlpVfsFileClose) {
                closers.erase(std::remove(closers.begin(), closers.end(), asked), closers.end());
                return;
            }
            const bool file = asked[0] == dlpVfsFileOpen;
            const size_t size = file ? 4 : 1;
            if (code || args.empty() || args[0].data.size() < size) return;
            closers.push_back(DlpRequest(file ? uint8_t(dlpVfsFileClose) : uint8_t(dlpCloseDB), {{0x20, Bytes(args[0].data.begin(), args[0].data.begin() + long(size))}}));
        }
        bool Passed(bool ok) {
            if (!ok) {
                error = s.packets->error;
                const auto says = [&](const char* text) { return error.find(text) != std::string::npos; };
                // A borrowed client's own line says nothing here but this.
                s.MarkLost(says("ended the sync") || says("went away") ? ErrorCode::disconnected
                           : says("too big") || says("framing broke") ? ErrorCode::badData
                           : s.client && s.Cancelled() && !s.shielded ? ErrorCode::cancelled : ErrorCode::timedOut);
            }
            return ok;
        }
        Palm& s;
        Bytes request;  // the one in hand, if it opens or closes something
    };

    // Closes what an answer that made no sense left open. Messages from before are read past, so the client is in step.
    void CloseAll() {
        for (const Bytes& close : gate.closers) {
            Bytes answer;
            uint16_t code = 0;
            std::vector<DlpArg> args;
            if (!packets->Send(close)) return;
            for (int i = 0; i < 16; ++i) {
                if (!packets->Receive(answer, client->TimeoutMs())) return;
                if (DlpParseResponse(answer, close[0], code, args)) break;
                // The handheld still waited for a file's bytes and took the request for them.
                if (DlpParseResponse(answer, dlpVfsFileWrite, code, args) && !packets->Send(close)) return;
            }
        }
    }

    uint64_t CallEnd(uint64_t now) {
        if (openEnd) return openEnd;
        if (ending && !drain) drain = now;  // nobody waits long for a goodbye
        if (Cancelled() && !shielded && !drain) drain = now;
        return std::min(progress + Ms(options.idleMs), drain ? *drain + Ms(options.cancelMs) : UINT64_MAX);
    }
    void TimeUp() {
        line.stop = true;
        MarkLost(drain ? ErrorCode::cancelled : ErrorCode::timedOut);
    }
    void MarkLost(ErrorCode why) {
        if (lost) return;
        lost = true;
        if (!broken) lostWhy = why;
        SetUnusable();
    }
    // An answer made no sense, so what the handheld did isn't known. Only the end of the session is still sent.
    void Broken() {
        if (Dead()) return;
        broken = true;
        lostWhy = ErrorCode::badData;
        SetUnusable();
    }
    bool Dead() const { return lost || broken; }

    bool SetSpeed(uint32_t speed) {
        SerialSetup setup;
        setup.speed = speed;
        return port->Configure(setup);
    }

    // ---- Errors

    static Error Stop(const std::string& path) { return {ErrorCode::cancelled, path, 0, true, "Cancelled."}; }
    Error LostError(const std::string& path) const {
        const char* why = lostWhy == ErrorCode::timedOut    ? "The handheld stopped answering."
                          : lostWhy == ErrorCode::cancelled ? "Cancelled. The handheld didn't answer in time, so the session was ended."
                          : lostWhy == ErrorCode::badData   ? "The handheld's answer made no sense, so the session was ended."
                                                            : "The link to the handheld is gone.";
        return {lostWhy, path, 0, true, why};
    }
    // Why a call failed. again is for a change that comes to the same when it's repeated.
    Error Failed(int rc, const std::string& path, bool changing = false, bool again = true) {
        if (held) return held = false, Error{ErrorCode::refused, path, 0, true, "This session is read-only."};
        if (rc > 0 && rc != dlpErrSize) return {CodeFor(rc), path, rc, true, TextFor(rc)};
        if (changing) {
            Broken();
            return {ErrorCode::uncertain, path, 0, again, "The handheld's answer was lost, so this may or may not have been done."};
        }
        if (rc == -1) Broken();
        return Dead() ? LostError(path) : Error{ErrorCode::badData, path, std::max(rc, 0), true, TextFor(dlpErrSize)};
    }

    // ---- Opening

    Error Start(int wait) {
        dlp = std::make_unique<DlpClient>(gate, wait);
        vfs = std::make_unique<DlpVfs>(*dlp, gate, wait);
        const Error e = Identify();
        if (!e.ok()) return e;
        const bool writes = !ReadOnly();
        capabilities.files = palm.cards;
        capabilities.databases = {true, true, writes, writes, writes && (renames || !options.recoveryFolder.empty())};
        capabilities.backup = true;
        capabilities.restore = capabilities.databases.replace;
        capabilities.installPackages = capabilities.databases.replace;
        if (capabilities.installPackages) capabilities.packageTypes = {"prc", "pdb", "pqa"};
        for (const auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos})
            capabilities.pim.push_back({kind, writes, writes, true});
        return {};
    }

    Error Identify() {
        SysInfo sys;
        UserInfo user;
        int rc = dlp->ReadSysInfo(sys);
        if (rc) return Failed(rc, {});
        if (sys.dlpMajor != 1)
            return {ErrorCode::unsupported, {}, 0, true, "The handheld speaks DLP " + std::to_string(sys.dlpMajor) + ", which isn't known."};
        if ((rc = dlp->ReadUserInfo(user))) return Failed(rc, {});
        palm.romVersion = sys.romVersion;
        palm.dlpMajor = sys.dlpMajor, palm.dlpMinor = sys.dlpMinor;
        palm.maxRecordSize = sys.maxRecordSize ? sys.maxRecordSize : largestMessage;
        owner = user;
        palm.userId = user.userId;
        palm.userName = Utf8(user.name);
        palm.lastSync = user.lastSync ? Micros(user.lastSync) : 0;
        palm.lastSuccessfulSync = user.successfulSync ? Micros(user.successfulSync) : 0;
        renames = sys.dlpMinor >= 2;
        const unsigned major = sys.romVersion >> 24, minor = sys.romVersion >> 20 & 15, fix = sys.romVersion >> 16 & 15;
        info.osVersion = std::to_string(major) + "." + std::to_string(minor) + (fix ? "." + std::to_string(fix) : "");
        info.name = palm.userName;
        DlpCardInfo memory;
        if (!(rc = vfs->Memory(0, memory))) {
            palm.memoryCard = Utf8(memory.name);
            palm.romSize = memory.romSize, palm.ramSize = memory.ramSize, palm.freeRam = memory.freeRam;
            info.maker = Utf8(memory.manufacturer);
        } else if (rc < 0 && Dead()) {
            return LostError({});
        }
        if (renames && major >= 4) {
            std::vector<uint16_t> volumes;
            rc = vfs->Volumes(volumes);
            if (rc < 0) return Failed(rc, {});
            // With no card in, some answer with an error of the card manager's own.
            palm.cards = !rc || rc >= 0x2900;
        }
        if ((rc = dlp->OpenConduit()) && (rc < 0 || rc == dlpErrSync)) return Failed(rc, {});
        return {};
    }

    // ---- Cards

    struct Card {
        uint16_t volume{0}, slot{0};
        std::string id{}, media{};
        bool readOnly{false};
    };
    struct Found {
        Entry entry;
        uint32_t attributes{0};
    };

    static uint32_t Shared(uint32_t a) {
        return (a & vfsAttrReadOnly ? Attribute::readOnly : 0u) | (a & vfsAttrHidden ? Attribute::hidden : 0u) |
               (a & vfsAttrSystem ? Attribute::system : 0u) | (a & vfsAttrArchive ? Attribute::archive : 0u);
    }
    static uint32_t Theirs(uint32_t a) {
        return (a & Attribute::readOnly ? vfsAttrReadOnly : 0u) | (a & Attribute::hidden ? vfsAttrHidden : 0u) |
               (a & Attribute::system ? vfsAttrSystem : 0u) | (a & Attribute::archive ? vfsAttrArchive : 0u);
    }
    // More than one volume in a slot is counted.
    static std::string SlotId(uint16_t slot, unsigned nth) {
        return "slot" + std::to_string(slot) + (nth ? "." + std::to_string(nth + 1) : "");
    }

    // The volumes there now. Hidden ones are the handheld's own.
    Error Cards(std::vector<Card>& out) {
        std::vector<uint16_t> volumes;
        int rc = vfs->Volumes(volumes);
        if (rc >= 0x2900) return {};  // no card in
        if (rc) return Failed(rc, {});
        for (const uint16_t volume : volumes) {
            VfsVolumeInfo about;
            if ((rc = vfs->Info(volume, about))) {
                if (rc < 0 || rc == dlpErrSync) return Failed(rc, {});
                continue;  // it went just now
            }
            if (about.attributes & 4) continue;
            Card c;
            c.volume = volume, c.slot = about.slot;
            c.readOnly = about.attributes & 2;
            const auto nth = std::count_if(out.begin(), out.end(), [&](const Card& o) {
                return o.id == SlotId(about.slot, 0) || o.id.rfind(SlotId(about.slot, 0) + ".", 0) == 0;
            });
            c.id = SlotId(about.slot, unsigned(nth));
            if ((rc = Media(c.slot, c.media)) < 0) return Failed(rc, {});
            out.push_back(std::move(c));
        }
        return {};
    }

    static Error Swapped(const std::string& path) { return {ErrorCode::changed, path, 0, false, "Another card is in the handheld, or none."}; }

    // The card's own id, which not every card has.
    int Media(uint16_t slot, std::string& out) {
        std::vector<std::string> text;
        const int rc = vfs->CardStrings(slot, text);
        out = !rc && text.size() > 3 ? Utf8(text[3]) : std::string();
        return rc;
    }

    // Whether the card this call began with is still in. Without an id, only that one is in the same place.
    bool SameCard() {
        VfsVolumeInfo about;
        std::string media;
        if (Dead()) return false;
        int rc = vfs->Info(card.volume, about);
        if (!rc && about.slot == card.slot) rc = Media(card.slot, media);
        if (rc < 0) Broken();
        return rc >= 0 && !Dead() && about.slot == card.slot && media == card.media;
    }

    static Error NativePath(const Path& path, std::string& out) {
        const Error bad{ErrorCode::refused, path.path, 0, true, TextFor(vfsErrBadName)};
        if (!Native(path.path, out) || out.size() > maxPath) return bad;
        for (const char c : out)
            if (uint8_t(c) < 32 || (c != '/' && std::string(forbiddenInNames).find(c) != std::string::npos)) return bad;
        return {};
    }

    // The handheld's path, once its card is known to be there.
    Error Check(const Path& path, std::string& out) {
        if (!palm.cards) return {ErrorCode::unsupported, path.path, 0, true, "This handheld takes no memory cards."};
        if (path.volume == memoryId)
            return {ErrorCode::unsupported, path.path, 0, true, "The handheld's memory holds databases and no files."};
        Error e = NativePath(path, out);
        std::vector<Card> cards;
        if (e.ok()) e = Cards(cards);
        if (!e.ok()) return e.path = path.path, e;
        const auto found = std::find_if(cards.begin(), cards.end(), [&](const Card& c) { return c.id == path.volume; });
        if (found == cards.end()) return {ErrorCode::notFound, path.path, 0, true, TextFor(cardNotPresent)};
        if (!path.media.empty() && path.media != found->media) return Swapped(path.path);
        card = *found;
        return {};
    }
    Error CheckWrite(const Path& path, std::string& out) {
        const Error e = Check(path, out);
        return e.ok() && card.readOnly ? Error{ErrorCode::refused, path.path, 0, true, "The card is write-protected."} : e;
    }

    // One file or folder.
    Error Look(const std::string& path, const std::string& name, Found& out) {
        uint32_t file = 0, value = 0;
        int rc = vfs->Open(card.volume, vfsModeRead, path, file);
        if (rc) return Failed(rc, name);
        out.entry.name = Utf8(path.substr(path.rfind('/') + 1));
        if (!(rc = vfs->Attributes(file, out.attributes))) {
            out.entry.folder = out.attributes & vfsAttrFolder;
            out.entry.attributes = Shared(out.attributes);
            if (!out.entry.folder && !(rc = vfs->FileSize(file, value))) out.entry.size = value;
        }
        // Some card formats keep no times.
        if (!rc && !vfs->Date(file, vfsDateModified, value)) out.entry.modified = Time(value);
        const Error e = rc ? Failed(rc, name) : Dead() ? LostError(name) : Error{};
        if (!Dead()) vfs->Close(file);
        return e;
    }

    Error Change(const Path& path, const std::function<int(uint32_t)>& change) {
        std::string native;
        Error e = CheckWrite(path, native);
        if (!e.ok()) return e;
        if (path.path == "/") return {ErrorCode::refused, "/", 0, true, "A volume's root has none."};
        uint32_t file = 0;
        int rc = vfs->Open(card.volume, vfsModeReadWrite, native, file);
        if (rc) return Failed(rc, path.path);
        rc = change(file);
        if (rc) e = Failed(rc, path.path, true);
        if (!Dead() && (rc = vfs->Close(file)) && e.ok()) e = Failed(rc, path.path, true);
        return e;
    }

    // Removes a file. One that isn't there counts only while the card is known to be.
    enum class Gone { yes, no, unsure };
    Gone Remove(const std::string& path) {
        // The name could belong to another card's file by now.
        if (Dead() || !SameCard()) return Gone::unsure;
        const int rc = vfs->Delete(card.volume, path);
        if (!rc) return SameCard() ? Gone::yes : Gone::unsure;
        if (rc < 0 || rc == dlpErrSize) return Broken(), Gone::unsure;
        if (CodeFor(rc) != ErrorCode::notFound) return Gone::no;
        return !card.media.empty() && SameCard() ? Gone::yes : Gone::unsure;
    }

    // Removes a file this session made and couldn't finish, and says in e when it may still be there.
    Error TakeAway(const std::string& path, const std::string& made, Error e) {
        const Gone gone = Remove(path);
        if (gone == Gone::yes) return e.retrySafe = true, e;
        e.code = gone == Gone::no ? ErrorCode::incomplete : ErrorCode::uncertain;
        e.retrySafe = false;
        e.message += " Part of the file may still be on the card as " + made + ".";
        return e;
    }

    // Writes all of source to a file just made. It's there in the end only if this answers none.
    Error Fill(const std::string& path, const std::string& made, const std::string& name, const Source& source, uint64_t& total) {
        uint32_t file = 0;
        int rc = vfs->Open(card.volume, vfsModeReadWrite, path, file);
        if (rc) return TakeAway(path, made, Failed(rc, name));
        // One with something in it is another card's file of the same name.
        uint32_t kept = 0;
        Error e;
        if ((rc = vfs->FileSize(file, kept))) e = Failed(rc, name);
        else if (kept) e = Swapped(name);
        Bytes data(filePart);
        while (e.ok()) {
            if (Cancelled()) {
                e = Stop(name);
                break;
            }
            const long n = source(data.data(), data.size());
            if (n < 0) e = {ErrorCode::cancelled, name, 0, true, "Stopped."};
            if (n <= 0) break;
            const size_t size = std::min(size_t(n), data.size());
            if (total + size > UINT32_MAX) e = {ErrorCode::refused, name, 0, true, "The file is too large for a card."};
            else if ((rc = vfs->Write(file, data.data(), size))) e = Failed(rc, name, true, false);
            else total += size;
        }
        if (e.ok() && (rc = vfs->FileSize(file, kept))) e = Failed(rc, name);
        if (e.ok() && kept != total) e = {ErrorCode::noSpace, name, 0, true, "The card didn't keep all of the file."};
        if (!Dead() && (rc = vfs->Close(file)) && e.ok()) e = Failed(rc, name, true, false);
        if (e.ok() && Cancelled()) e = Stop(name);
        return e.ok() ? e : TakeAway(path, made, e);
    }

    // A file that isn't there yet.
    Result<uint64_t> Create(const std::string& path, const std::string& name, const Source& source) {
        Result<uint64_t> r;
        if (const int rc = vfs->Create(card.volume, path)) {
            r.error = Failed(rc, name, true, false);
            if (r.error.code == ErrorCode::uncertain) r.error.message += " " + name + " may be on the card, empty.";
            return r;
        }
        r.error = Fill(path, name, name, source, r.value);
        return r;
    }

    // Writes beside the old file, then swaps: at every point one whole copy is there, and an error says where.
    Result<uint64_t> Replace(const std::string& path, const std::string& name, const Found& old, const Source& source) {
        Result<uint64_t> r;
        if (old.entry.folder) return r.error = {ErrorCode::refused, name, 0, true, TextFor(vfsErrIsADirectory)}, r;
        if (old.attributes & vfsAttrReadOnly) return r.error = {ErrorCode::refused, name, 0, true, "The file is read-only."}, r;
        std::string end;
        int rc = vfsErrFileAlreadyExists;
        for (int i = 0; i < 10 && rc == vfsErrFileAlreadyExists; ++i) {
            end = ".frond" + (i ? std::to_string(i) : "");
            // The longest name the swap needs has to fit too.
            if (path.size() + 11 > maxPath) return r.error = {ErrorCode::refused, name, 0, true, "The path is too long to replace the file safely."}, r;
            rc = vfs->Create(card.volume, path + end);
        }
        if (rc) {
            r.error = Failed(rc, name, true, false);
            if (r.error.code == ErrorCode::uncertain) r.error.message += " The old file is as it was. " + name + end + " may be there, empty.";
            if (r.error.code == ErrorCode::alreadyExists) r.error.message = "Files from earlier are in the way, such as " + name + end + ".";
            return r;
        }
        r.error = Fill(path + end, name + end, name, source, r.value);
        if (r.ok()) {
            shielded = true;
            r.error = SwapIn(path, name, end);
            shielded = false;
        } else if (r.error.code == ErrorCode::uncertain || r.error.code == ErrorCode::incomplete) {
            r.error.message += " " + name + " is as it was before.";
        }
        return r;
    }

    // The old file is moved aside and only removed once the new one has its name.
    Error SwapIn(const std::string& path, const std::string& name, const std::string& end) {
        const std::string made = name + end, leaf = path.substr(path.rfind('/') + 1);
        if (!SameCard())
            return {ErrorCode::uncertain, name, 0, false,
                    "The card or the link went before the new file took the old one's place. The new one is whole as " + made + ", and the old one as it was."};
        std::string aside;
        int rc = vfsErrFileAlreadyExists;
        for (int i = 0; i < 10 && rc == vfsErrFileAlreadyExists; ++i) {
            aside = ".frond-old" + (i ? std::to_string(i) : "");
            rc = vfs->Rename(card.volume, path, leaf + aside);
        }
        const std::string kept = name + aside;
        const auto unsure = [&](const std::string& what) {
            return Error{ErrorCode::uncertain, name, 0, false, "The handheld's answer was lost while the new file took the old one's place. " + what};
        };
        const auto sure = [&](int code) { return code > 0 && code != dlpErrSize; };
        if (rc) {
            const Error e = Failed(rc, name, true, false);
            if (!sure(rc)) return unsure("The new one is whole as " + made + ". The old one is whole, under its own name or as " + kept + ".");
            return TakeAway(path + end, made, e);
        }
        if ((rc = vfs->Rename(card.volume, path + end, leaf))) {
            Error e = Failed(rc, name, true, false);
            if (!sure(rc)) return unsure("The new one is whole, under its own name or as " + made + ". The old one is whole as " + kept + ".");
            // The caller's name may differ from the old one's in case alone, so the old one goes back by it.
            if ((rc = SameCard() ? vfs->Rename(card.volume, path + aside, leaf) : int(cardNotPresent))) {
                const bool known = sure(rc);
                Failed(rc, name, true, false);
                e.code = known ? ErrorCode::incomplete : ErrorCode::uncertain;
                e.retrySafe = false;
                e.message = "The new file is whole as " + made + ". The old one is whole as " + kept + (known ? "." : " or under its own name.");
                return e;
            }
            return TakeAway(path + end, made, e);
        }
        const Gone gone = Remove(path + aside);
        if (gone == Gone::yes) return {};
        return {gone == Gone::no ? ErrorCode::incomplete : ErrorCode::uncertain, name, 0, false,
                "The new file is in place. The old one may still be there as " + kept + "."};
    }

    // ---- Databases

    static bool InRom(const DbInfo& db) { return !(db.misc & 0x40); }
    static Database ToDatabase(const DbInfo& db) {
        Database d;
        d.name = Utf8(db.name);
        d.rom = InRom(db);
        d.type = db.type, d.creator = db.creator, d.version = db.version;
        d.attributes = db.attributes;
        d.resources = db.attributes & dbResource;
        d.open = db.attributes & dbOpen;
        d.created = Time(db.created), d.modified = Time(db.modified), d.backedUp = Time(db.backedUp);
        return d;
    }
    static Error NativeName(const std::string& name, std::string& out) {
        if (!Native(name, out) || out.empty() || out.size() > maxDbName) return {ErrorCode::refused, name, 0, true, TextFor(vfsErrBadName)};
        return {};
    }
    static std::string NoReplace() { return "This handheld can't rename databases, so replacing one needs a folder for the old copy."; }

    // Every database of one kind, or an error with what did come.
    Error ListDbs(bool rom, std::vector<DbInfo>& out) {
        const auto cut = [](int native) {
            return Error{ErrorCode::incomplete, {}, native, true, "The handheld's list didn't come through whole."};
        };
        for (uint32_t start = 0; start <= 0xffff;) {
            if (Cancelled() && !shielded) return Stop({});
            std::vector<DbInfo> page;
            // DLP 1.2 sends more than one at a time.
            const int rc = dlp->ReadDBList(uint8_t((rom ? 0x40 : 0x80) | (renames ? 0x20 : 0)), 0, uint16_t(start), page);
            if (rc == dlpErrNotFound) return {};
            if (rc && rc != dlpErrSize) return Failed(rc, {});
            for (auto& db : page) {
                if (db.index < start || db.name.empty() || db.name.size() > maxDbName) return cut(0);
                start = uint32_t(db.index) + 1;
                // An old handheld doesn't say where it is.
                if (rom) db.misc = uint8_t(db.misc & ~0x40);
                else db.misc |= 0x40;
                out.push_back(std::move(db));
            }
            if (rc || page.empty()) return cut(rc);
        }
        return {};
    }
    Error FindInList(const std::string& native, bool rom, DbInfo& out) {
        std::vector<DbInfo> list;
        const Error e = ListDbs(rom, list);
        if (!e.ok()) return e;
        const auto found = std::find_if(list.begin(), list.end(), [&](const DbInfo& db) { return db.name == native; });
        if (found == list.end()) return {ErrorCode::notFound, Utf8(native), 0, true, TextFor(dlpErrNotFound)};
        out = *found;
        return {};
    }

    // An info block, in parts. The answer gives its whole size each time.
    int ReadBlock(uint8_t function, uint8_t handle, Bytes& out) {
        out.clear();
        for (;;) {
            const uint16_t at = uint16_t(out.size());
            std::vector<DlpArg> answer;
            const int rc = dlp->Call(function, {{0x20, {handle, 0, uint8_t(at >> 8), uint8_t(at), blockPart >> 8, 0}}}, answer);
            if (rc == dlpErrNotFound && !at) return 0;  // it has none
            if (rc) return rc;
            if (answer.empty() || answer[0].data.size() < 2) return dlpErrSize;
            const Bytes& a = answer[0].data;
            const size_t size = size_t(a[0]) << 8 | a[1], count = a.size() - 2;
            if (count > blockPart || out.size() + count > size || (!count && out.size() < size)) return dlpErrSize;
            out.insert(out.end(), a.begin() + 2, a.end());
            if (out.size() == size) return 0;
        }
    }

    using Step = std::function<Error(const std::string& item, uint64_t done)>;

    // Whether an old handheld has another of that name, built in when this one is in memory or the other way round.
    Error OneOfName(const DbInfo& about) {
        std::vector<DbInfo> list;
        const bool rom = !InRom(about);
        const bool listed = rom && romList;
        if (!listed) {
            const Error e = ListDbs(rom, list);
            if (!e.ok()) return e;
            if (rom) romList = list;
        }
        if (!Taken(listed ? *romList : list, about.name)) return {};
        return {ErrorCode::unsupported, Utf8(about.name), 0, true, "The handheld has two of that name, and which one it gives can't be told."};
    }

    // A whole database. missing counts records the handheld has in its count and can't find; without it they're an error.
    // flags gets each record's flags as they came, as the archived one has no place in a file.
    Error ReadDb(const DbInfo& about, PalmDb& db, const Step& step, size_t* missing, Bytes* flags = nullptr) {
        const std::string name = Utf8(about.name);
        if (renames) {
            // The same name can be built in and in memory, and opening it takes the one in memory.
            DlpFindInfo there;
            const int rc = dlp->FindByName(0, 0, about.name, there);
            if (rc) return Failed(rc, name);
            if (InRom(there.db) != InRom(about))
                return {ErrorCode::unsupported, name, 0, true, "The handheld has two of that name and only gives the other one."};
        } else {
            const Error e = OneOfName(about);
            if (!e.ok()) return e;
        }
        db = {};
        db.name = about.name;
        db.attributes = uint16_t(about.attributes & ~dbOpen), db.version = about.version;
        db.created = about.created, db.modified = about.modified, db.backedUp = about.backedUp, db.modNumber = about.modNumber;
        db.type = about.type, db.creator = about.creator;
        uint8_t handle = 0;
        int rc = dlp->OpenDB(0, dbModeRead | dbModeSecret, about.name, handle);
        if (rc) return Failed(rc, name);
        OpenDbInfo open;
        if (!(rc = dlp->ReadOpenDBInfo(handle, open)) && !(rc = ReadBlock(dlpReadAppBlock, handle, db.appInfo)))
            rc = ReadBlock(dlpReadSortBlock, handle, db.sortInfo);
        Error e;
        uint64_t total = db.appInfo.size() + db.sortInfo.size();
        for (uint32_t i = 0; !rc && e.ok() && i < open.records; ++i) {
            if (!(e = step(name, total)).ok()) break;
            PalmRecord r;
            DlpRecord got;
            if (db.Resource()) rc = dlp->ReadResourceByIndex(handle, uint16_t(i), r);
            else if (!(rc = dlp->ReadPimRecordByIndex(handle, uint16_t(i), got)))
                r = {got.uid, uint8_t((got.flags & 0xf0) | got.category), 0, 0, std::move(got.data)};
            if (rc == dlpErrNotFound && missing) {
                ++*missing;
                rc = 0;
                continue;
            }
            total += r.data.size();
            if (total > maxDatabaseBytes) rc = dlpErrLimit;
            if (rc) break;
            db.records.push_back(std::move(r));
            if (flags) flags->push_back(got.flags);
        }
        if (rc) e = Failed(rc, name);
        if (!Dead()) dlp->CloseDB(handle);
        if (e.ok() && Dead()) e = LostError(name);
        return e;
    }

    // The caller's side of a job: progress, the question before the first write and its time limit.
    struct Job {
        Job(Palm& s, const JobControl& control)
            : s(s), control(control), end(control.deadlineMs ? s.link.NowNs() + control.deadlineMs * 1000000 : 0) {}
        Error Go(Progress::Stage stage, const std::string& item, uint64_t done, std::optional<uint64_t> total = {}) const {
            if (s.shielded) return {};
            if (control.progress) control.progress({stage, item, reached = done, total});
            if (s.Cancelled()) return Stop(item);
            if (end && s.link.NowNs() >= end) return {ErrorCode::timedOut, item, 0, true, "The job took too long."};
            return {};
        }
        // Asked once for the whole job.
        Error Begin(const std::string& item) {
            if (asked) return {};
            if (control.beforeFirstWrite && !control.beforeFirstWrite(nullptr))
                return {ErrorCode::cancelled, item, 0, true, "Stopped before the first write."};
            asked = true;
            return s.Cancelled() ? Stop(item) : Error{};
        }
        Palm& s;
        const JobControl& control;
        const uint64_t end;
        bool asked{false};
        mutable uint64_t reached{0};
    };

    Result<JobReport> RunSync(const SyncRequest& request, const JobControl& control, bool preview) {
        Job job(*this, control);
        const auto go = [&](Progress::Stage stage, const std::string& item, uint64_t done) {
            return Dead() ? LostError(item) : job.Go(stage, item, done);
        };
        PalmPimSession session{*dlp, owner, palm.maxRecordSize, client != nullptr, SyncKinds(request),
                               [this](int rc, const std::string& database, bool changing) { return Failed(rc, database, changing); },
                               go,
                               [&](bool answered) { return KeepWaiting(job, answered); },
                               [this](std::vector<DbInfo>& list) { return ListDbs(false, list); },
                               [&](const DbInfo& about, PalmDb& db) {
                                   return ReadDb(about, db, [&](const std::string& item, uint64_t done) { return go(Progress::Stage::reading, item, done); }, nullptr);
                               },
                               [this](uint8_t handle) { if (!Dead()) dlp->CloseDB(handle); },
                               [this](bool on) { shielded = on; }};
        return SyncPalmOrganiser(session, request, control, JudgeFor(request, control), preview);
    }
    // While a question is open. A quiet Palm III hangs up after half a minute, also between quick answers.
    Error KeepWaiting(const Job& job, bool answered) {
        if (!Dead() && link.NowNs() - asked >= questionPingNs) {
            uint32_t time = 0;
            if (const int rc = dlp->GetSysDateTime(time)) return Failed(rc, {});
        } else if (!Dead() && !answered) {
            line.Listen(20);
        }
        if (Dead()) return LostError({});
        if (Cancelled()) return Stop({});
        if (job.end && link.NowNs() >= job.end) return {ErrorCode::timedOut, {}, 0, true, "The job took too long."};
        return {};
    }

    // Whether the handheld can take it, before anything is written.
    Error Fits(const PalmDb& db) const {
        const auto problem = FindWriteProblem(db, palm.maxRecordSize, largestMessage);
        if (problem == WriteProblem::none) return {};
        const std::string name = Utf8(db.name);
        return {ErrorCode::unsupported, name, problem == WriteProblem::tooLarge ? dlpErrLimit : dlpErrParam, true, WriteProblemText(problem, name)};
    }

    // Whether it fits in the memory that's free, with freed more to come. A handheld with no room left for a request
    // doesn't refuse it, it stops answering.
    Error HasRoom(const PalmDb& db, uint64_t freed, const char* why) {
        DlpCardInfo memory;
        const int rc = vfs->Memory(0, memory);
        if (rc) return rc < 0 || rc == dlpErrSync ? Failed(rc, Utf8(db.name)) : Error{};
        // Each record takes some more than its bytes, and the largest is there twice while it's written.
        uint64_t largest = std::max(db.appInfo.size(), db.sortInfo.size());
        for (const auto& r : db.records) largest = std::max<uint64_t>(largest, r.data.size());
        if (Room(db) + largest + 1024 <= memory.freeRam + freed) return {};
        return {ErrorCode::noSpace, Utf8(db.name), 0, true, why};
    }
    static uint64_t Room(const PalmDb& db) {
        uint64_t size = db.appInfo.size() + db.sortInfo.size();
        for (const auto& r : db.records) size += r.data.size() + 16;
        return size;
    }

    // What a write that failed left behind under the name it was given.
    enum class Left { nothing, maybe };
    Left Delete(const std::string& native) {
        if (Dead()) return Left::maybe;
        const int rc = dlp->DeleteDB(0, native);
        if (rc < 0 || rc == dlpErrSize) Broken();
        return !rc || rc == dlpErrNotFound ? Left::nothing : Left::maybe;
    }

    // Reads back what was written and compares it. What WritesEntry leaves out isn't there, and the handheld sets the dirty and busy
    // flags and an ID that was 0 by itself.
    Error Compare(const PalmDb& db, const std::string& native, const Job& job, uint64_t total) {
        const std::string name = Utf8(db.name);
        if (options.route != Route::usb && options.route != Route::network && Room(db) > slowCheckMost) return {};
        DbInfo about;
        about.name = native, about.attributes = db.attributes & dbResource, about.misc = 0x40;
        PalmDb there;
        Bytes flags;
        const Error e = ReadDb(about, there, [&](const std::string&, uint64_t) { return job.Go(Progress::Stage::writing, name, total, total); }, nullptr, &flags);
        if (!e.ok()) return e;
        size_t at = 0;
        bool same = there.appInfo == db.appInfo && there.sortInfo == db.sortInfo;
        for (const auto& r : db.records) {
            if (!WritesEntry(db, r)) continue;
            if (!same || at >= there.records.size()) return Differs(name);
            const auto& t = there.records[at];
            same = t.data == r.data;
            if (db.Resource()) same = same && t.type == r.type && t.id == r.id;
            else
                same = same && (!r.uid || t.uid == r.uid) && !((t.attributes ^ r.attributes) & (recSecret | recCategoryMask)) &&
                       !(flags[at] & (recDeleted | recArchived));
            ++at;
        }
        return same && at == there.records.size() ? Error{} : Differs(name);
    }
    static Error Differs(const std::string& name) {
        return {ErrorCode::failed, name, 0, true, "What the handheld kept isn't the same as what was sent."};
    }

    // Makes a new database under a name that's free, and reads it back when it takes another one's place. With an error,
    // left says whether part of it is there.
    Error WriteDb(const PalmDb& db, const std::string& native, Job& job, Left& left, bool compare) {
        const std::string name = Utf8(db.name);
        uint64_t total = db.appInfo.size() + db.sortInfo.size(), done = 0;
        for (const auto& r : db.records) total += r.data.size();
        const uint16_t flags = db.attributes & (dbResource | dbBackup | dbOkToInstallNewer | dbResetAfterInstall | dbCopyPrevention |
                                                dbStream | dbHidden | dbLaunchableData | dbRecyclable | dbBundle);
        left = Left::nothing;
        uint8_t handle = 0;
        int rc = dlp->CreateDB(db.creator, db.type, 0, flags, db.version, native, handle);
        if (rc) {
            const Error e = Failed(rc, name, true, false);
            if (e.code == ErrorCode::uncertain) left = Left::maybe;
            return e;
        }
        if (!db.appInfo.empty()) rc = dlp->WriteAppBlock(handle, db.appInfo);
        if (!rc && !db.sortInfo.empty()) rc = dlp->WriteSortBlock(handle, db.sortInfo);
        done = db.appInfo.size() + db.sortInfo.size();
        Error e;
        size_t written = 0;
        for (size_t i = 0; !rc && i < db.records.size(); ++i) {
            const auto& r = db.records[i];
            if (!(e = job.Go(Progress::Stage::writing, name, done, total)).ok()) break;
            if (!WritesEntry(db, r)) continue;
            uint32_t uid = 0;
            rc = db.Resource() ? dlp->WriteResource(handle, r) : dlp->WriteRecord(handle, 0, r, uid);
            done += r.data.size();
            ++written;
        }
        OpenDbInfo now;
        if (!rc && e.ok() && !(rc = dlp->ReadOpenDBInfo(handle, now)) && now.records != written)
            e = {ErrorCode::failed, name, 0, true, "The handheld didn't keep all of the database."};
        if (rc) e = Failed(rc, name, true, false);
        if (!Dead() && (rc = dlp->CloseDB(handle)) && e.ok()) e = Failed(rc, name, true, false);
        if (e.ok()) e = job.Go(Progress::Stage::writing, name, total, total);
        if (e.ok() && compare) e = Compare(db, native, job, total);
        if (!e.ok()) left = Delete(native);
        return e;
    }

    enum class Renamed { yes, no, unsure };
    // Renames a database, or sets its dates with an empty name. It's opened for reading, as closing one opened for
    // writing gives it a new time.
    Renamed SetInfo(const std::string& native, const DbChange& change, Error& e) {
        uint8_t handle = 0;
        int rc = dlp->OpenDB(0, dbModeRead, native, handle);
        if (rc) return e = Failed(rc, Utf8(native)), Renamed::no;
        rc = vfs->SetDbInfo(handle, change);
        if (rc) e = Failed(rc, Utf8(native), true, false);
        // The change is made by now, whatever comes of the close.
        if (!Dead()) {
            const int closed = dlp->CloseDB(handle);
            if (closed < 0) Broken();
        }
        return !rc ? Renamed::yes : e.code == ErrorCode::uncertain ? Renamed::unsure : Renamed::no;
    }

    static bool Taken(const std::vector<DbInfo>& list, const std::string& native) {
        return std::any_of(list.begin(), list.end(), [&](const DbInfo& db) { return db.name == native; });
    }
    // A free name made from another one, cut to fit.
    static std::string Beside(const std::string& native, const std::string& end, const std::vector<DbInfo>& list) {
        for (int i = 0; i < 100; ++i) {
            const std::string tail = end + (i ? std::to_string(i) : "");
            const std::string name = native.substr(0, maxDbName - tail.size()) + tail;
            if (!Taken(list, name)) return name;
        }
        return {};
    }

    // Puts one database on the handheld. list has what's in its memory and is kept up to date.
    Error Install(const PalmDb& db, std::vector<DbInfo>& list, WriteMode mode, bool dates, Job& job, JobReport& report) {
        const Error e = Put(db, list, mode, dates, job, report);
        const std::string empty = EmptyResources(db);
        if (e.ok() && !empty.empty()) report.message += Utf8(db.name) + " went without its empty resources: " + empty + ". ";
        return e;
    }
    Error Put(const PalmDb& db, std::vector<DbInfo>& list, WriteMode mode, bool dates, Job& job, JobReport& report) {
        const std::string name = Utf8(db.name);
        Error e = Fits(db);
        if (!e.ok()) return e;
        const auto old = std::find_if(list.begin(), list.end(), [&](const DbInfo& o) { return o.name == db.name; });
        const DbChange times{db.created, db.modified, db.backedUp, {}};
        if (old == list.end()) {
            if (!(e = HasRoom(db, 0, TextFor(dlpErrMemory).c_str())).ok()) return e;
            if (!(e = job.Begin(name)).ok()) return e;
            Left left;
            if (!(e = WriteDb(db, db.name, job, left, false)).ok()) {
                if (left == Left::maybe) Name(e, report, "Part of it may be on the handheld as " + name + ".");
                return e;
            }
            report.changed = true;
            list.push_back({});
            list.back().name = db.name;
            if (dates) KeepDates(db.name, times, report);
            return {};
        }
        if (mode == WriteMode::create) return {ErrorCode::alreadyExists, name, 0, true, TextFor(dlpErrAlreadyExists)};
        if (old->attributes & dbOpen) return {ErrorCode::busy, name, 0, true, TextFor(dlpErrBusy)};
        if (old->attributes & dbReadOnly) return {ErrorCode::refused, name, 0, true, "The database is read-only."};
        return renames ? ReplaceDb(db, list, dates ? &times : nullptr, job, report) : ReplaceByCopy(db, *old, dates, job, report);
    }

    static void Name(Error& e, JobReport& report, const std::string& what) {
        if (e.code != ErrorCode::uncertain) e.code = ErrorCode::incomplete;
        e.retrySafe = false;
        e.message += " " + what;
        report.changed = true;
        report.rollback = Rollback::notPossible;
    }
    void KeepDates(const std::string& native, const DbChange& times, JobReport& report) {
        Error e;
        if (Dead() || SetInfo(native, times, e) != Renamed::yes) report.message += Utf8(native) + " has new dates. ";
    }

    // Writes the new one under a name of its own and swaps the names, so a whole copy is there at every point.
    Error ReplaceDb(const PalmDb& db, const std::vector<DbInfo>& list, const DbChange* times, Job& job, JobReport& report) {
        const std::string name = Utf8(db.name), from = Beside(db.name, "-frond", list), aside = Beside(db.name, "-frond-old", list);
        const std::string made = Utf8(from), kept = Utf8(aside);
        if (from.empty() || aside.empty())
            return {ErrorCode::alreadyExists, name, 0, true, "Databases from earlier are in the way, such as " + Utf8(Beside(db.name, "-frond", {})) + "."};
        constexpr char full[] = "The handheld needs room for both copies while a database is replaced. The old one is as it was.";
        Error e = HasRoom(db, 0, full);
        if (!e.ok() || !(e = job.Begin(name)).ok()) return e;
        Left left;
        if (!(e = WriteDb(db, from, job, left, true)).ok()) {
            if (left == Left::maybe) Name(e, report, "Part of the new one may be on the handheld as " + made + ". " + name + " is as it was before.");
            else if (e.code == ErrorCode::noSpace) e.message = full;
            else if (e.code == ErrorCode::uncertain) e.code = ErrorCode::failed, e.retrySafe = true;
            return e;
        }
        report.changed = true;
        shielded = true;
        e = SwapIn(db.name, from, aside, job, report);
        // A rename gives it a new time, so this comes last.
        if (e.ok() && times) KeepDates(db.name, *times, report);
        shielded = false;
        if (e.ok() || report.rollback == Rollback::notPossible) return e;
        report.changed = false;
        report.message.clear();
        return e;
    }
    Error SwapIn(const std::string& native, const std::string& from, const std::string& aside, const Job& job, JobReport& report) {
        const std::string name = Utf8(native), made = Utf8(from), kept = Utf8(aside);
        if (job.control.progress) job.control.progress({Progress::Stage::finishing, name, job.reached, {}});
        Error e;
        const auto say = [&](Error error, bool known, const std::string& what) {
            error.code = known ? ErrorCode::incomplete : ErrorCode::uncertain;
            error.path = name;
            error.message.clear();
            Name(error, report, what);
            error.message.erase(0, 1);
            return error;
        };
        // Takes the new one away again, the old one being in its place.
        const auto back = [&]() -> Error {
            e.path = name;
            if (Delete(from) == Left::nothing) return report.rollback = Rollback::done, e;
            return say(e, true, name + " is as it was before. The new one may still be on the handheld as " + made + ".");
        };
        switch (Dead() ? (e = LostError(name), Renamed::no) : SetInfo(native, {0, 0, 0, aside}, e)) {
            case Renamed::yes: break;
            case Renamed::no: return back();
            case Renamed::unsure:
                return say(e, false, "The handheld's answer was lost while the new database took the old one's place. The new one is whole as " +
                                         made + ". The old one is whole, as " + name + " or as " + kept + ".");
        }
        const std::string old = " The old one is whole as " + kept + ".";
        switch (Dead() ? (e = LostError(name), Renamed::no) : SetInfo(from, {0, 0, 0, native}, e)) {
            case Renamed::yes: break;
            case Renamed::unsure:
                return say(e, false, "The handheld's answer was lost while the new database took the old one's place. The new one is whole, as " +
                                         name + " or as " + made + "." + old);
            case Renamed::no: {
                Error again;
                const Renamed put = Dead() ? Renamed::no : SetInfo(aside, {0, 0, 0, native}, again);
                if (put == Renamed::yes) return back();
                return say(e, put == Renamed::no, "The new database is whole as " + made + (put == Renamed::no ? "." + old : ". The old one is whole, as " + kept + " or as " + name + "."));
            }
        }
        if (Delete(aside) == Left::nothing) return {};
        return say(e, !Dead(), "The new database is in place. The old one may still be on the handheld as " + kept + ".");
    }

    // For a handheld that can't rename: the old one is saved on this side and checked, then deleted, and put back if the
    // new one doesn't go on. In between, the handheld has neither.
    Error ReplaceByCopy(const PalmDb& db, const DbInfo& old, bool dates, Job& job, JobReport& report) {
        const std::string name = Utf8(db.name);
        if (options.recoveryFolder.empty()) return {ErrorCode::unsupported, name, 0, true, NoReplace()};
        PalmDb original;
        Bytes flags;
        Error e = ReadDb(old, original, [&](const std::string& item, uint64_t done) { return job.Go(Progress::Stage::reading, item, done); }, nullptr, &flags);
        if (!e.ok()) return e;
        if (!(e = Fits(original)).ok()) return e.message = "The old one couldn't be put back, so it isn't replaced. " + e.message, e;
        if (!(e = HasRoom(db, Room(original), "The handheld doesn't have room for it. The old one is as it was.")).ok()) return e;
        Bytes file, check;
        std::string why;
        if (!original.Write(file, &why)) return {ErrorCode::badData, name, 0, true, why};
        std::error_code failed;
        const fs::path folder = fs::u8path(options.recoveryFolder);
        const fs::path copy = folder / (HostName(db.name) + "-" + Sha256Hex(file.data(), file.size()).substr(0, 16) + (original.Resource() ? ".prc" : ".pdb"));
        fs::create_directories(folder, failed);
        if (!WriteHostFile(copy, file) || !ReadHostFile(copy, file.size(), check) || check != file)
            return {ErrorCode::failed, name, 0, true, "The old database couldn't be saved to " + options.recoveryFolder + " first. It's as it was."};
        const std::string saved = copy.u8string();
        const auto finish = [&](Error error) {
            fs::remove(copy, failed);
            return error;
        };
        if (!(e = job.Begin(name)).ok()) return finish(e);
        if (const int gone = dlp->DeleteDB(0, db.name)) {
            e = Failed(gone, name, true, false);
            if (e.code != ErrorCode::uncertain) return finish(e);
            Name(e, report, "The old database may be gone from the handheld. A whole copy is in " + saved + ".");
            return e;
        }
        report.changed = true;
        Left left;
        if ((e = WriteDb(db, db.name, job, left, true)).ok()) {
            if (dates) report.message += name + " has new dates. ";
            return finish({});
        }
        if (left == Left::nothing) {
            shielded = true;
            Left rest = Left::maybe;
            const bool back = !Dead() && WriteDb(original, db.name, job, rest, true).ok();
            shielded = false;
            // Records marked as deleted aren't written back, and an archived one of those still has its data.
            const bool less = std::any_of(flags.begin(), flags.end(), [](uint8_t f) { return f & recArchived; }) ||
                              std::any_of(original.records.begin(), original.records.end(), [&](const PalmRecord& r) { return !WritesEntry(original, r); });
            if (back && less) {
                Name(e, report, "The old one was put back with new dates and without its deleted and archived records or empty resources. A whole copy is in " + saved + ".");
                return e;
            }
            if (back) {
                report.message += name + " has new dates. ";
                report.changed = false;
                report.rollback = Rollback::done;
                if (e.code == ErrorCode::uncertain) e.code = ErrorCode::failed, e.retrySafe = true;
                return finish(e);
            }
        }
        Name(e, report, "The handheld may have part of " + name + " or nothing. The old one is whole in " + saved + ".");
        return e;
    }

    void Restart(JobReport& report) {
        const char* later = client ? "The handheld restarts when the HotSync ends." : "The handheld restarts when the session ends.";
        report.message += !Dead() && !dlp->ResetSystem() ? later : "Restart the handheld to finish.";
    }

    const std::unique_ptr<ByteLink> own;  // a network's connection or a NoLine, which link then is
    ByteLink& link;
    SerialLink* const port;
    const PalmOptions options;
    SerialRate rate;
    Line line;
    Gate gate;
    std::unique_ptr<HandheldLink> handheld;
    DlpClient* client{nullptr};      // a borrowed one
    PacketLink* packets{nullptr};    // handheld, or the borrowed client's
    std::unique_ptr<DlpClient> dlp;  // this session's own, through the gate
    std::unique_ptr<DlpVfs> vfs;
    UserInfo owner;                  // the HotSync user as the handheld has it
    Card card;  // the one the last checked path is on
    std::optional<std::vector<DbInfo>> romList;  // what's built in, for a handheld that can't look up a name
    bool renames{false};  // DLP 1.2: SetDBInfo, FindDB and lists of more than one
    bool lost{false}, broken{false}, ending{false};
    bool held{false};  // the gate kept a request back
    ErrorCode lostWhy{ErrorCode::disconnected};
    uint64_t openEnd{0}, progress{0}, asked{0};
    std::optional<uint64_t> drain;  // when the call in hand was cancelled
    bool shielded{false};           // a cancel waits until the swap is over
};

// ---- Backup and restore

// One file per database and backup.txt, which names each with its hash, and what was left out. It's all made in a folder
// of its own and moved up when it's whole.
Result<JobReport> Palm::DoBackup(const BackupRequest& request, const JobControl& control) {
    Result<JobReport> r;
    if (!request.volume.empty() && request.volume != memoryId)
        return r.error = {ErrorCode::unsupported, {}, 0, true, "Only the handheld's memory can be backed up. Copy a card's files instead."}, r;
    Job job(*this, control);
    std::error_code failed;
    const fs::path folder = fs::u8path(request.folder), partial = folder / partialName;
    if (request.folder.empty() || (fs::exists(folder, failed) && !fs::is_empty(folder, failed)))
        return r.error = {ErrorCode::refused, request.folder, 0, true, "The backup's folder has to be empty."}, r;
    std::vector<DbInfo> list;
    if (!(r.error = ListDbs(false, list)).ok()) return r;
    const bool made = !fs::exists(folder, failed);
    if (!fs::create_directories(partial, failed) || failed)
        return r.error = {ErrorCode::failed, request.folder, 0, true, "The backup's folder couldn't be made."}, r;
    const auto host = [&] { r.error = {ErrorCode::failed, request.folder, 0, true, "The backup couldn't be written to its folder."}; };
    std::string manifest = std::string(manifestHead) + "\n", skipped;
    std::vector<std::string> files;
    uint64_t done = 0;
    for (const auto& about : list) {
        const std::string name = Utf8(about.name);
        PalmDb db;
        size_t missing = 0;
        Bytes file;
        std::string why;
        Error e = job.Go(Progress::Stage::reading, name, done);
        if (e.ok()) e = ReadDb(about, db, [&](const std::string& item, uint64_t at) { return job.Go(Progress::Stage::reading, item, done + at); }, &missing);
        if (e.ok() && !db.Write(file, &why)) e = {ErrorCode::badData, name, 0, true, why};
        if (Dead() || e.code == ErrorCode::cancelled || e.code == ErrorCode::timedOut) {
            r.error = e;
            break;
        }
        const auto skip = [&](const std::string& what, ErrorCode code, int32_t native) {
            r.value.skipped.push_back({what, code, native});
            skipped += "skipped " + Hex(what) + " " + ErrorCodeName(code) + " " + std::to_string(native) + "\n";
        };
        if (!e.ok()) {
            skip(name, e.code, e.native);
            continue;
        }
        if (missing) skip(name + ": " + std::to_string(missing) + " records", ErrorCode::notFound, dlpErrNotFound);
        const std::string at = std::to_string(files.size() + 1) + "-" + HostName(db.name) + (db.Resource() ? ".prc" : ".pdb");
        if (!WriteHostFile(partial / at, file)) {
            host();
            break;
        }
        files.push_back(at);
        manifest += "database " + at + " " + std::to_string(file.size()) + " " + Sha256Hex(file.data(), file.size()) + " " + Hex(db.name) + "\n";
        done += file.size();
    }
    manifest += skipped + "end " + std::to_string(files.size()) + "\n";
    // The list goes up last, so a folder without it isn't a backup.
    if (r.ok() && !WriteHostFile(partial / manifestName, Bytes(manifest.begin(), manifest.end()))) host();
    files.push_back(manifestName);
    for (const auto& at : files) {
        if (!r.ok()) break;
        fs::rename(partial / at, folder / at, failed);
        if (failed) host();
    }
    fs::remove_all(partial, failed);
    if (!r.ok()) {
        for (const auto& at : files) fs::remove(folder / at, failed);
        if (made) fs::remove(folder, failed);
        return r;
    }
    r.value.message = std::to_string(files.size() - 1) + " databases saved" +
                      (r.value.skipped.empty() ? "." : ", " + std::to_string(r.value.skipped.size()) + " left out.");
    return r;
}

// Puts each database of a backup in place of the one there. Databases that aren't in the backup stay.
Result<JobReport> Palm::DoRestore(const RestoreRequest& request, const JobControl& control) {
    Result<JobReport> r;
    if (!capabilities.restore) return r.error = {ErrorCode::unsupported, {}, 0, true, NoReplace()}, r;
    Job job(*this, control);
    const fs::path folder = fs::u8path(request.folder);
    const Error bad{ErrorCode::badData, request.folder, 0, true, "That isn't a whole Palm backup."};
    Bytes text;
    if (!ReadHostFile(folder / manifestName, maxManifestBytes, text)) return r.error = bad, r;
    std::istringstream lines(std::string(text.begin(), text.end()));
    std::string row;
    std::vector<fs::path> files;
    bool whole = false;
    if (!std::getline(lines, row) || row != manifestHead) return r.error = bad, r;
    // Every file is read and checked before the first one goes on.
    while (std::getline(lines, row)) {
        std::istringstream words(row);
        std::string kind, at, hash, hex, native;
        uint64_t size = 0;
        words >> kind;
        if (whole) return r.error = bad, r;
        if (kind == "end") {
            size_t count = 0;
            whole = words >> count && count == files.size();
        } else if (kind == "database") {
            Bytes data;
            PalmDb db;
            std::string why;
            if (!(words >> at >> size >> hash >> hex) || at.find_first_of("/\\:") != std::string::npos || at[0] == '.' || !Unhex(hex, native) ||
                size > maxDatabaseBytes * 2 || !ReadHostFile(folder / at, size_t(size), data) || Sha256Hex(data.data(), data.size()) != hash ||
                !PalmDb::Read(data, db, why) || db.name != native)
                return r.error = {ErrorCode::badData, at, 0, true, "The backup's file " + at + " is missing or damaged."}, r;
            files.push_back(folder / at);
        } else if (kind != "skipped") {
            return r.error = bad, r;
        }
        if (!(r.error = job.Go(Progress::Stage::preparing, at, 0)).ok()) return r;
    }
    if (!whole) return r.error = bad, r;
    std::vector<DbInfo> list;
    if (!(r.error = ListDbs(false, list)).ok()) return r;
    size_t restored = 0;
    bool restart = false;
    for (const auto& path : files) {
        Bytes data;
        PalmDb db;
        std::string why;
        if (!ReadHostFile(path, maxDatabaseBytes * 2, data) || !PalmDb::Read(data, db, why)) {
            if (r.ok()) r.error = {ErrorCode::badData, path.filename().u8string(), 0, true, "The backup's file changed."};
            r.value.skipped.push_back({path.filename().u8string(), ErrorCode::badData, 0});
            continue;
        }
        const std::string name = Utf8(db.name);
        if (!r.ok()) {
            // Not tried any more.
            r.value.skipped.push_back({name, r.error.code, 0});
            continue;
        }
        JobReport one;
        const Error e = Install(db, list, WriteMode::replace, true, job, one);
        r.value.changed |= one.changed;
        r.value.message += one.message;
        if (e.ok()) {
            ++restored;
            restart |= db.attributes & dbResetAfterInstall;
        } else if (Dead() || e.code == ErrorCode::cancelled || e.code == ErrorCode::timedOut || e.code == ErrorCode::uncertain ||
                   e.code == ErrorCode::incomplete) {
            r.error = e;
            r.value.skipped.push_back({name, e.code, e.native});
        } else {
            r.value.skipped.push_back({name, e.code, e.native});
        }
    }
    if (!r.ok() && r.value.changed) r.value.rollback = Rollback::notPossible;
    r.value.message += std::to_string(restored) + " databases restored" +
                       (r.value.skipped.empty() ? "." : ", " + std::to_string(r.value.skipped.size()) + " left out.");
    if (r.ok() && restart) r.value.message += " ", Restart(r.value);
    return r;
}

Result<std::unique_ptr<PalmSession>> OpenOn(ByteLink& link, SerialLink* port, const PalmOptions& options, std::unique_ptr<ByteLink> own = {}) {
    Result<std::unique_ptr<PalmSession>> r;
    auto session = std::make_unique<Palm>(link, port, options, std::move(own));
    r.error = session->Open();
    if (r.ok()) r.value = std::move(session);
    return r;
}

}  // namespace

bool PalmOnlyReads(const std::vector<uint8_t>& message) { return OnlyReads(message); }

Result<std::unique_ptr<PalmSession>> OpenPalm(SerialLink& link, const PalmOptions& options) {
    return OpenOn(link, options.route == Route::serial ? &link : nullptr, options);
}
Result<std::unique_ptr<PalmSession>> OpenPalm(ByteLink& link, const PalmOptions& options) { return OpenOn(link, nullptr, options); }

Result<std::unique_ptr<PalmSession>> BorrowPalm(DlpClient& client, const PalmOptions& options) {
    PalmOptions over = options;
    // Only tells how fast it is.
    over.route = client.Link().Name() == "serial" ? Route::serial : Route::usb;
    auto line = std::make_unique<NoLine>();
    ByteLink& link = *line;
    auto session = std::make_unique<Palm>(link, nullptr, over, std::move(line));
    Result<std::unique_ptr<PalmSession>> r;
    r.error = session->Borrow(client);
    if (r.ok()) r.value = std::move(session);
    return r;
}

Result<std::unique_ptr<PalmSession>> OpenPalm(NetworkLink& network, const PalmOptions& options) {
    constexpr uint16_t port = 14238;
    PalmOptions over = options;
    over.route = Route::network;
    auto listener = network.Listen(port);
    if (!listener) return {{ErrorCode::busy, {}, 0, true, "Port 14238 is in use."}, {}};
    const uint64_t end = network.NowNs() + Ms(options.openMs);
    std::unique_ptr<ByteLink> connection;
    int early = 0;
    for (uint64_t now; !connection && (now = network.NowNs()) < end;) {
        const uint64_t wait = std::min<uint64_t>((end - now) / 1000000 + 1, 1000);
        connection = listener->Accept(int(wait));
        // A wake ends a wait early once, a closed listener ends every one.
        early = network.NowNs() - now < Ms(int(wait)) / 2 ? early + 1 : 0;
        if (!connection && early > 3) return {{ErrorCode::cancelled, {}, 0, true, "Stopped before the handheld started a HotSync."}, {}};
    }
    if (!connection) return {{ErrorCode::timedOut, {}, 0, true, "The handheld didn't start a HotSync."}, {}};
    ByteLink& link = *connection;
    return OpenOn(link, nullptr, over, std::move(connection));
}

}  // namespace frondDevice
