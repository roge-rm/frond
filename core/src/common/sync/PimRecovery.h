#pragma once

#include <set>

#include "PimRules.h"
#include "SyncManager.h"
#include "SyncStore.h"

namespace frondSync {

// Unlinked records from a full list. The records must outlive the search.
// Reserve identical pairs first so a changed namesake can't claim an exact match.
class PimRecovery {
   public:
    void Add(const PimRecord& local) {
        if (local.archived || local.deleted) return;
        const auto keys = PimMatchKeys(local);
        if (keys.empty()) index[""].emplace(local.id, &local);
        for (const auto& key : keys) index[key].emplace(local.id, &local);
    }

    void Consider(uint32_t id, const PimRecord& guest, const std::function<bool(const PimRecord&)>& same) {
        auto keys = PimMatchKeys(guest);
        if (keys.empty()) keys.emplace_back();
        for (const auto& key : keys) {
            const auto row = index.find(key);
            if (row == index.end()) continue;
            for (const auto& [number, local] : row->second) {
                if (taken.count(number) || local->kind != guest.kind || !same(*local)) continue;
                taken.insert(number);
                exact[id] = local;
                return;
            }
        }
    }

    struct Choice {
        SyncDecision decision;
        const PimRecord* local;
    };
    Choice Find(uint32_t id, const PimRecord& guest, SyncJudge* decisions = nullptr) {
        distinct.clear();
        if (auto it = exact.find(id); it != exact.end()) return {SyncDecision::apply, it->second};
        std::map<int64_t, const PimRecord*> candidates;
        for (const auto& key : PimMatchKeys(guest)) {
            const auto row = index.find(key);
            if (row == index.end()) continue;
            for (const auto& [number, local] : row->second)
                if (!taken.count(number) && local->kind == guest.kind) candidates.emplace(number, local);
        }
        if (candidates.empty()) return {SyncDecision::apply, nullptr};
        SyncJudge judge;
        judge.decideMatch = [](const SyncChange& change) { return SyncManager::Get().DecideMatch(change); };
        auto& ask = decisions ? *decisions : judge;
        auto defer = [&] {
            for (const auto& row : candidates) held.insert(row.first);
            return Choice{SyncDecision::defer, candidates.begin()->second};
        };
        for (const auto& row : candidates)
            if (Held(row.first)) return defer();
        for (const auto& [number, local] : candidates) {
            const auto decision = ask.Ask(PossibleChange(*local, guest, id), SyncDecision::defer);
            if (decision == SyncDecision::defer) return defer();
            if (decision == SyncDecision::both) {
                distinct.push_back(number);
                separate[number] = ask.changes.back().id;
                continue;
            }
            taken.insert(number);
            return {decision, local};
        }
        return {SyncDecision::both, candidates.begin()->second};
    }

    // Asks about one record the item may belong to, whether they look alike or not. The record isn't offered to others.
    Choice Ask(uint32_t id, const PimRecord& guest, const PimRecord& local, SyncJudge& ask) {
        distinct.clear();
        const auto decision = ask.Ask(PossibleChange(local, guest, id), SyncDecision::defer);
        if (decision == SyncDecision::defer) {
            held.insert(local.id);
        } else if (decision == SyncDecision::both) {
            distinct.push_back(local.id);
            separate[local.id] = ask.changes.back().id;
        } else {
            taken.insert(local.id);
        }
        return {decision, &local};
    }

    // Once the handheld copy has a profile id, remember the pairs the user kept separate.
    bool Remember(SyncProfile& profile, int64_t record, std::string& error) const {
        for (auto other : distinct)
            if (!profile.KeepSeparate(record, other, error)) return false;
        return true;
    }
    std::map<int64_t, std::string> separate;  // consent to send a distinct record
    bool Held(int64_t id) const { return held.count(id); }

   private:
    std::map<std::string, std::map<int64_t, const PimRecord*>> index;
    std::map<uint32_t, const PimRecord*> exact;
    std::vector<int64_t> distinct;
    std::set<int64_t> taken, held;
};

}  // namespace frondSync
