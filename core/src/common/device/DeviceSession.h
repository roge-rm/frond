#ifndef FROND_DEVICE_SESSION_H
#define FROND_DEVICE_SESSION_H

// One open device. Calls block and belong on the thread that opened the session, one at a time; Cancel, Usable
// and the link's Wake and Close work from any thread. Nothing else runs between calls, so an open session with
// nothing to do has to be given time with Idle.
//
// Calls answer with an Error and throw nothing of their own. The caller's callbacks mustn't throw: nothing here catches
// it, and it would cut through a request the device still has to answer.
//
// A read-only session is refused every changing call here, before an adapter sees it. An adapter also has to hold
// back changing requests where its bytes leave (as the Psion's does in Ncp::permit), so its jobs can't make one.

#include <atomic>
#include <thread>

#include "DeviceDatabases.h"
#include "DeviceError.h"
#include "DeviceFiles.h"
#include "DeviceInfo.h"
#include "DeviceJobs.h"

namespace frondDevice {

enum class Access { readOnly, readWrite };

class Session {
   public:
    virtual ~Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    const DeviceInfo& Info() const { return info; }
    const Capabilities& Can() const { return capabilities; }
    bool ReadOnly() const { return access == Access::readOnly; }
    // False once the link is lost, or after a cancel or timeout the device didn't answer in time. It stays that
    // way: open a new session.
    bool Usable() const { return usable; }

    // Ends the running call with cancelled, once the device's answer in hand is in or its time is up, and every call
    // after it until ClearCancel. An organiser sync that has begun to write finishes first, except on Windows Mobile,
    // which stops between two answers and finishes the next time.
    void Cancel();
    void ClearCancel() { cancelled = false; }

    // Keeps the link alive for ms: call it over and over while there's nothing to do.
    Error Idle(int ms);

    // Volumes that are there and card slots that are empty.
    Result<std::vector<Volume>> Volumes();
    // Every entry of a folder. A listing that didn't reach its end is incomplete, with what did come.
    Result<std::vector<Entry>> List(const Path& folder);
    Result<Entry> Stat(const Path& path);
    // The bytes read. sink runs with parts of at most a few KB.
    Result<uint64_t> Read(const Path& file, const Sink& sink);
    // The bytes written. A stopped write leaves nothing behind, or answers incomplete.
    Result<uint64_t> Write(const Path& file, WriteMode mode, const Source& source);
    // Makes the folder and any missing above it.
    Error MakeFolder(const Path& folder);
    // Within the volume. to is a path there; a name that's taken is refused.
    Error Rename(const Path& from, const std::string& to);
    // A file or an empty folder.
    Error Remove(const Path& path);
    Error SetAttributes(const Path& path, uint32_t set, uint32_t clear);
    // Microseconds since 1970, as in Entry.
    Error SetModified(const Path& path, int64_t modified);

    // The device's own databases. rom picks between those built in and those in memory.
    Result<std::vector<Database>> Databases();
    // One of them, with its size and count.
    Result<Database> FindDatabase(const std::string& name, bool rom = false);
    // The whole database as a PDB or PRC file. sink only runs once all of it was read.
    Result<uint64_t> ExportDatabase(const std::string& name, bool rom, const Sink& sink);
    // The report says what was changed. A stopped install leaves the old database, or answers uncertain or incomplete
    // and names what's there.
    Result<JobReport> InstallDatabase(const DatabaseInstall& install, const JobControl& control = {});
    Error RemoveDatabase(const std::string& name);

    Result<JobReport> Backup(const BackupRequest& request, const JobControl& control = {});
    Result<JobReport> Restore(const RestoreRequest& request, const JobControl& control = {});
    Result<StagedPackage> Stage(const Package& package, const JobControl& control = {});
    Result<JobReport> Install(const Package& package, const JobControl& control = {});
    // Reads and merges, and changes neither the device nor the profile's records.
    Result<JobReport> PreviewSync(const SyncRequest& request, const JobControl& control = {});
    Result<JobReport> Sync(const SyncRequest& request, const JobControl& control = {});

   protected:
    explicit Session(Access access) : access(access), owner(std::this_thread::get_id()) { capabilities.readOnly = ReadOnly(); }

    // The adapter's side. Each runs with the session free, usable and allowed to do it, and paths checked for shape.
    virtual void DoWake() = 0;  // any thread: ends the link's current wait
    virtual Error DoIdle(int ms) = 0;
    virtual Result<std::vector<Volume>> DoVolumes();
    virtual Result<std::vector<Entry>> DoList(const Path& folder);
    virtual Result<Entry> DoStat(const Path& path);
    virtual Result<uint64_t> DoRead(const Path& file, const Sink& sink);
    virtual Result<uint64_t> DoWrite(const Path& file, WriteMode mode, const Source& source);
    virtual Error DoMakeFolder(const Path& folder);
    virtual Error DoRename(const Path& from, const Path& to);
    virtual Error DoRemove(const Path& path);
    virtual Error DoSetAttributes(const Path& path, uint32_t set, uint32_t clear);
    virtual Error DoSetModified(const Path& path, int64_t modified);
    virtual Result<std::vector<Database>> DoDatabases();
    virtual Result<Database> DoFindDatabase(const std::string& name, bool rom);
    virtual Result<uint64_t> DoExportDatabase(const std::string& name, bool rom, const Sink& sink);
    virtual Result<JobReport> DoInstallDatabase(const DatabaseInstall& install, const JobControl& control);
    virtual Error DoRemoveDatabase(const std::string& name);
    virtual Result<JobReport> DoBackup(const BackupRequest& request, const JobControl& control);
    virtual Result<JobReport> DoRestore(const RestoreRequest& request, const JobControl& control);
    virtual Result<StagedPackage> DoStage(const Package& package, const JobControl& control);
    virtual Result<JobReport> DoInstall(const Package& package, const JobControl& control);
    virtual Result<JobReport> DoPreviewSync(const SyncRequest& request, const JobControl& control);
    virtual Result<JobReport> DoSync(const SyncRequest& request, const JobControl& control);

    bool Cancelled() const { return cancelled; }
    void SetUnusable() { usable = false; }
    // The request's rules and the caller's answers. The adapter adds wait.
    static frondSync::SyncJudge JudgeFor(const SyncRequest& request, const JobControl& control);
    // The kinds a sync answers for, one receipt each.
    std::vector<PimKind> SyncKinds(const SyncRequest& request) const;

    DeviceInfo info;
    Capabilities capabilities;
    bool choicesAlone{false};  // a choice's id says what it was made on, so it needs no preview's token

   private:
    Error CheckSync(const SyncRequest& request, bool preview) const;
    enum class Kind { reads, changes };
    template <class R, class Call>
    R Run(Kind kind, const std::vector<const Path*>& paths, Call call);

    const Access access;
    const std::thread::id owner;
    std::atomic<bool> usable{true}, cancelled{false};
    bool running{false};
};

}  // namespace frondDevice

#endif
