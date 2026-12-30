#ifndef FROND_RUNNING_APPLICATIONS_H
#define FROND_RUNNING_APPLICATIONS_H

#include <algorithm>
#include <atomic>
#include <map>
#include <random>
#include <tuple>

#include "Applications.h"

namespace frondDevice {

// The core handles a whole request at one safe point. The port never waits for
// another guest call and must keep the database identity stable through each write.
struct RunningDatabase {
    std::string name;
    uint32_t type{}, creator{}, created{}, localId{};
    uint16_t card{};
    bool resource{}, rom{};

    bool application() const { return type == 0x6170706c && resource; }
    auto key() const { return std::tie(card, localId, created, type, creator, name, resource, rom); }
    bool operator==(const RunningDatabase& other) const { return key() == other.key(); }
};

struct ApplicationPort {
    virtual ~ApplicationPort() = default;
    virtual ApplicationCapabilities Can() const = 0;
    virtual Result<std::vector<RunningDatabase>> Read() = 0;
    virtual Error Launch(const RunningDatabase&) = 0;
    virtual Error Delete(const RunningDatabase&) = 0;
    virtual Result<RunningDatabase> Inspect(const Package& package) {
        const auto& data = package.data;
        if (data.size() < 78 || data.size() > (64u << 20)) return {{ErrorCode::badData}};
        const auto end = std::find(data.begin(), data.begin() + 32, 0);
        if (end == data.begin() || end == data.begin() + 32) return {{ErrorCode::badData}};
        auto word = [&](size_t pos) { return (uint32_t(data[pos]) << 8) | data[pos + 1]; };
        auto longWord = [&](size_t pos) { return (word(pos) << 16) | word(pos + 2); };
        const bool resource = word(32) & 1;
        if (!longWord(60) || !longWord(64) || longWord(72) || (longWord(60) == 0x6170706c && !resource))
            return {{ErrorCode::badData}};
        const size_t stride = resource ? 10 : 8, count = word(76);
        size_t lower = 78 + stride * count;
        if (lower > data.size()) return {{ErrorCode::badData}};
        for (size_t i = 0; i < count; ++i) {
            const auto offset = longWord(78 + i * stride + (resource ? 6 : 0));
            if (offset < lower || offset > data.size()) return {{ErrorCode::badData}};
            lower = offset;
        }
        return {{}, {std::string(data.begin(), end), longWord(60), longWord(64), longWord(36), 0, 0, resource}};
    }
    virtual Result<ApplicationInstall> Write(const Package&, const RunningDatabase* replacement) = 0;
};

class RunningApplications final : public Applications {
    using Rows = std::vector<RunningDatabase>;
    struct Entry {
        RunningDatabase database;
        Rows related;
        bool listed;
    };
    ApplicationPort& port;
    inline static std::atomic<uint64_t> runs{};
    // Scope tokens to a process too. Loading a machine can start a fresh core.
    static uint64_t nonce() {
        static const uint64_t value = [] {
            std::random_device source;
            return (uint64_t(source()) << 32) | source();
        }();
        return value;
    }
    const std::string run = std::to_string(nonce()) + "-" + std::to_string(++runs);
    uint64_t generation{}, serial{};
    std::map<std::string, Entry> entries;
    std::atomic<bool> disconnected{};
    std::atomic<uint64_t> cancellation{};
    std::atomic_flag busy = ATOMIC_FLAG_INIT;

    struct Call {
        RunningApplications& owner;
        uint64_t epoch = owner.cancellation.load();
        bool acquired = !owner.busy.test_and_set();
        ~Call() { if (acquired) owner.busy.clear(); }
        Error Check(bool sent = false) const {
            if (!acquired) return {ErrorCode::busy};
            if (owner.disconnected)
                return sent ? Error{ErrorCode::uncertain, {}, 0, false} : Error{ErrorCode::disconnected};
            if (!sent && owner.cancellation != epoch) return {ErrorCode::cancelled};
            return {};
        }
        Error Before(const JobControl& control) const {
            if (auto e = Check(); !e.ok()) return e;
            if (control.beforeFirstWrite && !control.beforeFirstWrite(nullptr)) return {ErrorCode::cancelled};
            return Check();
        }
    };

    static Rows Related(const Rows& rows, const RunningDatabase& db) {
        Rows related;
        for (const auto& row : rows)
            if (!row.rom && row.creator == db.creator && !(row == db)) related.push_back(row);
        std::sort(related.begin(), related.end(), [](auto& a, auto& b) { return a.key() < b.key(); });
        return related;
    }

    ApplicationId Remember(const RunningDatabase& db, Rows related, bool listed) {
        ApplicationId id{run + "-" + std::to_string(generation) + "-" + std::to_string(++serial)};
        entries.emplace(id.token, Entry{db, std::move(related), listed});
        return id;
    }

    Result<const Entry*> Lookup(const ApplicationId& id, const Call& call, bool removing) {
        const auto found = entries.find(id.token);
        if (found == entries.end()) return {{ErrorCode::notFound}};
        const auto& entry = found->second;
        if (!entry.listed || !entry.database.application()) return {{ErrorCode::refused}};
        if (removing && entry.database.rom) return {{ErrorCode::refused}};
        auto rows = port.Read();
        if (auto e = call.Check(); !e.ok()) return {e};
        if (!rows.ok()) return {rows.error};
        if (std::find(rows.value.begin(), rows.value.end(), entry.database) == rows.value.end())
            return {{ErrorCode::notFound}};
        if (removing && Related(rows.value, entry.database) != entry.related) return {{ErrorCode::changed}};
        return {{}, &entry};
    }

   public:
    explicit RunningApplications(ApplicationPort& port) : port(port) {}
    void Cancel() override { ++cancellation; }
    void Disconnect() { disconnected = true; }
    ApplicationCapabilities Can() const override { return disconnected ? ApplicationCapabilities{} : port.Can(); }

    Result<std::vector<Application>> List(const JobControl& = {}) override {
        Call call{*this};
        if (auto e = call.Check(); !e.ok()) return {e};
        entries.clear();
        ++generation;
        const auto can = Can();
        if (!can.list) return {{ErrorCode::unsupported}};
        auto rows = port.Read();
        if (auto e = call.Check(); !e.ok()) return {e};
        if (!rows.ok()) return {rows.error};
        Result<std::vector<Application>> result{};
        for (const auto& db : rows.value) {
            if (!db.application()) continue;
            auto related = Related(rows.value, db);
            Application app{Remember(db, related, true), db.name, db.rom, can.launch,
                            !db.rom && can.replace, !db.rom && can.remove};
            if (app.remove) for (const auto& row : related) app.related.push_back(row.name);
            result.value.push_back(std::move(app));
        }
        return result;
    }

    Error Launch(const ApplicationId& id) override {
        Call call{*this};
        if (auto e = call.Check(); !e.ok()) return e;
        if (!Can().launch) return {ErrorCode::unsupported};
        auto found = Lookup(id, call, false);
        if (!found.ok()) return found.error;
        const auto result = port.Launch(found.value->database);
        if (auto e = call.Check(true); !e.ok()) return e;
        return result;
    }

    Result<ApplicationInstall> Install(const Package& package,
                                       const std::optional<ApplicationId>& replacement = {},
                                       const JobControl& control = {}) override {
        Call call{*this};
        if (auto e = call.Check(); !e.ok()) return {e};
        const auto can = Can();
        if (!can.install || (replacement && !can.replace)) return {{ErrorCode::unsupported}};
        auto db = port.Inspect(package);
        if (!db.ok()) return {db.error};
        auto rows = port.Read();
        if (auto e = call.Check(); !e.ok()) return {e};
        if (!rows.ok()) return {rows.error};
        const RunningDatabase* old = nullptr;
        for (const auto& row : rows.value) {
            if (row.name != db.value.name) continue;
            if (row.rom || old) return {{ErrorCode::refused}};
            old = &row;
        }
        if (replacement) {
            const auto it = entries.find(replacement->token);
            if (!old || it == entries.end() || !(it->second.database == *old) ||
                old->creator != db.value.creator || old->type != db.value.type || old->resource != db.value.resource)
                return {{ErrorCode::changed}};
        } else if (old) {
            Result<ApplicationInstall> collision{{ErrorCode::alreadyExists}};
            const auto related = Related(rows.value, *old);
            for (const auto& entry : entries) {
                if (!entry.second.listed && entry.second.database == *old && entry.second.related == related) {
                    collision.value.existing = ApplicationId{entry.first};
                    return collision;
                }
            }
            collision.value.existing = Remember(*old, related, false);
            return collision;
        }
        if (auto e = call.Before(control); !e.ok()) return {e};
        auto result = port.Write(package, old);
        entries.clear();
        if (auto e = call.Check(true); !e.ok()) result.error = e;
        return result;
    }

    Result<JobReport> Remove(const ApplicationId& id, Removal decision, const JobControl& control = {}) override {
        Call call{*this};
        if (auto e = call.Check(); !e.ok()) return {e};
        if (!Can().remove) return {{ErrorCode::unsupported}};
        if (decision != Removal::confirmed) return {{ErrorCode::refused}};
        auto found = Lookup(id, call, true);
        if (!found.ok()) return {found.error};
        if (!found.value->database.application()) return {{ErrorCode::refused}};
        if (auto e = call.Before(control); !e.ok()) return {e};
        Rows plan{found.value->database};
        plan.insert(plan.end(), found.value->related.begin(), found.value->related.end());
        entries.clear();
        Result<JobReport> result{};
        for (size_t i = 0; i < plan.size(); ++i) {
            auto error = call.Check();
            if (error.ok()) {
                error = port.Delete(plan[i]);
                if (auto e = call.Check(true); !e.ok()) error = e;
            }
            if (!error.ok()) {
                result.error = error;
                if (i && error.code != ErrorCode::uncertain) result.error = {ErrorCode::incomplete, {}, 0, false};
                for (; i < plan.size(); ++i) result.value.skipped.push_back({plan[i].name, error.code});
                break;
            }
            result.value.changed = true;
        }
        return result;
    }

    Result<StagedPackage> Stage(const Package&, const JobControl& = {}) override {
        Call call{*this};
        if (auto e = call.Check(); !e.ok()) return {e};
        return {{ErrorCode::unsupported}};
    }
};

}  // namespace frondDevice

#endif
