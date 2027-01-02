#pragma once

#include <algorithm>

#include "DeviceSession.h"
#include "../sync/MRouterPhone.h"
#include "../sync/PhoneStores.h"

namespace frondDevice {

struct PhonePimSetup {
    std::string computer{"PC Suite"};  // the name used for the discovery. OBEX only
    std::string remoteSync{"Frond"};   // the name of the settings in the phone's Remote sync. Sony Ericsson only
    // Receive only unless this is set: the phone's changes come into the profile, and no item or delete ever goes to the
    // phone, whatever it asks for. Set it only once the user has agreed to have this phone changed. Then the sync goes
    // both ways in the stores that take items, see Can().pim. Changes that waited in the profile are sent too, deletions
    // included.
    bool allowWrites{false};
    // Whether a deletion on the phone deletes the profile's record, if nobody changed it since. Apart from allowWrites.
    // Off, the record stays, the deletion is in Waiting() and the receipt's skipped, and it's asked about on every sync
    // until this is on or there's a choice for it. Turning it on takes the deletions that wait, in the next sync.
    bool allowProfileDeletes{false};
};

// Contacts, calendar and tasks of a phone that offers SyncML over OBEX, or of a Sony Ericsson P800, P900 or P910i over
// its cable, on a link the caller supplies.
//
// OBEX: first run DiscoverStoresByStartingSync for phone, with the user's consent. Only the stores and formats in it are
// used, and Left() has the others. Give each phone its own deviceKey, see PhonePairingKey, and assign it with kind
// "symbian". The first sync with a key remembers the phone by the address it gives itself, and another phone is then
// refused. That can't tell phones apart that give themselves the same address, like IMEI:000000000000000.
//
// Sony Ericsson: first run Connect and IdentifyMRouter, and sync without allowWrites. Phone() then also has what the
// phone said in the sync, so keep that for the next session. Until it has said which items it takes all stores
// are receive only. The caller makes up a deviceKey for each phone, as the P900's ID is too short for PhonePairingKey.
// Phones that give themselves the same address can't be told apart here either. Call Serve on the client between syncs. MRouterPhone.h says what a sync changes on the phone.
//
// Each Sync is a whole SyncML session, which the phone shows and takes note of also when it's receive only. There is no
// preview, as the phone sends its changes right away. PreviewSync and rules are refused, so are overwrites in the
// profile's PimAction. Set within in the request, as the caller holds the profile's lock.
//
// What a Sync answers:
// - A store the phone refuses or doesn't send whole keeps its anchor, links and records. The others are synced, and
//   the answer is incomplete.
// - If nothing could be synced it's refused, or unsupported if no store can be used. Nothing was changed.
// - If the link breaks or it's cancelled, everything stays as it was in the profile. It's disconnected if nothing was
//   written to the phone, incomplete if the phone confirmed some writes and uncertain if it didn't answer for some. The
//   next sync sorts that out. A Sony Ericsson syncs its stores one by one, so those that had finished stay as they are
//   then, have done in their receipt, and the answer is incomplete.
// - Waiting() has what was left as it is on both sides: possible matches, records whose item was deleted on the phone or
//   is missing there, and new records that may be on the phone already. None of them is deleted, doubled or sent to the
//   phone by itself. Deletions that weren't taken count as skipped in the receipt, the others as deferred. They come up
//   again on each sync until they're settled. mayBeThere says that a missing item may still be on the phone.
// - If the next sync compares everything, the receipt's compareAll says why. An item that's missing then is never taken
//   as deleted.
//
// To settle one, put its change's id with one of the allowed decisions in the next request's decisions. No expected is
// needed. The id only fits this phone, its store and both sides as they were, so an older choice does nothing and is in
// UnusedChoices(). If nothing was saved all of them are, and can be given again. Those for a store that wasn't synced are
// in UntriedChoices().
//
// The job keeps the profile locked and the link alive. A link that polls calls Checkpoint before each bounded step.
// Without that, Cancel waits for the phone's next message. A sync that has begun to write always finishes first.
class PhonePimSession : public Session {
   public:
    PhonePimSession(frondSync::ObexClient& link, frondSync::SyncProfile& profile, const frondSync::Assignment& job,
                    const frondSync::PhoneIdentity& phone, const PhonePimSetup& setup = {})
        : PhonePimSession(Obex(link, setup.computer), profile, job, frondSync::ChoosePhoneStores(phone, setup.allowWrites), true) {
        Describe(phone, setup);
    }
    PhonePimSession(frondSync::MRouterClient& link, frondSync::SyncProfile& profile, const frondSync::Assignment& job,
                    const frondSync::PhoneIdentity& phone, const PhonePimSetup& setup = {})
        : PhonePimSession(MRouter(link, setup.remoteSync), profile, job, frondSync::ChooseMRouterStores(phone, setup.allowWrites), true) {
        Describe(phone, setup);
    }

    // What the session was made with, and what a Sony Ericsson said in its syncs since.
    const frondSync::PhoneIdentity& Phone() const { return phone; }

    // The phone's stores that weren't used, by name, and why. Includes those the last Sync left out.
    const std::map<std::string, std::string>& Left() const { return left; }

    // From the last Sync, empty if nothing was saved. A store that wasn't synced has what was there after its last one,
    // which isn't in the receipts.
    const std::vector<frondSync::SyncMlWaiting>& Waiting() const { return waiting; }
    // The ids in the last request's decisions that didn't fit what was there.
    const std::vector<std::string>& UnusedChoices() const { return unused; }
    // Those for a store that wasn't synced, so nobody looked at them. Give them again next time.
    const std::vector<std::string>& UntriedChoices() const { return untried; }
    // The stores that are compared in full next time and why, by name. Has those without a receipt too.
    const std::map<std::string, std::string>& CompareAll() const { return compareAll; }

    void Checkpoint() const {
        if (!writing && Cancelled()) throw std::runtime_error("Sync cancelled.");
    }

   protected:
    // With separate off, a store the phone refuses stops the sync.
    PhonePimSession(frondSync::ObexClient& link, frondSync::SyncProfile& profile, const frondSync::Assignment& job,
                    frondSync::PhoneStores stores, std::string computer, bool separate)
        : PhonePimSession(Obex(link, std::move(computer)), profile, job, std::move(stores), separate) {}

   private:
    // The phone's own way to sync.
    struct Route {
        std::function<bool()> reusable;
        std::function<void()> finish;  // after a sync that failed with the phone still there
        std::function<frondSync::SyncMlResult(PhonePimSession&, const frondSync::PhoneSyncOptions&, frondSync::SyncMlServer::Progress,
                                              frondSync::SyncMlResult*)> sync;
    };
    static Route Obex(frondSync::ObexClient& link, std::string computer) {
        return {[&link] { return link.Reusable(); }, [&link] { link.Finish(); },
                [&link, computer = std::move(computer)](PhonePimSession& s, const auto& options, auto progress, auto* partial) {
                    return frondSync::SyncPhoneStores(link, s.profile, s.key, s.scope, computer, s.stores.use, options,
                                                      std::move(progress), {}, partial);
                }};
    }
    static Route MRouter(frondSync::MRouterClient& link, std::string name) {
        return {[&link] { return link.Connected(); }, [] {},
                [&link, name = std::move(name)](PhonePimSession& s, const auto& options, auto progress, auto* partial) {
                    return frondSync::SyncMRouterPhone(link, s.profile, s.key, s.scope,
                                                       {name, &s.phone, s.stores.use, options, [&s] { s.Checkpoint(); }, {}},
                                                       std::move(progress), partial);
                }};
    }

    PhonePimSession(Route way, frondSync::SyncProfile& profile, const frondSync::Assignment& job, frondSync::PhoneStores stores, bool separate)
        : Session(Access::readWrite), route(std::move(way)), profile(profile), key(job.deviceKey), scope(key + "/" + job.generation),
          separate(separate), stores(std::move(stores)), left(this->stores.left) {
        if (!route.reusable() || !profile.IsOpen() || job.kind != "symbian" || key.empty() || job.generation.empty()) {
            SetUnusable();
            return;
        }
        choicesAlone = separate;
        for (const auto& store : this->stores.use)
            for (auto kind : store.kinds) capabilities.pim.push_back({kind, !store.receiveOnly, true, false, store.name});
    }
    void Describe(const frondSync::PhoneIdentity& from, const PhonePimSetup& setup) {
        phone = from;
        allowProfileDeletes = setup.allowProfileDeletes;
        info.maker = phone.maker;
        info.model = phone.model;
        info.osVersion = phone.software;
        if (key.rfind("phone:", 0) == 0) info.stableId = key;
    }

    const Route route;
    frondSync::SyncProfile& profile;
    frondSync::PhoneIdentity phone;
    const std::string key, scope;
    const bool separate;
    const frondSync::PhoneStores stores;
    std::map<std::string, std::string> left;
    std::vector<frondSync::SyncMlWaiting> waiting;
    std::vector<std::string> unused, untried;
    std::map<std::string, std::string> compareAll;
    bool allowProfileDeletes{false};
    bool writing{false};  // owner thread only, through the last phone acknowledgement

    void DoWake() override {}  // The link's own pump looks at Cancelled.
    Error DoIdle(int) override { return {}; }

    Result<JobReport> DoSync(const SyncRequest& r, const JobControl& control) override {
        using namespace frondSync;
        waiting.clear();
        unused.clear();
        untried.clear();
        compareAll.clear();
        if (separate)
            for (const auto& choice : r.decisions) unused.push_back(choice.first);
        if (!r.within || r.deviceKey != key || !r.profile.empty() || !r.root.empty() ||
            !r.rules.empty() || (!separate && !r.decisions.empty()) || r.expected || r.previewAll ||
            r.askAllRemovals || r.linkIdentical || r.trustMarks || control.deadlineMs ||
            control.decide || control.decideMatch || control.decideRemovals)
            return {{ErrorCode::unsupported, {}, 0, true, "Use the phone's assigned sync settings."}};
        if (stores.use.empty()) {
            TakeLeftOut(r);
            return {{ErrorCode::unsupported, {}, 0, true, "The phone has no store Frond can sync." + Reasons(stores.left)}};
        }
        left = stores.left;
        JobReport report;
        bool enabled = false;
        for (const auto& capability : capabilities.pim) {
            const auto action = profile.GetPimAction(key, capability.kind);
            if (action != PimAction::skip && action != PimAction::synchronize)
                return {{ErrorCode::refused, {}, 0, true, "The phone's stores can't be overwritten."}};
            SyncReceipt receipt;
            receipt.kind = capability.kind;
            if (action == PimAction::synchronize) {
                receipt.state = SyncReceipt::State::done;
                enabled = true;
            }
            report.receipts.push_back(receipt);
        }
        if (!enabled) {
            TakeLeftOut(r);
            return {{}, std::move(report)};
        }
        if ((control.beforeFirstWrite && !control.beforeFirstWrite(nullptr)) || Cancelled())
            return {{ErrorCode::cancelled}};
        for (const auto& receipt : report.receipts) {
            const auto expected = receipt.state == SyncReceipt::State::done ? PimAction::synchronize : PimAction::skip;
            if (profile.GetPimAction(key, receipt.kind) != expected)
                return {{ErrorCode::changed, {}, 0, true, "The phone's sync settings changed."}};
        }
        SyncMlResult result;
        Error failure;
        bool someDone = false;  // it failed after a store was synced and saved
        struct Reset {
            bool& flag;
            ~Reset() { flag = false; }
        } reset{writing};
        try {
            result = route.sync(*this, {separate, allowProfileDeletes, r.decisions},
                                [&](const std::string& store, int, int total) {
                if (control.progress) control.progress({total ? Progress::Stage::writing : Progress::Stage::reading, store});
                Checkpoint();
                if (total) writing = true;
            }, &result);
            if (!route.reusable()) SetUnusable();
        } catch (const std::exception& e) {
            ErrorCode code = ErrorCode::disconnected;
            if (separate && route.reusable()) {
                // The phone is still there and didn't like something.
                const bool no = dynamic_cast<const ObexRefusal*>(&e) || dynamic_cast<const SyncMlRefusal*>(&e);
                code = no ? ErrorCode::refused : ErrorCode::failed;
                route.finish();
            }
            if (!separate || !route.reusable()) SetUnusable();
            someDone = std::any_of(result.details.begin(), result.details.end(), [](const auto& d) { return d.second.finished; });
            if (!result.unconfirmed.empty()) code = ErrorCode::uncertain;
            else if (result.deviceChanged || someDone) code = ErrorCode::incomplete;
            else if (!writing && Cancelled()) code = ErrorCode::cancelled;
            failure = {code, {}, 0, !result.deviceChanged && result.unconfirmed.empty(), e.what()};
        }
        compareAll = result.compareAll;
        if (failure.ok() || someDone) Took(result);
        for (const auto& [store, why] : result.left) left[store] = why;
        report.changed = result.deviceChanged || !result.unconfirmed.empty();
        if (!failure.ok() && report.changed) report.rollback = JobReport::Rollback::notPossible;
        for (auto& receipt : report.receipts) {
            if (receipt.state == SyncReceipt::State::notStarted) continue;
            const auto& counts = result.counts[receipt.kind];
            receipt.toDevice = counts.uploaded;
            receipt.fromDevice = counts.downloaded;
            receipt.deleted = counts.deleted;
            receipt.conflicts = counts.conflicts;
            const auto pending = result.unconfirmed.find(receipt.kind);
            if (pending != result.unconfirmed.end()) receipt.unconfirmed = pending->second;
            const auto& detail = result.details[receipt.kind];
            receipt.unsupported = detail.unsupported;
            receipt.deferred = detail.deferred;
            receipt.skipped = detail.skipped;
            for (const auto& store : stores.use)
                if (const auto why = result.compareAll.find(store.name);
                    why != result.compareAll.end() && std::count(store.kinds.begin(), store.kinds.end(), receipt.kind))
                    receipt.compareAll = why->second;
            if (receipt.unconfirmed || detail.refused || detail.unsupported || detail.deferred)
                receipt.state = SyncReceipt::State::partly;
            else if ((!failure.ok() || !result.left.empty()) && !detail.finished)
                receipt.state = detail.confirmed ? SyncReceipt::State::partly : SyncReceipt::State::notStarted;
        }
        if (!failure.ok()) return {failure, std::move(report)};
        report.message = std::to_string(result.phoneOnly) + " phone items skipped, " +
                         std::to_string(result.pcOnly) + " profile items skipped, " +
                         std::to_string(result.refused) + " writes refused or missing confirmation or mapping.";
        if (!result.left.empty()) report.message += Reasons(result.left);
        if (separate)
            for (const auto& [store, why] : result.compareAll)
                report.message += " " + store + ": " + why + " The next sync compares everything.";
        if (!untried.empty()) report.message += " " + std::to_string(untried.size()) + " choices are for a store that wasn't synced.";
        if (!unused.empty()) report.message += " " + std::to_string(unused.size()) + " choices didn't fit any more.";
        if (result.refused || !result.unconfirmed.empty())
            return {{ErrorCode::incomplete, {}, 0, false, report.message}, std::move(report)};
        if (!result.left.empty()) return {{ErrorCode::incomplete, {}, 0, true, report.message}, std::move(report)};
        return {{}, std::move(report)};
    }

    // What waits when nothing is synced.
    void TakeLeftOut(const SyncRequest& r) {
        if (!separate) return;
        frondSync::SyncMlResult result;
        frondSync::SyncMlServer::AddLeftOut(profile, key, scope, {}, r.decisions, result);
        Took(result);
    }
    void Took(const frondSync::SyncMlResult& result) {
        waiting = result.waiting;
        compareAll = result.compareAll;
        untried.assign(result.untried.begin(), result.untried.end());
        unused.erase(std::remove_if(unused.begin(), unused.end(),
                                    [&](const auto& id) { return result.used.count(id) || result.untried.count(id); }), unused.end());
    }

    static std::string Reasons(const std::map<std::string, std::string>& left) {
        std::string out;
        for (const auto& [store, why] : left) out += " " + store + ": " + why;
        return out;
    }
};

}  // namespace frondDevice
