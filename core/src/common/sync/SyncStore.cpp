#include "SyncStore.h"
#include "PhoneWaits.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <random>
#include <tuple>
#include <utility>

#include "PwiNote.h"
#include "Sha256.h"
#include "vendor/sqlite/sqlite3.h"

namespace fs = std::filesystem;

namespace frondSync {

std::string DefaultSyncRoot() {
#if defined(_WIN32)
    if (const char* appData = std::getenv("APPDATA"); appData && *appData) return std::string(appData) + "\\Frond\\sync";
    return "Frond\\sync";
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME"); home && *home) return std::string(home) + "/Library/Application Support/Frond/sync";
    return "Frond/sync";
#else
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data == '/') return std::string(data) + "/frond/sync";
    if (const char* home = std::getenv("HOME"); home && *home) return std::string(home) + "/.local/share/frond/sync";
    return "frond-sync";
#endif
}

int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

namespace {

// One prepared statement; finalized when it goes.
class Query {
   public:
    Query(sqlite3* db, const char* sql) { ok = sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK; }
    ~Query() { sqlite3_finalize(stmt); }
    Query& Bind(int i, int64_t v) { return sqlite3_bind_int64(stmt, i, v), *this; }
    Query& Bind(int i, const std::string& v) { return sqlite3_bind_text(stmt, i, v.data(), int(v.size()), SQLITE_TRANSIENT), *this; }
    Query& BindBlob(int i, const Bytes& v) {
        return sqlite3_bind_blob(stmt, i, v.empty() ? "" : static_cast<const void*>(v.data()), int(v.size()), SQLITE_TRANSIENT), *this;
    }
    // A row is ready.
    bool Row() { return ok && sqlite3_step(stmt) == SQLITE_ROW; }
    // Runs to the end; false on an error.
    bool Run() {
        if (!ok) return false;
        int rc;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {}
        return rc == SQLITE_DONE;
    }
    int64_t Int(int i) { return sqlite3_column_int64(stmt, i); }
    std::string Text(int i) {
        const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt, i));
        return p ? std::string(p, size_t(sqlite3_column_bytes(stmt, i))) : std::string();
    }
    Bytes Blob(int i) {
        const auto* p = static_cast<const uint8_t*>(sqlite3_column_blob(stmt, i));
        return p ? Bytes(p, p + sqlite3_column_bytes(stmt, i)) : Bytes();
    }
    bool ok{false};

   private:
    sqlite3_stmt* stmt{nullptr};
};

bool Exec(sqlite3* db, const char* sql, std::string& error) {
    char* message = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &message) == SQLITE_OK) return true;
    error = message ? message : "SQLite error";
    sqlite3_free(message);
    return false;
}

std::string LastError(sqlite3* db) { return db ? sqlite3_errmsg(db) : "not open"; }

bool OpenDb(const fs::path& path, sqlite3*& db, std::string& error) {
    if (sqlite3_open_v2(path.string().c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        error = "Could not open " + path.string() + ": " + LastError(db);
        sqlite3_close_v2(db);
        db = nullptr;
        return false;
    }
    sqlite3_busy_timeout(db, 5000);
    return Exec(db, "PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", error);
}

int SchemaVersion(sqlite3* db) {
    Query q(db, "PRAGMA user_version");
    return q.Row() ? int(q.Int(0)) : -1;
}

bool ExistingDb(const fs::path& path, int expected, sqlite3*& db, std::string& error) {
    if (sqlite3_open_v2(path.string().c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK ||
        sqlite3_db_config(db, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr) != SQLITE_OK) {
        error = "Could not open " + path.string() + ": " + LastError(db);
        return false;
    }
    sqlite3_busy_timeout(db, 5000);
    if (!Exec(db, "PRAGMA foreign_keys=ON", error)) return false;
    const int version = SchemaVersion(db);
    if (version == expected) return true;
    error = path.string() + (version < 0 ? " could not be read." :
                             version < expected ? " needs a database upgrade." : " is from a newer Frond.");
    return false;
}

bool Migrate(sqlite3* db, int version, const char* sql, std::string& error) {
    if (!Exec(db, "BEGIN IMMEDIATE", error)) return false;
    if ((SchemaVersion(db) >= version || Exec(db, sql, error)) && Exec(db, "COMMIT", error)) return true;
    std::string ignored;
    Exec(db, "ROLLBACK", ignored);
    return false;
}

// Copies a database as it is now, with what's still in its WAL. The caller keeps others from writing meanwhile.
bool CopyDb(const fs::path& from, const fs::path& to, std::string& error) {
    std::error_code ec;
    const fs::path part = to.string() + ".part";
    for (const char* tail : {"", "-journal", "-wal", "-shm"}) fs::remove(part.string() + tail, ec);
    sqlite3 *source = nullptr, *copy = nullptr;
    bool ok = sqlite3_open_v2(from.string().c_str(), &source, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK &&
              sqlite3_open_v2(part.string().c_str(), &copy, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK;
    if (ok) {
        auto* backup = sqlite3_backup_init(copy, "main", source, "main");
        ok = backup && sqlite3_backup_step(backup, -1) == SQLITE_DONE;
        ok = sqlite3_backup_finish(backup) == SQLITE_OK && ok;
    }
    if (ok) {
        Query check(copy, "PRAGMA quick_check(1)");
        ok = check.Row() && check.Text(0) == "ok" && SchemaVersion(copy) == SchemaVersion(source);
    }
    // A copy of its own, with no WAL beside it.
    std::string ignored;
    ok = ok && Exec(copy, "PRAGMA journal_mode=DELETE", ignored);
    ok = sqlite3_close(copy) == SQLITE_OK && ok;
    sqlite3_close(source);
    if (ok) fs::rename(part, to, ec), ok = !ec;
    if (ok) return true;
    for (const char* tail : {"", "-journal", "-wal", "-shm"}) fs::remove(part.string() + tail, ec);
    error = "The sync profile couldn't be copied before its upgrade. Nothing was changed. Check the free space.";
    return false;
}

constexpr char heldTable[] =
    "CREATE TABLE pim_held(scope TEXT NOT NULL, kind INTEGER NOT NULL, op TEXT NOT NULL, guest_id INTEGER NOT NULL CHECK(guest_id>0),"
    " client_id TEXT NOT NULL, record_id INTEGER NOT NULL, base_revision INTEGER NOT NULL, base_hash TEXT NOT NULL,"
    " hash TEXT NOT NULL, payload BLOB NOT NULL, codec TEXT NOT NULL, sync_key TEXT NOT NULL, received INTEGER NOT NULL,"
    " state TEXT NOT NULL, PRIMARY KEY(scope,guest_id));"
    "PRAGMA user_version=4;";

// To version 4, with a copy of an older profile first. Nobody else writes from the copy to the commit.
bool UpgradeToHeld(sqlite3* db, const fs::path& folder, bool made, bool& upgraded, std::string& error) {
    if (!Exec(db, "BEGIN IMMEDIATE", error)) return false;
    fs::path copy;
    const auto run = [&] {
        if (SchemaVersion(db) >= 4) return Exec(db, "COMMIT", error);
        if (!made) {
            std::error_code ec;
            copy = folder / "profile-v3.db";
            for (int n = 2; fs::exists(copy, ec); ++n) copy = folder / ("profile-v3-" + std::to_string(n) + ".db");
            if (!CopyDb(folder / "profile.db", copy, error)) return copy.clear(), false;
        }
        if (!Exec(db, heldTable, error)) return false;
        if (!made) {
            Query note(db, "INSERT INTO meta(key,value) VALUES('older_copy',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
            note.Bind(1, copy.filename().string());
            Query log(db, "INSERT INTO log(device_key,time,text) VALUES('',?,?)");
            log.Bind(1, NowSeconds()).Bind(2, "This profile was upgraded. Earlier versions of Frond can't open it any more, the old one is kept as " +
                                                  copy.filename().string() + ".");
            if (!note.Run() || !log.Run()) return error = LastError(db), false;
        }
        return Exec(db, "COMMIT", error);
    };
    if (run()) return upgraded = !copy.empty(), true;
    std::string ignored;
    Exec(db, "ROLLBACK", ignored);
    std::error_code ec;
    if (!copy.empty()) fs::remove(copy, ec);
    return false;
}

// A phone's scope is "<device>/<generation>/syncml/<store>".
bool PhoneScope(const std::string& scope, std::string& device, std::string& generation) {
    const auto store = scope.find("/syncml/");
    const auto end = store && store != std::string::npos ? scope.rfind('/', store - 1) : std::string::npos;
    if (end == std::string::npos || scope.rfind("airsync:", 0) == 0) return false;
    device = scope.substr(0, end);
    generation = scope.substr(end + 1, store - end - 1);
    return true;
}

// What's held in the profile at this path, of one device or of all. Nothing for one that can't be read.
std::vector<HeldCount> HeldAt(const fs::path& path, const std::string& deviceKey, const std::string& generation = {}) {
    std::vector<HeldCount> out;
    std::error_code ec;
    sqlite3* db = nullptr;
    if (fs::exists(path, ec) && sqlite3_open_v2(path.string().c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK) {
        sqlite3_busy_timeout(db, 5000);
        // What a phone left before it was reassigned has an older generation, and can't be decided any more.
        const auto current = [&](const std::string& device, const std::string& made) {
            return deviceKey.empty() || (device == deviceKey && made == generation);
        };
        Query q(db, "SELECT scope,kind,sum(op='add'),sum(op='edit'),sum(op='delete') FROM pim_held GROUP BY scope,kind ORDER BY scope,kind");
        while (q.Row()) {
            // Others are "airsync:<device>/<folder>".
            const auto scope = q.Text(0);
            std::string device, made;
            bool counts;
            if (PhoneScope(scope, device, made)) {
                counts = current(device, made);
            } else {
                const auto from = scope.find(':') + 1;
                device = scope.substr(from, scope.rfind('/') - from);
                counts = deviceKey.empty() || device == deviceKey;
            }
            if (counts) out.push_back({device, PimKind(q.Int(1)), unsigned(q.Int(2)), unsigned(q.Int(3)), unsigned(q.Int(4))});
        }
        // A phone's possible matches and the new records it may have aren't held rows. Each record counts once.
        std::map<std::string, std::map<int64_t, bool>> waits;  // by scope, true for a match
        const std::string unsure = "syncml-unsure:";
        Query values(db, "SELECT key,value FROM device_value WHERE key LIKE 'syncml-waiting:%' OR key LIKE 'syncml-unsure:%' ORDER BY key DESC");
        while (values.Row()) {
            const auto key = values.Text(0), value = values.Text(1);
            const bool marks = key.rfind(unsure, 0) == 0;
            auto& its = waits[key.substr(marks ? unsure.size() : sizeof phoneWaits - 1)];
            if (!marks) {
                for (const auto& w : ReadPhoneWaits(value)) its[w.record] |= !w.text.empty();
                continue;
            }
            for (size_t at = 0; at < value.size() && value != "*";) {
                const auto end = std::min(value.find(',', at), value.size());
                its.emplace(std::strtoll(value.substr(at, end - at).c_str(), nullptr, 10), false);
                at = end + 1;
            }
        }
        for (const auto& [scope, records] : waits) {
            std::string device, made;
            if (!PhoneScope(scope, device, made) || !current(device, made)) continue;
            for (const auto& [record, match] : records) {
                Query kind(db, "SELECT kind FROM pim_record WHERE id=? AND deleted=0 AND archived=0 AND NOT EXISTS"
                               "(SELECT 1 FROM pim_held WHERE scope=? AND record_id=pim_record.id)");
                kind.Bind(1, record).Bind(2, scope);
                if (!kind.Row()) continue;
                const auto which = PimKind(kind.Int(0));
                auto at = std::find_if(out.begin(), out.end(), [&](const HeldCount& h) { return h.deviceKey == device && h.kind == which; });
                if (at == out.end()) at = out.insert(at, {device, which, 0, 0, 0});
                ++(match ? at->edits : at->adds);
            }
        }
    }
    sqlite3_close_v2(db);
    return out;
}

std::string HeldText(const std::vector<HeldCount>& held, const char* what) {
    unsigned count = 0;
    for (const auto& h : held) count += h.adds + h.edits + h.removes;
    return std::to_string(count) + (count == 1 ? " change from the handheld waits" : " changes from the handheld wait") +
           " for a decision in " + what + ". Sync it and decide first.";
}

uint32_t RandomId() {
    std::random_device device;
    std::mt19937 generator(device());
    std::uniform_int_distribution<uint32_t> pick(1, 0xfffffffe);
    return pick(generator);
}


// A folder name from a profile name: letters, digits and dashes, unique under the root.
std::string FolderFor(const fs::path& root, const std::string& name) {
    std::string base;
    for (unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) base += char(c);
        else if (c >= 'A' && c <= 'Z') base += char(c + 32);
        else if (!base.empty() && base.back() != '-') base += '-';
    }
    while (!base.empty() && base.back() == '-') base.pop_back();
    if (base.empty()) base = "profile";
    if (base.size() > 40) base.resize(40);
    std::string folder = base;
    std::error_code ec;
    for (int n = 2; fs::exists(root / folder, ec); ++n) folder = base + "-" + std::to_string(n);
    return folder;
}

}  // namespace

ProfileSyncLock::~ProfileSyncLock() {
    if (fd >= 0) close(fd);
}

bool ProfileSyncLock::Acquire(const std::string& root, int64_t profileId, std::string& error) {
    if (fd >= 0) return error = "The profile lock is already held", false;
    const auto path = (fs::path(root) / (".sync-" + std::to_string(profileId) + ".lock")).string();
    fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return error = "Could not open the profile sync lock", false;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) return true;
    close(fd);
    fd = -1;
    return error = "This profile is already syncing", false;
}

SyncLibrary::SyncLibrary() = default;
SyncLibrary::~SyncLibrary() { Close(); }

void SyncLibrary::Close() {
    if (db) sqlite3_close_v2(db);
    db = nullptr;
    root.clear();
}

bool SyncLibrary::OpenExisting(const std::string& folder, std::string& error) {
    Close();
    if (!ExistingDb(fs::path(folder) / "profiles.db", 2, db, error)) {
        Close();
        return false;
    }
    root = folder;
    return true;
}

bool SyncLibrary::Open(const std::string& folder, std::string& error) {
    Close();
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) {
        error = "Could not make " + folder + ": " + ec.message();
        return false;
    }
    if (!OpenDb(fs::path(folder) / "profiles.db", db, error)) return false;
    const int version = SchemaVersion(db);
    if (version > 2) {
        error = "profiles.db is from a newer Frond.";
        Close();
        return false;
    }
    if (version < 1 && !Migrate(db, 1,
                             "CREATE TABLE IF NOT EXISTS profile(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE COLLATE NOCASE,"
                             " folder TEXT NOT NULL UNIQUE, created INTEGER NOT NULL);"
                             "CREATE TABLE IF NOT EXISTS assignment(device_key TEXT PRIMARY KEY,"
                             " profile_id INTEGER NOT NULL REFERENCES profile(id) ON DELETE CASCADE, kind TEXT NOT NULL,"
                             " user_name TEXT NOT NULL DEFAULT '', user_id INTEGER NOT NULL DEFAULT 0,"
                             " last_sync INTEGER NOT NULL DEFAULT 0, slow_next INTEGER NOT NULL DEFAULT 0);"
                             "PRAGMA user_version=1;",
                             error)) {
        Close();
        return false;
    }
    if (version < 2 &&
        !Migrate(db, 2, "ALTER TABLE assignment ADD COLUMN generation TEXT NOT NULL DEFAULT '';"
                  "UPDATE assignment SET generation=lower(hex(randomblob(16))), slow_next=1;"
                  "PRAGMA user_version=2;", error)) {
        Close();
        return false;
    }
    root = folder;
    return true;
}

std::vector<ProfileInfo> SyncLibrary::Profiles() {
    std::vector<ProfileInfo> out;
    Query q(db, "SELECT id,name,folder,created FROM profile ORDER BY name COLLATE NOCASE");
    while (q.Row()) out.push_back({q.Int(0), q.Text(1), q.Text(2), q.Int(3)});
    return out;
}

std::optional<ProfileInfo> SyncLibrary::FindProfile(int64_t id) {
    Query q(db, "SELECT id,name,folder,created FROM profile WHERE id=?");
    q.Bind(1, id);
    if (!q.Row()) return std::nullopt;
    return ProfileInfo{q.Int(0), q.Text(1), q.Text(2), q.Int(3)};
}

std::optional<ProfileInfo> SyncLibrary::FindProfile(const std::string& name) {
    Query q(db, "SELECT id,name,folder,created FROM profile WHERE name=? COLLATE NOCASE");
    q.Bind(1, name);
    if (!q.Row()) return std::nullopt;
    return ProfileInfo{q.Int(0), q.Text(1), q.Text(2), q.Int(3)};
}

std::string SyncLibrary::ProfilePath(const ProfileInfo& profile) const { return (fs::path(root) / profile.folder).string(); }

bool SyncLibrary::CreateProfile(const std::string& name, ProfileInfo& out, std::string& error) {
    if (!db) return error = "The sync folder isn't open.", false;
    if (name.empty() || name.size() > 100 || name.find('\0') != std::string::npos) return error = "Give the profile a name.", false;
    if (FindProfile(name)) return error = "There is already a profile called " + name + ".", false;
    const std::string folder = FolderFor(root, name);
    std::error_code ec;
    fs::create_directories(fs::path(root) / folder, ec);
    if (ec) return error = "Could not make the profile folder: " + ec.message(), false;
    SyncProfile profile;
    if (!profile.Open((fs::path(root) / folder).string(), error)) return false;
    // One timestamp for the row and the caller, so a check against the row matches.
    const auto created = NowSeconds();
    Query q(db, "INSERT INTO profile(name,folder,created) VALUES(?,?,?)");
    q.Bind(1, name).Bind(2, folder).Bind(3, created);
    if (!q.Run()) return error = LastError(db), false;
    out = {sqlite3_last_insert_rowid(db), name, folder, created};
    return true;
}

bool SyncLibrary::RenameProfile(int64_t id, const std::string& name, std::string& error) {
    if (name.empty() || name.size() > 100) return error = "Give the profile a name.", false;
    auto other = FindProfile(name);
    if (other && other->id != id) return error = "There is already a profile called " + name + ".", false;
    Query q(db, "UPDATE profile SET name=? WHERE id=?");
    q.Bind(1, name).Bind(2, id);
    if (!q.Run()) return error = LastError(db), false;
    if (!sqlite3_changes(db)) return error = "No such profile.", false;
    return true;
}

bool SyncLibrary::DeleteProfile(int64_t id, std::string& error, bool dropHeld) {
    ProfileSyncLock lock;
    if (!lock.Acquire(root, id, error)) return false;
    auto profile = FindProfile(id);
    if (!profile) return error = "No such profile.", false;
    if (const auto held = HeldAt(fs::path(ProfilePath(*profile)) / "profile.db", {}); !held.empty() && !dropHeld)
        return error = HeldText(held, "this profile"), false;
    Query q(db, "DELETE FROM profile WHERE id=?");
    q.Bind(1, id);
    if (!q.Run()) return error = LastError(db), false;
    std::error_code ec;
    fs::remove_all(ProfilePath(*profile), ec);
    if (ec) return error = "The profile is gone but its folder stays: " + ec.message(), false;
    return true;
}

std::optional<Assignment> SyncLibrary::FindAssignment(const std::string& deviceKey) {
    Query q(db, "SELECT device_key,profile_id,kind,user_name,user_id,last_sync,slow_next,generation FROM assignment WHERE device_key=?");
    q.Bind(1, deviceKey);
    if (!q.Row()) return std::nullopt;
    return Assignment{q.Text(0), q.Int(1), q.Text(2), q.Text(3), uint32_t(q.Int(4)), q.Int(5), q.Int(6) != 0, q.Text(7)};
}

std::vector<Assignment> SyncLibrary::Assignments() {
    std::vector<Assignment> out;
    Query q(db, "SELECT device_key,profile_id,kind,user_name,user_id,last_sync,slow_next,generation FROM assignment ORDER BY device_key");
    while (q.Row()) out.push_back({q.Text(0), q.Int(1), q.Text(2), q.Text(3), uint32_t(q.Int(4)), q.Int(5), q.Int(6) != 0, q.Text(7)});
    return out;
}

std::vector<HeldCount> SyncLibrary::Held(const std::string& deviceKey) {
    const auto assigned = FindAssignment(deviceKey);
    const auto profile = assigned ? FindProfile(assigned->profileId) : std::nullopt;
    return profile ? HeldAt(fs::path(ProfilePath(*profile)) / "profile.db", deviceKey, assigned->generation) : std::vector<HeldCount>();
}

bool SyncLibrary::Assign(const std::string& deviceKey, int64_t profileId, std::string& error, const std::string& kind, bool leaveHeld) {
    if (!FindProfile(profileId)) return error = "No such profile.", false;
    auto current = FindAssignment(deviceKey);
    if (current && current->profileId == profileId && (kind.empty() || current->kind == kind)) return true;
    if (current && current->profileId != profileId && !leaveHeld)
        if (const auto held = Held(deviceKey); !held.empty()) return error = HeldText(held, "its profile"), false;
    Assignment a = current.value_or(Assignment{});
    a.deviceKey = deviceKey;
    a.slowNext = current && (current->profileId != profileId || current->slowNext);
    if (!kind.empty()) a.kind = kind;
    a.profileId = profileId;
    return UpdateAssignment(a, error);
}

bool SyncLibrary::UpdateAssignment(const Assignment& a, std::string& error) {
    Query q(db,
            "INSERT INTO assignment(device_key,profile_id,kind,user_name,user_id,last_sync,slow_next,generation) VALUES(?,?,?,?,?,?,?,lower(hex(randomblob(16))))"
            " ON CONFLICT(device_key) DO UPDATE SET profile_id=excluded.profile_id, kind=excluded.kind,"
            " user_name=excluded.user_name, user_id=excluded.user_id, last_sync=excluded.last_sync,"
            " slow_next=CASE WHEN assignment.profile_id<>excluded.profile_id OR assignment.kind<>excluded.kind THEN 1"
            " ELSE excluded.slow_next END,"
            " generation=CASE WHEN assignment.profile_id<>excluded.profile_id OR assignment.kind<>excluded.kind"
            " THEN excluded.generation ELSE assignment.generation END");
    q.Bind(1, a.deviceKey).Bind(2, a.profileId).Bind(3, a.kind).Bind(4, a.userName).Bind(5, int64_t(a.userId)).Bind(6, a.lastSync)
        .Bind(7, a.slowNext ? 1 : 0);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncLibrary::RememberAssignmentUser(const Assignment& a, std::string& error) {
    Query q(db, "UPDATE assignment SET user_name=?,user_id=?"
                " WHERE device_key=? AND profile_id=? AND generation=?");
    q.Bind(1, a.userName).Bind(2, a.userId).Bind(3, a.deviceKey).Bind(4, a.profileId).Bind(5, a.generation);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncLibrary::FinishAssignment(const Assignment& a, std::string& error) {
    // Respect an assignment changed by the frontend during the sync.
    Query q(db, "UPDATE assignment SET user_name=?,user_id=?,last_sync=?,slow_next=0,kind=?"
                " WHERE device_key=? AND profile_id=? AND generation=?");
    q.Bind(1, a.userName).Bind(2, a.userId).Bind(3, a.lastSync).Bind(4, a.kind).Bind(5, a.deviceKey).Bind(6, a.profileId).Bind(7, a.generation);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncLibrary::Unassign(const std::string& deviceKey, std::string& error, bool leaveHeld) {
    if (!leaveHeld)
        if (const auto held = Held(deviceKey); !held.empty()) return error = HeldText(held, "its profile"), false;
    Query q(db, "DELETE FROM assignment WHERE device_key=?");
    q.Bind(1, deviceKey);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

SyncProfile::SyncProfile() = default;
SyncProfile::~SyncProfile() { Close(); }

void SyncProfile::Close() {
    if (db) sqlite3_close_v2(db);
    db = nullptr;
    pcId = 0;
    upgraded = durable = false;
}

bool SyncProfile::OpenExisting(const std::string& folder, std::string& error) {
    Close();
    if (!ExistingDb(fs::path(folder) / "profile.db", schemaVersion, db, error)) {
        Close();
        return false;
    }
    return ReadPcId(false, error);
}

bool SyncProfile::Open(const std::string& folder, std::string& error) {
    Close();
    if (!OpenDb(fs::path(folder) / "profile.db", db, error)) return false;
    const int version = SchemaVersion(db);
    if (version > schemaVersion) {
        error = "This profile is from a newer Frond.";
        Close();
        return false;
    }
    // Version 1. Later versions add their steps after this one.
    if (version < 1 &&
        !Migrate(db, 1,
              "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);"
              "CREATE TABLE IF NOT EXISTS blob(sha256 TEXT PRIMARY KEY, data BLOB NOT NULL);"
              "CREATE TABLE IF NOT EXISTS backup(device_key TEXT NOT NULL, name BLOB NOT NULL, type INTEGER NOT NULL,"
              " creator INTEGER NOT NULL, attributes INTEGER NOT NULL, version INTEGER NOT NULL, modified INTEGER NOT NULL,"
              " mod_number INTEGER NOT NULL, size INTEGER NOT NULL, sha256 TEXT NOT NULL REFERENCES blob(sha256),"
              " stored_at INTEGER NOT NULL, PRIMARY KEY(device_key, name));"
              "CREATE TABLE IF NOT EXISTS install_queue(id INTEGER PRIMARY KEY, device_key TEXT NOT NULL DEFAULT '',"
              " file_name TEXT NOT NULL, db_name BLOB NOT NULL, target TEXT NOT NULL DEFAULT 'ram',"
              " state TEXT NOT NULL DEFAULT 'queued', message TEXT NOT NULL DEFAULT '',"
              " sha256 TEXT NOT NULL REFERENCES blob(sha256), size INTEGER NOT NULL, queued_at INTEGER NOT NULL,"
              " done_at INTEGER NOT NULL DEFAULT 0);"
              "CREATE TABLE IF NOT EXISTS device_value(device_key TEXT NOT NULL, key TEXT NOT NULL, value TEXT NOT NULL,"
              " PRIMARY KEY(device_key, key));"
              "CREATE TABLE IF NOT EXISTS log(id INTEGER PRIMARY KEY, device_key TEXT NOT NULL, time INTEGER NOT NULL,"
              " text TEXT NOT NULL);"
              "CREATE INDEX IF NOT EXISTS log_device ON log(device_key, time);"
              "PRAGMA user_version=1;",
              error)) {
        Close();
        return false;
    }
    if (version < 2 &&
        !Migrate(db, 2,
              "CREATE TABLE IF NOT EXISTS pim_record(id INTEGER PRIMARY KEY, kind INTEGER NOT NULL,"
              " revision INTEGER NOT NULL, category TEXT NOT NULL, secret INTEGER NOT NULL, archived INTEGER NOT NULL,"
              " deleted INTEGER NOT NULL, payload BLOB NOT NULL);"
              "CREATE INDEX IF NOT EXISTS pim_record_kind ON pim_record(kind,deleted,id);"
              "CREATE TABLE IF NOT EXISTS pim_link(scope TEXT NOT NULL, guest_id INTEGER NOT NULL,"
              " record_id INTEGER NOT NULL REFERENCES pim_record(id), revision INTEGER NOT NULL, guest_hash TEXT NOT NULL,"
              " PRIMARY KEY(scope,guest_id), UNIQUE(scope,record_id));"
              "CREATE TABLE IF NOT EXISTS pim_pending(scope TEXT NOT NULL, record_id INTEGER NOT NULL REFERENCES pim_record(id),"
              " revision INTEGER NOT NULL, guest_hash TEXT NOT NULL, PRIMARY KEY(scope,record_id));"
              "CREATE TABLE IF NOT EXISTS pim_action(device_key TEXT NOT NULL, kind INTEGER NOT NULL,"
              " action INTEGER NOT NULL, next_action INTEGER, PRIMARY KEY(device_key,kind));"
              "PRAGMA user_version=2;",
              error)) {
        Close();
        return false;
    }
    if (version < 3 &&
        !Migrate(db, 3, "ALTER TABLE install_queue RENAME TO install_queue_old;"
                  "CREATE TABLE install_queue(id INTEGER PRIMARY KEY AUTOINCREMENT, device_key TEXT NOT NULL DEFAULT '',"
                  " file_name TEXT NOT NULL, db_name BLOB NOT NULL, target TEXT NOT NULL DEFAULT 'ram',"
                  " state TEXT NOT NULL DEFAULT 'queued', message TEXT NOT NULL DEFAULT '',"
                  " sha256 TEXT NOT NULL REFERENCES blob(sha256), size INTEGER NOT NULL, queued_at INTEGER NOT NULL,"
                  " done_at INTEGER NOT NULL DEFAULT 0);"
                  "INSERT INTO install_queue SELECT * FROM install_queue_old;"
                  "DROP TABLE install_queue_old;"
                  "PRAGMA user_version=3;", error)) {
        Close();
        return false;
    }
    if (version < 4 && !UpgradeToHeld(db, folder, version < 1, upgraded, error)) {
        Close();
        return false;
    }
    // Optional tables. Older versions can still edit the profile and invalidate undo by revision.
    if (!Exec(db,
              "CREATE TABLE IF NOT EXISTS pim_separate(a INTEGER NOT NULL REFERENCES pim_record(id),"
              " b INTEGER NOT NULL REFERENCES pim_record(id),PRIMARY KEY(a,b),CHECK(a<b));"
              "CREATE TABLE IF NOT EXISTS pim_undo_separate(a INTEGER NOT NULL, b INTEGER NOT NULL,PRIMARY KEY(a,b));"
              "CREATE TABLE IF NOT EXISTS pim_undo(id INTEGER PRIMARY KEY REFERENCES pim_record(id),"
              " revision INTEGER NOT NULL,category TEXT NOT NULL,payload BLOB NOT NULL);", error)) {
        Close();
        return false;
    }
    return ReadPcId(true, error);
}

bool SyncProfile::ReadPcId(bool allowCreate, std::string& error) {
    Query q(db, "SELECT value FROM meta WHERE key='pc_id'");
    if (q.Row()) {
        const auto value = q.Text(0);
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, pcId);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !pcId) {
            error = "The profile has an invalid HotSync PC ID.";
            Close();
            return false;
        }
    } else {
        if (!allowCreate) {
            error = "The profile has no HotSync PC ID.";
            Close();
            return false;
        }
        pcId = RandomId();
        Query put(db, "INSERT INTO meta(key,value) VALUES('pc_id',?),('created',?)");
        put.Bind(1, std::to_string(pcId)).Bind(2, std::to_string(NowSeconds()));
        if (!put.Run()) {
            error = LastError(db);
            Close();
            return false;
        }
    }
    return true;
}

bool SyncProfile::PutBlob(const Bytes& data, std::string& sha, std::string& error) {
    sha = Sha256Hex(data.data(), data.size());
    Query q(db, "INSERT OR IGNORE INTO blob(sha256,data) VALUES(?,?)");
    q.Bind(1, sha).BindBlob(2, data);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncProfile::GetBlob(const std::string& sha, Bytes& data) {
    Query q(db, "SELECT data FROM blob WHERE sha256=?");
    q.Bind(1, sha);
    if (!q.Row()) return false;
    data = q.Blob(0);
    return Sha256Hex(data.data(), data.size()) == sha;
}

void SyncProfile::DropUnusedBlobs() {
    std::string ignored;
    Exec(db,
         "DELETE FROM blob WHERE sha256 NOT IN (SELECT sha256 FROM backup) AND sha256 NOT IN (SELECT sha256 FROM install_queue)",
         ignored);
}

bool IsRecoverySource(const std::string& source, std::string* device) {
    static const std::string marker = " / recovery ";
    const auto at = source.rfind(marker);
    if (at == std::string::npos) return false;
    if (device) *device = source.substr(0, at);
    return true;
}

std::vector<std::string> SyncProfile::BackupDevices(bool withRecovery) {
    std::vector<std::string> out;
    Query q(db, "SELECT DISTINCT device_key FROM backup ORDER BY device_key");
    while (q.Row()) if (withRecovery || !IsRecoverySource(q.Text(0))) out.push_back(q.Text(0));
    return out;
}

std::vector<RecoveryCopy> SyncProfile::RecoveryCopies(const std::string& deviceKey) {
    std::vector<RecoveryCopy> out;
    Query q(db, "SELECT device_key,MAX(stored_at) FROM backup GROUP BY device_key ORDER BY MAX(stored_at),device_key");
    while (q.Row()) {
        std::string device;
        if (IsRecoverySource(q.Text(0), &device) && device == deviceKey) out.push_back({q.Text(0), q.Int(1)});
    }
    return out;
}

std::vector<BackupEntry> SyncProfile::Backups(const std::string& deviceKey) {
    std::vector<BackupEntry> out;
    Query q(db,
            "SELECT device_key,name,type,creator,attributes,version,modified,mod_number,size,sha256,stored_at FROM backup"
            " WHERE device_key=? ORDER BY name");
    q.Bind(1, deviceKey);
    while (q.Row())
        out.push_back({q.Text(0), q.Text(1), uint32_t(q.Int(2)), uint32_t(q.Int(3)), uint16_t(q.Int(4)), uint16_t(q.Int(5)),
                       uint32_t(q.Int(6)), uint32_t(q.Int(7)), q.Int(8), q.Text(9), q.Int(10)});
    return out;
}

std::optional<BackupEntry> SyncProfile::FindBackup(const std::string& deviceKey, const std::string& name) {
    Query q(db,
            "SELECT device_key,name,type,creator,attributes,version,modified,mod_number,size,sha256,stored_at FROM backup"
            " WHERE device_key=? AND name=?");
    q.Bind(1, deviceKey).Bind(2, name);
    if (!q.Row()) return std::nullopt;
    return BackupEntry{q.Text(0), q.Text(1), uint32_t(q.Int(2)), uint32_t(q.Int(3)), uint16_t(q.Int(4)), uint16_t(q.Int(5)),
                       uint32_t(q.Int(6)), uint32_t(q.Int(7)), q.Int(8), q.Text(9), q.Int(10)};
}

bool SyncProfile::StoreBackup(const std::string& deviceKey, const PalmDb& palm, const Bytes& file, std::string& error) {
    std::string sha;
    if (!Exec(db, "BEGIN", error)) return false;
    if (!PutBlob(file, sha, error)) {
        std::string ignored;
        Exec(db, "ROLLBACK", ignored);
        return false;
    }
    Query q(db,
            "INSERT OR REPLACE INTO backup(device_key,name,type,creator,attributes,version,modified,mod_number,size,sha256,stored_at)"
            " VALUES(?,?,?,?,?,?,?,?,?,?,?)");
    q.Bind(1, deviceKey).Bind(2, palm.name).Bind(3, palm.type).Bind(4, palm.creator).Bind(5, palm.attributes).Bind(6, palm.version)
        .Bind(7, palm.modified).Bind(8, palm.modNumber).Bind(9, int64_t(file.size())).Bind(10, sha).Bind(11, NowSeconds());
    if (q.Run()) {
        DropUnusedBlobs();
        if (Exec(db, "COMMIT", error)) return true;
    } else {
        error = LastError(db);
    }
    std::string ignored;
    Exec(db, "ROLLBACK", ignored);
    return false;
}

bool SyncProfile::StoreRecovery(const std::string& source, const PalmDb& palm, const Bytes& file, std::string& error) {
    if (!Exec(db, "PRAGMA synchronous=FULL", error)) return false;
    const bool stored = StoreBackup(source, palm, file, error);
    std::string ignored;
    Exec(db, "PRAGMA synchronous=NORMAL", ignored);
    return stored;
}

bool SyncProfile::LoadBackup(const std::string& deviceKey, const std::string& name, Bytes& file) {
    auto entry = FindBackup(deviceKey, name);
    return entry && GetBlob(entry->sha256, file);
}

bool SyncProfile::DeleteBackup(const std::string& deviceKey, const std::string& name, std::string& error) {
    Query q(db, "DELETE FROM backup WHERE device_key=? AND name=?");
    q.Bind(1, deviceKey).Bind(2, name);
    if (!q.Run()) return error = LastError(db), false;
    DropUnusedBlobs();
    return true;
}

static bool HasExtension(const std::string& name, const char* extension) {
    if (name.size() <= 4) return false;
    for (size_t i = 0; i < 4; ++i) {
        const char c = name[name.size() - 4 + i];
        if ((c >= 'A' && c <= 'Z' ? char(c + 32) : c) != extension[i]) return false;
    }
    return true;
}
bool IsCabFileName(const std::string& name) { return HasExtension(name, ".cab"); }
bool IsSisFileName(const std::string& name) { return HasExtension(name, ".sis"); }
std::string InstallTarget(const std::string& name) { return IsCabFileName(name) ? "cab" : IsSisFileName(name) ? "sis" : "ram"; }

std::string SisProblem(const Bytes& file) {
    const auto word = [&](size_t at) {
        return uint32_t(file[at]) | uint32_t(file[at + 1]) << 8 | uint32_t(file[at + 2]) << 16 | uint32_t(file[at + 3]) << 24;
    };
    if (file.size() >= 16 && word(0) == 0x10201a7a) return "This .sis is for Symbian OS 9 and doesn't go on this phone.";
    if (file.size() >= 16 && word(4) == 0x1000006d && word(8) == 0x10000419) return "This .sis is for EPOC Release 5 and doesn't go on this phone.";
    if (file.size() < 100 || file.size() >= 64u << 20 || word(4) != 0x10003a12 || word(8) != 0x10000419) return "This isn't a Symbian .sis file.";
    // Bytes 16 and 17 are a CRC-16 of the rest. A signed file, with its signature's place in byte 68, is left to the phone.
    uint16_t crc = 0;
    for (size_t i = 0; i < file.size(); ++i) {
        if (i == 16 || i == 17) continue;
        crc = uint16_t(crc >> 8 | crc << 8) ^ file[i];
        crc ^= (crc & 0xff) >> 4;
        crc ^= uint16_t(crc << 12);
        crc ^= uint16_t((crc & 0xff) << 5);
    }
    if (!word(68) && crc != (word(16) & 0xffff)) return "This .sis file is damaged. Get another copy of it.";
    return {};
}

bool SyncProfile::QueueInstall(const std::string& deviceKey, const std::string& fileName, const Bytes& file, InstallItem& out,
                               std::string& error, const std::string& target) {
    if (!Exec(db, "BEGIN IMMEDIATE", error)) return false;
    if (AddInstall(deviceKey, fileName, file, out, error, target)) {
        DropUnusedBlobs();
        if (Exec(db, "COMMIT", error)) return true;
    }
    std::string ignored;
    Exec(db, "ROLLBACK", ignored);
    return false;
}

bool SyncProfile::AddInstall(const std::string& deviceKey, const std::string& fileName, const Bytes& file, InstallItem& out,
                              std::string& error, const std::string& target) {
    std::string name;
    if (target == "cab") {
        if (!IsCabFileName(fileName) || fileName.size() > 255 || fileName.find_first_of("/\\") != std::string::npos ||
            file.size() < 36 || file.size() > 64 * 1024 * 1024 ||
            !std::equal(file.begin(), file.begin() + 4, "MSCF"))
            return error = "Choose a valid Windows Mobile CAB file.", false;
        name = fileName;
    } else if (target == "sis") {
        if (!IsSisFileName(fileName) || fileName.size() > 200 || fileName.find_first_of("/\\:") != std::string::npos)
            return error = "Choose a .sis file.", false;
        error = SisProblem(file);
        if (!error.empty()) return false;
        name = fileName;
    } else {
        if (target != "ram") return error = "Installing to a card isn't done yet.", false;
        PalmDb palm;
        if (!PalmDb::Read(file, palm, error)) return false;
        name = palm.name;
    }
    std::string sha;
    if (!PutBlob(file, sha, error)) return false;
    // A newer copy of the same database for the same device replaces a queued one.
    Query drop(db, "DELETE FROM install_queue WHERE device_key=? AND db_name=? AND target=? AND state='queued'");
    drop.Bind(1, deviceKey).Bind(2, name).Bind(3, target);
    Query q(db, "INSERT INTO install_queue(device_key,file_name,db_name,target,sha256,size,queued_at) VALUES(?,?,?,?,?,?,?)");
    q.Bind(1, deviceKey).Bind(2, fileName).Bind(3, name).Bind(4, target).Bind(5, sha).Bind(6, int64_t(file.size()))
        .Bind(7, NowSeconds());
    if (!drop.Run() || !q.Run()) return error = LastError(db), false;
    out = {sqlite3_last_insert_rowid(db), deviceKey, fileName, name, target, "queued", "", sha, int64_t(file.size()), NowSeconds(), 0};
    return true;
}

int SyncProfile::QueueRestore(const std::string& fromDevice, const std::string& toDevice, std::string& error) {
    error.clear();
    if (!Exec(db, "BEGIN IMMEDIATE", error)) return -1;
    int count = 0;
    for (const auto& entry : Backups(fromDevice)) {
        if (entry.name == "Unsaved Preferences") continue;  // backed up, never restored, as Palm Desktop does
        // Copy-protected databases go back only to the device they came from.
        if ((entry.attributes & dbCopyPrevention) && fromDevice != toDevice &&
            fromDevice != toDevice + " / recovery " + entry.sha256) continue;
        Bytes file;
        InstallItem item;
        if (!GetBlob(entry.sha256, file)) {
            error = "A stored backup of " + entry.name + " is damaged.";
            break;
        }
        const auto name = entry.name + (entry.attributes & dbResource ? ".prc" : ".pdb");
        if (!AddInstall(toDevice, name, file, item, error, "ram")) break;
        ++count;
    }
    if (error.empty()) {
        DropUnusedBlobs();
        if (Exec(db, "COMMIT", error)) return count;
    }
    std::string ignored;
    Exec(db, "ROLLBACK", ignored);
    return -1;
}

namespace {
const char* installColumns =
    "SELECT id,device_key,file_name,db_name,target,state,message,sha256,size,queued_at,done_at FROM install_queue ";
}

std::vector<InstallItem> SyncProfile::InstallQueue(bool pendingOnly) {
    std::vector<InstallItem> out;
    Query q(db, (std::string(installColumns) + (pendingOnly ? "WHERE state='queued' " : "") + "ORDER BY id").c_str());
    while (q.Row())
        out.push_back({q.Int(0), q.Text(1), q.Text(2), q.Text(3), q.Text(4), q.Text(5), q.Text(6), q.Text(7), q.Int(8), q.Int(9), q.Int(10)});
    return out;
}

std::vector<InstallItem> SyncProfile::PendingInstalls(const std::string& deviceKey) {
    std::vector<InstallItem> out;
    Query q(db, (std::string(installColumns) + "WHERE state='queued' AND (device_key=? OR device_key='') ORDER BY id").c_str());
    q.Bind(1, deviceKey);
    while (q.Row())
        out.push_back({q.Int(0), q.Text(1), q.Text(2), q.Text(3), q.Text(4), q.Text(5), q.Text(6), q.Text(7), q.Int(8), q.Int(9), q.Int(10)});
    return out;
}

bool SyncProfile::LoadInstall(int64_t id, Bytes& file) {
    Query q(db, "SELECT sha256 FROM install_queue WHERE id=?");
    q.Bind(1, id);
    return q.Row() && GetBlob(q.Text(0), file);
}

bool SyncProfile::FinishInstall(int64_t id, bool ok, const std::string& message) {
    Query q(db, "UPDATE install_queue SET state=?, message=?, done_at=? WHERE id=? AND state='queued'");
    q.Bind(1, std::string(ok ? "done" : "failed")).Bind(2, message).Bind(3, NowSeconds()).Bind(4, id);
    return q.Run() && sqlite3_changes(db) == 1;
}

bool SyncProfile::RemoveInstall(int64_t id, std::string& error) {
    Query q(db, "DELETE FROM install_queue WHERE id=?");
    q.Bind(1, id);
    if (!q.Run()) return error = LastError(db), false;
    DropUnusedBlobs();
    return true;
}

void SyncProfile::Log(const std::string& deviceKey, const std::string& text) {
    Query q(db, "INSERT INTO log(device_key,time,text) VALUES(?,?,?)");
    q.Bind(1, deviceKey).Bind(2, NowSeconds()).Bind(3, text);
    q.Run();
}

std::vector<SyncLogEntry> SyncProfile::LogEntries(const std::string& deviceKey, int limit) {
    std::vector<SyncLogEntry> out;
    Query q(db, "SELECT device_key,time,text FROM log WHERE device_key=? OR ?='' ORDER BY id DESC LIMIT ?");
    q.Bind(1, deviceKey).Bind(2, deviceKey).Bind(3, limit);
    while (q.Row()) out.push_back({q.Text(0), q.Int(1), q.Text(2)});
    std::reverse(out.begin(), out.end());
    return out;
}

bool SyncProfile::HotSyncUsesNetwork(const std::string& deviceKey) {
    return DeviceValue(deviceKey, "hotsync-transport") == "network";
}

bool SyncProfile::SetHotSyncNetwork(const std::string& deviceKey, bool network, std::string& error) {
    return SetDeviceValue(deviceKey, "hotsync-transport", network ? "network" : "local", &error);
}

std::string ActiveSyncFilesFolder(const std::string& profileFolder, bool create) {
    const auto folder = fs::u8path(profileFolder) / "Files";
    if (create) fs::create_directory(folder);
    if (fs::is_directory(fs::symlink_status(folder))) return folder.u8string();
    if (create) throw std::runtime_error("Couldn't open the profile Files folder.");
    return {};
}

bool SyncProfile::ActiveSyncUsesSerial(const std::string& deviceKey) {
    return DeviceValue(deviceKey, "activesync-transport") == "serial";
}

bool SyncProfile::SetActiveSyncSerial(const std::string& deviceKey, bool serial, std::string& error) {
    return SetDeviceValue(deviceKey, "activesync-transport", serial ? "serial" : "usb", &error);
}

std::string SyncProfile::ActiveSyncPairing(const std::string& deviceKey) {
    // No row pairs on the next sync; a stored empty value is a cancelled request, as before.
    Query q(db, "SELECT value FROM device_value WHERE device_key=? AND key='activesync-pair'");
    q.Bind(1, deviceKey);
    if (!q.Row()) return "requested";
    const auto value = q.Text(0);
    return value == "declined" ? std::string() : value;
}

bool SyncProfile::RequestActiveSyncPairing(const std::string& deviceKey, bool request, std::string& error) {
    if (!request && ActiveSyncPairing(deviceKey) != "requested") return true;
    return SetDeviceValue(deviceKey, "activesync-pair", request ? "requested" : "", &error);
}

bool SyncProfile::ConfirmActiveSyncPairing(const std::string& deviceKey, std::string& error) {
    return SetDeviceValue(deviceKey, "activesync-pair", "confirmed", &error);
}

bool SyncProfile::ForgetActiveSyncPairing(const std::string& deviceKey, std::string& error) {
    Query q(db, "DELETE FROM device_value WHERE device_key=? AND key='activesync-pair'");
    q.Bind(1, deviceKey);
    if (q.Run()) return true;
    error = LastError(db);
    return false;
}

bool SyncProfile::ClearConfirmedActiveSyncPairing(const std::string& deviceKey, std::string& error) {
    Query q(db, "DELETE FROM device_value WHERE device_key=? AND key='activesync-pair' AND value='confirmed'");
    q.Bind(1, deviceKey);
    if (q.Run()) return true;
    error = LastError(db);
    return false;
}

std::string SyncProfile::DeviceValue(const std::string& deviceKey, const std::string& key) {
    Query q(db, "SELECT value FROM device_value WHERE device_key=? AND key=?");
    q.Bind(1, deviceKey).Bind(2, key);
    return q.Row() ? q.Text(0) : std::string();
}

std::vector<std::string> SyncProfile::DeviceValueNames(const std::string& deviceKey, const std::string& prefix, std::string& error) {
    Query q(db, "SELECT key FROM device_value WHERE device_key=? AND substr(key,1,length(?))=? AND value<>'' ORDER BY key");
    q.Bind(1, deviceKey).Bind(2, prefix).Bind(3, prefix);
    std::vector<std::string> names;
    while (q.Row()) names.push_back(q.Text(0));
    if (sqlite3_errcode(db) != SQLITE_DONE) error = LastError(db);
    return names;
}

bool SyncProfile::HasDeviceValue(const std::string& deviceKey, const std::string& key) {
    Query q(db, "SELECT 1 FROM device_value WHERE device_key=? AND key=?");
    q.Bind(1, deviceKey).Bind(2, key);
    return q.Row();
}

std::optional<std::string> SyncProfile::LatestDeviceValue(const std::string& prefix, const std::string& key) {
    // Every save gives the row a new, higher rowid.
    Query q(db, "SELECT value FROM device_value WHERE key=? AND substr(device_key,1,length(?))=? ORDER BY rowid DESC LIMIT 1");
    q.Bind(1, key).Bind(2, prefix).Bind(3, prefix);
    if (!q.Row()) return std::nullopt;
    return q.Text(0);
}

bool SyncProfile::SetDeviceValue(const std::string& deviceKey, const std::string& key, const std::string& value,
                                 std::string* error) {
    Query q(db, "INSERT OR REPLACE INTO device_value(device_key,key,value) VALUES(?,?,?)");
    q.Bind(1, deviceKey).Bind(2, key).Bind(3, value);
    if (q.Run()) return true;
    if (error) *error = LastError(db);
    return false;
}

namespace {

void PutPimPart(Bytes& out, const uint8_t* data, size_t size) {
    for (int shift : {24, 16, 8, 0}) out.push_back(uint8_t(size >> shift));
    if (size) out.insert(out.end(), data, data + size);
}

void PutPimPart(Bytes& out, const std::string& value) {
    PutPimPart(out, reinterpret_cast<const uint8_t*>(value.data()), value.size());
}

// Each entry is a kind byte followed by a length-prefixed key and value.
Bytes PimPayload(const PimRecord& record) {
    Bytes out;
    for (const auto& field : record.fields) {
        out.push_back(0);
        PutPimPart(out, field.first);
        PutPimPart(out, field.second);
    }
    for (const auto& field : record.extras) {
        out.push_back(1);
        PutPimPart(out, field.first);
        PutPimPart(out, field.second.data(), field.second.size());
    }
    return out;
}

bool ReadPimPayload(const Bytes& data, PimRecord& record) {
    size_t pos = 0;
    auto take = [&](Bytes& part) {
        if (data.size() - pos < 4) return false;
        size_t count = 0;
        for (int i = 0; i < 4; ++i) count = (count << 8) | data[pos++];
        if (count > data.size() - pos) return false;
        part.assign(data.begin() + pos, data.begin() + pos + count);
        pos += count;
        return true;
    };
    while (pos < data.size()) {
        const uint8_t kind = data[pos++];
        Bytes key, value;
        if (kind > 1 || !take(key) || !take(value) || key.empty()) return false;
        std::string name(key.begin(), key.end());
        if (kind) record.extras.emplace(std::move(name), std::move(value));
        else record.fields.emplace(std::move(name), std::string(value.begin(), value.end()));
    }
    return true;
}

std::optional<PimRecord> ReadPimRecord(Query& q) {
    const int64_t kind = q.Int(1);
    if (kind < 0 || kind > int(PimKind::memos)) return std::nullopt;
    PimRecord r;
    r.id = q.Int(0);
    r.kind = PimKind(kind);
    r.revision = q.Int(2);
    r.category = q.Text(3);
    r.secret = q.Int(4) != 0;
    r.archived = q.Int(5) != 0;
    r.deleted = q.Int(6) != 0;
    if (!ReadPimPayload(q.Blob(7), r)) return std::nullopt;
    return r;
}

}  // namespace

std::vector<PimRecord> SyncProfile::PimRecords(PimKind kind, bool includeDeleted) {
    std::vector<PimRecord> records;
    std::string error;
    ReadPimRecords(kind, includeDeleted, records, error);
    return records;
}

bool SyncProfile::ReadPimRecords(PimKind kind, bool includeDeleted, std::vector<PimRecord>& records, std::string& error) {
    Query q(db, "SELECT id,kind,revision,category,secret,archived,deleted,payload FROM pim_record"
                " WHERE kind=? AND (deleted=0 OR ?) ORDER BY id");
    q.Bind(1, int(kind)).Bind(2, includeDeleted ? 1 : 0);
    std::vector<PimRecord> result;
    while (q.Row()) {
        auto r = ReadPimRecord(q);
        if (!r) return error = "Invalid record in the sync profile", false;
        result.push_back(std::move(*r));
    }
    if (sqlite3_errcode(db) != SQLITE_DONE) return error = LastError(db), false;
    records = std::move(result);
    return true;
}

std::optional<PimRecord> SyncProfile::FindPimRecord(int64_t id) {
    Query q(db, "SELECT id,kind,revision,category,secret,archived,deleted,payload FROM pim_record WHERE id=?");
    q.Bind(1, id);
    return q.Row() ? ReadPimRecord(q) : std::nullopt;
}

bool SyncProfile::SavePimRecord(PimRecord& r, std::string& error) {
    const bool existing = r.id > 0;
    Query q(db, existing
        ? "UPDATE pim_record SET category=?,secret=?,archived=?,deleted=?,payload=?,revision=revision+1"
          " WHERE kind=? AND id=? AND revision=? RETURNING id,revision"
        : "INSERT INTO pim_record(category,secret,archived,deleted,payload,kind,revision)"
          " VALUES(?,?,?,?,?,?,1) RETURNING id,revision");
    q.Bind(1, r.category).Bind(2, r.secret ? 1 : 0).Bind(3, r.archived ? 1 : 0)
        .Bind(4, r.deleted ? 1 : 0).BindBlob(5, PimPayload(r)).Bind(6, int(r.kind));
    if (existing) q.Bind(7, r.id).Bind(8, r.revision);
    if (!q.Row()) {
        error = existing && sqlite3_errcode(db) == SQLITE_DONE ? pimRecordChanged : LastError(db);
        return false;
    }
    const int64_t id = q.Int(0), revision = q.Int(1);
    if (!q.Run()) return error = LastError(db), false;
    r.id = id;
    r.revision = revision;
    return true;
}

bool SyncProfile::DeletePimRecord(int64_t id, int64_t revision, std::string& error) {
    Query q(db, "UPDATE pim_record SET deleted=1, revision=revision+1 WHERE id=? AND revision=? AND deleted=0");
    q.Bind(1, id).Bind(2, revision);
    if (!q.Run()) return error = LastError(db), false;
    if (sqlite3_changes(db) == 0) return error = pimRecordChanged, false;
    return true;
}

bool SyncProfile::KeepSeparate(int64_t a, int64_t b, std::string& error) {
    Query q(db, "INSERT INTO pim_separate(a,b) VALUES(?,?) ON CONFLICT(a,b) DO NOTHING");
    q.Bind(1, std::min(a, b)).Bind(2, std::max(a, b));
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

namespace {
using RecordPair = std::pair<int64_t, int64_t>;

bool Identical(const PimRecord& a, const PimRecord& b) {
    return a.kind == b.kind && a.category == b.category && a.fields == b.fields && a.extras == b.extras;
}

// Additional clues for entries whose title changed. Only used to suggest a pair for review.
std::vector<std::string> DuplicateKeys(const PimRecord& r) {
    auto keys = PimMatchKeys(r);
    const auto field = [&](const char* key) {
        const auto it = r.fields.find(key);
        return it == r.fields.end() ? std::string() : it->second;
    };
    const auto note = field("note");
    if (note.size() >= 24) keys.push_back("note:" + note);
    if (r.kind == PimKind::contacts && !field("birthday").empty() && !field("street").empty())
        keys.push_back("home:" + field("birthday") + "\n" + field("street"));
    if (r.kind == PimKind::calendar && !field("startTime").empty() && !field("date").empty() && !field("location").empty())
        keys.push_back("where:" + field("date") + "/" + field("startTime") + "/" + field("location"));
    if (r.kind == PimKind::memos) {
        const auto text = field("text");
        const auto line = text.find('\n');
        if (line != text.npos && text.size() - line > 24) keys.push_back("body:" + text.substr(line + 1));
    }
    return keys;
}

struct DuplicateState {
    std::set<RecordPair> separate;
    std::set<int64_t> pending;

    bool Read(sqlite3* db, std::string& error) {
        Query pairs(db, "SELECT a,b FROM pim_separate");
        while (pairs.Row()) separate.emplace(pairs.Int(0), pairs.Int(1));
        if (sqlite3_errcode(db) != SQLITE_DONE) return error = LastError(db), false;
        Query busy(db, "SELECT record_id,'' FROM pim_pending UNION ALL SELECT record_id,"
                       " CASE WHEN op='add' AND record_id>0 THEN base_hash ELSE '' END FROM pim_held");
        while (busy.Row()) {
            pending.insert(busy.Int(0));
            // A held AirSync add can have several possible matches.
            const auto ids = busy.Text(1);
            const auto end = ids.data() + ids.size();
            bool second = false;
            for (auto at = ids.data(); at < end;) {
                if (*at == '|' && !second) {
                    second = true;
                    ++at;
                    continue;
                }
                int64_t id;
                const auto n = std::from_chars(at, end, id);
                if (n.ec != std::errc() || (n.ptr != end && *n.ptr != ',' && *n.ptr != '|')) return error = "Invalid pending record.", false;
                pending.insert(id);
                if (n.ptr == end) break;
                at = n.ptr + (*n.ptr == ',');
            }
        }
        if (sqlite3_errcode(db) != SQLITE_DONE) return error = LastError(db), false;
        return true;
    }
    bool Eligible(const PimRecord& r) const {
        return !r.secret && !r.deleted && !r.archived && !pending.count(r.id);
    }
    bool Apart(int64_t a, int64_t b) const { return separate.count(std::minmax(a, b)); }
};

bool UndoReady(sqlite3* db, const DuplicateState& state, bool& ready, std::string& error) {
    Query q(db, "SELECT u.id,u.revision=r.revision AND NOT r.secret AND NOT r.archived"
                " FROM pim_undo u LEFT JOIN pim_record r ON u.id=r.id");
    ready = false;
    while (q.Row()) {
        ready = q.Int(1) && !state.pending.count(q.Int(0));
        if (!ready) return true;
    }
    if (sqlite3_errcode(db) != SQLITE_DONE) return error = LastError(db), false;
    return true;
}

template <class Work>
bool EditDuplicates(SyncProfile& profile, std::string& error, Work work) {
    if (!profile.BeginPimChange(error, true)) return false;
    struct Guard {
        SyncProfile& profile;
        bool done{false};
        ~Guard() { if (!done) profile.RollBackPimChange(); }
    } guard{profile};
    guard.done = work() && profile.CommitPimChange(error);
    return guard.done;
}
}  // namespace

bool SyncProfile::FindDuplicates(std::vector<PimDuplicate>& pairs, bool& canUndo, std::string& error,
                                 bool* more, size_t skip) {
    pairs.clear();
    canUndo = false;
    if (more) *more = false;
    DuplicateState state;
    if (!state.Read(db, error) || !UndoReady(db, state, canUndo, error)) return false;
    // Many people may share a business number. Copy only one page, including any attachments.
    size_t bytes = 0;
    const auto size = [](const PimRecord& r) {
        size_t n = r.category.size();
        for (const auto& [key, value] : r.fields) n += 96 + key.size() + value.size();
        for (const auto& [key, value] : r.extras) n += 96 + key.size() + value.size();
        return n;
    };
    const auto emitPair = [&](const PimRecord& a, const PimRecord& b, bool exact) {
        if (skip) {
            --skip;
            return true;
        }
        bytes += size(a) + size(b);
        if (pairs.size() >= 100 || (!pairs.empty() && bytes > 8 * 1024 * 1024)) {
            if (more) *more = true;
            return false;
        }
        pairs.push_back({a, b, exact});
        return true;
    };
    const auto less = [](const PimRecord* a, const PimRecord* b) {
        return std::tie(a->category, a->fields, a->extras) < std::tie(b->category, b->fields, b->extras);
    };
    for (bool exact : {true, false}) {
        for (auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos}) {
            std::vector<PimRecord> records;
            if (!ReadPimRecords(kind, false, records, error)) return false;
            struct Group {
                const PimRecord* first;
                std::set<int64_t> excluded;
            };
            std::map<const PimRecord*, std::vector<Group>, decltype(less)> groups(less);
            std::map<std::string, std::vector<const PimRecord*>> index;
            for (const auto& r : records) {
                if (!state.Eligible(r)) continue;
                auto& matches = groups[&r];
                auto group = std::find_if(matches.begin(), matches.end(),
                                          [&](const Group& g) { return !g.excluded.count(r.id); });
                if (group == matches.end()) {
                    matches.push_back({&r, {}});
                    group = std::prev(matches.end());
                }
                // Exclusions apply to the whole batch, including records merged into the same survivor.
                for (auto i = state.separate.lower_bound({r.id, 0}); i != state.separate.end() && i->first == r.id; ++i)
                    group->excluded.insert(i->second);
                if (group->first != &r) {
                    if (exact && !emitPair(*group->first, r, true)) return true;
                    continue;
                }
                if (exact) continue;
                std::set<int64_t> seen;
                for (const auto& key : DuplicateKeys(r)) {
                    auto& previous = index[key];
                    for (const auto* a : previous) {
                        if (a == &r || !seen.insert(a->id).second || state.Apart(a->id, r.id) || Identical(*a, r)) continue;
                        if (!emitPair(*a, r, false)) return true;
                    }
                    previous.push_back(&r);
                }
            }
        }
    }
    return true;
}

bool SyncProfile::ResolveDuplicates(const std::vector<PimDuplicate>& pairs, bool keepSeparate, std::string& error) {
    if (pairs.empty()) return error = "Choose a pair of records.", false;
    return EditDuplicates(*this, error, [&] {
        DuplicateState state;
        if (!state.Read(db, error)) return false;
        std::map<int64_t, PimRecord> winners;
        std::map<int64_t, int64_t> losers;
        for (const auto& pair : pairs) {
            const auto a = FindPimRecord(pair.a.id), b = FindPimRecord(pair.b.id);
            if (!a || !b || a->kind != b->kind || a->id == b->id || a->revision != pair.a.revision ||
                b->revision != pair.b.revision || !state.Eligible(*a) || !state.Eligible(*b) || state.Apart(a->id, b->id) ||
                pair.exact != Identical(*a, *b) || (!pair.exact && pairs.size() > 1))
                return error = pimRecordChanged, false;
            if (!pair.exact) {
                const auto first = DuplicateKeys(*a), second = DuplicateKeys(*b);
                if (std::none_of(first.begin(), first.end(), [&](const auto& key) {
                        return std::find(second.begin(), second.end(), key) != second.end();
                    })) return error = pimRecordChanged, false;
            }
            if (keepSeparate) {
                if (!KeepSeparate(a->id, b->id, error)) return false;
                continue;
            }
            if (losers.count(a->id) || winners.count(b->id) || !losers.emplace(b->id, a->id).second)
                return error = pimRecordChanged, false;
            auto& winner = winners.emplace(a->id, *a).first->second;
            if (winner.category.empty()) winner.category = b->category;
            for (const auto& [key, value] : b->fields)
                if (winner.fields[key].empty()) winner.fields[key] = value;
            for (const auto& [key, value] : b->extras)
                if (!winner.extras.count(key) || (key != noteTextField && winner.extras[key].empty()))
                    winner.extras[key] = value;
        }
        if (keepSeparate) return true;
        if (!Exec(db, "DELETE FROM pim_undo; DELETE FROM pim_undo_separate;", error)) return false;
        // A pair kept separate must stay separate even when one of them is folded into a third record.
        const auto survivor = [&](int64_t id) { return losers.count(id) ? losers.at(id) : id; };
        for (const auto& [a, b] : state.separate) {
            if (!losers.count(a) && !losers.count(b)) continue;
            if (survivor(a) == survivor(b)) return error = pimRecordChanged, false;
            const auto left = std::min(survivor(a), survivor(b)), right = std::max(survivor(a), survivor(b));
            if (state.Apart(left, right)) continue;
            if (!KeepSeparate(left, right, error)) return false;
            Query inherited(db, "INSERT OR IGNORE INTO pim_undo_separate VALUES(?,?)");
            inherited.Bind(1, left).Bind(2, right);
            if (!inherited.Run()) return error = LastError(db), false;
        }
        const auto backup = [&](int64_t id, bool changed) {
            Query copy(db, "INSERT INTO pim_undo SELECT id,revision+?,category,payload FROM pim_record WHERE id=?");
            copy.Bind(1, changed).Bind(2, id);
            if (!copy.Run() || sqlite3_changes(db) != 1) return error = LastError(db), false;
            return true;
        };
        for (auto& [id, winner] : winners) {
            const bool changed = !pairs.front().exact;
            if (!backup(id, changed) || (changed && !SavePimRecord(winner, error))) return false;
        }
        for (const auto& pair : pairs) {
            if (!backup(pair.b.id, true)) return false;
            const auto& extras = winners.at(pair.a.id).extras;
            auto removed = FindPimRecord(pair.b.id);
            if (!removed) return error = pimRecordChanged, false;
            // A deleted memo must never remove the surviving memo's file on the next sync.
            if (removed->kind == PimKind::memos && removed->extras.count(noteFileField) &&
                extras.count(noteFileField) && extras.at(noteFileField) == removed->extras.at(noteFileField)) {
                removed->extras.erase(noteFileField);
                removed->extras.erase(noteTextField);
                removed->deleted = true;
                if (!SavePimRecord(*removed, error)) return false;
            } else if (!DeletePimRecord(pair.b.id, pair.b.revision, error)) return false;
        }
        return true;
    });
}

bool SyncProfile::UndoDuplicates(std::string& error) {
    return EditDuplicates(*this, error, [&] {
        DuplicateState state;
        bool ready;
        if (!state.Read(db, error) || !UndoReady(db, state, ready, error)) return false;
        if (!ready) return error = "The merged records have changed. Scan for duplicates again.", false;
        return Exec(db, "UPDATE pim_record SET (category,payload)=(SELECT category,payload FROM pim_undo WHERE id=pim_record.id),"
                        " deleted=0,revision=revision+1 WHERE id IN (SELECT id FROM pim_undo);"
                        "DELETE FROM pim_separate WHERE (a,b) IN (SELECT a,b FROM pim_undo_separate);"
                        "DELETE FROM pim_undo_separate; DELETE FROM pim_undo;", error);
    });
}

PimAction SyncProfile::GetPimAction(const std::string& deviceKey, PimKind kind) {
    Query q(db, "SELECT coalesce(next_action,action) FROM pim_action WHERE device_key=? AND kind=?");
    q.Bind(1, deviceKey).Bind(2, int(kind));
    if (!q.Row() || q.Int(0) < 0 || q.Int(0) > int(PimAction::skip)) return PimAction::synchronize;
    return PimAction(q.Int(0));
}

bool SyncProfile::PimActionChosen(const std::string& deviceKey, PimKind kind) {
    Query q(db, "SELECT 1 FROM pim_action WHERE device_key=? AND kind=?");
    q.Bind(1, deviceKey).Bind(2, int(kind));
    return q.Row();
}

bool SyncProfile::SetPimAction(const std::string& deviceKey, PimKind kind, PimAction action, std::string& error) {
    const bool once = action == PimAction::desktopOverwrites || action == PimAction::handheldOverwrites;
    Query q(db, once ?
        "INSERT INTO pim_action(device_key,kind,action,next_action) VALUES(?,?,0,?)"
        " ON CONFLICT(device_key,kind) DO UPDATE SET next_action=excluded.next_action" :
        "INSERT INTO pim_action(device_key,kind,action) VALUES(?,?,?)"
        " ON CONFLICT(device_key,kind) DO UPDATE SET action=excluded.action,next_action=NULL");
    q.Bind(1, deviceKey).Bind(2, int(kind)).Bind(3, int(action));
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncProfile::FinishPimAction(const std::string& deviceKey, PimKind kind, PimAction action, std::string& error) {
    if (action != PimAction::desktopOverwrites && action != PimAction::handheldOverwrites) return true;
    Query q(db, "UPDATE pim_action SET next_action=NULL WHERE device_key=? AND kind=? AND next_action=?");
    q.Bind(1, deviceKey).Bind(2, int(kind)).Bind(3, int(action));
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

std::vector<PimLink> SyncProfile::PimLinks(const std::string& scope, std::string& error) {
    Query q(db, "SELECT guest_id,record_id,revision,guest_hash FROM pim_link WHERE scope=?");
    q.Bind(1, scope);
    std::vector<PimLink> links;
    while (q.Row()) links.push_back({uint32_t(q.Int(0)), q.Int(1), q.Int(2), q.Text(3)});
    if (sqlite3_errcode(db) != SQLITE_DONE) error = LastError(db);
    return links;
}

bool SyncProfile::SavePimLink(const std::string& scope, const PimLink& link, std::string& error) {
    Query q(db, "INSERT INTO pim_link(scope,guest_id,record_id,revision,guest_hash) VALUES(?,?,?,?,?)"
                " ON CONFLICT(scope,guest_id) DO UPDATE SET record_id=excluded.record_id,revision=excluded.revision,"
                " guest_hash=excluded.guest_hash");
    q.Bind(1, scope).Bind(2, link.guestId).Bind(3, link.recordId).Bind(4, link.revision).Bind(5, link.guestHash);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncProfile::RemovePimLink(const std::string& scope, uint32_t guestId, std::string& error) {
    Query q(db, "DELETE FROM pim_link WHERE scope=? AND guest_id=?");
    q.Bind(1, scope).Bind(2, guestId);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

std::vector<PimPending> SyncProfile::PendingPimWrites(const std::string& scope, std::string& error) {
    Query q(db, "SELECT record_id,revision,guest_hash FROM pim_pending WHERE scope=?");
    q.Bind(1, scope);
    std::vector<PimPending> pending;
    while (q.Row()) pending.push_back({q.Int(0), q.Int(1), q.Text(2)});
    if (sqlite3_errcode(db) != SQLITE_DONE) error = LastError(db);
    return pending;
}

bool SyncProfile::SetPendingPimWrite(const std::string& scope, const PimPending& pending, std::string& error) {
    Query q(db, "INSERT INTO pim_pending(scope,record_id,revision,guest_hash) VALUES(?,?,?,?)"
                " ON CONFLICT(scope,record_id) DO UPDATE SET revision=excluded.revision,guest_hash=excluded.guest_hash");
    q.Bind(1, scope).Bind(2, pending.recordId).Bind(3, pending.revision).Bind(4, pending.guestHash);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncProfile::ClearPendingPimWrite(const std::string& scope, int64_t id, std::string& error) {
    Query q(db, "DELETE FROM pim_pending WHERE scope=? AND record_id=?");
    q.Bind(1, scope).Bind(2, id);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncProfile::AdvanceMagicCapCheckpoint(const std::string& scope, const std::string& previous,
                                             std::string& next, std::string& error) {
    Query get(db, "SELECT COALESCE((SELECT value FROM meta WHERE key=?),''),lower(hex(randomblob(16)))");
    get.Bind(1, scope);
    if (!get.Row()) return error = LastError(db), false;
    const auto stored = get.Text(0);
    if (!stored.empty() && stored != previous) {
        error = "The Magic Cap session predates the profile's last sync. Open the latest session or use a new profile.";
        return false;
    }
    next = get.Text(1);
    Query put(db, "INSERT INTO meta(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    put.Bind(1, scope).Bind(2, next);
    if (!put.Run()) return error = LastError(db), false;
    return true;
}

std::string SyncProfile::OlderCopy() {
    Query q(db, "SELECT value FROM meta WHERE key='older_copy'");
    return q.Row() ? q.Text(0) : std::string();
}

std::string SyncProfile::UpgradeNote() {
    return upgraded ? "The sync profile was upgraded. Earlier versions of Frond can't open it any more, the old one is kept as " +
                          OlderCopy() + "." : std::string();
}

constexpr const char* heldOps[] = {"add", "edit", "delete"};

std::vector<PimHeld> SyncProfile::HeldChanges(const std::string& scope, std::string& error) {
    Query q(db, "SELECT kind,op,guest_id,client_id,record_id,base_revision,base_hash,hash,payload,codec,sync_key,received"
                " FROM pim_held WHERE scope=? ORDER BY received,guest_id");
    q.Bind(1, scope);
    std::vector<PimHeld> out;
    while (q.Row()) {
        const auto op = q.Text(1);
        const auto known = std::find(std::begin(heldOps), std::end(heldOps), op);
        if (known == std::end(heldOps) || q.Int(0) < 0 || q.Int(0) > int(PimKind::memos)) return error = "Invalid held change in the sync profile", out;
        out.push_back({PimKind(q.Int(0)), PimHeld::Op(known - heldOps), q.Int(2), q.Text(3), q.Int(4), q.Int(5), q.Text(6),
                       q.Text(7), q.Blob(8), q.Text(9), q.Text(10), q.Int(11)});
    }
    if (sqlite3_errcode(db) != SQLITE_DONE) error = LastError(db);
    return out;
}

bool SyncProfile::SaveHeldChange(const std::string& scope, const PimHeld& h, std::string& error) {
    Query q(db, "INSERT INTO pim_held(scope,kind,op,guest_id,client_id,record_id,base_revision,base_hash,hash,payload,codec,"
                "sync_key,received,state) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,'held') ON CONFLICT(scope,guest_id) DO UPDATE SET"
                " op=excluded.op,client_id=excluded.client_id,record_id=excluded.record_id,base_revision=excluded.base_revision,"
                "base_hash=excluded.base_hash,hash=excluded.hash,payload=excluded.payload,codec=excluded.codec,"
                "sync_key=excluded.sync_key,received=excluded.received,state=excluded.state");
    q.Bind(1, scope).Bind(2, int(h.kind)).Bind(3, heldOps[int(h.op)]).Bind(4, h.guestId).Bind(5, h.clientId).Bind(6, h.recordId)
        .Bind(7, h.baseRevision).Bind(8, h.baseHash).Bind(9, h.hash).BindBlob(10, h.payload).Bind(11, h.codec).Bind(12, h.syncKey)
        .Bind(13, h.received);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncProfile::RemoveHeldChange(const std::string& scope, int64_t guestId, std::string& error) {
    Query q(db, "DELETE FROM pim_held WHERE scope=? AND guest_id=?");
    q.Bind(1, scope).Bind(2, guestId);
    if (!q.Run()) return error = LastError(db), false;
    return true;
}

bool SyncProfile::ReservePimRecord(PimKind kind, PimRecord& record, std::string& error) {
    record = {};
    record.kind = kind;
    record.deleted = true;
    return SavePimRecord(record, error);
}

// The pragma does nothing inside a transaction.
bool SyncProfile::BeginPimChange(std::string& error, bool onDisk) {
    if (onDisk && !Exec(db, "PRAGMA synchronous=FULL", error)) return false;
    durable = onDisk;
    if (Exec(db, "BEGIN IMMEDIATE", error)) return true;
    std::string ignored;
    if (std::exchange(durable, false)) Exec(db, "PRAGMA synchronous=NORMAL", ignored);
    return false;
}
bool SyncProfile::CommitPimChange(std::string& error) {
    if (!Exec(db, "COMMIT", error)) return false;
    std::string ignored;
    if (std::exchange(durable, false)) Exec(db, "PRAGMA synchronous=NORMAL", ignored);
    return true;
}
void SyncProfile::RollBackPimChange() {
    std::string ignored;
    Exec(db, "ROLLBACK", ignored);
    if (std::exchange(durable, false)) Exec(db, "PRAGMA synchronous=NORMAL", ignored);
}

}  // namespace frondSync
