#include "ZaurusSync.h"

#include <chrono>
#include <thread>

#include "ZaurusContacts.h"
#include "../sync/PimMerge.h"
#include "../sync/Sha256.h"
#include "../sync/SyncManager.h"

namespace frondDevice {
namespace {
using namespace frondSync;
constexpr auto contacts = PimKind::contacts;

std::string Hash(const std::string& text) {
    return Sha256Hex(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

struct ImportBook final : PimBook {
    bool Put(uint32_t, const PimRecord&, uint32_t&, std::string&, std::string&) override { return false; }
    bool Remove(uint32_t, std::string&) override { return false; }
    // A missing record leaves the local copy alone. Never match by a name alone.
    bool Has(uint32_t) const override { return true; }
    bool Leaves(const PimRecord&) const override { return true; }
    void Take(const PimGuest& from, PimRecord& to) const override {
        ZaurusContact::ClearMapped(to.fields);
        for (const auto& [field, value] : from.record.fields) to.fields[field] = value;
    }
};

struct Transaction {
    SyncProfile& profile;
    bool committed{false};
    ~Transaction() { if (!committed) profile.RollBackPimChange(); }
};

class ZaurusSession final : public Session {
   public:
    ZaurusSession(ByteLink& link, Access access, int timeoutMs)
        : Session(access), link(link), wire(link, timeoutMs) {}

    Error Start() {
        if (auto e = wire.Open(); !e.ok()) return e;
        info.family = Family::zaurus;
        info.maker = "Sharp";
        info.model = "SL-C3000";
        capabilities.deviceStartsJobs = true;
        capabilities.pim.push_back({contacts, false, !ReadOnly(), true});
        return {};
    }
    ~ZaurusSession() override {
        if (wire.Usable()) wire.Close();
    }

   private:
    void DoWake() override { link.Wake(); }
    Error DoIdle(int) override { return {}; }

    Result<JobReport> DoPreviewSync(const SyncRequest& request, const JobControl& control) override {
        return Import(request, control, true);
    }
    Result<JobReport> DoSync(const SyncRequest& request, const JobControl& control) override {
        return Import(request, control, false);
    }

    Result<JobReport> Import(const SyncRequest& request, const JobControl& control, bool preview) {
        const auto start = link.NowNs();
        auto expired = [&] { return control.deadlineMs && (link.NowNs() - start) / 1000000 >= control.deadlineMs; };
        auto stop = [&] { return Cancelled() || expired(); };
        auto stopped = [&] { return Error{Cancelled() ? ErrorCode::cancelled : ErrorCode::timedOut}; };
        if (request.deviceKey.empty() || request.deviceKey.find('\0') != std::string::npos)
            return {{ErrorCode::refused, {}, 0, true, "Choose a paired Zaurus."}};
        if (!preview && (!request.expected || request.expected->empty()))
            return {{ErrorCode::refused, {}, 0, true, "Preview the contacts first."}};
        for (const auto& [kind, rule] : request.rules)
            if (kind != contacts && rule.direction != SyncDirection::off) return {{ErrorCode::unsupported}};
        auto judge = JudgeFor(request, control);
        if (!judge.Rule(contacts) || judge.Rule(contacts)->direction != SyncDirection::receive)
            return {{ErrorCode::unsupported, {}, 0, true, "Choose receive only for contacts."}};
        judge.rules[contacts].deletes = false;
        judge.planOnly = preview;
        judge.wait = [&](bool answered) {
            if (!answered) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return !stop();
        };

        SyncLibrary library;
        std::string why;
        auto failed = [&] { return Error{ErrorCode::failed, {}, 0, true, why}; };
        const auto root = request.root.empty() ? SyncManager::Get().Root() : request.root;
        if (!library.OpenExisting(root, why)) return {failed()};
        const auto pairing = MachineDeviceKey(request.deviceKey);
        const auto assigned = library.FindAssignment(pairing);
        auto reassigned = [&] {
            if (!request.profile.empty()) return false;
            const auto now = library.FindAssignment(pairing);
            return bool(assigned) != bool(now) || (assigned && (now->generation != assigned->generation ||
                                                               now->profileId != assigned->profileId));
        };
        auto chosen = request.profile.empty() && assigned ? library.FindProfile(assigned->profileId)
            : library.FindProfile(request.profile.empty() ? "Default" : request.profile);
        if (!chosen) return {{ErrorCode::notFound, {}, 0, true, "Choose an existing sync profile."}};

        if (control.progress) control.progress({Progress::Stage::reading, "contacts"});
        if (stop()) return {stopped()};
        auto read = wire.Read(stop);
        if (!wire.Usable()) SetUnusable();
        if (stop()) return {stopped()};
        if (!read.ok()) return {read.error};

        std::map<std::string, unsigned> omitted;
        std::map<uint32_t, PimGuest> guests;
        for (const auto& contact : read.value) {
            auto [it, added] = guests.try_emplace(contact.id);
            if (!contact.id || !added) return {{ErrorCode::badData}};
            for (const char* label : contact.omitted) ++omitted[label];
            auto& guest = it->second;
            guest.id = contact.id;
            guest.record.kind = contacts;
            guest.record.fields = contact.fields;
            guest.hash = Hash(contact.raw);
        }

        ProfileSyncLock lock;
        if (!preview && !request.within && !lock.Acquire(root, chosen->id, why)) return {{ErrorCode::busy}};
        auto current = library.FindProfile(chosen->id);
        if (!current || current->folder != chosen->folder || reassigned()) return {{ErrorCode::changed}};
        SyncProfile profile;
        if (!profile.OpenExisting(library.ProfilePath(*chosen), why)) return {failed()};
        if (!profile.BeginPimChange(why, !preview)) return {failed()};
        Transaction change{profile};

        // Pairing and links are scoped to this profile. A preview never assigns a handheld.
        const std::string scope = "zaurus/SL-C3000/contacts/" + Hash(pairing);
        std::string text = scope + " " + Hash(wire.Fingerprint()) + " " + Hash(root) + " " + std::to_string(chosen->id) + " " +
                           std::to_string(profile.PcId()) + " " + judge.Text() + "\n";
        text += request.profile.empty() ? "a" + (assigned ? assigned->generation : "") + "\n"
                                        : "p" + Hash(request.profile) + "\n";
        for (const auto& [id, guest] : guests) text += "g" + std::to_string(id) + " " + guest.hash + "\n";
        std::map<uint32_t, PimLink> links;
        for (auto& item : profile.PimLinks(scope, why)) links.emplace(item.guestId, std::move(item));
        if (!why.empty()) return {failed()};
        for (const auto& [id, item] : links)
            text += "l" + std::to_string(id) + " " + std::to_string(item.recordId) + " " +
                    std::to_string(item.revision) + " " + item.guestHash + "\n";
        std::vector<PimRecord> records;
        if (!profile.ReadPimRecords(contacts, true, records, why)) return {failed()};
        for (const auto& record : records)
            text += "c" + std::to_string(record.id) + " " + std::to_string(record.revision) + "\n";

        JobReport report;
        auto& plan = report.plan.emplace();
        plan.token = Hash(text);
        if (!preview && plan.token != *request.expected) return {{ErrorCode::changed}};
        if (stop()) return {stopped()};
        // Keep all records in the token. An empty linked record still clears its mapped fields.
        unsigned skipped = 0;
        for (auto it = guests.begin(); it != guests.end();) {
            if (it->second.record.fields.empty() && !links.count(it->first)) {
                ++skipped;
                it = guests.erase(it);
            } else ++it;
        }
        ImportBook book;
        PimSyncCounts counts;
        if (!MergePim(profile, contacts, PimAction::synchronize, scope, links, guests, book, judge, counts, why))
            return {stop() ? stopped() : failed()};
        if (counts.uploaded || counts.deleted) return {{ErrorCode::refused}};
        plan.parts.push_back({{contacts}, 0, counts.downloaded, 0, counts.conflicts});
        plan.changes = judge.changes;
        plan.note = std::to_string(read.value.size()) + (read.value.size() == 1 ? " contact" : " contacts") +
                    " on the Zaurus. Only the host library changes.";
        if (skipped)
            plan.note += " " + std::to_string(skipped) + (skipped == 1 ? " contact has" : " contacts have") +
                         " nothing to import.";
        if (!omitted.empty()) {
            const char* separator = " Not imported: ";
            for (const auto& [label, count] : omitted) {
                plan.note += separator + label + " (" + std::to_string(count) + ")";
                separator = ", ";
            }
            plan.note += ".";
        }
        report.message = plan.note;
        if (stop()) return {stopped()};
        if (reassigned()) return {{ErrorCode::changed}};
        if (!preview) {
            if (!profile.CommitPimChange(why)) return {failed()};
            change.committed = true;
            report.receipts = judge.Receipts(SyncKinds(request));
        }
        return {{}, std::move(report)};
    }

    ByteLink& link;
    ZaurusContacts wire;
};
}  // namespace

Result<std::unique_ptr<Session>> OpenZaurusSync(ByteLink& link, Access access, int timeoutMs) {
    auto session = std::make_unique<ZaurusSession>(link, access, timeoutMs);
    if (auto e = session->Start(); !e.ok()) return {e};
    return {{}, std::move(session)};
}

Error EnableZaurusContacts(ByteLink& link, const std::function<bool()>& confirmStockC3000ContactsUnknownRom,
                           int timeoutMs) {
    ZaurusContacts wire(link, timeoutMs);
    auto result = wire.Enable(confirmStockC3000ContactsUnknownRom);
    if (!wire.Usable()) return result;
    auto end = wire.Close();
    return result.ok() ? end : result;
}

}  // namespace frondDevice
