#pragma once

#include <chrono>
#include <thread>
#include <set>

#include "DeviceSession.h"
#include "../sync/GeosPim.h"

namespace frondDevice {

// The cable owner supplies one complete Contacts export per request. Only wake runs on another thread.
class GeosSession final : public Session {
   public:
    GeosSession(std::function<Result<std::string>()> receive, std::function<void()> wake, bool deviceStartsJobs = false,
                std::string generation = {})
        : Session(Access::readWrite), receive(std::move(receive)), wake(std::move(wake)), generation(std::move(generation)) {
        info.family = Family::nokiaGeos;
        info.maker = "Nokia";
        if (!this->receive) { SetUnusable(); return; }
        capabilities.deviceStartsJobs = deviceStartsJobs;
        capabilities.pim.push_back({PimKind::contacts, false, true, true, "Contacts"});
    }

   private:
    std::function<Result<std::string>()> receive;
    std::function<void()> wake;

    std::string generation;

    void DoWake() override {
        if (wake) wake();
    }
    Error DoIdle(int) override { return {}; }
    Result<JobReport> DoSync(const SyncRequest& r, const JobControl& c) override { return RunContacts(r, c, false); }
    Result<JobReport> DoPreviewSync(const SyncRequest& r, const JobControl& c) override { return RunContacts(r, c, true); }

    static Result<JobReport> Fail(ErrorCode code, const std::string& why) {
        return {{code, {}, 0, true, why}, {}};
    }

    Result<JobReport> RunContacts(const SyncRequest& request, const JobControl& control, bool preview) {
        using namespace frondSync;
        constexpr auto kind = PimKind::contacts;
        const auto start = std::chrono::steady_clock::now();
        const auto stopped = [&] {
            return Cancelled() || (control.deadlineMs &&
                uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start).count()) >= control.deadlineMs);
        };
        const auto interrupted = [&] {
            return Cancelled() ? Fail(ErrorCode::cancelled, "Contacts transfer cancelled.")
                               : Fail(ErrorCode::timedOut, "Contacts transfer timed out.");
        };
        for (const auto& [k, rule] : request.rules)
            if (rule.direction != SyncDirection::off && (k != kind || rule.direction != SyncDirection::receive))
                return Fail(ErrorCode::unsupported, "PC Suite can only receive Contacts.");
        auto judge = JudgeFor(request, control);
        if (judge.Rule(kind) && judge.Rule(kind)->direction == SyncDirection::off)
            return Fail(ErrorCode::refused, "Contacts are switched off.");
        auto& rule = judge.rules[kind];
        rule.direction = SyncDirection::receive;
        rule.deletes = false;
        judge.planOnly = preview;
        judge.wait = [&](bool answered) {
            if (!answered) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return !stopped();
        };
        const auto& key = request.deviceKey;
        if (key.empty()) return Fail(ErrorCode::refused, "Choose a saved machine before syncing.");
        SyncLibrary library;
        std::string error;
        if (!library.Open(request.root.empty() ? DefaultSyncRoot() : request.root, error))
            return Fail(ErrorCode::failed, error);
        auto assigned = library.FindAssignment(key);
        if (!generation.empty() && (!assigned || assigned->generation != generation))
            return Fail(ErrorCode::changed, "The machine's profile changed during the export.");
        const auto chosen = request.profile.empty() && assigned ? library.FindProfile(assigned->profileId)
                            : library.FindProfile(request.profile.empty() ? "Default" : request.profile);
        if (!chosen) return Fail(ErrorCode::notFound, "Choose a profile in Sync Manager.");
        ProfileSyncLock lock;
        if (!request.within && !lock.Acquire(library.Root(), chosen->id, error)) return Fail(ErrorCode::busy, error);
        const auto current = library.FindProfile(chosen->id);
        if (!current || current->folder != chosen->folder || (assigned && assigned->profileId != chosen->id))
            return Fail(ErrorCode::changed, "The machine's profile changed.");
        SyncProfile profile;
        if (!profile.Open(library.ProfilePath(*chosen), error)) return Fail(ErrorCode::failed, error);
        if (!request.rules.count(kind) && profile.GetPimAction(key, kind) != PimAction::synchronize)
            return Fail(ErrorCode::refused, "Contacts are switched off.");
        if (control.progress) control.progress({Progress::Stage::reading, "Contacts"});
        if (stopped()) return interrupted();
        auto data = receive();
        if (!data.ok() && (data.error.code == ErrorCode::disconnected || data.error.code == ErrorCode::timedOut))
            SetUnusable();
        if (stopped()) return interrupted();
        if (!data.ok()) return {data.error, {}};
        std::map<uint32_t, PimGuest> guests;
        std::vector<uint32_t> order;
        unsigned unsupported = 0;
        if (!DecodeGeosContacts(data.value, guests, order, unsupported))
            return Fail(ErrorCode::badData, "Incomplete or ambiguous PC Suite Contacts export.");
        if (control.progress) control.progress({Progress::Stage::finishing, "Contacts", data.value.size(), data.value.size()});
        if (stopped()) return interrupted();

        if (!profile.BeginPimChange(error)) return Fail(ErrorCode::busy, error);
        struct Transaction {
            SyncProfile& profile;
            bool committed{false};
            ~Transaction() { if (!committed) profile.RollBackPimChange(); }
        } transaction{profile};
        const auto scope = "geos/export/" + key + "/" + PimKindName(kind);
        std::vector<PimRecord> records;
        if (!profile.ReadPimRecords(kind, true, records, error)) return Fail(ErrorCode::failed, error);
        std::string state = scope + "|" + chosen->folder + "|" + judge.Text() + "|" +
                            Sha256Hex(reinterpret_cast<const uint8_t*>(data.value.data()), data.value.size());
        if (assigned) state += "|" + assigned->generation;
        std::map<std::string, std::vector<const PimRecord*>> index;
        for (const auto& record : records) {
            state += "|" + std::to_string(record.id) + ":" + std::to_string(record.revision);
            if (!record.deleted && !record.archived && !record.secret)
                for (const auto& k : PimMatchKeys(record)) index[k].push_back(&record);
        }
        // The export has no card IDs. An unchanged snapshot stays linked even after a desktop edit.
        for (const auto& link : profile.PimLinks(scope, error)) {
            state += "|" + std::to_string(link.guestId) + ":" + std::to_string(link.recordId) + ":" + link.guestHash;
            auto found = guests.find(link.guestId);
            if (found == guests.end()) continue;
            if (found->second.hash != link.guestHash) return Fail(ErrorCode::badData, "Ambiguous contact identity.");
            guests.erase(found);
        }
        if (!error.empty()) return Fail(ErrorCode::failed, error);
        SyncPlan plan;
        plan.token = Sha256Hex(reinterpret_cast<const uint8_t*>(state.data()), state.size());
        if (request.expected && *request.expected != plan.token)
            return Fail(ErrorCode::changed, "Contacts or the profile changed since the preview.");

        // A similar card may be kept separately or deferred. It can never replace a desktop edit.
        auto& receipt = judge.Receipt(kind);
        receipt.unsupported = unsupported;
        std::vector<PimRecord> incoming;
        incoming.reserve(guests.size());
        for (const auto id : order) {
            auto it = guests.find(id);
            if (it == guests.end()) continue;
            std::set<int64_t> asked;
            bool keep = true;
            const auto& card = it->second.record;
            for (const auto& k : PimMatchKeys(card)) {
                for (const auto* local : index[k]) {
                    if (!asked.insert(local->id).second) continue;
                    auto change = PossibleChange(*local, card, it->first);
                    change.allowed = {SyncDecision::defer, SyncDecision::both};
                    const auto ask = control.decideMatch ? control.decideMatch : control.decide;
                    std::optional<SyncDecision> decision = SyncDecision::defer;
                    if (!preview) {
                        if (request.decisions.count(change.id)) decision = request.decisions.at(change.id);
                        else if (ask) {
                            do {
                                if (stopped()) return interrupted();
                                decision = ask(change);
                                if (!decision) judge.wait(false);
                            } while (!decision);
                        }
                    }
                    judge.changes.push_back(std::move(change));
                    if (*decision != SyncDecision::both) {
                        keep = false;
                        if (!preview) break;
                    }
                }
                if (!keep && !preview) break;
            }
            // Keep both already approves the corresponding unlinked addition in PimMerge.
            if (keep && !asked.empty())
                judge.decisions[std::string(PimKindName(kind)) + ":d" + std::to_string(it->first)] = SyncDecision::apply;
            if (preview || keep) {
                // A later card can match a new one in this same export. Only saved records have positive IDs.
                auto& earlier = incoming.emplace_back(card);
                earlier.id = -int64_t(id);
                for (const auto& k : PimMatchKeys(earlier)) index[k].push_back(&earlier);
            }
            if (!keep) {
                ++receipt.deferred;
                guests.erase(it);
            }
        }
        GeosExport book;
        PimSyncCounts counts;
        const bool merged = MergePim(profile, kind, PimAction::synchronize, scope, {}, guests, book, judge, counts, error);
        if (stopped()) return interrupted();
        if (!merged) return Fail(ErrorCode::failed, error);
        JobReport report;
        report.message = std::to_string(counts.downloaded) + (counts.downloaded == 1 ? " contact" : " contacts") +
                         (preview ? " to receive" : " received") +
                         ", " + std::to_string(receipt.deferred) + " deferred, " + std::to_string(unsupported) +
                         " unsupported. Other fields are kept in the original card.";
        if (preview) {
            plan.changes = std::move(judge.changes);
            plan.parts.push_back({{kind}, 0, counts.downloaded, 0, receipt.deferred});
            plan.note = report.message;
            report.plan = std::move(plan);
            return {{}, std::move(report)};
        }
        auto selected = library.FindAssignment(key);
        if (bool(selected) != bool(assigned) || (assigned && (assigned->generation != selected->generation ||
            selected->profileId != chosen->id))) return Fail(ErrorCode::changed, "The profile assignment changed.");
        if (!assigned && !request.within) {
            if (!library.Assign(key, chosen->id, error, "geos")) return Fail(ErrorCode::failed, error);
            selected = library.FindAssignment(key);
            if (!selected || selected->profileId != chosen->id) return Fail(ErrorCode::changed, "The profile assignment changed.");
        }
        if (stopped()) return interrupted();
        if (!profile.CommitPimChange(error)) return Fail(ErrorCode::failed, error);
        transaction.committed = true;
        report.receipts = judge.Receipts(SyncKinds(request));
        if (!request.within) {
            profile.Log(key, "PC Suite: " + report.message);
            selected->lastSync = NowSeconds();
            if (!library.FinishAssignment(*selected, error))
                return {{ErrorCode::incomplete, {}, 0, true, "Contacts saved. " + error}, std::move(report)};
        }
        return {{}, std::move(report)};
    }
};

}  // namespace frondDevice
