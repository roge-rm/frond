#ifndef FROND_SYNC_STORE_H
#define FROND_SYNC_STORE_H

// The sync manager's storage, the same files on every platform. A root folder holds
// profiles.db (the profiles and which device syncs to which) and one folder per profile with
// its profile.db (backups, the install queue, per-device sync state and the log). Text is
// UTF-8 except Palm database names, which are kept as the handheld's bytes; times are UTC
// seconds since 1970. No host paths are stored, so a root or a profile folder can move to
// another computer or phone. Each object is used from one thread at a time.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "PalmDb.h"
#include "PimRecord.h"

struct sqlite3;

namespace frondSync {

struct ProfileInfo {
    int64_t id{0};
    std::string name;
    std::string folder;  // folder name under the root
    int64_t created{0};
};

// One handheld. Palm devices are keyed by "palm:" and the machine key the frontend gives, or
// by the Palm user ID and name when it gives none.
struct Assignment {
    std::string deviceKey;
    int64_t profileId{0};
    std::string kind{"palm"};  // palm or winmo
    std::string userName;
    uint32_t userId{0};
    int64_t lastSync{0};
    bool slowNext{false};  // the next sync is a slow one (moved to another profile)
    std::string generation;  // changes when the device leaves this assignment
};

// Serializes guest syncs and profile deletion across frontend and core processes.
class ProfileSyncLock {
   public:
    ProfileSyncLock() = default;
    ~ProfileSyncLock();
    ProfileSyncLock(const ProfileSyncLock&) = delete;
    ProfileSyncLock& operator=(const ProfileSyncLock&) = delete;

    bool Acquire(const std::string& root, int64_t profileId, std::string& error);

   private:
    int fd{-1};
};

// How many changes wait in a profile, of one kind from one device.
struct HeldCount {
    std::string deviceKey;
    PimKind kind{PimKind::contacts};
    unsigned adds{0}, edits{0}, removes{0};
};

class SyncLibrary {
   public:
    SyncLibrary();
    ~SyncLibrary();
    SyncLibrary(const SyncLibrary&) = delete;
    SyncLibrary& operator=(const SyncLibrary&) = delete;

    // Opens or makes root/profiles.db, making the root folder too.
    bool Open(const std::string& root, std::string& error);
    // Requires a current database. Skips creation, journal changes and upgrades.
    bool OpenExisting(const std::string& root, std::string& error);
    void Close();
    const std::string& Root() const { return root; }

    std::vector<ProfileInfo> Profiles();
    std::optional<ProfileInfo> FindProfile(int64_t id);
    std::optional<ProfileInfo> FindProfile(const std::string& name);
    // A new profile and its folder. Names are unique, compared without case.
    bool CreateProfile(const std::string& name, ProfileInfo& out, std::string& error);
    bool RenameProfile(int64_t id, const std::string& name, std::string& error);
    // Deletes the profile, its folder and its assignments. Refused while it has held changes, unless dropHeld is set.
    bool DeleteProfile(int64_t id, std::string& error, bool dropHeld = false);
    // The folder's full path.
    std::string ProfilePath(const ProfileInfo& profile) const;

    std::optional<Assignment> FindAssignment(const std::string& deviceKey);
    std::vector<Assignment> Assignments();
    // Changes from this device that wait in the profile it's assigned to, see PimHeld. With a phone that includes
    // possible matches, as edits, and new records it may have already, as adds.
    std::vector<HeldCount> Held(const std::string& deviceKey);
    // Assigns or moves a device. Moving it to another profile makes its next sync slow. Moving it is refused while it
    // has held changes, unless leaveHeld is set. They stay in the old profile then, and so does Unassign's.
    bool Assign(const std::string& deviceKey, int64_t profileId, std::string& error, const std::string& kind = {},
                bool leaveHeld = false);
    bool UpdateAssignment(const Assignment& assignment, std::string& error);
    bool RememberAssignmentUser(const Assignment& assignment, std::string& error);
    bool FinishAssignment(const Assignment& assignment, std::string& error);
    bool Unassign(const std::string& deviceKey, std::string& error, bool leaveHeld = false);

   private:
    std::string root;
    sqlite3* db{nullptr};
};

struct BackupEntry {
    std::string deviceKey;
    std::string name;
    uint32_t type{0}, creator{0};
    uint16_t attributes{0}, version{0};
    uint32_t modified{0}, modNumber{0};  // the handheld's, Palm seconds
    int64_t size{0};
    std::string sha256;
    int64_t storedAt{0};
};

struct RecoveryCopy {
    std::string source;  // the key to give Backups, LoadBackup and QueueRestore
    int64_t storedAt{0};
};

// True for a recovery source; device gets the key of the device it belongs to.
bool IsRecoverySource(const std::string& source, std::string* device = nullptr);

struct InstallItem {
    int64_t id{0};
    std::string deviceKey;  // empty: the next device in this profile to sync
    std::string fileName;   // as given, for showing
    std::string dbName;
    std::string target{"ram"};  // ram for Palm databases, cab for Windows Mobile, sis for Symbian phones
    std::string state{"queued"};  // queued, done, failed
    std::string message;
    std::string sha256;
    int64_t size{0};
    int64_t queuedAt{0}, doneAt{0};
};

// The assignment kind a target installs on: palm, winmo or symbian.
inline const char* InstallTargetKind(const std::string& target) {
    return target == "cab" ? "winmo" : target == "sis" ? "symbian" : "palm";
}
// Whether a queued item applies to a device of this assignment kind. An empty kind keeps every item.
inline bool InstallItemFitsKind(const InstallItem& item, const std::string& kind) {
    if (kind.empty()) return true;
    const std::string wanted = InstallTargetKind(item.target);
    return wanted == "palm" ? kind != "winmo" && kind != "symbian" : kind == wanted;
}

struct SyncLogEntry {
    std::string deviceKey;
    int64_t time{0};
    std::string text;
};

struct PimDuplicate {
    PimRecord a, b;
    bool exact{false};
};

struct PimLink {
    uint32_t guestId{0};
    int64_t recordId{0};
    int64_t revision{0};
    std::string guestHash;
};

struct PimPending {
    int64_t recordId{0};
    int64_t revision{0};
    std::string guestHash;
};

// A change a handheld sent once that isn't in the profile yet, as it won't send it again.
struct PimHeld {
    enum class Op { add, edit, remove };
    PimKind kind{PimKind::contacts};
    Op op{Op::edit};
    // The number in the item's id on the handheld. An add has the one it was given, which is kept free for its record.
    int64_t guestId{0};
    std::string clientId{};   // the handheld's own id for an add
    int64_t recordId{0};      // for an add, 0 or the profile record it might match
    int64_t baseRevision{0};  // of the record the change was made to, 0 when that isn't known
    std::string baseHash{}, hash{};  // of the link's view and of the payload
    Bytes payload{};
    std::string codec{};  // how to read the payload
    std::string syncKey{};
    int64_t received{0};  // seconds since 1970
};

// The error of a save or deletion of a record that has another revision by now.
inline constexpr char pimRecordChanged[] = "The record changed. Open it again.";

class SyncProfile {
   public:
    static constexpr int schemaVersion = 4;

    SyncProfile();
    ~SyncProfile();
    SyncProfile(const SyncProfile&) = delete;
    SyncProfile& operator=(const SyncProfile&) = delete;

    // Opens or makes folder/profile.db. A newer schema than this build knows is refused. An older one is copied first,
    // then brought up to this one, which earlier versions of Frond can't open.
    bool Open(const std::string& folder, std::string& error);
    // Requires a current database. Skips creation, journal changes and upgrades.
    bool OpenExisting(const std::string& folder, std::string& error);
    // Once that happened, the name of the copy in the profile's folder. The profile's log says so too.
    std::string OlderCopy();
    // True when this Open did it.
    bool Upgraded() const { return upgraded; }
    // A sentence for the user about it, empty when it didn't.
    std::string UpgradeNote();
    void Close();
    bool IsOpen() const { return db; }
    // This profile's HotSync PC ID, made once at random; a handheld whose last sync PC is this
    // one can fast sync.
    uint32_t PcId() const { return pcId; }

    // Sources of stored backups. Recovery copies ("<device> / recovery <sha>") are listed only when asked for.
    std::vector<std::string> BackupDevices(bool withRecovery = false);
    // The recovery copies kept for a device, oldest first, with when each was stored.
    std::vector<RecoveryCopy> RecoveryCopies(const std::string& deviceKey);
    std::vector<BackupEntry> Backups(const std::string& deviceKey);
    std::optional<BackupEntry> FindBackup(const std::string& deviceKey, const std::string& name);
    // Stores the file form of a database as the latest backup of it from this device.
    bool StoreBackup(const std::string& deviceKey, const PalmDb& db, const Bytes& file, std::string& error);
    // Flushes the recovery backup before the guest database can be changed.
    bool StoreRecovery(const std::string& source, const PalmDb& db, const Bytes& file, std::string& error);
    bool LoadBackup(const std::string& deviceKey, const std::string& name, Bytes& file);
    bool DeleteBackup(const std::string& deviceKey, const std::string& name, std::string& error);

    // Validates and queues a Palm database or, with target "cab" or "sis", a Windows Mobile CAB or a Symbian .sis.
    bool QueueInstall(const std::string& deviceKey, const std::string& fileName, const Bytes& file, InstallItem& out,
                      std::string& error, const std::string& target = "ram");
    // Queues every backup from fromDevice for installing on toDevice, as after a hard reset.
    int QueueRestore(const std::string& fromDevice, const std::string& toDevice, std::string& error);
    std::vector<InstallItem> InstallQueue(bool pendingOnly = false);
    // Queued items for this device and for any device, oldest first.
    std::vector<InstallItem> PendingInstalls(const std::string& deviceKey);
    bool LoadInstall(int64_t id, Bytes& file);
    bool FinishInstall(int64_t id, bool ok, const std::string& message);
    bool RemoveInstall(int64_t id, std::string& error);

    std::vector<PimRecord> PimRecords(PimKind kind, bool includeDeleted = false);
    bool ReadPimRecords(PimKind kind, bool includeDeleted, std::vector<PimRecord>& records, std::string& error);
    std::optional<PimRecord> FindPimRecord(int64_t id);
    bool SavePimRecord(PimRecord& record, std::string& error);
    bool DeletePimRecord(int64_t id, int64_t revision, std::string& error);

    // Live, non-private records. Each exact group pairs the oldest with each of the others.
    // Exact pairs first. To read the next page, skip the number of pairs already read.
    bool FindDuplicates(std::vector<PimDuplicate>& pairs, bool& canUndo, std::string& error,
                        bool* more = nullptr, size_t skip = 0);
    // Hold the profile sync lock for resolve and undo. Pass the ids, revisions and exact flag from the scan.
    // Keep a, filling its missing fields from b. Only exact matches can be merged in a batch.
    bool ResolveDuplicates(const std::vector<PimDuplicate>& pairs, bool keepSeparate, std::string& error);
    bool UndoDuplicates(std::string& error);
    // Also used in the transaction that creates a separate copy during sync.
    bool KeepSeparate(int64_t a, int64_t b, std::string& error);

    PimAction GetPimAction(const std::string& deviceKey, PimKind kind);
    // Whether one was ever set for this handheld. Without that it's synchronize.
    bool PimActionChosen(const std::string& deviceKey, PimKind kind);
    // Sync and skip are defaults. Either overwrite is consumed after a successful conduit.
    bool SetPimAction(const std::string& deviceKey, PimKind kind, PimAction action, std::string& error);

    bool FinishPimAction(const std::string& deviceKey, PimKind kind, PimAction action, std::string& error);

    // Links are scoped by device, Palm user and database, since guest IDs can be reused.
    std::vector<PimLink> PimLinks(const std::string& scope, std::string& error);
    bool SavePimLink(const std::string& scope, const PimLink& link, std::string& error);
    bool RemovePimLink(const std::string& scope, uint32_t guestId, std::string& error);
    std::vector<PimPending> PendingPimWrites(const std::string& scope, std::string& error);
    bool SetPendingPimWrite(const std::string& scope, const PimPending& pending, std::string& error);
    bool ClearPendingPimWrite(const std::string& scope, int64_t recordId, std::string& error);
    bool AdvanceMagicCapCheckpoint(const std::string& scope, const std::string& previous,
                                   std::string& next, std::string& error);
    std::vector<PimHeld> HeldChanges(const std::string& scope, std::string& error);
    bool SaveHeldChange(const std::string& scope, const PimHeld& held, std::string& error);
    bool RemoveHeldChange(const std::string& scope, int64_t guestId, std::string& error);
    // An id no record has or gets, for a held add. Its record is saved over the deleted one this makes.
    bool ReservePimRecord(PimKind kind, PimRecord& record, std::string& error);

    // durable: the commit is on the disk before it returns.
    bool BeginPimChange(std::string& error, bool durable = false);
    bool CommitPimChange(std::string& error);
    void RollBackPimChange();

    void Log(const std::string& deviceKey, const std::string& text);
    std::vector<SyncLogEntry> LogEntries(const std::string& deviceKey, int limit = 100);

    bool HotSyncUsesNetwork(const std::string& deviceKey);
    bool SetHotSyncNetwork(const std::string& deviceKey, bool network, std::string& error);

    bool ActiveSyncUsesSerial(const std::string& deviceKey);
    bool SetActiveSyncSerial(const std::string& deviceKey, bool serial, std::string& error);
    // "requested" (also with nothing chosen yet), "confirmed", or empty when the user cancelled (stored as "").
    std::string ActiveSyncPairing(const std::string& deviceKey);
    bool RequestActiveSyncPairing(const std::string& deviceKey, bool request, std::string& error);
    bool ConfirmActiveSyncPairing(const std::string& deviceKey, std::string& error);
    // Back to nothing chosen, which pairs on the next sync.
    bool ForgetActiveSyncPairing(const std::string& deviceKey, std::string& error);
    bool ClearConfirmedActiveSyncPairing(const std::string& deviceKey, std::string& error);

    // Small per-device values kept between syncs (last backup time and the like).
    std::string DeviceValue(const std::string& deviceKey, const std::string& key);
    // The names that start with prefix, for a device.
    std::vector<std::string> DeviceValueNames(const std::string& deviceKey, const std::string& prefix, std::string& error);
    // Tells a value saved empty from one never saved.
    bool HasDeviceValue(const std::string& deviceKey, const std::string& key);
    // The value saved last under any device key that starts with prefix.
    std::optional<std::string> LatestDeviceValue(const std::string& prefix, const std::string& key);
    bool SetDeviceValue(const std::string& deviceKey, const std::string& key, const std::string& value,
                        std::string* error = nullptr);

   private:
    bool ReadPcId(bool allowCreate, std::string& error);
    bool AddInstall(const std::string& deviceKey, const std::string& fileName, const Bytes& file, InstallItem& out,
                    std::string& error, const std::string& target);
    bool PutBlob(const Bytes& data, std::string& sha, std::string& error);
    bool GetBlob(const std::string& sha, Bytes& data);
    void DropUnusedBlobs();

    sqlite3* db{nullptr};
    uint32_t pcId{0};
    bool upgraded{false}, durable{false};
};

int64_t NowSeconds();
// The platform data folder used when a sync root was not specified.
std::string DefaultSyncRoot();
bool IsCabFileName(const std::string& name);
bool IsSisFileName(const std::string& name);
// Why a Symbian OS 6 to 8 phone can't be given this .sis, or empty.
std::string SisProblem(const Bytes& file);
// The install queue's target for a file: cab, sis or ram.
std::string InstallTarget(const std::string& name);
std::string ActiveSyncFilesFolder(const std::string& profileFolder, bool create = false);

inline std::string MachineDeviceKey(const std::string& id) { return "machine:" + id; }

}  // namespace frondSync

#endif
