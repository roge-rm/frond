#ifndef FROND_RUNNING_PALM_APPLICATIONS_H
#define FROND_RUNNING_PALM_APPLICATIONS_H

#include "GuestDatabaseOps.h"
#include "device/ApplicationCommands.h"

namespace frondNative {

class RunningPalmApplications final : public frondDevice::ApplicationPort {
    using Error = frondDevice::Error;
    using Code = frondDevice::ErrorCode;
    using Row = frondDevice::RunningDatabase;
    using Install = frondDevice::ApplicationInstall;
    using Session = NativeBoundary::Session;
    using Database = NativeDatabase<Session>;
    SoC& soc;

    // DmDatabaseInfo takes creation date as the first stack argument.
    static Row metadata(Session& session, uint32_t id) {
        const auto p = session.DataAddress();
        char name[32]{};
        uint16_t attributes{};
        Row row{};
        if (!id || session.Call(0x812c, {id, p + 64, p + 56, 0}, {p + 60, 0, 0, 0, 0, 0, p + 52, p + 48}) ||
            !session.Read(p + 48, &row.creator, 4) || !session.Read(p + 52, &row.type, 4) ||
            !session.Read(p + 56, &attributes, 2) || !session.Read(p + 60, &row.created, 4) ||
            !session.Read(p + 64, name, sizeof(name)) || !std::memchr(name, 0, sizeof(name)))
            throw std::runtime_error("Palm database lookup failed");
        row.name = name;
        row.resource = attributes & 1;
        row.localId = id;
        row.rom = !(id & 0x80000000u);
        return row;
    }

    static Error available(Session& session) {
        const auto address = session.DataAddress() + 96;
        uint32_t current{};
        if (session.Call(0x8800, {address, 0, 0, 0}) || !session.Read(address, &current, 4) || !current)
            return {Code::busy};
        const auto creator = metadata(session, current).creator;
        if (creator == 0x73796e63) return {Code::busy};  // HotSync
        if (creator == 0x73656372) return {Code::locked};  // Security
        return {};
    }

    static bool matches(Session& session, Database& db, const Row& row) {
        return db.Find(row.name) == row.localId && metadata(session, row.localId) == row;
    }

   public:
    frondDevice::RunningApplications api{*this};
    explicit RunningPalmApplications(SoC& soc) : soc(soc) {}

    frondDevice::ApplicationCapabilities Can() const override {
        if (soc.GetDeviceType() != deviceTypeTX || guestAsleep(soc) ||
            syscallDispatchInProgress(soc.GetSyscallDispatch())) return {};
        return {true, true, true, true, true, false, {"prc", "pdb"}, {}};
    }

    frondDevice::Result<std::vector<Row>> Read() override {
        if (!GuestDatabaseOps::NativePrepare(soc)) return {{Code::busy}};
        ReadOnlyGuest transaction(soc);
        Session session(soc);
        Database db(session);
        std::vector<Row> rows;
        if (auto error = available(session); !error.ok()) return {error};
        const auto count = session.Call(0x81d4);
        if (count > 65535) return {{Code::badData}};
        for (uint32_t i = 0; i < count; ++i) {
            const auto id = session.Call(0x8188, {i, 0, 0, 0});
            auto row = metadata(session, id);
            if (row.creator != 0x6136386bu && !row.name.empty()) rows.push_back(std::move(row));
        }
        db.Finish();
        session.Close();
        return {{}, std::move(rows)};
    }

    Error Launch(const Row& row) override {
        ReadOnlyGuest transaction(soc);
        Session session(soc);
        Database db(session);
        if (auto error = available(session); !error.ok()) return error;
        if (!matches(session, db, row)) return {Code::notFound};
        if (!db.Launch(row.name)) return {Code::failed};
        db.Finish();
        session.Close();
        transaction.Commit();
        return {};
    }

    Error Delete(const Row& row) override {
        ReadOnlyGuest transaction(soc);
        Session session(soc);
        Database db(session);
        if (auto error = available(session); !error.ok()) return error;
        if (row.rom || !matches(session, db, row)) return {Code::changed};
        if (db.Delete(row.name) != DeleteDbResult::deleted) return {Code::refused};
        db.Finish();
        session.Close();
        transaction.Commit();
        GuestDatabaseOps::noteStoreWrite(soc);
        return {};
    }

    frondDevice::Result<Install> Write(const frondDevice::Package& package, const Row* old) override {
        const auto& bytes = package.data;
        int status{};
        {
            ReadOnlyGuest transaction(soc);
            Session session(soc);
            Database db(session);
            if (auto error = available(session); !error.ok()) return {error};
            if (old ? !matches(session, db, *old) : db.Find(Inspect(package).value.name) != 0)
                return {{Code::changed}};
            frondDevice::ReplacementGuard guard(old ? old->card : 0, old ? old->localId : 0);
            status = db.Install(bytes.data(), bytes.size(), &guard);
            // On error the checkpoint restores all writes, including a deletion.
            if (guard.refused) return {{old ? Code::changed : Code::alreadyExists}};
            if (status < 0) return {{Code::refused}};
            db.Finish();
            session.Close();
            transaction.Commit();
        }
        if (status == DB_INSTALL_RESULT_OK) {
            std::array<uint8_t, 78> header{};
            std::copy_n(bytes.begin(), header.size(), header.begin());
            GuestDatabaseOps::FinishPrepared(soc, true, {header});
        }
        GuestDatabaseOps::noteStoreWrite(soc);
        Install result{};
        result.state = Install::State::installed;
        result.needsReset = status == DB_INSTALL_RESULT_NEEDS_RESET;
        result.report.changed = true;
        return {{}, std::move(result)};
    }
};

}  // namespace frondNative

#endif
