#pragma once

#include "PimMerge.h"
#include "Sha256.h"

namespace frondSync {

// An export may be only part of a phone book. Missing entries never imply deletions.
class GeosExport final : public PimBook {
   public:
    bool Leaves(const PimRecord&) const override { return true; }
    bool Has(uint32_t) const override { return true; }
    bool Keeps(uint32_t) const override { return true; }
    bool Remove(uint32_t, std::string&) override { return false; }
    bool Put(uint32_t, const PimRecord&, uint32_t& id, std::string&, std::string&) override {
        id = 0;
        return true;
    }
    void Take(const PimGuest& guest, PimRecord& local) const override {
        for (const auto& [key, value] : guest.record.fields) local.fields[key] = value;
        for (const auto& [key, value] : guest.record.extras) local.extras[key] = value;
    }

    // Use a distinct source per phone and guest file. Only link records with a stable identity.
    bool Receive(SyncProfile& profile, const std::string& source, PimKind kind,
                 const std::map<uint32_t, PimGuest>& guests, SyncJudge& judge,
                 PimSyncCounts& counts, std::string& error) {
        error.clear();
        if (source.empty() || guests.empty()) return error = "Missing GEOS source or records.", false;
        for (const auto& [id, guest] : guests)
            if (!id || guest.record.kind != kind || guest.hash.empty())
                return error = "Invalid GEOS record.", false;
        const auto scope = "geos/export/" + source + "/" + PimKindName(kind);
        if (!profile.BeginPimChange(error)) return false;
        std::map<uint32_t, PimLink> links;
        for (const auto& link : profile.PimLinks(scope, error)) links.emplace(link.guestId, link);
        if (kind == PimKind::contacts)
            for (const auto& [id, entry] : guests)
                if (links.count(id) && links.at(id).guestHash != entry.hash) {
                    profile.RollBackPimChange();
                    return error = "Ambiguous GEOS contact identity.", false;
                }
        PimSyncCounts staged{};
        if (!error.empty() ||
            !MergePim(profile, kind, PimAction::synchronize, scope, links, guests, *this, judge, staged, error) ||
            !profile.CommitPimChange(error)) {
            profile.RollBackPimChange();
            return false;
        }
        counts = staged;
        return true;
    }
};

}  // namespace frondSync
