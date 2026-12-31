#include "PimMerge.h"

#include "PwiNote.h"
#include "PimRecovery.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <vector>

namespace frondSync {

namespace {

using What = SyncChange::What;
using Decision = SyncDecision;

class Merge {
   public:
    Merge(SyncProfile& profile, PimKind kind, PimAction action, const std::string& scope,
          const std::map<uint32_t, PimLink>& links, const std::map<uint32_t, PimGuest>& guests, PimBook& book,
          SyncJudge& judge, PimSyncCounts& counts, std::string& error)
        : profile(profile), kind(kind), action(action), scope(scope), links(links), guests(guests), book(book), judge(judge),
          counts(counts), receipt(judge.Receipt(kind)), error(error) {}

    void Run() {
        CountRemovals();
        if (action == PimAction::synchronize) Recover();
        for (const auto& [id, guest] : guests) try {
            const auto link = links.find(id);
            if (recovered.count(id)) continue;
            if (link == links.end()) Unlinked(id, guest);
            else Linked(id, guest, link->second);
        } catch (const PimBook::RetryRecord&) {
            if (links.count(id)) matched.insert(links.at(id).recordId);
        }
        for (const auto& [id, link] : links) try {
            if (!guests.count(id)) Gone(id, link);
        } catch (const PimBook::RetryRecord&) {
            matched.insert(link.recordId);
        }
        for (const auto& record : Records()) try {
            if (!record.archived && !matched.count(record.id)) Local(record);
        } catch (const PimBook::RetryRecord&) {
            continue;
        }
    }

   private:
    void Check(bool ok) {
        if (!ok) throw std::runtime_error(error.empty() ? "Could not update the sync profile." : error);
    }
    static bool Dead(const PimRecord& r) { return r.deleted || r.archived; }
    PimRecord Find(const PimLink& link) {
        auto record = profile.FindPimRecord(link.recordId);
        if (!record) throw std::runtime_error("Missing mapped profile record");
        return *std::move(record);
    }
    std::vector<PimRecord> Records() {
        std::vector<PimRecord> records;
        Check(profile.ReadPimRecords(kind, false, records, error));
        return records;
    }

    // The deletions each side is in for, for the question about all of them. Goes by the same tests as the merge.
    void CountRemovals() {
        unsigned here = 0, there = 0;
        std::set<int64_t> known;
        for (const auto& [id, link] : links) {
            const auto found = profile.FindPimRecord(link.recordId);
            if (!found) continue;
            const auto& local = *found;
            known.insert(local.id);
            if (judge.Protects(local)) continue;
            const auto guest = guests.find(id);
            if (guest == guests.end() || guest->second.record.archived) {
                if ((guest != guests.end() || !book.Has(id)) && !Dead(local) && action != PimAction::desktopOverwrites &&
                    (action == PimAction::handheldOverwrites || local.revision == link.revision))
                    here++;
            } else if (Dead(local) && (action == PimAction::desktopOverwrites ||
                                       (action == PimAction::synchronize && guest->second.hash == link.guestHash))) {
                there++;
            }
        }
        if (action == PimAction::desktopOverwrites) {
            for (const auto& [id, guest] : guests) there += !links.count(id);
        } else if (action == PimAction::handheldOverwrites) {
            for (const auto& record : Records()) here += !record.archived && !known.count(record.id) && !book.Leaves(record);
        }
        judge.Removals(kind, SyncSide::computer, here, unsigned(links.size()));
        judge.Removals(kind, SyncSide::device, there, unsigned(links.size()));
    }

    SyncChange Change(What what, SyncSide to, const PimRecord* local, const PimGuest* guest, uint32_t id) const {
        SyncChange c;
        c.kind = kind;
        c.what = what;
        c.to = to;
        if (local) c.computer = *local;
        if (guest) c.device = guest->record;
        c.id = std::string(PimKindName(kind)) + (local ? ":c" + std::to_string(local->id) : ":d" + std::to_string(id));
        return c;
    }
    Decision Ask(SyncChange change, Decision usual = Decision::apply) { return judge.Ask(std::move(change), usual); }

    // The profile's record with what the device has in it.
    PimRecord Projected(const PimRecord& local, const PimGuest& guest) const {
        PimRecord r = local;
        book.Take(guest, r);
        return r;
    }
    What Difference(const PimRecord& local, const PimGuest& guest) const {
        if (book.Same(local, guest, true)) return What::category;
        const auto p = Projected(local, guest);
        return p.fields == local.fields && p.extras == local.extras && p.secret == local.secret ? What::category : What::edit;
    }
    bool Alike(const PimRecord& local, const PimGuest& guest) const {
        return Difference(local, guest) == What::category && Projected(local, guest).category == local.category;
    }

    // One step in the profile, all of it or nothing.
    class Step {
       public:
        explicit Step(Merge& m) : m(m), open(m.book.Direct()) {
            if (open && !m.profile.BeginPimChange(m.error)) open = false, m.Check(false);
        }
        ~Step() {
            if (open) m.profile.RollBackPimChange();
        }
        void Commit() {
            if (open) m.Check(m.profile.CommitPimChange(m.error));
            open = false;
        }

       private:
        Merge& m;
        bool open;
    };

    // ---- The writes, each after its answer

    // base is the profile's record it comes from, if there is one.
    void Receive(uint32_t id, const PimGuest& guest, PimRecord local, const PimRecord& base, bool archives = false, const PimRecovery* search = nullptr) {
        book.Still(id, base);
        const int64_t before = local.id ? local.revision : 0;
        book.Take(guest, local);
        local.kind = kind;
        local.deleted = false;
        Step step(*this);
        Check(profile.SavePimRecord(local, error));
        if (search) Check(search->Remember(profile, local.id, error));
        Check(profile.SavePimLink(scope, {id, local.id, local.revision, guest.hash}, error));
        step.Commit();
        matched.insert(local.id);
        if (local.archived) ++counts.archived;
        ++(archives ? counts.deleted : counts.downloaded);
        ++(archives ? receipt.deleted : receipt.fromDevice);
        receipt.touched.push_back({local.id, before, local.revision, id, SyncSide::computer});
    }
    void Send(const PimRecord& local, uint32_t id, const std::string* current, const std::string& change) {
        book.Still(id, local);
        uint32_t newId = 0;
        std::string hash;
        Check(book.Put(id, local, newId, hash, error));
        if (!newId) {
            if (!change.empty()) judge.Unsupported(kind, change);
            return;
        }
        Step step(*this);
        Check(profile.SavePimLink(scope, {newId, local.id, local.revision, hash}, error));
        Check(book.Linked(local, error));
        step.Commit();
        if (current && *current == hash) return;
        ++counts.uploaded;
        ++receipt.toDevice;
        receipt.touched.push_back({local.id, local.revision, local.revision, newId, SyncSide::device});
    }
    void RemoveThere(uint32_t id, const PimRecord* local, const std::string& change) {
        book.Still(id, local ? *local : PimRecord{});
        if (!book.Keeps(id)) Check(book.Remove(id, error));
        if (book.Keeps(id)) return judge.Unsupported(kind, change);
        if (local) Check(profile.RemovePimLink(scope, id, error));
        ++counts.deleted;
        ++receipt.deleted;
        receipt.touched.push_back({local ? local->id : 0, local ? local->revision : 0, local ? local->revision : 0, id,
                                   SyncSide::device});
    }
    void RemoveHere(const PimRecord& local, uint32_t id) {
        book.Still(id, local);
        Check(profile.DeletePimRecord(local.id, local.revision, error));
        ++counts.deleted;
        ++receipt.deleted;
        receipt.touched.push_back({local.id, local.revision, local.revision + 1, id, SyncSide::computer});
    }
    void Relink(uint32_t id, const PimRecord& local, const PimGuest& guest) {
        Check(profile.SavePimLink(scope, {id, local.id, local.revision, guest.hash}, error));
    }

    // ---- The cases

    // Compare only the two sets without links. Reserve identical pairs before asking about edits.
    void Recover() {
        const auto free = [&](uint32_t id, const PimGuest& g) { return !links.count(id) && !Dead(g.record); };
        if (std::none_of(guests.begin(), guests.end(), [&](const auto& g) { return free(g.first, g.second); })) return;
        const auto records = Records();
        std::set<int64_t> linked;
        for (const auto& [id, link] : links) linked.insert(link.recordId);
        PimRecovery search;
        for (const auto& r : records)
            if (!linked.count(r.id) && !book.Leaves(r)) search.Add(r);
        for (const auto& [id, guest] : guests)
            if (free(id, guest))
                search.Consider(id, guest.record, [&](const PimRecord& r) {
                    return r.secret == guest.record.secret && (book.Same(r, guest, false) || Alike(r, guest));
                });
        for (const auto& [id, guest] : guests) {
            if (!free(id, guest)) continue;
            const auto [decision, local] = search.Find(id, guest.record, &judge);
            if (!local) continue;
            recovered.insert(id);
            if (decision == Decision::defer) continue;
            if (decision != Decision::both) matched.insert(local->id);
            try {
                if (decision == Decision::apply) {
                    if (judge.Protects(*local)) continue;
                    book.Still(id, *local);
                    Relink(id, *local, guest);
                } else if (decision == Decision::handheld) {
                    Receive(id, guest, *local, *local, false, &search);
                } else if (decision == Decision::computer) {
                    Send(*local, id, &guest.hash, judge.changes.back().id);
                    Check(search.Remember(profile, local->id, error));
                } else {
                    Receive(id, guest, PimRecord{}, PimRecord{}, false, &search);
                    ++counts.conflicts;
                    ++receipt.conflicts;
                }
            } catch (const PimBook::RetryRecord&) {
                matched.insert(local->id);
            }
        }
        for (const auto& r : records)
            if (search.Held(r.id)) matched.insert(r.id);
        agreed = std::move(search.separate);
    }

    void Unlinked(uint32_t id, const PimGuest& guest) {
        if (action == PimAction::desktopOverwrites) {
            auto c = Change(What::remove, SyncSide::device, nullptr, &guest, id);
            c.overwrites = true;
            const std::string change = c.id;
            if (Ask(std::move(c)) == Decision::apply) RemoveThere(id, nullptr, change);
        } else if (Ask(Change(What::add, SyncSide::computer, nullptr, &guest, id)) == Decision::apply) {
            Receive(id, guest, PimRecord{}, PimRecord{});
        }
    }

    void Linked(uint32_t id, const PimGuest& guest, const PimLink& link) {
        if (guest.record.archived) return Archived(id, guest, link);
        const auto local = Find(link);
        const bool guestChanged = guest.hash != link.guestHash;
        const bool localChanged = local.revision != link.revision;
        const bool dead = Dead(local);
        matched.insert(local.id);
        if (action == PimAction::synchronize && !guestChanged && !localChanged && !dead) return;
        const bool alike = !dead && (Alike(local, guest) || book.Same(local, guest, false));
        // Under a rule a side may be closed to any write, so nothing but the link goes when they say the same.
        if (alike && judge.Rule(kind)) {
            if (!judge.Protects(local)) Relink(id, local, guest);
            return;
        }
        auto ask = [&](What what, SyncSide to, bool overwrites) {
            if (alike) return true;
            auto c = Change(what, to, &local, &guest, id);
            c.overwrites = overwrites;
            return Ask(std::move(c)) == Decision::apply;
        };
        const std::string name = alike ? std::string() : Change(What::edit, SyncSide::device, &local, &guest, id).id;
        const What edit = dead ? What::add : Difference(local, guest);
        if (action == PimAction::desktopOverwrites) {
            if (dead) {
                if (ask(What::remove, SyncSide::device, guestChanged)) RemoveThere(id, &local, name);
            } else if (ask(edit, SyncSide::device, guestChanged)) {
                Send(local, id, &guest.hash, name);
            }
        } else if (action == PimAction::handheldOverwrites) {
            if ((guestChanged || localChanged || dead) && ask(edit, SyncSide::computer, localChanged)) Receive(id, guest, local, local);
        } else if (!guestChanged) {
            if (dead) {
                if (ask(What::remove, SyncSide::device, false)) RemoveThere(id, &local, name);
            } else if (ask(edit, SyncSide::device, false)) {
                Send(local, id, &guest.hash, name);
            }
        } else if (!localChanged) {
            if (ask(edit, SyncSide::computer, false)) Receive(id, guest, local, local);
        } else if (alike) {
            Relink(id, local, guest);
        } else {
            Conflict(id, guest, local);
        }
    }

    PimRecord Copy(const PimRecord& local) const {
        PimRecord copy = local;
        copy.id = 0;
        copy.revision = 0;
        if (kind == PimKind::memos) DetachPwiMemo(copy);
        return copy;
    }

    // Deleted on the device, which has kept what it said for the computer's archive.
    void Archived(uint32_t id, const PimGuest& guest, const PimLink& link) {
        const auto local = Find(link);
        matched.insert(local.id);
        if (local.archived && guest.hash == link.guestHash) return;  // taken before
        if (Dead(local)) {
            if (Ask(Change(What::add, SyncSide::computer, &local, &guest, id)) == Decision::apply) Receive(id, guest, local, local);
            return;
        }
        const bool localChanged = local.revision != link.revision;
        if (action == PimAction::synchronize && localChanged) {
            const auto c = Change(What::conflict, SyncSide::computer, &local, &guest, id);
            const Decision d = Ask(c, Decision::computer);
            if (d == Decision::handheld) Receive(id, guest, local, local, true);
            if (d != Decision::computer) return;
            // The archived copy is a record of its own, and this one goes to the device again.
            Receive(id, guest, Copy(local), local);
            matched.erase(local.id);
            agreed[local.id] = c.id;
            return;
        }
        auto c = Change(What::remove, SyncSide::computer, &local, &guest, id);
        c.overwrites = localChanged;
        if (Ask(std::move(c)) == Decision::apply) Receive(id, guest, local, local, true);
    }

    void Conflict(uint32_t id, const PimGuest& guest, const PimRecord& local) {
        const bool dead = Dead(local);
        const auto change = Change(What::conflict, SyncSide::computer, &local, &guest, id);
        switch (Ask(change, dead ? Decision::handheld : Decision::both)) {
            case Decision::handheld: return Receive(id, guest, local, local);
            case Decision::computer:
                if (dead) return RemoveThere(id, &local, change.id);
                return Send(local, id, &guest.hash, change.id);
            case Decision::both: {
                Receive(id, guest, Copy(local), local);
                ++counts.conflicts;
                ++receipt.conflicts;
                matched.erase(local.id);
                agreed[local.id] = change.id;
                return;
            }
            default: return;
        }
    }

    // A linked record the device doesn't have any more.
    void Gone(uint32_t id, const PimLink& link) {
        if (book.Has(id)) {
            matched.insert(link.recordId);
            return;
        }
        const auto local = Find(link);
        const bool localChanged = local.revision != link.revision;
        matched.insert(local.id);
        if (local.archived && judge.Protects(local)) return;
        if (!Dead(local)) {
            Decision d;
            if (action == PimAction::desktopOverwrites) {
                d = Ask(Change(What::add, SyncSide::device, &local, nullptr, id)) == Decision::apply ? Decision::computer
                                                                                                    : Decision::defer;
            } else if (action == PimAction::synchronize && localChanged) {
                d = Ask(Change(What::conflict, SyncSide::device, &local, nullptr, id), Decision::computer);
            } else {
                auto c = Change(What::remove, SyncSide::computer, &local, nullptr, id);
                c.overwrites = localChanged;
                d = Ask(std::move(c)) == Decision::apply ? Decision::handheld : Decision::defer;
            }
            if (d == Decision::defer) return;
            if (d == Decision::handheld) RemoveHere(local, id);
            else matched.erase(local.id), agreed[local.id] = Change(What::add, SyncSide::device, &local, nullptr, id).id;
        }
        Check(profile.RemovePimLink(scope, id, error));
    }

    // One the device never had, or that goes there again.
    void Local(const PimRecord& local) {
        const auto before = agreed.find(local.id);
        if (before != agreed.end()) return Send(local, 0, nullptr, before->second);
        if (book.Leaves(local)) return;
        if (action == PimAction::handheldOverwrites) {
            auto c = Change(What::remove, SyncSide::computer, &local, nullptr, 0);
            c.overwrites = true;
            if (Ask(std::move(c)) == Decision::apply) RemoveHere(local, 0);
            return;
        }
        const auto c = Change(What::add, SyncSide::device, &local, nullptr, 0);
        if (Ask(c) == Decision::apply) Send(local, 0, nullptr, c.id);
    }

    SyncProfile& profile;
    const PimKind kind;
    const PimAction action;
    const std::string& scope;
    const std::map<uint32_t, PimLink>& links;
    const std::map<uint32_t, PimGuest>& guests;
    PimBook& book;
    SyncJudge& judge;
    PimSyncCounts& counts;
    SyncReceipt& receipt;
    std::string& error;
    std::set<uint32_t> recovered;
    std::set<int64_t> matched;
    std::map<int64_t, std::string> agreed;  // records to send that were asked about already, by change
};

}  // namespace

bool MergePim(SyncProfile& profile, PimKind kind, PimAction action, const std::string& linkScope,
              const std::map<uint32_t, PimLink>& links, const std::map<uint32_t, PimGuest>& guests, PimBook& book,
              SyncJudge& judge, PimSyncCounts& counts, std::string& error) {
    if (action == PimAction::skip) return true;
    try {
        Merge(profile, kind, action, linkScope, links, guests, book, judge, counts, error).Run();
    } catch (const std::runtime_error& e) {
        error = e.what();
        return false;
    }
    return true;
}

}  // namespace frondSync
