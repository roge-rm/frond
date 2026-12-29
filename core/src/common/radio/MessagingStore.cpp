#include "MessagingStore.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fcntl.h>
#include <sys/file.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include <unistd.h>
#include <utility>

#include "MmsService.h"
#include "SmsPdu.h"
#include "sync/Sha256.h"
#include "sync/vendor/sqlite/sqlite3.h"

namespace frondRadio {
namespace {

class Query {
public:
    Query(sqlite3* db, const char* sql) { sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr); }
    ~Query() { sqlite3_finalize(stmt); }
    Query& Set(int index, std::string_view text) {
        if (stmt) sqlite3_bind_text(stmt, index, text.empty() ? "" : text.data(), text.size(), SQLITE_TRANSIENT);
        return *this;
    }
    Query& Set(int index, int64_t integer) {
        if (stmt) sqlite3_bind_int64(stmt, index, integer);
        return *this;
    }
    Query& Set(int index, const std::vector<uint8_t>& bytes) {
        if (stmt) sqlite3_bind_blob(stmt, index, bytes.empty() ? static_cast<const void*>("") : bytes.data(),
                                    bytes.size(), SQLITE_TRANSIENT);
        return *this;
    }
    bool Run() { return stmt && sqlite3_step(stmt) == SQLITE_DONE; }
    bool Row() { return stmt && sqlite3_step(stmt) == SQLITE_ROW; }
    int64_t Int(int index) const { return sqlite3_column_int64(stmt, index); }
    std::string Text(int index) const {
        const auto* ptr = reinterpret_cast<const char*>(sqlite3_column_text(stmt, index));
        return ptr ? std::string(ptr, sqlite3_column_bytes(stmt, index)) : std::string{};
    }
    std::vector<uint8_t> Bytes(int index) const {
        const auto* ptr = static_cast<const uint8_t*>(sqlite3_column_blob(stmt, index));
        return ptr ? std::vector<uint8_t>(ptr, ptr + sqlite3_column_bytes(stmt, index)) : std::vector<uint8_t>{};
    }
private:
    sqlite3_stmt* stmt = nullptr;
};

bool Exec(sqlite3* db, const char* sql) {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db(db), active(Exec(db, "BEGIN IMMEDIATE")) {}
    ~Transaction() { if (active) Exec(db, "ROLLBACK"); }
    explicit operator bool() const { return active; }
    bool Commit() {
        if (!active || !Exec(db, "COMMIT")) return false;
        active = false;
        return true;
    }
private:
    sqlite3* db;
    bool active;
};

int64_t Now() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}
constexpr int64_t lifetime = 24 * 60 * 60;
constexpr int64_t maxMmsStorage = 128 * 1024 * 1024;

bool PrepareDirectory(const std::filesystem::path& path) {
    std::error_code error;
#ifdef _WIN32
    // The installation's AppData ACL is inherited by the directory.
    std::filesystem::create_directories(path, error);
    return !error && std::filesystem::is_directory(path, error);
#else
    const auto parent = path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, error);
    if (error || (mkdir(path.c_str(), 0700) != 0 && errno != EEXIST)) return false;
    const int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat info {};
    const bool safe = fstat(fd, &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == geteuid() &&
        !(info.st_mode & (S_IRWXG | S_IRWXO));
    close(fd);
    return safe;
#endif
}

MessagingRouter::Result CanSubmit(sqlite3* db, std::string_view number, MessageKind kind) {
    using Result = MessagingRouter::Result;
    Query address(db, "SELECT sms,mms FROM addresses WHERE number=?");
    if (!address.Set(1, number).Row()) return Result::UnknownNumber;
    if (!address.Int(kind == MessageKind::Sms ? 0 : 1)) return Result::Unavailable;
    Query count(db, "SELECT count(*) FROM messages WHERE recipient=? AND state=0 AND created>?");
    if (!count.Set(1, number).Set(2, Now() - lifetime).Row() || count.Int(0) >= 64)
        return Result::Unavailable;
    return Result::Accepted;
}

}

MessagingStore::MessagingStore(std::string root) : root(std::move(root)) {}
MessagingStore::~MessagingStore() {
    if (db) sqlite3_close_v2(db);
    if (ownerLock >= 0) close(ownerLock);
}

std::shared_ptr<MessagingStore> MessagingStore::Open(const std::string& root) {
    auto store = std::shared_ptr<MessagingStore>(new MessagingStore(root));
    return store->Init() ? std::move(store) : nullptr;
}

bool MessagingStore::Init() {
    if (root.empty()) return false;
    auto directory = std::filesystem::u8path(root).lexically_normal();
    if (directory.filename().empty()) directory = directory.parent_path();
    if (!PrepareDirectory(directory)) return false;
    std::error_code error;
    // Android and XDG may place app storage under a symlinked parent.
    directory = std::filesystem::canonical(directory, error);
    if (error) return false;
    root = directory.u8string();
    const auto path = (directory / "messages.sqlite").u8string();
    constexpr int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX | SQLITE_OPEN_NOFOLLOW;
    if (sqlite3_open_v2(path.c_str(), &db, flags, nullptr) != SQLITE_OK) return false;
    sqlite3_busy_timeout(db, 1000);
    return Exec(db, R"SQL(
        PRAGMA journal_mode=WAL;
        PRAGMA secure_delete=FAST;
        CREATE TABLE IF NOT EXISTS addresses(
            id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id BETWEEN 0 AND 99999),
            machine TEXT UNIQUE NOT NULL,
            number TEXT GENERATED ALWAYS AS (printf('+155501%05d',id)) STORED UNIQUE,
            sms INTEGER NOT NULL,
            mms INTEGER NOT NULL
        );
        INSERT OR IGNORE INTO addresses(id,machine,sms,mms) VALUES(0,'',1,1);
        CREATE TABLE IF NOT EXISTS messages(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            sender TEXT NOT NULL,
            recipient TEXT NOT NULL,
            kind INTEGER NOT NULL,
            text TEXT NOT NULL,
            state INTEGER NOT NULL,
            pdu BLOB NOT NULL,
            notified INTEGER NOT NULL DEFAULT 0,
            created INTEGER NOT NULL,
            transaction_id TEXT NOT NULL DEFAULT '',
            retrieval BLOB NOT NULL DEFAULT X'',
            jpeg BLOB NOT NULL DEFAULT X'',
            attachment_expired INTEGER NOT NULL DEFAULT 0,
            digest TEXT NOT NULL DEFAULT ''
        );
        CREATE INDEX IF NOT EXISTS message_recipient ON messages(recipient,state,id);
        CREATE INDEX IF NOT EXISTS message_sender ON messages(sender,id);
        CREATE UNIQUE INDEX IF NOT EXISTS mms_transaction ON messages(sender,transaction_id)
            WHERE transaction_id<>'';
    )SQL");
}

std::string MessagingStore::Register(std::string_view machine, MessagingCapabilities capabilities) {
    return Register(machine, capabilities, Registration::Force);
}

std::string MessagingStore::Register(std::string_view machine, MessagingCapabilities capabilities, Registration mode) {
    if (machine.empty() || machine.size() > 128 || machine.find('\0') != machine.npos) return {};
    const std::lock_guard lock(guard);
    Transaction transaction(db);
    if (!transaction) return {};
    Query insert(db, "INSERT INTO addresses(machine,sms,mms) SELECT ?,?,? "
                     "WHERE NOT EXISTS(SELECT 1 FROM addresses WHERE machine=?)");
    if (!insert.Set(1, machine).Set(2, capabilities.sms).Set(3, capabilities.mms).Set(4, machine).Run())
        return {};
    Query address(db, "SELECT number,sms,mms FROM addresses WHERE machine=?");
    if (!address.Set(1, machine).Row()) return {};
    auto number = address.Text(0);
    if (mode == Registration::Attach && !AcquireLocked(number)) return {};
    if (mode == Registration::Discover &&
        (address.Int(1) != capabilities.sms || address.Int(2) != capabilities.mms)) {
        // A running radio knows its capabilities better than the saved session.
        // BEGIN IMMEDIATE keeps new attachments out until this update commits.
        const int fd = LockNumber(number);
        if (fd < 0) return number;
        close(fd);
    }
    Query update(db, "UPDATE addresses SET sms=?,mms=? WHERE machine=? AND (sms<>? OR mms<>?)");
    if (!update.Set(1, capabilities.sms).Set(2, capabilities.mms).Set(3, machine)
               .Set(4, capabilities.sms).Set(5, capabilities.mms).Run())
        return {};
    Query fail(db, "UPDATE messages SET state=2 WHERE recipient=? AND state=0 "
                   "AND ((kind=0 AND ?=0) OR (kind=1 AND ?=0))");
    if (!fail.Set(1, number).Set(2, capabilities.sms).Set(3, capabilities.mms).Run()) return {};
    return transaction.Commit() ? number : std::string{};
}

bool MessagingStore::Acquire(std::string_view number) {
    const auto canonical = CanonicalNumber(number);
    if (canonical.empty() || canonical == centreNumber) return false;
    const std::lock_guard lock(guard);
    return AcquireLocked(canonical);
}

bool MessagingStore::AcquireLocked(const std::string& canonical) {
    if (ownerLock >= 0) return owner == canonical;
    const int fd = LockNumber(canonical);
    if (fd < 0) return false;
    ownerLock = fd;
    owner = canonical;
    return true;
}

int MessagingStore::LockNumber(const std::string& canonical) const {
    const auto path = std::filesystem::u8path(root) / (canonical + ".lock");
#ifdef _WIN32
    const auto fd = _wopen(path.c_str(), O_RDWR | O_CREAT | O_NOINHERIT | O_BINARY, 0600);
#else
    const auto fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
#endif
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
    close(fd);
    return -1;
}

std::vector<MessagingStore::Address> MessagingStore::Addresses() const {
    const std::lock_guard lock(guard);
    Query query(db, "SELECT machine,number,sms,mms FROM addresses WHERE id<>0 ORDER BY id");
    std::vector<Address> out;
    while (query.Row()) out.push_back({query.Text(0), query.Text(1), {query.Int(2) != 0, query.Int(3) != 0}});
    return out;
}

void MessagingStore::Expire() const {
    Query update(db, "UPDATE messages SET state=4,pdu=X'',retrieval=X'',jpeg=X'' "
                     "WHERE state IN (0,2) AND created<=?");
    update.Set(1, Now() - lifetime).Run();
    Query cleanup(db, "UPDATE messages SET pdu=X'',retrieval=X'',jpeg=X'',attachment_expired=length(jpeg)>0 "
                      "WHERE state=1 AND kind=1 AND (length(retrieval)>0 OR length(jpeg)>0) AND created<=?");
    cleanup.Set(1, Now() - lifetime).Run();
}

std::vector<MessagingStore::Message> MessagingStore::Messages(std::string_view number) const {
    const auto canonical = CanonicalNumber(number);
    const std::lock_guard lock(guard);
    Expire();
    Query query(db, "SELECT id,sender,recipient,kind,text,state,length(jpeg),attachment_expired FROM messages "
                    "WHERE sender=? OR recipient=? ORDER BY id DESC LIMIT 200");
    query.Set(1, canonical).Set(2, canonical);
    std::vector<Message> out;
    while (query.Row()) {
        out.push_back({static_cast<uint64_t>(query.Int(0)), query.Text(1), query.Text(2), query.Text(4),
                       static_cast<MessageKind>(query.Int(3)), static_cast<State>(query.Int(5)), query.Int(6) > 0, query.Int(7) != 0});
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::vector<uint8_t> MessagingStore::Attachment(uint64_t id) const {
    const std::lock_guard lock(guard);
    Expire();
    Query query(db, "SELECT jpeg FROM messages WHERE id=?");
    return query.Set(1, id).Row() ? query.Bytes(0) : std::vector<uint8_t>{};
}

bool MessagingStore::Configure(std::string_view number, MessagingCapabilities capabilities) {
    const auto canonical = CanonicalNumber(number);
    const std::lock_guard lock(guard);
    if (owner != canonical || ownerLock < 0) return false;
    Query query(db, "SELECT sms,mms FROM addresses WHERE number=?");
    return query.Set(1, canonical).Row() &&
           query.Int(0) == capabilities.sms && query.Int(1) == capabilities.mms;
}

MessagingRouter::Result MessagingStore::Submit(std::string_view destination, MessageKind kind,
                                               std::vector<uint8_t> pdu) {
    if (kind != MessageKind::Sms || pdu.size() > 176) return Result::Unavailable;
    const auto message = ReadSmsText(pdu);
    if (!message) return Result::Unavailable;
    const auto sender = CanonicalNumber(message->sender);
    const std::lock_guard lock(guard);
    if (sender.empty() || sender != owner) return Result::Unavailable;
    return SubmitSms(CanonicalNumber(destination), sender, message->text, pdu);
}

MessagingRouter::Result MessagingStore::SubmitSms(std::string_view destination, std::string_view sender,
                                                 std::string_view text, const std::vector<uint8_t>& pdu) {
    Transaction transaction(db);
    if (!transaction) return Result::Unavailable;
    Expire();
    const auto canSubmit = CanSubmit(db, destination, MessageKind::Sms);
    if (canSubmit != Result::Accepted) return canSubmit;
    Query add(db, "INSERT INTO messages(sender,recipient,kind,text,state,pdu,created) VALUES(?,?,0,?,?,?,?)");
    return add.Set(1, sender).Set(2, destination).Set(3, text).Set(4, destination == centreNumber)
              .Set(5, pdu).Set(6, Now()).Run() && transaction.Commit() ? Result::Accepted : Result::Unavailable;
}

bool MessagingStore::SendText(std::string_view recipient, std::string_view text) {
    const auto pdu = MakeSmsText(centreNumber, text);
    if (pdu.empty()) return false;
    const std::lock_guard lock(guard);
    return SubmitSms(CanonicalNumber(recipient), centreNumber, text, pdu) == Result::Accepted;
}

std::optional<MessagingRouter::Delivery> MessagingStore::Pending(std::string_view destination) const {
    const auto canonical = CanonicalNumber(destination);
    const std::lock_guard lock(guard);
    if (canonical != owner || ownerLock < 0) return {};
    Query query(db, "SELECT id,kind,pdu FROM messages WHERE recipient=? AND state=0 AND notified=0 "
                    "AND created>? ORDER BY id LIMIT 1");
    if (!query.Set(1, canonical).Set(2, Now() - lifetime).Row()) return {};
    return Delivery{static_cast<uint64_t>(query.Int(0)), static_cast<MessageKind>(query.Int(1)), query.Bytes(2)};
}

bool MessagingStore::Reject(std::string_view destination, uint64_t id) {
    const auto canonical = CanonicalNumber(destination);
    const std::lock_guard lock(guard);
    if (canonical != owner || ownerLock < 0) return false;
    Query update(db, "UPDATE messages SET state=2 WHERE recipient=? AND id=? AND state=0 "
                     "AND notified=0 AND created>?");
    return update.Set(1, canonical).Set(2, id).Set(3, Now() - lifetime).Run() && sqlite3_changes(db) == 1;
}

bool MessagingStore::Acknowledge(std::string_view destination, uint64_t id) {
    const auto canonical = CanonicalNumber(destination);
    const std::lock_guard lock(guard);
    if (canonical != owner || ownerLock < 0) return false;
    Query update(db, "UPDATE messages SET notified=1,state=CASE kind WHEN 0 THEN 1 ELSE 0 END "
                     "WHERE recipient=? AND id=? AND state=0 AND notified=0 AND created>?");
    return update.Set(1, canonical).Set(2, id).Set(3, Now() - lifetime).Run() && sqlite3_changes(db) == 1;
}

bool MessagingStore::Discard(uint64_t id) {
    const std::lock_guard lock(guard);
    Expire();
    Query update(db, "UPDATE messages SET state=3,pdu=X'',retrieval=X'',jpeg=X'',attachment_expired=0 "
                     "WHERE id=? AND state NOT IN (3,4)");
    return update.Set(1, id).Run() && sqlite3_changes(db) == 1;
}

bool MessagingStore::Retry(uint64_t id) {
    const std::lock_guard lock(guard);
    Transaction transaction(db);
    if (!transaction) return false;
    Expire();
    Query message(db, "SELECT recipient,kind FROM messages WHERE id=? AND state=2 AND notified=0");
    if (!message.Set(1, id).Row()) return false;
    if (CanSubmit(db, message.Text(0), static_cast<MessageKind>(message.Int(1))) != Result::Accepted) return false;
    Query update(db, "UPDATE messages SET state=0,created=? WHERE id=?");
    return update.Set(1, Now()).Set(2, id).Run() && transaction.Commit();
}

std::string MessagingStore::SubmitMms(std::string_view sender, std::string_view recipient,
    std::string_view txn, std::string_view subject, const std::function<MmsPayload(std::string_view)>& encode) {
    const std::lock_guard lock(guard);
    if (sender != centreNumber && sender != owner) return {};
    Transaction transaction(db);
    if (!transaction) return {};
    Expire();
    if (!txn.empty()) {
        Query existing(db, "SELECT id,recipient,digest FROM messages WHERE sender=? AND transaction_id=?");
        if (existing.Set(1, sender).Set(2, txn).Row()) {
            const auto id = std::to_string(existing.Int(0));
            if (existing.Text(1) != recipient) return {};
            const auto retrieval = encode(id).retrieval;
            return !retrieval.empty() && existing.Text(2) == frondSync::Sha256Hex(retrieval.data(), retrieval.size())
                       ? id : std::string{};
        }
    }
    if (CanSubmit(db, recipient, MessageKind::Mms) != Result::Accepted) return {};
    Query add(db, "INSERT INTO messages(sender,recipient,kind,text,state,pdu,created,transaction_id) "
                  "VALUES(?,?,1,?,?,X'',?,?)");
    if (!add.Set(1, sender).Set(2, recipient).Set(3, subject).Set(4, recipient == centreNumber)
            .Set(5, Now()).Set(6, txn).Run()) return {};
    const auto index = sqlite3_last_insert_rowid(db);
    const auto id = std::to_string(index);
    const auto payload = encode(id);
    if (payload.pdu.empty() || payload.retrieval.empty()) return {};
    {
        Query used(db, "SELECT coalesce(sum(length(retrieval)+length(jpeg)),0) FROM messages WHERE kind=1");
        if (!used.Row() || used.Int(0) + static_cast<int64_t>(payload.retrieval.size() + payload.jpeg.size()) >
                           maxMmsStorage) return {};
    }
    Query update(db, "UPDATE messages SET pdu=?,retrieval=?,jpeg=?,digest=? WHERE id=?");
    const auto digest = frondSync::Sha256Hex(payload.retrieval.data(), payload.retrieval.size());
    if (!update.Set(1, payload.pdu).Set(2, payload.retrieval).Set(3, payload.jpeg).Set(4, digest).Set(5, index).Run() ||
        !transaction.Commit()) return {};
    return id;
}

std::vector<uint8_t> MessagingStore::Retrieval(std::string_view recipient, std::string_view resource) const {
    const std::lock_guard lock(guard);
    if (recipient != owner) return {};
    Query query(db, "SELECT retrieval FROM messages WHERE id=? AND recipient=? AND kind=1 "
                    "AND state IN (0,1) AND created>?");
    return query.Set(1, resource).Set(2, recipient).Set(3, Now() - lifetime).Row() ? query.Bytes(0) :
           std::vector<uint8_t>{};
}

void MessagingStore::Retrieved(std::string_view recipient, std::string_view resource) {
    const std::lock_guard lock(guard);
    if (recipient != owner) return;
    Query update(db, "UPDATE messages SET state=1,notified=1 WHERE id=? AND recipient=? AND kind=1 "
                     "AND state=0 AND created>?");
    update.Set(1, resource).Set(2, recipient).Set(3, Now() - lifetime).Run();
}

}
