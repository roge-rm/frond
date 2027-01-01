#include "DeviceSession.h"

#include <algorithm>

namespace frondDevice {

const char* ErrorCodeName(ErrorCode code) {
    switch (code) {
        case ErrorCode::none: return "none";
        case ErrorCode::disconnected: return "disconnected";
        case ErrorCode::busy: return "busy";
        case ErrorCode::locked: return "locked";
        case ErrorCode::refused: return "refused";
        case ErrorCode::unsupported: return "unsupported";
        case ErrorCode::timedOut: return "timed-out";
        case ErrorCode::badData: return "bad-data";
        case ErrorCode::cancelled: return "cancelled";
        case ErrorCode::changed: return "changed";
        case ErrorCode::notFound: return "not-found";
        case ErrorCode::alreadyExists: return "already-exists";
        case ErrorCode::noSpace: return "no-space";
        case ErrorCode::incomplete: return "incomplete";
        case ErrorCode::uncertain: return "uncertain";
        case ErrorCode::failed: return "failed";
    }
    return "failed";
}

namespace {
void Put(Error& out, Error error) { out = std::move(error); }
template <class T>
void Put(Result<T>& out, Error error) { out.error = std::move(error); }

// Absolute, with no empty, . or .. parts and no slash at the end.
bool GoodPath(const Path& p) {
    if (p.volume.empty() || p.path.empty() || p.path[0] != '/' || p.path.find('\0') != std::string::npos) return false;
    if (p.path == "/") return true;
    for (size_t start = 1; start <= p.path.size();) {
        const size_t end = std::min(p.path.find('/', start), p.path.size());
        const std::string part = p.path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    return true;
}

Error Unsupported() { return {ErrorCode::unsupported, {}, 0, true, "This device can't do that."}; }
Error Refused(const std::string& path, const std::string& why) { return {ErrorCode::refused, path, 0, true, why}; }
}  // namespace

template <class R, class Call>
R Session::Run(Kind kind, const std::vector<const Path*>& paths, Call call) {
    R result{};
    if (std::this_thread::get_id() != owner) {
        Put(result, {ErrorCode::busy, {}, 0, true, "The session belongs to another thread."});
        return result;
    }
    if (running) {
        Put(result, {ErrorCode::busy, {}, 0, true, "The session is in use."});
        return result;
    }
    const std::string path = paths.empty() ? std::string() : paths[0]->path;
    if (kind == Kind::changes && ReadOnly()) {
        Put(result, Refused(path, "This session is read-only."));
        return result;
    }
    for (const Path* p : paths)
        if (!GoodPath(*p)) {
            Put(result, Refused(p->path, "That isn't a full path on the device."));
            return result;
        }
    if (!usable) {
        Put(result, {ErrorCode::disconnected, path, 0, true, "The link to the device is gone."});
        return result;
    }
    if (cancelled) {
        Put(result, {ErrorCode::cancelled, path, 0, true, "Cancelled."});
        return result;
    }
    struct Busy {
        bool& flag;
        explicit Busy(bool& flag) : flag(flag) { flag = true; }
        ~Busy() { flag = false; }
    } busy(running);
    return call();
}

void Session::Cancel() {
    cancelled = true;
    DoWake();
}

Error Session::Idle(int ms) {
    return Run<Error>(Kind::reads, {}, [&] { return DoIdle(ms); });
}
Result<std::vector<Volume>> Session::Volumes() {
    return Run<Result<std::vector<Volume>>>(Kind::reads, {}, [&] { return DoVolumes(); });
}
Result<std::vector<Entry>> Session::List(const Path& folder) {
    return Run<Result<std::vector<Entry>>>(Kind::reads, {&folder}, [&] { return DoList(folder); });
}
Result<Entry> Session::Stat(const Path& path) {
    return Run<Result<Entry>>(Kind::reads, {&path}, [&] { return DoStat(path); });
}
Result<uint64_t> Session::Read(const Path& file, const Sink& sink) {
    return Run<Result<uint64_t>>(Kind::reads, {&file}, [&] { return DoRead(file, sink); });
}
Result<uint64_t> Session::Write(const Path& file, WriteMode mode, const Source& source) {
    return Run<Result<uint64_t>>(Kind::changes, {&file}, [&] { return DoWrite(file, mode, source); });
}
Error Session::MakeFolder(const Path& folder) {
    return Run<Error>(Kind::changes, {&folder}, [&] { return DoMakeFolder(folder); });
}
Error Session::Rename(const Path& from, const std::string& to) {
    const Path target{from.volume, to, from.media};
    return Run<Error>(Kind::changes, {&from, &target}, [&] {
        if (from.path == "/" || to == "/") return Refused("/", "A volume's root can't be renamed.");
        return DoRename(from, target);
    });
}
Error Session::Remove(const Path& path) {
    return Run<Error>(Kind::changes, {&path}, [&] {
        return path.path == "/" ? Refused("/", "A volume's root can't be removed.") : DoRemove(path);
    });
}
Error Session::SetAttributes(const Path& path, uint32_t set, uint32_t clear) {
    return Run<Error>(Kind::changes, {&path}, [&] { return DoSetAttributes(path, set, clear); });
}
Error Session::SetModified(const Path& path, int64_t modified) {
    return Run<Error>(Kind::changes, {&path}, [&] { return DoSetModified(path, modified); });
}
Result<std::vector<Database>> Session::Databases() {
    return Run<Result<std::vector<Database>>>(Kind::reads, {}, [&] { return DoDatabases(); });
}
Result<Database> Session::FindDatabase(const std::string& name, bool rom) {
    return Run<Result<Database>>(Kind::reads, {}, [&] { return DoFindDatabase(name, rom); });
}
Result<uint64_t> Session::ExportDatabase(const std::string& name, bool rom, const Sink& sink) {
    return Run<Result<uint64_t>>(Kind::reads, {}, [&] { return DoExportDatabase(name, rom, sink); });
}
Result<JobReport> Session::InstallDatabase(const DatabaseInstall& install, const JobControl& control) {
    return Run<Result<JobReport>>(Kind::changes, {}, [&] { return DoInstallDatabase(install, control); });
}
Error Session::RemoveDatabase(const std::string& name) {
    return Run<Error>(Kind::changes, {}, [&] { return DoRemoveDatabase(name); });
}
Result<JobReport> Session::Backup(const BackupRequest& request, const JobControl& control) {
    BackupRequest allowed = request;
    if (ReadOnly()) allowed.closePrograms = false;
    return Run<Result<JobReport>>(Kind::reads, {}, [&] { return DoBackup(allowed, control); });
}
Result<JobReport> Session::Restore(const RestoreRequest& request, const JobControl& control) {
    return Run<Result<JobReport>>(Kind::changes, {}, [&] { return DoRestore(request, control); });
}
Result<StagedPackage> Session::Stage(const Package& package, const JobControl& control) {
    return Run<Result<StagedPackage>>(Kind::changes, {}, [&] { return DoStage(package, control); });
}
Result<JobReport> Session::Install(const Package& package, const JobControl& control) {
    return Run<Result<JobReport>>(Kind::changes, {}, [&] { return DoInstall(package, control); });
}
Result<JobReport> Session::PreviewSync(const SyncRequest& request, const JobControl& control) {
    return Run<Result<JobReport>>(Kind::reads, {}, [&] {
        if (Error e = CheckSync(request, true); !e.ok()) return Result<JobReport>{std::move(e), {}};
        return DoPreviewSync(request, control);
    });
}
Result<JobReport> Session::Sync(const SyncRequest& request, const JobControl& control) {
    return Run<Result<JobReport>>(Kind::changes, {}, [&] {
        if (Error e = CheckSync(request, false); !e.ok()) return Result<JobReport>{std::move(e), {}};
        return DoSync(request, control);
    });
}

// What's wrong with a request itself, before anything is read.
Error Session::CheckSync(const SyncRequest& request, bool preview) const {
    if (!preview && !request.decisions.empty() && !request.expected && !choicesAlone)
        return Refused({}, "Decisions made on a preview need that preview's token.");
    std::map<std::string, std::vector<PimKind>> stores;
    for (const auto& p : capabilities.pim)
        if (!p.store.empty()) stores[p.store].push_back(p.kind);
    std::string why;
    for (const auto& [store, kinds] : stores)
        if (!frondSync::SyncRulesAgree(request.rules, kinds, why)) return Refused({}, why);
    return {};
}

frondSync::SyncJudge Session::JudgeFor(const SyncRequest& request, const JobControl& control) {
    frondSync::SyncJudge judge;
    judge.rules = request.rules;
    judge.previewAll = request.previewAll;
    judge.askAllRemovals = request.askAllRemovals;
    judge.decisions = request.decisions;
    judge.decide = control.decide;
    judge.decideMatch = control.decideMatch;
    judge.decideRemovals = control.decideRemovals;
    return judge;
}

std::vector<PimKind> Session::SyncKinds(const SyncRequest& request) const {
    std::vector<PimKind> kinds;
    for (const auto& p : capabilities.pim) kinds.push_back(p.kind);
    for (const auto& [kind, rule] : request.rules)
        if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end()) kinds.push_back(kind);
    return kinds;
}

Result<std::vector<Volume>> Session::DoVolumes() { return {Unsupported(), {}}; }
Result<std::vector<Entry>> Session::DoList(const Path&) { return {Unsupported(), {}}; }
Result<Entry> Session::DoStat(const Path&) { return {Unsupported(), {}}; }
Result<uint64_t> Session::DoRead(const Path&, const Sink&) { return {Unsupported(), {}}; }
Result<uint64_t> Session::DoWrite(const Path&, WriteMode, const Source&) { return {Unsupported(), {}}; }
Error Session::DoMakeFolder(const Path&) { return Unsupported(); }
Error Session::DoRename(const Path&, const Path&) { return Unsupported(); }
Error Session::DoRemove(const Path&) { return Unsupported(); }
Error Session::DoSetAttributes(const Path&, uint32_t, uint32_t) { return Unsupported(); }
Error Session::DoSetModified(const Path&, int64_t) { return Unsupported(); }
Result<std::vector<Database>> Session::DoDatabases() { return {Unsupported(), {}}; }
Result<Database> Session::DoFindDatabase(const std::string&, bool) { return {Unsupported(), {}}; }
Result<uint64_t> Session::DoExportDatabase(const std::string&, bool, const Sink&) { return {Unsupported(), {}}; }
Result<JobReport> Session::DoInstallDatabase(const DatabaseInstall&, const JobControl&) { return {Unsupported(), {}}; }
Error Session::DoRemoveDatabase(const std::string&) { return Unsupported(); }
Result<JobReport> Session::DoBackup(const BackupRequest&, const JobControl&) { return {Unsupported(), {}}; }
Result<JobReport> Session::DoRestore(const RestoreRequest&, const JobControl&) { return {Unsupported(), {}}; }
Result<StagedPackage> Session::DoStage(const Package&, const JobControl&) { return {Unsupported(), {}}; }
Result<JobReport> Session::DoInstall(const Package&, const JobControl&) { return {Unsupported(), {}}; }
Result<JobReport> Session::DoPreviewSync(const SyncRequest&, const JobControl&) { return {Unsupported(), {}}; }
Result<JobReport> Session::DoSync(const SyncRequest&, const JobControl&) { return {Unsupported(), {}}; }

}  // namespace frondDevice
