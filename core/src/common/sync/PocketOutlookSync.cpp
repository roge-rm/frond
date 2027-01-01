#include "PocketOutlookSync.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <vector>

#include "PocketOutlookKind.h"

namespace frondSync {

using namespace pocketOutlook;

namespace {

void Must(bool ok, const std::string& error) {
    if (!ok) throw std::runtime_error(error.empty() ? "Could not update sync profile" : error);
}

}  // namespace

const char* PocketOutlookName(PimKind kind) {
    for (const auto& each : kindList)
        if (each.kind == kind) return each.folder;
    return "";
}

bool PocketOutlookStartAgain(SyncProfile& profile, const std::string& deviceKey, const std::vector<PimKind>& kinds, std::string& error,
                             bool sameHandheld) {
    if (!profile.BeginPimChange(error)) return false;
    for (const auto& kind : kindList) {
        if (std::find(kinds.begin(), kinds.end(), kind.kind) == kinds.end()) continue;
        const auto scope = Scope(deviceKey, kind);
        const auto links = profile.PimLinks(scope, error);
        const auto former = profile.PimLinks(scope + "/former", error);
        bool ok = error.empty();
        // After a reset a number is only a hint. FormerId returns zero for a hint.
        for (auto link : former) {
            if (sameHandheld) continue;
            if (FormerId(link.guestHash)) link.guestHash = "?" + link.guestHash;
            else if (link.guestHash.find('!') == 0) link.guestHash.front() = '?';
            else continue;
            ok = ok && profile.SavePimLink(scope + "/former", link, error);
        }
        for (const auto& link : links)
            ok = ok && profile.SavePimLink(scope + "/former", {uint32_t(link.recordId), link.recordId, link.revision,
                                                               (sameHandheld ? "" : "?") + std::to_string(link.guestId) + ":" + link.guestHash}, error) &&
                 profile.RemovePimLink(scope, link.guestId, error);
        // Another handheld, or an emptied one, can take what this one refused.
        for (const char* value : {"refused", "alone"})
            ok = ok && (sameHandheld || profile.SetDeviceValue(scope, value, "", &error));
        if (!ok) return profile.RollBackPimChange(), false;
    }
    return profile.CommitPimChange(error);
}

void PocketOutlookSubscribe(RraClient& handheld, const std::vector<PimKind>& kinds) {
    handheld.Types();
    std::set<uint32_t> types;
    for (const auto& kind : kindList)
        if (std::find(kinds.begin(), kinds.end(), kind.kind) != kinds.end())
            if (const auto type = TypeOf(handheld, kind)) types.insert(*type);
    handheld.Subscribe(types);
}

PocketOutlookNotes ReadPocketOutlookNotes(SyncProfile& profile, const std::string& deviceKey) {
    PocketOutlookNotes out;
    std::string error;
    const auto kind = std::find_if(std::begin(kindList), std::end(kindList), [](const Kind& each) { return each.notes; });
    const auto scope = Scope(deviceKey, *kind);
    for (const auto& from : {scope, scope + "/former"})
        for (const auto& link : profile.PimLinks(from, error)) {
            out.memos.insert(link.recordId);
            const auto raw = Unpack(Record(link.guestHash));
            if (raw && RraNoteIsFile(RraNotePath(*raw))) out.files.insert(RraNoteFile(RraNotePath(*raw)));
        }
    for (const auto& sent : profile.PendingPimWrites(scope, error)) out.memos.insert(sent.recordId);
    Must(error.empty(), error);
    for (const auto& record : Split(profile.DeviceValue(scope, "theirs"), ',')) out.memos.insert(std::strtoll(record.c_str(), nullptr, 10));
    return out;
}

}  // namespace frondSync
