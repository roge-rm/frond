#pragma once

#include "CasioFields.h"
#include "CasioZone.h"
#include "DeviceSession.h"
#include "../sync/PimMerge.h"
#include "../sync/Sha256.h"
#include "../sync/SyncManager.h"

#include <stdexcept>

namespace frondDevice::casio {
namespace {
using namespace frondSync;

void check(Error error) {
    if (!error.ok()) throw error;
}
void require(bool ok, const std::string& why) {
    if (!ok) throw Error{ErrorCode::failed, {}, 0, true, why};
}

std::string digest(const Props& props) {
    Bytes data;
    for (const auto& [tag, value] : props) {
        for (unsigned n : {tag, unsigned(value.size())})
            for (unsigned i = 0; i < 32; i += 8) data.push_back(n >> i);
        data.insert(data.end(), value.begin(), value.end());
    }
    return Sha256Hex(data.data(), data.size());
}

struct Part {
    PimKind kind;
    unsigned db;
    std::string zone;
    std::map<uint32_t, Props> raw;
    std::map<uint32_t, PimGuest> guests;
    std::map<uint32_t, PimLink> links;
    uint32_t placeholder = 0xffffffff;
};

struct Database {
    Store& store;
    Database(Store& store, unsigned db) : store(store) { check(store.open(db)); }
    ~Database() { if (store.handle) store.close(); }
    void close() { check(store.close()); }
};

class Book : public PimBook {
   public:
    Book(Part& part, Store& store, SyncProfile& profile, bool live, JobReport& report,
         const std::function<void()>& poll)
        : part(part), store(store), profile(profile), live(live), report(report), poll(poll) {}

    bool Direct() const override { return live; }

    void Take(const PimGuest& from, PimRecord& to) const override { take(from.record, to); }

    Props fetch(uint32_t id) {
        uint32_t found{};
        check(store.seek(3, id, found));
        if (found != id) throw Error{ErrorCode::changed};
        Props props;
        check(store.read(found, props));
        if (found != id) throw Error{ErrorCode::changed};
        return props;
    }

    void Still(uint32_t id, const PimRecord& local) override {
        poll();
        if (!live) return;
        if (local.id) {
            auto current = profile.FindPimRecord(local.id);
            if (!current || current->revision != local.revision) throw Error{ErrorCode::changed};
        }
        if (id && part.raw.count(id)) {
            if (fetch(id) != part.raw.at(id)) throw Error{ErrorCode::changed};
        } else if (id) {
            uint32_t found{};
            auto err = store.seek(3, id, found);
            if (err.ok()) throw Error{ErrorCode::changed};
            if (err.code != ErrorCode::notFound || err.native != 25) throw err;
        }
        poll();
    }

    bool Put(uint32_t id, const PimRecord& record, uint32_t& out, std::string& hash, std::string&) override {
        const Props empty;
        const auto& old = id ? part.raw.at(id) : empty;
        Props props = old;
        if (!encode(record, props, part.zone)) return true;
        Props patch;
        std::vector<uint32_t> removed;
        for (const auto& [tag, value] : props)
            if (!old.count(tag) || value != old.at(tag)) patch[tag] = value;
        for (const auto& [tag, value] : old)
            if (!props.count(tag)) removed.push_back(tag);
        if (patch.empty() && removed.empty()) {
            out = id;
            hash = digest(old);
            return true;
        }
        // Appointments and tasks need the notification and recurrence fields even on edits.
        Bytes body;
        if (!store.prepare(id, part.kind == PimKind::contacts ? patch : props, removed, body)) return true;
        if (!live) {
            while (part.raw.count(part.placeholder)) --part.placeholder;
            out = id ? id : part.placeholder--;
            hash = digest(props);
            return true;
        }
        out = id;
        poll();
        confirm(store.write(out, body));
        if ((id && out != id) || (!id && part.raw.count(out))) throw Error{ErrorCode::uncertain, {}, 0, false};
        auto saved = fetch(out);
        PimRecord decoded;
        if (!decode(part.kind, saved, decoded, part.zone)) throw Error{ErrorCode::incomplete, {}, 0, false};
        for (const auto& [tag, value] : patch) {
            // The handheld assigns its own notification handle.
            if (tag == 0x00020003) continue;
            if (!saved.count(tag) || saved.at(tag) != value) throw Error{ErrorCode::incomplete, {}, 0, false};
        }
        for (auto tag : removed)
            if (saved.count(tag) && !saved.at(tag).empty() && saved.at(tag) != Bytes{0, 0})
                throw Error{ErrorCode::incomplete, {}, 0, false};
        hash = digest(saved);
        return true;
    }
    bool Remove(uint32_t id, std::string&) override {
        if (live) {
            poll();
            confirm(store.remove(id));
        }
        return true;
    }

   private:
    void confirm(Error e) {
        if (!e.ok()) {
            if (e.code == ErrorCode::failed || e.code == ErrorCode::notFound) throw e;
            throw Error{ErrorCode::uncertain, {}, e.native, false, "The Casio didn't confirm the change."};
        }
        report.changed = true;
    }
    Part& part;
    Store& store;
    SyncProfile& profile;
    bool live;
    JobReport& report;
    const std::function<void()>& poll;
};

class Organiser {
   public:
    Organiser(Store store, const SyncRequest& request, const JobControl& control, SyncJudge judge,
              std::function<void()> poll)
        : store(std::move(store)), request(request), control(control), judge(std::move(judge)), poll(std::move(poll)) {}

    Result<JobReport> run(bool preview, const std::vector<PimKind>& kinds) {
        Result<JobReport> result;
        auto& report = result.value;
        bool began = false;
        try {
            poll();
            open(preview);
            judge.planOnly = preview;
            judge.wait = [&](bool) { poll(); return true; };
            std::vector<Part> parts;
            auto token = snapshot(parts);
            if (!preview && request.expected && token != *request.expected) throw Error{ErrorCode::changed};
            auto& plan = report.plan.emplace();
            plan.token = token;
            std::string error;
            require(profile.BeginPimChange(error), error);
            try {
                for (auto& p : parts) {
                    auto n = merge(p, false, report);
                    plan.parts.push_back({{p.kind}, n.uploaded, n.downloaded, n.deleted, n.conflicts});
                    for (const auto& t : judge.Receipt(p.kind).touched) plan.writes |= t.to == SyncSide::device;
                }
                plan.changes = judge.changes;
                plan.removals = judge.removals;
            } catch (...) {
                profile.RollBackPimChange();
                throw;
            }
            profile.RollBackPimChange();
            poll();
            if (preview) return result;
            if (parts.empty()) {
                report.receipts = judge.Receipts(kinds);
                return result;
            }
            if (plan.writes && control.beforeFirstWrite && !control.beforeFirstWrite(&plan))
                throw Error{ErrorCode::cancelled};
            poll();
            if (snapshot(parts) != token) throw Error{ErrorCode::changed};
            poll();
            judge.Again();
            require(library.Assign(key, info.id, error), error);
            auto a = library.FindAssignment(key);
            if (!a || a->profileId != info.id || (!generation.empty() && generation != a->generation))
                throw Error{ErrorCode::changed};
            generation = a->generation;
            began = true;
            for (auto& p : parts) {
                try {
                    merge(p, true, report);
                } catch (const Error& e) {
                    if (e.code == ErrorCode::uncertain) ++judge.Receipt(p.kind).unconfirmed;
                    throw;
                }
            }
            report.message = "Casio organiser sync finished.";
            if (!request.within) profile.Log(key, report.message);
        } catch (const Error& e) {
            result.error = e;
        } catch (const std::exception& e) {
            result.error = {ErrorCode::failed, {}, 0, true, e.what()};
        }
        if (!preview) report.receipts = (began ? judge : SyncJudge{}).Receipts(kinds, result.ok());
        if (!result.ok() && report.changed) {
            report.rollback = JobReport::Rollback::notPossible;
            result.error.retrySafe = false;
        }
        return result;
    }

   private:
    void open(bool preview) {
        if (request.deviceKey.empty() || request.deviceKey.find('\0') != std::string::npos)
            throw Error{ErrorCode::refused, {}, 0, true, "Give each Casio a stable device key."};
        for (const auto& [kind, rule] : request.rules)
            if (kind != PimKind::contacts && kind != PimKind::calendar && kind != PimKind::tasks &&
                rule.direction != SyncDirection::off) throw Error{ErrorCode::unsupported};
        key = MachineDeviceKey(request.deviceKey);
        std::string error;
        const auto root = request.root.empty() ? SyncManager::Get().Root() : request.root;
        require(preview ? library.OpenExisting(root, error) : library.Open(root, error), error);
        auto a = library.FindAssignment(key);
        auto chosen = request.profile.empty() && a ? library.FindProfile(a->profileId)
            : library.FindProfile(request.profile.empty() ? "Default" : request.profile);
        if (!chosen) throw Error{ErrorCode::notFound, {}, 0, true, "Choose an existing sync profile."};
        info = *chosen;
        if (!preview && !request.within && !lock.Acquire(library.Root(), info.id, error)) throw Error{ErrorCode::busy};
        auto current = library.FindProfile(info.id);
        if (!current || current->folder != info.folder) throw Error{ErrorCode::changed};
        const auto path = library.ProfilePath(info);
        require(preview ? profile.OpenExisting(path, error) : profile.Open(path, error), error);
    }

    std::string scope(PimKind kind) const {
        return key + "/casio/" + generation + "/" + PimKindName(kind);
    }

    std::string snapshot(std::vector<Part>& parts) {
        parts.clear();
        auto a = library.FindAssignment(key);
        generation = a && a->profileId == info.id ? a->generation : "";
        std::string text = judge.Text() + "\n" + key + "\n" + std::to_string(info.id) + "/" + generation + "\n";
        size_t bytes = 0;
        for (auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks}) {
            auto action = judge.Action(kind, profile.GetPimAction(key, kind));
            if (action == PimAction::skip) continue;
            if (action != PimAction::synchronize)
                throw Error{ErrorCode::unsupported, {}, 0, true, "Choose synchronisation for the Casio."};
            if (control.progress) control.progress({Progress::Stage::reading, PimKindName(kind)});
            poll();
            auto& p = parts.emplace_back();
            p.kind = kind;
            p.db = kind == PimKind::contacts ? 0 : kind == PimKind::calendar ? 1 : 2;
            text += std::string(PimKindName(kind)) + "\n";
            if (kind == PimKind::calendar) {
                check(readZone(store, p.zone));
                text += p.zone + "\n";
            }
            Database db(store, p.db);
            uint32_t count{};
            check(store.info(count));
            if (count > 65535) throw Error{ErrorCode::badData};
            for (uint32_t i = 0; i < count; ++i) {
                poll();
                Props props;
                uint32_t id{};
                check(store.read(id, props));
                for (const auto& item : props) bytes += 12 + item.second.size();
                if (bytes > (64u << 20) || !id || p.raw.count(id)) throw Error{ErrorCode::badData};
                auto& guest = p.guests[id];
                if (!decode(kind, props, guest.record, p.zone))
                    throw Error{ErrorCode::unsupported, PimKindName(kind), 0, true, "A Casio record couldn't be converted."};
                guest.hash = digest(props);
                guest.id = id;
                p.raw.emplace(id, std::move(props));
                text += "g" + std::to_string(id) + " " + guest.hash + "\n";
            }
            uint32_t after{};
            check(store.info(after));
            if (after != count) throw Error{ErrorCode::changed};
            db.close();
            poll();
            std::string error;
            if (!generation.empty()) {
                for (auto& link : profile.PimLinks(scope(kind), error)) {
                    text += "l" + std::to_string(link.guestId) + " " + std::to_string(link.recordId) + " " +
                            std::to_string(link.revision) + " " + link.guestHash + "\n";
                    p.links.emplace(link.guestId, std::move(link));
                }
                require(error.empty(), error);
            }
            std::vector<PimRecord> records;
            require(profile.ReadPimRecords(kind, true, records, error), error);
            for (const auto& r : records)
                text += "c" + std::to_string(r.id) + " " + std::to_string(r.revision) + "\n";
        }
        return Sha256Hex(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    }

    PimSyncCounts merge(Part& p, bool live, JobReport& report) {
        poll();
        std::optional<Database> db;
        if (live) db.emplace(store, p.db);
        Book book(p, store, profile, live, report, poll);
        PimSyncCounts counts;
        std::string error;
        require(MergePim(profile, p.kind, PimAction::synchronize, scope(p.kind), p.links, p.guests,
                         book, judge, counts, error), error);
        if (db) db->close();
        return counts;
    }

    Store store;
    const SyncRequest& request;
    const JobControl& control;
    SyncJudge judge;
    std::function<void()> poll;
    SyncLibrary library;
    ProfileSyncLock lock;
    SyncProfile profile;
    ProfileInfo info;
    std::string key, generation;
};
}  // namespace
}  // namespace frondDevice::casio
