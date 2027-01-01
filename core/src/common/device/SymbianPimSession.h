#pragma once

#include "DeviceSession.h"
#include "../device_type5.h"
#include "../sync/NokiaSync.h"

namespace frondDevice {

// One 9300 SyncML service claimed by Sync Manager. Its job keeps the profile locked
// and the OBEX link alive. The USB pump calls Checkpoint before each bounded step.
class SymbianPimSession final : public Session {
   public:
    SymbianPimSession(frondSync::ObexClient& link, frondSync::SyncProfile& profile, const frondSync::Assignment& job)
        : Session(Access::readWrite), link(link), profile(profile), key(job.deviceKey), scope(key + "/" + job.generation) {
        if (!link.Reusable() || !profile.IsOpen() || job.kind != "symbian" || key.empty() || job.generation.empty()) {
            SetUnusable();
            return;
        }
        info.family = Family::nokiaSymbian;
        info.maker = "Nokia";
        info.model = "9300";
        info.nativeType = deviceTypeNokia9300;
        for (const auto& store : frondSync::NokiaSyncStores())
            for (auto kind : store.kinds) capabilities.pim.push_back({kind, true, true, false, store.name});
    }

    void Checkpoint() const {
        if (Cancelled()) throw std::runtime_error("Sync cancelled.");
    }

   private:
    frondSync::ObexClient& link;
    frondSync::SyncProfile& profile;
    const std::string key, scope;

    void DoWake() override {}  // The USB pump never sleeps.
    Error DoIdle(int) override { return {}; }

    Result<JobReport> DoSync(const SyncRequest& r, const JobControl& control) override {
        using namespace frondSync;
        if (!r.within || r.deviceKey != key || !r.profile.empty() || !r.root.empty() ||
            !r.rules.empty() || !r.decisions.empty() || r.expected || r.previewAll ||
            r.askAllRemovals || r.linkIdentical || r.trustMarks || control.deadlineMs ||
            control.decide || control.decideMatch || control.decideRemovals)
            return {{ErrorCode::unsupported, {}, 0, true, "Use the assigned 9300 sync settings."}};
        JobReport report;
        bool enabled = false;
        for (const auto& capability : capabilities.pim) {
            const auto action = profile.GetPimAction(key, capability.kind);
            if (action != PimAction::skip && action != PimAction::synchronize)
                return {{ErrorCode::refused, {}, 0, true, "The 9300 session cannot overwrite a store."}};
            SyncReceipt receipt;
            receipt.kind = capability.kind;
            if (action == PimAction::synchronize) {
                receipt.state = SyncReceipt::State::done;
                enabled = true;
            }
            report.receipts.push_back(receipt);
        }
        if (!enabled) return {{}, std::move(report)};
        if ((control.beforeFirstWrite && !control.beforeFirstWrite(nullptr)) || Cancelled())
            return {{ErrorCode::cancelled}};
        for (const auto& receipt : report.receipts) {
            const auto expected = receipt.state == SyncReceipt::State::done ? PimAction::synchronize : PimAction::skip;
            if (profile.GetPimAction(key, receipt.kind) != expected)
                return {{ErrorCode::changed, {}, 0, true, "The 9300 sync settings changed."}};
        }
        SyncMlResult result;
        Error failure;
        try {
            result = SyncNokiaPhone(link, profile, key, scope, [&](const std::string& store, int, int) {
                if (control.progress) control.progress({Progress::Stage::reading, store});
                Checkpoint();
            }, {}, &result);
            if (!link.Reusable()) SetUnusable();
        } catch (const std::exception& e) {
            SetUnusable();
            report.rollback = JobReport::Rollback::notPossible;
            failure = {Cancelled() ? ErrorCode::cancelled : ErrorCode::uncertain, {}, 0, false, e.what()};
        }
        report.changed = result.deviceChanged;
        for (auto& receipt : report.receipts) {
            if (receipt.state == SyncReceipt::State::notStarted) continue;
            const auto& counts = result.counts[receipt.kind];
            receipt.toDevice = counts.uploaded;
            receipt.fromDevice = counts.downloaded;
            receipt.deleted = counts.deleted;
            receipt.conflicts = counts.conflicts;
            const auto pending = result.unconfirmed.find(receipt.kind);
            if (pending != result.unconfirmed.end()) receipt.unconfirmed = pending->second;
            if (!failure.ok() || receipt.unconfirmed || result.refused || result.phoneOnly || result.pcOnly)
                receipt.state = SyncReceipt::State::partly;
        }
        if (!failure.ok()) return {failure, std::move(report)};
        report.message = std::to_string(result.phoneOnly) + " phone items skipped, " +
                         std::to_string(result.pcOnly) + " profile items skipped, " +
                         std::to_string(result.refused) + " writes refused or missing confirmation or mapping.";
        if (result.refused || !result.unconfirmed.empty())
            return {{ErrorCode::incomplete, {}, 0, false, report.message}, std::move(report)};
        return {{}, std::move(report)};
    }
};

}  // namespace frondDevice
