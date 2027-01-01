#include "PsionDevice.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <map>
#include <set>

#include "../plp/PlpServices.h"
#include "../sync/PsionBackup.h"
#include "../sync/PsionSync.h"
#include "../sync/SyncManager.h"

namespace frondDevice {

namespace {

namespace plp = frondPlp;
using plp::Bytes;
using plp::DirEntry;
using plp::JobResult;
using plp::Rfsv32;
using plp::Rpcs;

constexpr int32_t errGeneral = -2, errNotSupported = -5, errDiskFull = -26, errBadName = -28;
// EPOC counts microseconds from 0 AD; 1970 in that count.
constexpr int64_t epoc1970 = 62168256000000000;
const char* const badNameCharacters = "<>:\"/|?*\\";

ErrorCode CodeFor(int32_t status) {
    switch (status) {
        case plp::errNone: return ErrorCode::none;
        case plp::errNotFound: case plp::errPathNotFound: return ErrorCode::notFound;
        case plp::errCancelled: return ErrorCode::cancelled;
        case errNotSupported: return ErrorCode::unsupported;
        case plp::errAlreadyExists: return ErrorCode::alreadyExists;
        case plp::errInUse: case -16: return ErrorCode::busy;
        case plp::errCorrupt: return ErrorCode::badData;
        case -6: case plp::errAccessDenied: case errBadName: case -46: return ErrorCode::refused;
        case -22: return ErrorCode::locked;
        case errDiskFull: return ErrorCode::noSpace;
        case plp::errDisconnected: return ErrorCode::disconnected;
        default: return ErrorCode::failed;
    }
}

std::string HexText(uint64_t v) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    do s.insert(s.begin(), digits[v & 15]); while (v >>= 4);
    return s;
}

std::string Fold(std::string name) {
    for (char& c : name) {
        const auto b = static_cast<unsigned char>(c);
        if ((b >= 'A' && b <= 'Z') || (b >= 0xc0 && b <= 0xde && b != 0xd7)) c = char(b + 0x20);
    }
    return name;
}

// "C:\Documents\x", Latin-1. False for a name EPOC can't hold.
bool EpocPath(const Path& p, std::string& out) {
    if (p.volume.size() != 1 || p.volume[0] < 'A' || p.volume[0] > 'Z') return false;
    const std::string latin = plp::Utf8ToLatin1(p.path);
    if (plp::Latin1ToUtf8(latin) != p.path) return false;
    out = p.volume + ":";
    for (size_t i = 0; i < latin.size(); i++) {
        const auto c = static_cast<unsigned char>(latin[i]);
        if (c == '/') {
            out += '\\';
            continue;
        }
        if (c < 32 || std::string(badNameCharacters).find(char(c)) != std::string::npos) return false;
        out += char(c);
    }
    return out.size() <= 255;
}

// The folder a path is in, with its backslash, and its own name.
std::string ParentOf(const std::string& epoc) { return epoc.substr(0, epoc.rfind('\\') + 1); }
std::string LeafOf(const std::string& epoc) { return epoc.substr(epoc.rfind('\\') + 1); }
std::string AsFolder(const std::string& epoc) { return epoc.back() == '\\' ? epoc : epoc + "\\"; }

// The caller's form of an EPOC path, without its drive.
std::string PlainPath(const std::string& epoc) {
    std::string p = plp::Latin1ToUtf8(epoc.size() > 2 && epoc[1] == ':' ? epoc.substr(2) : epoc);
    std::replace(p.begin(), p.end(), '\\', '/');
    if (p.empty() || p[0] != '/') p.insert(p.begin(), '/');
    return p;
}

Entry ToEntry(const DirEntry& d) {
    Entry e;
    e.name = plp::Latin1ToUtf8(d.name);
    e.folder = d.attributes & Rfsv32::directory;
    if (!e.folder) e.size = d.size;
    if (d.modified) e.modified = int64_t(d.modified) - epoc1970;
    e.attributes = (d.attributes & Rfsv32::readOnly ? Attribute::readOnly : 0u) |
                   (d.attributes & Rfsv32::hidden ? Attribute::hidden : 0u) |
                   (d.attributes & Rfsv32::system ? Attribute::system : 0u) |
                   (d.attributes & Rfsv32::archive ? Attribute::archive : 0u);
    return e;
}

uint32_t ToEpocAttributes(uint32_t a) {
    return (a & Attribute::readOnly ? uint32_t(Rfsv32::readOnly) : 0u) | (a & Attribute::hidden ? uint32_t(Rfsv32::hidden) : 0u) |
           (a & Attribute::system ? uint32_t(Rfsv32::system) : 0u) | (a & Attribute::archive ? uint32_t(Rfsv32::archive) : 0u);
}

// Only a card's own id tells it from another; empty without one.
std::string MediaToken(const Rfsv32::DriveInfo& i) {
    if (!i.uid) return {};
    return HexText(i.mediaType) + "-" + HexText(i.uid) + "-" + HexText(i.size) + "-" + i.name;
}

class PsionSession final : public Session {
   public:
    PsionSession(SerialLink& link, const PsionOptions& options)
        : Session(options.access), link(link), port(&link), options(options),
          own(std::make_unique<plp::Host>([&link] { return link.NowNs(); })), host(*own) {
        host.ncp.hostTime = options.hostTime ? options.hostTime : [] {
            return uint32_t(std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::system_clock::now().time_since_epoch()).count());
        };
        Hook();
    }
    PsionSession(plp::Host& host, PsionLine& line, const PsionOptions& options)
        : Session(options.access), link(line), line(&line), options(options), host(host) {
        if (options.hostTime) host.ncp.hostTime = options.hostTime;
        Hook();
    }
    ~PsionSession() override {
        if (own && !lost && !closed) {
            host.link.Stop();
            Flush();
        }
        host.link.changed = channels;
        host.ncp.permit = permitted;
    }

    Error Open() {
        if (port && options.serial && !port->Configure(*options.serial))
            return {ErrorCode::refused, {}, 0, true, "The serial port couldn't be set up."};
        const uint64_t end = link.NowNs() + Ms(options.openMs);
        if (own) host.Start();
        for (;;) {
            // EPOC may start its link again while it connects, so what was lost then is tried again.
            while (!closed && link.NowNs() < end && !host.ncp.Ready()) {
                if (host.link.GetState() == plp::Link::State::down) {
                    if (own) host.Start();
                    else if (lost) return MakeError(plp::errDisconnected, {});  // only its owner can start it again
                }
                Pump(end - link.NowNs());
            }
            lost = closed;
            stopped = false;
            if (closed) return {ErrorCode::disconnected, {}, 0, true, "The link was closed."};
            if (!host.ncp.Ready())
                return {ErrorCode::timedOut, {}, 0, true,
                        "The Psion didn't answer. In System, open Tools > Remote link and select Cable."};
            if (host.ncp.PsionVersion() && host.ncp.PsionVersion() <= 3)
                return {ErrorCode::unsupported, {}, 0, true, "Only EPOC Release 3 to 5 Psions are supported."};
            uint32_t drives = 0;
            const int32_t s = Drives(drives);
            if (s == plp::errNone) Identify(drives);
            if (!lost) {
                if (s != plp::errNone) return MakeError(s, {});
                break;
            }
            if (!own || closed || lostWhy == ErrorCode::timedOut || link.NowNs() >= end) return MakeError(plp::errDisconnected, {});
            lost = stopped = false;
        }
        opened = true;
        return {};
    }

   protected:
    void DoWake() override { link.Wake(); }

    Error DoIdle(int ms) override {
        PumpFor(Ms(ms));
        if (lost) return MakeError(plp::errDisconnected, {});
        if (Cancelled()) return {ErrorCode::cancelled, {}, 0, true, "Cancelled."};
        return {};
    }

    Result<std::vector<Volume>> DoVolumes() override {
        Result<std::vector<Volume>> r;
        uint32_t drives = 0;
        int32_t s = Drives(drives);
        for (int i = 0; i < 26 && s == plp::errNone; i++) {
            if (!(drives >> i & 1)) continue;
            Rfsv32::DriveInfo d;
            const int32_t ds = Info(char('A' + i), d);
            if (lost || ds == plp::errCancelled) {
                s = ds;
                break;
            }
            Volume v;
            v.id = std::string(1, char('A' + i));
            v.label = plp::Latin1ToUtf8(d.name);
            v.removable = d.driveAttributes & Rfsv32::driveRemovable;
            v.maxPath = 253;
            v.maxName = 253;
            v.forbidden = badNameCharacters;
            v.caseSensitive = false;
            v.localTimes = true;
            v.present = ds == plp::errNone && d.mediaType != 0;
            if (ds != plp::errNone) v.removable = true;  // a slot that's empty or can't be read
            v.locked = ds == -22 || d.mediaAttributes & Rfsv32::mediaLocked;
            if (v.present) {
                v.media = MediaToken(d);
                if (d.uid) v.stableId = HexText(d.uid);
                v.size = d.size;
                v.free = d.free;
                const bool writes = !ReadOnly() && !v.locked && !(d.driveAttributes & Rfsv32::driveRom) &&
                                    !(d.mediaAttributes & Rfsv32::mediaWriteProtected);
                v.can.list = v.can.read = !v.locked;
                v.can.write = v.can.makeFolder = v.can.rename = v.can.remove = v.can.attributes = v.can.times = writes;
            }
            r.value.push_back(std::move(v));
        }
        r.error = MakeError(s, {});
        return r;
    }

    Result<std::vector<Entry>> DoList(const Path& folder) override {
        Result<std::vector<Entry>> r;
        std::string epoc;
        if (!(r.error = Check(folder, epoc)).ok()) return r;
        std::vector<DirEntry> entries;
        bool begun = false;
        const int32_t s = ReadFolder(AsFolder(epoc), entries, begun);
        for (const auto& e : entries) r.value.push_back(ToEntry(e));
        r.error = MakeError(s, folder.path);
        if (!r.ok() && begun && !lost && s != plp::errCancelled) {
            r.error.code = ErrorCode::incomplete;
            r.error.message = "The Psion stopped before the end of the folder.";
        }
        return r;
    }

    Result<Entry> DoStat(const Path& path) override {
        Result<Entry> r;
        std::string epoc;
        if (!(r.error = Check(path, epoc)).ok()) return r;
        if (path.path == "/") {
            Rfsv32::DriveInfo d;
            r.value.folder = true;
            r.error = MakeError(Info(epoc[0], d), path.path);
            return r;
        }
        DirEntry e;
        r.error = MakeError(Find(epoc, e), path.path);
        if (r.ok()) r.value = ToEntry(e);
        return r;
    }

    Result<uint64_t> DoRead(const Path& file, const Sink& sink) override {
        Result<uint64_t> r;
        std::string epoc;
        if (!(r.error = Check(file, epoc)).ok()) return r;
        bool refused = false;
        const int32_t s = ReadParts(epoc, [&](const Bytes& part) {
            if (!sink(part.data(), part.size())) return !(refused = true);
            r.value += part.size();
            return true;
        });
        r.error = refused && !lost ? Stopped(file.path) : MakeError(s, file.path);
        return r;
    }

    Result<uint64_t> DoWrite(const Path& file, WriteMode mode, const Source& source) override {
        Result<uint64_t> r;
        std::string epoc;
        if (!(r.error = Check(file, epoc)).ok()) return r;
        if (file.path == "/") {
            r.error = MakeError(errBadName, file.path);
            return r;
        }
        std::string to = epoc;
        uint32_t handle = 0;
        int32_t s = plp::errNone;
        if (mode == WriteMode::create) {
            s = OpenHandle(&Rfsv32::Create, to, handle);
        } else {
            // Into a file beside it, which takes its place once it's whole.
            DirEntry old;
            s = Find(epoc, old);
            if (s == plp::errNone && old.attributes & Rfsv32::directory) s = plp::errAlreadyExists;
            else if (s == plp::errNone && old.attributes & Rfsv32::readOnly) s = plp::errAccessDenied;
            if (s != plp::errNone && s != plp::errNotFound) {
                r.error = MakeError(s, file.path);
                return r;
            }
            s = OpenBeside(epoc, to, handle);
        }
        if (s != plp::errNone && !(s == errDiskFull && mode == WriteMode::replace && options.checkpointed)) {
            r.error = MakeError(s, file.path, true, mode == WriteMode::replace);
            return r;
        }
        bool refused = false;
        uint64_t written = 0;
        const bool open = s == plp::errNone;
        Bytes whole;  // what may have to go in place of the old file instead
        const bool inPlace = mode == WriteMode::replace && options.checkpointed;
        for (Bytes part(Rfsv32::readChunk);;) {
            if (Cancelled()) {
                s = plp::errCancelled;
                break;
            }
            part.resize(Rfsv32::readChunk);
            const long n = source(part.data(), part.size());
            if (n < 0 || size_t(n) > part.size()) refused = true;
            if (n <= 0 || refused) break;
            part.resize(size_t(n));
            if (inPlace) whole.insert(whole.end(), part.begin(), part.end());
            // Once it's full the rest is only read.
            if (s == plp::errNone) s = AskStatus([&](auto done) { host.rfsv.WritePart(handle, part, done); });
            if (s != plp::errNone && !(inPlace && s == errDiskFull)) break;
            written += uint64_t(n);
        }
        if (open) {
            const int32_t closing = AskStatus([&](auto done) { host.rfsv.CloseHandle(handle, done); });
            if (s == plp::errNone) s = closing;
        }
        if (s == errDiskFull && inPlace && !refused) {
            r.error = TakeAway(to, {});
            if (r.ok()) r.error = WriteInPlace(epoc, whole, [](size_t) { return true; });
            if (r.ok()) r.value = written;
            return r;
        }
        if (s == plp::errNone && !refused) {
            if (mode == WriteMode::replace) r.error = SwapIn(to, epoc);
            if (r.ok()) r.value = written;
            return r;
        }
        r.error = TakeAway(to, refused && !lost ? Stopped(file.path)
                                                : MakeError(s, file.path, true, mode == WriteMode::replace));
        return r;
    }

    Error DoMakeFolder(const Path& folder) override {
        return Change(folder, true, [&](const std::string& epoc, auto done) { host.rfsv.MakeDir(epoc, done); });
    }

    Error DoRename(const Path& from, const Path& to) override {
        std::string target;
        if (!EpocPath(to, target)) return MakeError(errBadName, to.path);
        std::string source;
        Error e = Check(from, source);
        if (!e.ok()) return e;
        // EPOC refuses a name that's taken itself; looking first keeps that true on machines nobody has tried.
        if (Fold(source) != Fold(target)) {
            DirEntry there;
            const int32_t s = Find(target, there);
            if (s == plp::errNone) return MakeError(plp::errAlreadyExists, to.path);
            if (s != plp::errNotFound) return MakeError(s, to.path);
        }
        return MakeError(AskStatus([&](auto done) { host.rfsv.Rename(source, target, done); }), from.path, true, false);
    }

    Error DoRemove(const Path& path) override {
        std::string epoc;
        Error e = Check(path, epoc);
        if (!e.ok()) return e;
        DirEntry there;
        int32_t s = Find(epoc, there);
        if (s != plp::errNone) return MakeError(s, path.path);
        if (there.attributes & Rfsv32::directory) s = AskStatus([&](auto done) { host.rfsv.RemoveDir(epoc, done); });
        else s = Remove(epoc);
        return MakeError(s, path.path, true, false);
    }

    Error DoSetAttributes(const Path& path, uint32_t set, uint32_t clear) override {
        return Change(path, true, [&](const std::string& epoc, auto done) {
            host.rfsv.SetAttributes(epoc, ToEpocAttributes(set), ToEpocAttributes(clear), done);
        });
    }

    Error DoSetModified(const Path& path, int64_t modified) override {
        return Change(path, true, [&](const std::string& epoc, auto done) {
            host.rfsv.SetModified(epoc, uint64_t(modified + epoc1970), done);
        });
    }

    Result<JobReport> DoBackup(const BackupRequest& request, const JobControl& control) override {
        if (request.volume.size() != 1) return {MakeError(plp::errNotFound, request.volume), {}};
        const char drive = request.volume[0];
        Job job(*this, control);
        return job.Run([&](plp::Remote& remote, Ended done) {
            if (request.closePrograms) plp::BackupDrive(remote, drive, request.folder, done, Apps());
            else plp::BackupDriveOpen(remote, drive, request.folder, done);
        });
    }

    Result<JobReport> DoRestore(const RestoreRequest& request, const JobControl& control) override {
        Job job(*this, control);
        return job.Run([&](plp::Remote& remote, Ended done) {
            if (request.closePrograms) plp::RestoreDrive(remote, request.folder, done, Apps());
            else plp::RestoreDriveOpen(remote, request.folder, done);
        });
    }

    Result<JobReport> DoInstall(const Package& package, const JobControl& control) override {
        if (package.volume.size() != 1 || package.volume[0] < 'A' || package.volume[0] > 'Y')
            return {MakeError(plp::errNotFound, package.volume), {}};
        Job job(*this, control);
        job.startsPrograms = true;
        return job.Run([&](plp::Remote& remote, Ended done) {
            plp::InstallSis(remote, package.data, plp::Utf8ToLatin1(package.name), package.volume[0], done);
        });
    }

    Result<JobReport> DoPreviewSync(const SyncRequest& request, const JobControl& control) override {
        return RunSync(request, control, true);
    }
    Result<JobReport> DoSync(const SyncRequest& request, const JobControl& control) override {
        return RunSync(request, control, false);
    }

   private:
    using Ended = std::function<void(JobResult)>;

    // The Psion as the jobs use it. Each request becomes a task that blocks when it runs, so a job's answers never
    // come from inside the link's callbacks and its steps don't pile up on the stack.
    class Job final : public plp::Remote {
       public:
        enum class Stop { no, cancelled, deadline, vetoed };
        Job(PsionSession& psion, const JobControl& control) : psion(psion), control(control) {
            if (control.deadlineMs) deadline = psion.link.NowNs() + control.deadlineMs * 1000000;
        }
        bool closesPrograms{true};
        bool startsPrograms{false};  // Exec is the job's own work, not programs started again
        bool keepsReads{false};
        std::map<std::string, Bytes> reads, removed;  // whole files read, and of those the ones deleted
        bool asked{false};
        Stop stop{Stop::no};

        // Runs start to its end and tells how it went.
        Result<JobReport> Run(const std::function<void(plp::Remote&, Ended)>& start) {
            const JobResult r = Finish(start);
            Result<JobReport> out;
            out.value.message = r.message;
            out.value.changed = changed;
            for (const auto& s : r.skipped) out.value.skipped.push_back({PlainPathUtf8(s.path), CodeFor(s.status), s.status});
            if (r.ok() && trouble.ok()) return out;
            if (changed) out.value.rollback = JobReport::Rollback::notPossible;
            Error& e = out.error;
            if (!trouble.ok()) {
                e = trouble;
            } else if (psion.lost) {
                e = psion.MakeError(plp::errDisconnected, item, writing, false);
            } else if (stop == Stop::cancelled || stop == Stop::vetoed) {
                e = {ErrorCode::cancelled, cut, 0, true, stop == Stop::vetoed ? "Stopped before the first write." : "Cancelled."};
            } else if (stop == Stop::deadline) {
                e = {ErrorCode::timedOut, cut, 0, true, "The job took too long."};
            } else {
                // The jobs use -1 for trouble on the host too.
                e.code = r.status == -1 && last != -1 ? ErrorCode::failed : CodeFor(r.status);
                e.native = r.status == -1 && last != -1 ? 0 : r.status;
                if (e.code == ErrorCode::disconnected) e.code = ErrorCode::failed;  // the link itself is up
                e.path = e.native ? item : std::string();
                e.message = r.message;
            }
            if (e.message.empty()) e.message = r.message;
            if (!cut.empty() && trouble.ok()) e.message += " " + cut + " is as it was before.";
            return out;
        }

        // The same without the report, for a job inside a job.
        JobResult Finish(const std::function<void(plp::Remote&, Ended)>& start) {
            JobResult result{-1, "The job stopped without an answer."};
            bool finished = false;
            start(*this, [&](JobResult r) {
                result = std::move(r);
                finished = true;
            });
            while (!finished && !tasks.empty()) {
                auto task = std::move(tasks.front());
                tasks.pop_front();
                task();
            }
            // What's left is clean-up nobody waits for.
            while (!tasks.empty()) {
                auto task = std::move(tasks.front());
                tasks.pop_front();
                task();
            }
            return result;
        }

        void Dir(const std::string& path, std::function<void(int32_t, std::vector<DirEntry>)> done) override {
            Add([this, path, done] {
                std::vector<DirEntry> entries;
                bool begun = false;
                int32_t s = May(path, false);
                if (s == plp::errNone) s = psion.ReadFolder(path, entries, begun);
                done(Note(s), std::move(entries));
            });
        }
        void Read(const std::string& path, std::function<void(int32_t, Bytes)> done) override {
            Add([this, path, done] {
                Bytes data;
                int32_t s = May(path, false);
                if (s == plp::errNone) s = psion.ReadParts(path, [&](const Bytes& part) {
                    data.insert(data.end(), part.begin(), part.end());
                    Moved(part.size(), Progress::Stage::reading);
                    return !Stopped();
                });
                if (s == plp::errNone && keepsReads) reads.emplace(path, data);
                done(Note(s), std::move(data));
            });
        }
        void Write(const std::string& path, const Bytes& data, Done done) override {
            Add([this, path, data, done] {
                int32_t s = May(path, true);
                if (s == plp::errNone) s = WriteWhole(path, data);
                if (s == plp::errNone) finishing = path;
                done(Note(s));
            });
        }
        void MakeDir(const std::string& path, Done done) override {
            Changing(path, done, [this, path](auto d) { psion.host.rfsv.MakeDir(path, d); });
        }
        void Delete(const std::string& path, Done done) override {
            Add([this, path, done] {
                int32_t s = May(path, true);
                if (s == plp::errNone) s = Unsure(psion.Remove(path), path);
                const auto kept = reads.find(path);
                // A lost answer may still have deleted it, with the link up or down.
                if (kept != reads.end() && (s == plp::errNone || s == plp::errDisconnected)) removed.insert(*kept);
                done(Note(s));
            });
        }
        void RemoveDir(const std::string& path, Done done) override {
            Changing(path, done, [this, path](auto d) { psion.host.rfsv.RemoveDir(path, d); });
        }
        void Rename(const std::string& from, const std::string& to, Done done) override {
            Add([this, from, to, done] {
                int32_t s = May(from, true);
                if (s == plp::errNone) s = Unsure(psion.AskStatus([&](auto d) { psion.host.rfsv.Rename(from, to, d); }), from);
                // What was read under the old name is what the new one holds now.
                const auto kept = reads.find(from);
                if (s == plp::errNone && kept != reads.end()) reads.emplace(to, kept->second);
                done(Note(s));
            });
        }
        void SetAttributes(const std::string& path, uint32_t set, uint32_t clear, Done done) override {
            Add([this, path, set, clear, done] {
                int32_t s = May(path, true, path == finishing);
                if (s == plp::errNone) s = Unsure(psion.AskStatus([&](auto d) { psion.host.rfsv.SetAttributes(path, set, clear, d); }), path);
                // A read-only file opened up for a write is closed again even after a cancel.
                if (s == plp::errNone && !set && clear == Rfsv32::readOnly) finishing = path;
                done(Note(s));
            });
        }
        void SetModified(const std::string& path, uint64_t modified, Done done) override {
            Changing(path, done, [this, path, modified](auto d) { psion.host.rfsv.SetModified(path, modified, d); }, path);
        }
        void DriveInfo(char drive, std::function<void(int32_t, Rfsv32::DriveInfo)> done) override {
            Add([this, drive, done] {
                Rfsv32::DriveInfo info;
                const int32_t s = Note(psion.Info(drive, info));
                done(s, info);
            });
        }
        // Closing programs and starting them again carry on after a cancel, so the Psion is left as it was found.
        void Exec(const std::string& program, const std::string& arguments, Done done) override {
            Add([this, program, arguments, done] {
                if (startsPrograms && Stopped()) return done(plp::errCancelled);
                done(Note(psion.AskPrograms([&](auto d) { psion.host.rpcs.Exec(program, arguments, d); })));
            });
        }
        void Programs(char drive, std::function<void(int32_t, std::vector<Rpcs::Process>)> done) override {
            Add([this, drive, done] {
                if (!closesPrograms) return done(errNotSupported, {});
                std::vector<Rpcs::Process> list;
                const int32_t s = psion.AskPrograms<std::vector<Rpcs::Process>>(
                    [&](auto d) { psion.host.rpcs.QueryDrive(drive, d); }, list);
                done(s, std::move(list));
            });
        }
        void CommandLine(const std::string& id, std::function<void(int32_t, std::string)> done) override {
            Add([this, id, done] {
                std::string line;
                const int32_t s = psion.AskPrograms<std::string>([&](auto d) { psion.host.rpcs.CommandLine(id, d); }, line);
                done(s, line);
            });
        }
        void Stop(const std::string& id, Done done) override {
            Add([this, id, done] { done(psion.AskPrograms([&](auto d) { psion.host.rpcs.Stop(id, d); })); });
        }
        void AfterGuestTime(uint64_t nanoseconds, std::function<void()> done) override {
            Add([this, nanoseconds, done] {
                psion.PumpFor(nanoseconds);
                done();
            });
        }

        // Into the file itself when there's none yet, else into one beside it, so what's there stays until the new
        // one is whole.
        int32_t WriteWhole(const std::string& path, const Bytes& data, int tries = 1) {
            uint32_t handle = 0;
            std::string to = path;
            int32_t s = psion.OpenHandle(&Rfsv32::Create, to, handle);
            const bool beside = s == plp::errAlreadyExists;
            if (beside) s = psion.OpenBeside(path, to, handle);
            const bool inPlace = beside && psion.options.checkpointed;
            if (inPlace && s == errDiskFull) return InPlace(to, path, data);
            if (s != plp::errNone) return Unsure(s, path);
            for (size_t at = 0; at < data.size() && s == plp::errNone;) {
                if (Stopped()) {
                    s = plp::errCancelled;
                    break;
                }
                const Bytes part(data.begin() + long(at), data.begin() + long(std::min<size_t>(data.size(), at + Rfsv32::readChunk)));
                s = psion.AskStatus([&](auto d) { psion.host.rfsv.WritePart(handle, part, d); });
                at += part.size();
                Moved(part.size(), Progress::Stage::writing);
            }
            const int32_t closing = psion.AskStatus([&](auto d) { psion.host.rfsv.CloseHandle(handle, d); });
            if (s == plp::errNone) s = closing;
            if (inPlace && s == errDiskFull) return InPlace(to, path, data);
            Error e;
            if (s != plp::errNone) {
                e = psion.TakeAway(to, psion.MakeError(s, PlainPath(path), true, false));
                if (psion.lost) {
                    e.code = ErrorCode::uncertain;
                    e.retrySafe = false;
                    if (beside) e.message += " " + PlainPath(path) + " is as it was before.";
                } else if (s == plp::errCancelled && e.code == ErrorCode::cancelled) {
                    cut = PlainPath(path);
                }
            } else if (beside) {
                e = psion.SwapIn(to, path, tries);
                s = e.native;
            }
            return Settle(e, s);
        }
        bool Stopped() {
            if (stop == Stop::no && !psion.shielded) {
                if (psion.Cancelled()) stop = Stop::cancelled;
                else if (deadline && psion.link.NowNs() >= deadline) stop = Stop::deadline;
            }
            return stop != Stop::no;
        }
        // The first change whose outcome isn't known, or that was left half done.
        Error trouble;
        bool changed{false}, writing{false};

       private:
        // With no room for a second copy, which goes first.
        int32_t InPlace(const std::string& part, const std::string& path, const Bytes& data) {
            Error e = psion.TakeAway(part, {});
            if (e.ok()) e = psion.WriteInPlace(path, data, [this](size_t size) {
                Moved(size, Progress::Stage::writing);
                return !Stopped();
            });
            return Settle(e, e.native);
        }
        // A change left half done ends the job, so its status is never one a job passes over, such as in use.
        int32_t Settle(const Error& e, int32_t s) {
            if (e.code != ErrorCode::uncertain && e.code != ErrorCode::incomplete) return s;
            trouble = e;
            return s == plp::errDisconnected || s == plp::errCancelled ? s : errGeneral;
        }
        void Add(std::function<void()> task) { tasks.push_back(std::move(task)); }
        template <class Start>
        void Changing(const std::string& path, Done done, Start start, const std::string& file = {}) {
            Add([this, path, done, start, file] {
                int32_t s = May(path, true, !file.empty() && file == finishing);
                if (s == plp::errNone) s = Unsure(psion.AskStatus(start), path);
                done(Note(s));
            });
        }
        // Whether the next request may go, asking the caller before the first change.
        int32_t May(const std::string& path, bool changes, bool anyway = false) {
            if (psion.lost) return plp::errDisconnected;
            if (Stopped() && !anyway) return plp::errCancelled;
            item = PlainPath(path);
            writing = changes;
            if (changes && !asked) {
                asked = true;
                if (control.beforeFirstWrite && !control.beforeFirstWrite(nullptr)) {
                    stop = Stop::vetoed;
                    return plp::errCancelled;
                }
            }
            changed |= changes;
            return plp::errNone;
        }
        int32_t Note(int32_t s) { return last = s; }
        int32_t Unsure(int32_t s, const std::string& path) {
            if (s == plp::errDisconnected && trouble.ok()) trouble = psion.MakeError(s, PlainPath(path), true, false);
            return s;
        }
        void Moved(size_t bytes, Progress::Stage stage) {
            moved += bytes;
            if (control.progress) control.progress({stage, item, moved, std::nullopt});
        }
        static std::string PlainPathUtf8(std::string p) {
            std::replace(p.begin(), p.end(), '\\', '/');
            return "/" + p;
        }

        PsionSession& psion;
        const JobControl& control;
        std::deque<std::function<void()>> tasks;
        std::string item;
        std::string cut;  // the file a cancel or deadline stopped, once it's known to be as it was
        std::string finishing;  // a file written or opened up, whose time and attributes still go after a cancel
        uint64_t moved{0}, deadline{0};
        int32_t last{0};
    };

    plp::DriveJobApps Apps() const {
        return options.keepClockAndCalculator ? plp::DriveJobApps::keepClockAndCalculator : plp::DriveJobApps::all;
    }

    Result<JobReport> RunSync(const SyncRequest& request, const JobControl& control, bool preview) {
        if (capabilities.pim.empty() && !options.hasContacts) return {MakeError(errNotSupported, {}), {}};
        frondSync::SyncOptions where;
        where.root = request.root;
        where.profile = request.profile;
        where.machineKey = request.deviceKey;
        if (where.machineKey.empty() && !hasContacts && info.stableId) where.machineKey = "psion-" + *info.stableId;
        using Alarms = plp::PsionPimSync::AgendaAlarms;
        auto judge = JudgeFor(request, control);
        judge.planOnly = preview;
        const auto kept = std::make_shared<plp::PsionPimSync>(hasContacts, options.overInfrared,
                                                              options.agendaAlarmsOnOpen ? Alarms::onOpen : Alarms::refresh);
        plp::PsionPimSync& sync = *kept;
        sync.UseOptions(where);
        sync.previewOnly = preview;
        sync.checkpointed = bool(options.syncFailed);
        sync.judge = &judge;
        sync.expected = request.expected;
        std::optional<SyncPlan> plan;
        bool stale = false;
        Job job(*this, control);
        job.keepsReads = !preview;
        job.closesPrograms = !ReadOnly() && !preview;
        judge.wait = [&](bool answered) {
            if (!answered) PumpFor(Ms(20));
            return !lost && !job.Stopped();
        };
        sync.review = [&](const plp::PsionPimSync::Plan& p) {
            plan.emplace();
            auto part = [&](std::vector<PimKind> kinds, const frondSync::PimSyncCounts& c) {
                plan->parts.push_back({std::move(kinds), c.uploaded, c.downloaded, c.deleted, c.conflicts});
            };
            if (p.hasContacts) part({PimKind::contacts}, p.contacts);
            if (p.hasAgenda) part({PimKind::calendar, PimKind::tasks}, p.agenda);
            plan->changes = judge.changes;
            plan->removals = judge.removals;
            plan->writes = p.writes;
            plan->token = p.token;
            plan->note = p.note;
            if (preview) return false;
            if (request.expected && *request.expected != p.token) {
                stale = true;
                return false;
            }
            if (!p.writes) return true;
            job.asked = true;
            if (control.beforeFirstWrite && !control.beforeFirstWrite(&*plan)) {
                job.stop = Job::Stop::vetoed;
                return false;
            }
            // Half a swap could leave the Psion without its Contacts, so from here it runs to its end.
            shielded = true;
            return true;
        };
        auto r = job.Run([&](plp::Remote& remote, Ended done) { sync.Start(remote, done); });
        std::string message = r.value.message;
        if (r.ok() && !plan && request.expected) stale = true;
        if (sync.ChangedMeanwhile()) r.error.code = ErrorCode::changed;
        if (stale) r.error = {ErrorCode::changed, {}, 0, true, "The Psion or the profile changed since the preview."};
        if (preview && plan && r.error.code == ErrorCode::cancelled && job.stop == Job::Stop::no) {
            r.error = {};
            r.value.message = "Nothing was changed.";
            message = "Preview only.";
        } else if (preview && r.ok()) {
            // Nothing there to sync yet.
        } else if (r.ok()) {
            if (sync.Settle(true, message)) {
                shielded = false;
                r.value.plan = plan;
                r.value.receipts = judge.Receipts(SyncKinds(request));
                return r;
            }
            r.error = {ErrorCode::failed, {}, 0, true, message};
        }
        if (options.syncFailed && !preview && !r.ok()) {
            shielded = false;
            r.value.plan = plan;
            r.value.receipts = Undone(judge, request, false);
            sync.judge = nullptr;
            sync.review = {};
            options.syncFailed([kept](std::string text) { kept->Settle(false, text); });
            return r;
        }
        // A staged file isn't one the Psion had.
        for (auto it = job.removed.begin(); it != job.removed.end();) {
            const std::string& path = it->first;
            it = path.size() > 6 && !path.compare(path.size() - 6, 6, ".frond") ? job.removed.erase(it) : std::next(it);
        }
        if (!r.ok() && !job.removed.empty()) PutBack(job, sync, r);
        shielded = false;
        if (!r.ok()) message = r.error.message;
        sync.Settle(false, message);
        r.value.plan = plan;
        if (!preview) r.value.receipts = Undone(judge, request, r.error.code == ErrorCode::uncertain);
        return r;
    }

    // Receipts of a sync the profile forgot. The Psion was put back, or may have some of what was meant for it.
    std::vector<SyncReceipt> Undone(const frondSync::SyncJudge& judge, const SyncRequest& request, bool unsure) const {
        auto all = judge.Receipts(SyncKinds(request), false);
        for (auto& r : all) {
            const auto touched = std::move(r.touched);
            r = SyncReceipt{r.kind};
            if (!unsure) continue;
            for (const auto& t : touched)
                if (t.to == SyncSide::device) r.touched.push_back(t);
            r.unconfirmed = unsigned(r.touched.size());
            if (r.unconfirmed) r.state = SyncReceipt::State::partly;
        }
        return all;
    }

    // Writes back the files a failed sync had replaced, as the profile forgets that sync too.
    void PutBack(Job& job, plp::PsionPimSync& sync, Result<JobReport>& r) {
        bool all = !lost;
        if (all) {
            job.stop = Job::Stop::no;
            job.trouble = {};
            const JobResult back = job.Finish([&](plp::Remote& remote, Ended done) {
                plp::WithProgramsClosed(remote, 'C', [&](Ended finished) {
                    for (const auto& [path, data] : job.removed) {
                        if (lost) break;
                        sync.PuttingBack(path, false);
                        const bool back = job.WriteWhole(path, data, 80) == plp::errNone;
                        if (back) sync.PuttingBack(path, true);
                        all = all && back;
                    }
                    finished({});
                }, done, {}, Apps());
            });
            all = all && back.ok() && !lost;
        }
        if (all) {
            r.value.rollback = JobReport::Rollback::done;
            if (r.error.code == ErrorCode::uncertain || r.error.code == ErrorCode::incomplete)
                r.error = {ErrorCode::failed, r.error.path, r.error.native, true, "The sync stopped while it was writing."};
            r.error.message += " The Psion's Contacts and Agenda were put back as they were.";
            return;
        }
        r.value.rollback = JobReport::Rollback::notPossible;
        r.error.code = ErrorCode::uncertain;
        r.error.retrySafe = false;
        if (!lost && !job.trouble.ok()) r.error.message += " " + job.trouble.message;
        r.error.message += " Check the Psion's Contacts and Agenda. Copies from before the sync are in the sync profile's "
                           "psion folder.";
    }

    // ---- The link

    void Hook() {
        permitted = host.ncp.permit;
        if (ReadOnly()) host.ncp.permit = PsionOnlyReads;
        // The NCP's own hook stays; it fails what's waiting, which has to see the link as lost already.
        channels = host.link.changed;
        host.link.changed = [this](bool up) {
            if (!up) MarkLost(ErrorCode::disconnected);
            channels(up);
        };
    }

    static uint64_t Ms(int ms) { return uint64_t(std::max(ms, 0)) * 1000000; }

    void MarkLost(ErrorCode why) {
        if (lost) return;
        lost = true;
        lostWhy = why;
        if (opened) SetUnusable();
    }
    // Everything still waiting is answered as disconnected, so no callback outlives the call that made it.
    void StopLink() {
        if (!lost || stopped) return;
        stopped = true;
        host.link.Stop();
        if (!closed) Flush();
    }

    // False once the line can't take more just now.
    bool Flush() {
        if (!port) return true;
        for (;;) {
            uint8_t byte;
            while (out.size() < 512 && host.link.NextByte(byte)) out.push_back(byte);
            if (out.empty()) return true;
            const long n = port->Write(out.data(), out.size(), 1000);
            if (n < 0) {
                closed = true;
                MarkLost(ErrorCode::disconnected);
                return false;
            }
            out.erase(out.begin(), out.begin() + n);
            if (n == 0) return false;
        }
    }

    // One round of the link: what's due goes out, then what comes in within wait.
    void Pump(uint64_t waitNs) {
        host.Service();
        if (!Flush()) waitNs = 0;
        if (!closed) {
            const uint64_t now = link.NowNs(), next = host.NextServiceNs();
            waitNs = std::min({waitNs, next > now ? next - now : 0, uint64_t(1000000000)});
            const int wait = int((waitNs + 999999) / 1000000);
            uint8_t in[512];
            const long n = port ? port->Read(in, sizeof in, wait) : line->Wait(wait) ? 0 : -1;
            if (n < 0) {
                closed = true;
                MarkLost(ErrorCode::disconnected);
            }
            // The link's state can go down and up again within these bytes: nothing after the drop belongs to
            // an open session.
            for (long i = 0; i < n && !(lost && opened); i++) plp::Host::WriteByte(in[i], &host);
            if (n > 0 && !closed) Flush();
        }
        if (opened || closed) StopLink();
    }

    void PumpFor(uint64_t ns) {
        const uint64_t end = link.NowNs() + ns;
        while (!lost && (shielded || !Cancelled())) {
            const uint64_t now = link.NowNs();
            if (now >= end) break;
            Pump(end - now);
        }
    }

    uint64_t Frames() const {
        const auto c = host.link.GetCounters();
        return c.framesIn - c.duplicates;
    }

    // Until ready, the link's end, no new frame for the idle limit, or a cancel's own limit.
    template <class Ready>
    void Wait(Ready ready) {
        uint64_t last = link.NowNs(), frames = Frames();
        std::optional<uint64_t> drain;
        while (!ready() && !lost) {
            const uint64_t now = link.NowNs();
            const bool cancelled = Cancelled() && !shielded;
            if (cancelled && !drain) drain = now;
            const uint64_t end = std::min(last + Ms(options.idleMs), cancelled ? *drain + Ms(options.cancelMs) : UINT64_MAX);
            if (now >= end) {
                MarkLost(cancelled ? ErrorCode::cancelled : ErrorCode::timedOut);
                break;
            }
            Pump(end - now);
            if (Frames() != frames) {
                frames = Frames();
                last = link.NowNs();
            }
        }
        StopLink();
    }

    // One request and its answer. The answer's place is shared, so a late one has somewhere to go.
    template <class T, class Start>
    int32_t Ask(Start start, T& value) {
        if (lost) return plp::errDisconnected;
        struct Answer {
            bool done{false};
            int32_t status{plp::errDisconnected};
            T value{};
        };
        auto answer = std::make_shared<Answer>();
        if (!host.rfsv.IsOpen() && !host.rfsv.Connecting()) host.rfsv.Open(nullptr);
        start(std::function<void(int32_t, T)>([answer](int32_t s, T v) {
            answer->done = true;
            answer->status = s;
            answer->value = std::move(v);
        }));
        Wait([&] { return answer->done; });
        value = std::move(answer->value);
        return answer->status;
    }
    template <class Start>
    int32_t AskStatus(Start start) {
        bool unused = false;
        return Ask(
            [&](std::function<void(int32_t, bool)> done) {
                start(std::function<void(int32_t)>([done](int32_t s) { done(s, true); }));
            },
            unused);
    }
    // The program server opens on first use; a Psion without one refuses.
    bool OpenPrograms() {
        if (lost || host.rpcs.IsOpen()) return !lost;
        auto answer = std::make_shared<std::pair<bool, bool>>();
        host.rpcs.Open([answer](bool ok) { *answer = {true, ok}; });
        Wait([&] { return answer->first; });
        return answer->second && !lost;
    }
    template <class T, class Start>
    int32_t AskPrograms(Start start, T& value) {
        return OpenPrograms() ? Ask(start, value) : lost ? plp::errDisconnected : errNotSupported;
    }
    template <class Start>
    int32_t AskPrograms(Start start) {
        return OpenPrograms() ? AskStatus(start) : lost ? plp::errDisconnected : errNotSupported;
    }

    // ---- Requests

    int32_t Drives(uint32_t& bits) {
        return Ask([&](auto done) { host.rfsv.DriveList(done); }, bits);
    }
    int32_t Info(char drive, Rfsv32::DriveInfo& d) {
        return Ask([&](auto done) { host.rfsv.GetDriveInfo(drive, done); }, d);
    }
    int32_t Remove(const std::string& path) {
        return AskStatus([&](auto done) { host.rfsv.Delete(path, done); });
    }
    int32_t OpenHandle(void (Rfsv32::*open)(const std::string&, Rfsv32::Handle), const std::string& path, uint32_t& handle) {
        return Ask([&](auto done) { (host.rfsv.*open)(path, done); }, handle);
    }
    // A new file next to path, for what takes its place once it's whole.
    int32_t OpenBeside(const std::string& path, std::string& to, uint32_t& handle) {
        int32_t s = plp::errAlreadyExists;
        for (int i = 0; i < 10 && s == plp::errAlreadyExists; i++) {
            const std::string end = ".frond" + (i ? std::to_string(i) : "");
            to = path.size() + end.size() <= 255 ? path + end : ParentOf(path) + "~" + end;
            s = OpenHandle(&Rfsv32::Create, to, handle);
        }
        return s;
    }
    // Puts the whole file from in path's place. From the moment the old file may be gone, from is never removed.
    // tries is for an old file in use, a tenth of a second apart.
    Error SwapIn(const std::string& from, const std::string& path, int tries = 1) {
        const std::string name = PlainPath(path);
        int32_t s = Remove(path);
        while (s == plp::errInUse && --tries > 0) {
            PumpFor(100000000);
            s = Remove(path);
        }
        if (s == plp::errDisconnected)
            return {ErrorCode::uncertain, name, s, false,
                    "The Psion's answer was lost while the old file was taken away. The new one is whole as " +
                        PlainPath(from) + "."};
        if (s != plp::errNone && s != plp::errNotFound) return TakeAway(from, MakeError(s, name));
        s = AskStatus([&](auto done) { host.rfsv.Rename(from, path, done); });
        if (s == plp::errNone) return {};
        if (s == plp::errDisconnected)
            return {ErrorCode::uncertain, name, s, false,
                    "The Psion's answer was lost at the last step. The new file is whole, under its own name or as " +
                        PlainPath(from) + "."};
        return {ErrorCode::uncertain, name, s, false, "The new file is whole but is still called " + PlainPath(from) + "."};
    }
    // Over the old file, for a caller that can put it back. part is told of each piece and says whether to go on.
    Error WriteInPlace(const std::string& path, const Bytes& data, const std::function<bool(size_t)>& part) {
        const std::string name = PlainPath(path);
        uint32_t handle = 0;
        int32_t s = OpenHandle(&Rfsv32::Replace, path, handle);
        // Refused, the old file is still whole.
        if (s == plp::errInUse || s == plp::errAccessDenied) return MakeError(s, name);
        const bool open = s == plp::errNone;
        for (size_t at = 0; at < data.size() && s == plp::errNone;) {
            const Bytes piece(data.begin() + long(at), data.begin() + long(std::min<size_t>(data.size(), at + Rfsv32::readChunk)));
            s = AskStatus([&](auto done) { host.rfsv.WritePart(handle, piece, done); });
            at += piece.size();
            if (s == plp::errNone && (!part(piece.size()) || Cancelled())) s = plp::errCancelled;
        }
        if (open) {
            const int32_t closing = AskStatus([&](auto done) { host.rfsv.CloseHandle(handle, done); });
            if (s == plp::errNone) s = closing;
        }
        if (s == plp::errNone) return {};
        return {s == plp::errDisconnected ? ErrorCode::uncertain : ErrorCode::incomplete, name, s, false,
                "The file was being written over the old one and may be cut short."};
    }
    // Removes a file this session made and couldn't finish, and says in e when it may still be there.
    Error TakeAway(const std::string& made, Error e) {
        const std::string left = "Part of the file may still be on the Psion as " + PlainPath(made) + ".";
        if (lost) {
            e.message += " " + left;
            return e;
        }
        const int32_t gone = Remove(made);
        if (gone != plp::errNone && gone != plp::errNotFound)
            return {gone == plp::errDisconnected ? ErrorCode::uncertain : ErrorCode::incomplete, e.path, gone, false, left};
        if (e.code == ErrorCode::uncertain) {
            e.code = ErrorCode::failed;  // it's known after all: nothing of it is there
            e.retrySafe = true;
            e.message = "The Psion's answer was lost, so the file wasn't written.";
        }
        return e;
    }
    void CloseHandle(uint32_t handle) {
        if (!lost) AskStatus([&](auto done) { host.rfsv.CloseHandle(handle, done); });
    }

    // begun is set once the folder is open, so an error after it means part of a listing.
    int32_t ReadFolder(const std::string& path, std::vector<DirEntry>& entries, bool& begun) {
        uint32_t handle = 0;
        int32_t s = OpenHandle(&Rfsv32::OpenDir, path, handle);
        if (s != plp::errNone) return s;
        begun = true;
        while (s == plp::errNone) {
            if (Cancelled() && !shielded) {
                s = plp::errCancelled;
                break;
            }
            struct Part {
                std::vector<DirEntry> entries;
                bool whole{true};
            } part;
            s = Ask([&](std::function<void(int32_t, Part)> done) {
                host.rfsv.ReadDir(handle, [done](int32_t status, std::vector<DirEntry> e, bool whole) {
                    done(status, Part{std::move(e), whole});
                });
            }, part);
            if (s == plp::errNone && (!part.whole || part.entries.empty())) s = plp::errCorrupt;
            entries.insert(entries.end(), part.entries.begin(), part.entries.end());
        }
        CloseHandle(handle);
        return s == plp::errEof ? plp::errNone : s;
    }

    // An entry by its full path.
    int32_t Find(const std::string& epoc, DirEntry& out) {
        std::vector<DirEntry> entries;
        bool begun = false;
        const int32_t s = ReadFolder(ParentOf(epoc), entries, begun);
        const std::string name = Fold(LeafOf(epoc));
        for (const auto& e : entries)
            if (Fold(e.name) == name) {
                out = e;
                return lost ? plp::errDisconnected : plp::errNone;
            }
        return s == plp::errNone ? plp::errNotFound : s;
    }

    // take answers false to stop, which reads as errCancelled.
    template <class Take>
    int32_t ReadParts(const std::string& epoc, Take take) {
        uint32_t handle = 0;
        int32_t s = OpenHandle(&Rfsv32::OpenRead, epoc, handle);
        if (s != plp::errNone) return s;
        for (;;) {
            if (Cancelled() && !shielded) {
                s = plp::errCancelled;
                break;
            }
            Bytes part;
            s = Ask([&](auto done) { host.rfsv.ReadPart(handle, done); }, part);
            if (s != plp::errNone || part.empty()) break;
            if (!take(part)) {
                s = plp::errCancelled;
                break;
            }
        }
        CloseHandle(handle);
        return s == plp::errEof ? plp::errNone : s;
    }

    // ---- Errors and checks

    Error MakeError(int32_t status, const std::string& path, bool changing = false, bool again = true) const {
        Error e;
        if (status == plp::errNone) return e;
        e.path = path;
        e.native = status;
        e.code = CodeFor(status);
        e.message = status == plp::errCancelled ? "Cancelled." : plp::ErrorText(status);
        if (status != plp::errDisconnected) return e;
        if (changing) {
            e.code = ErrorCode::uncertain;
            e.retrySafe = again;
            e.message = "The Psion's answer was lost, so this may or may not have been done.";
        } else if (lost) {
            e.code = lostWhy;
            if (lostWhy == ErrorCode::timedOut) e.message = "The Psion stopped answering.";
            if (lostWhy == ErrorCode::cancelled) e.message = "Cancelled. The Psion didn't answer in time, so the link was closed.";
        }
        return e;
    }
    static Error Stopped(const std::string& path) { return {ErrorCode::cancelled, path, 0, true, "Stopped."}; }

    // The EPOC path, once the card is known to be the one the caller means.
    Error Check(const Path& path, std::string& epoc) {
        if (!EpocPath(path, epoc)) {
            Error e = MakeError(errBadName, path.path);
            e.native = 0;
            return e;
        }
        if (path.media.empty()) return {};
        Rfsv32::DriveInfo d;
        const int32_t s = Info(epoc[0], d);
        if (lost || s == plp::errCancelled) return MakeError(s, path.path);
        if (s != plp::errNone || MediaToken(d) != path.media)
            return {ErrorCode::changed, path.path, s, false, "Another card is in the Psion."};
        return {};
    }

    template <class Start>
    Error Change(const Path& path, bool again, Start start) {
        std::string epoc;
        Error e = Check(path, epoc);
        if (!e.ok()) return e;
        return MakeError(AskStatus([&](auto done) { start(epoc, done); }), path.path, true, again);
    }

    void Identify(uint32_t drives) {
        info = {};
        info.family = Family::psionEpoc;
        Rpcs::MachineInfo m;
        if (AskPrograms<Rpcs::MachineInfo>([&](auto done) { host.rpcs.GetMachineInfo(done); }, m) == plp::errNone) {
            // EPOC names every one of these machines the same, so the model stays empty.
            info.osVersion = std::to_string(m.romMajor) + "." + (m.romMinor < 10 ? "0" : "") + std::to_string(m.romMinor) +
                             "(" + std::to_string(m.romBuild) + ")";
            info.name = plp::Latin1ToUtf8(m.name);
            info.nativeType = m.type;
            if (m.uid) info.stableId = HexText(m.uid);
        }
        std::vector<DirEntry> apps;
        bool begun = false, hasAgenda = false;
        hasContacts = false;
        if (drives >> ('Z' - 'A') & 1) ReadFolder("Z:\\System\\Apps\\", apps, begun);
        for (const auto& a : apps) {
            if (Fold(a.name) == "contacts") hasContacts = true;
            if (Fold(a.name) == "agenda") hasAgenda = true;
        }
        hasContacts = options.hasContacts.value_or(hasContacts);
        const bool writes = !ReadOnly();
        capabilities = {};
        capabilities.readOnly = ReadOnly();
        capabilities.files = capabilities.backup = true;
        capabilities.restore = capabilities.installPackages = writes;
        if (writes) capabilities.packageTypes = {"sis"};
        if (hasContacts) capabilities.pim.push_back({PimKind::contacts, writes, writes, true, "contacts"});
        if (hasAgenda)
            for (const PimKind kind : {PimKind::calendar, PimKind::tasks})
                capabilities.pim.push_back({kind, writes, writes, true, "agenda"});
    }

    Link& link;
    // One of the two carries the bytes: port with a link of the session's own, line with the caller's.
    SerialLink* const port{nullptr};
    PsionLine* const line{nullptr};
    const PsionOptions options;
    const std::unique_ptr<plp::Host> own;
    plp::Host& host;
    std::function<void(bool)> channels;  // host's hooks from before
    std::function<bool(const std::string&, const Bytes&)> permitted;
    Bytes out;             // taken from the link's queue, not yet by the line
    bool opened{false};    // Open is over, so a lost link stays lost
    bool lost{false}, stopped{false};
    bool closed{false};    // the caller's link is gone too
    ErrorCode lostWhy{ErrorCode::none};
    bool shielded{false};  // a cancel waits until the job is over
    bool hasContacts{false};
};

}  // namespace

bool PsionOnlyReads(const std::string& server, const Bytes& m) {
    if (server == "SYS$RFSV") {
        switch (plp::GetU16(m, 0)) {
            case Rfsv32::closeHandle: case Rfsv32::openDir: case Rfsv32::readDir: case Rfsv32::getDriveList:
            case Rfsv32::driveInfo: case Rfsv32::readFile: case Rfsv32::seekFile: case Rfsv32::att:
            case Rfsv32::modified: case Rfsv32::pathTest:
                return true;
            case Rfsv32::openFile:
                return m.size() >= 8 && (plp::GetU32(m, 4) & ~uint32_t(Rfsv32::shareReaders | Rfsv32::shareAny)) == 0;
            default: return false;
        }
    }
    if (server != "SYS$RPCS" || m.empty()) return false;
    switch (m[0]) {
        case Rpcs::queryNcp: case Rpcs::queryDrive: case Rpcs::queryProgram: case Rpcs::getUniqueId:
        case Rpcs::getOwnerInfo: case Rpcs::getMachineType: case Rpcs::getCommandLine: case Rpcs::getMachineInfo:
            return true;
        default: return false;
    }
}

namespace {
Result<std::unique_ptr<Session>> Opened(std::unique_ptr<PsionSession> session) {
    Result<std::unique_ptr<Session>> r;
    r.error = session->Open();
    if (r.ok()) r.value = std::move(session);
    return r;
}
}  // namespace

Result<std::unique_ptr<Session>> OpenPsion(SerialLink& link, const PsionOptions& options) {
    return Opened(std::make_unique<PsionSession>(link, options));
}

Result<std::unique_ptr<Session>> OpenPsion(plp::Host& host, PsionLine& line, const PsionOptions& options) {
    return Opened(std::make_unique<PsionSession>(host, line, options));
}

}  // namespace frondDevice
