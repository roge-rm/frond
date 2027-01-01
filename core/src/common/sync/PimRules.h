#ifndef FROND_SYNC_PIM_RULES_H
#define FROND_SYNC_PIM_RULES_H

// What an organiser sync may do, what it would do and what it did, and the one place that decides on each change.
// Every engine asks SyncJudge where a record or link would be written, on either side, and writes nothing, no link
// and no clean mark for a change it answers with defer. That one comes up again on the next sync.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "PimRecord.h"

namespace frondSync {

enum class SyncSide { computer, device };
// As seen from the computer: receive only changes the profile, send only the device.
enum class SyncDirection { both, receive, send, off };

struct SyncRule {
    SyncDirection direction{SyncDirection::both};
    bool deletes{true};
    // Off, a private record in the profile is left alone from both sides. A new private one on the device still comes in.
    bool privates{false};
    bool preview{false};   // ask about every change
    bool To(SyncSide side) const {
        return direction == SyncDirection::both ||
               direction == (side == SyncSide::device ? SyncDirection::send : SyncDirection::receive);
    }
};
using SyncRuleSet = std::map<PimKind, SyncRule>;

// apply is for a change on one side. On a conflict handheld and computer say whose version stays, and both keeps
// the two as separate records.
enum class SyncDecision { defer, apply, handheld, computer, both };

struct SyncChange {
    enum class What { add, edit, remove, conflict, category };  // category: nothing else differs
    enum class Why { none, direction, deletes, privateRecord, oneWayConflict, unsupported };
    std::string id{};  // the same in the preview and the sync that uses it
    PimKind kind{PimKind::contacts};
    What what{What::edit};
    SyncSide to{SyncSide::computer};  // where it lands; for a conflict it can be either
    // Not set where there's none. One deleted in the profile has its deleted flag. Private ones only have their id,
    // revision and flags in what callers are given.
    std::optional<PimRecord> computer{}, device{};
    bool overwrites{false};  // an overwrite that loses what only the other side has
    bool held{false};        // waits since an earlier sync. A deletion that does needs a yes
    std::vector<SyncDecision> allowed{};  // defer always is
    Why why{Why::none};                   // why it can't be done, or why less is allowed
    bool possibleMatch{false};  // no link yet, so neither side wins without an answer
    bool Allows(SyncDecision decision) const;
};
// Leaves a private record's id, revision and flags.
void RedactSyncChange(SyncChange& change);
bool PossiblePimMatch(const PimRecord& local, const PimRecord& device);
SyncChange PossibleChange(const PimRecord& local, const PimRecord& device, uint32_t id);
const char* SyncWhyName(SyncChange::Why why);

std::string SyncRemovalsId(PimKind kind, SyncSide from);

// The deletions one side would make in a kind, asked about together before any of them.
struct SyncRemovals {
    std::string id{};
    PimKind kind{PimKind::contacts};
    SyncSide from{SyncSide::computer};  // the side that would lose them
    unsigned count{0}, linked{0};       // linked: how many records both sides know
    bool complete{true};                // false while more may follow
    bool held{false};                   // some wait since an earlier sync, so it's asked about however small
    // All of them, 20 or more, or 3 or more that are at least a quarter; and any with more to follow.
    bool Large() const {
        return count && (!complete || count >= linked || count >= 20 || (count >= 3 && count * 4 >= linked));
    }
};

// What came of one kind.
struct SyncReceipt {
    // deferred: nothing was done and something waits. partly: some was done and some waits or isn't confirmed.
    enum class State { notStarted, done, partly, deferred };
    struct Touched {
        int64_t record{0};
        int64_t before{0}, after{0};  // the profile record's revision, 0 for one that wasn't there
        uint32_t device{0};           // its id on the device, 0 with none
        SyncSide to{SyncSide::computer};  // the side that was written
    };
    PimKind kind{PimKind::contacts};
    State state{State::notStarted};
    unsigned toDevice{0}, fromDevice{0}, deleted{0}, conflicts{0};
    // Not done: waiting for a decision, written with no answer, kept back as private, against the direction or delete
    // rule, and nothing the device can hold.
    unsigned deferred{0}, unconfirmed{0}, privates{0}, skipped{0}, unsupported{0};
    // Why the next sync compares everything on both sides, empty if it doesn't. Only phone syncs say so.
    std::string compareAll{};
    std::vector<Touched> touched{};
};

// Records of kinds kept in one store are written together, so their rules have to agree. A kind that's off doesn't
// count. False with a sentence for the user.
bool SyncRulesAgree(const SyncRuleSet& rules, const std::vector<PimKind>& store, std::string& error);

class SyncJudge {
   public:
    // Set before the sync. A kind with no rule goes by the profile's PimAction, with everything allowed.
    SyncRuleSet rules;
    bool previewAll{false};
    bool askAllRemovals{false};  // ask about every batch of deletions, however small, also with no rule
    // By change or removals id. These go before the questions.
    std::map<std::string, SyncDecision> decisions;
    // Not set, a conflict goes by the usual merge and what a preview rule wants to ask is deferred. No answer yet
    // is asked again after wait.
    std::function<std::optional<SyncDecision>(const SyncChange&)> decide;
    std::function<std::optional<SyncDecision>(const SyncChange&)> decideMatch;
    // Not set, a batch is deferred under a rule or askAllRemovals, and so are deletions held before. Others go ahead.
    std::function<std::optional<bool>(const SyncRemovals&)> decideRemovals;
    // After each question: without an answer it keeps the link alive for a moment. False stops the sync.
    std::function<bool(bool answered)> wait;
    // Only a plan: nothing is asked, and what could be done counts as done.
    bool planOnly{false};

    const SyncRule* Rule(PimKind kind) const;
    PimAction Action(PimKind kind, PimAction profile) const;
    // The record is private and its kind's rule leaves those alone. It goes by the profile's record, not the device's:
    // one that was only made private on the device comes in like a new one, and is protected from then on.
    bool Protects(const PimRecord& computer) const;
    // The deletions to come in a kind, before the first of them. More than once while complete is false.
    void Removals(PimKind kind, SyncSide from, unsigned count, unsigned linked, bool complete = true, bool held = false);
    // usual is what the merge does with nobody to ask. For a conflict, a side that doesn't have the record is empty
    // or deleted. Throws std::runtime_error once wait said to stop.
    SyncDecision Ask(SyncChange change, SyncDecision usual);
    // The device can't hold what was asked about last.
    void Unsupported(PimKind kind, const std::string& id);
    void Done(PimKind kind, const SyncReceipt::Touched& touched) { receipts[kind].touched.push_back(touched); }
    SyncReceipt& Receipt(PimKind kind) { return receipts[kind]; }
    // For an engine that decides everything first and then writes: the next pass asks nothing and gets the same
    // answers. A change that wasn't there before is deferred.
    void Again();

    bool Asked() const { return asked; }
    bool Stopped() const { return stopped; }
    std::vector<SyncChange> changes;  // with private values blanked
    std::vector<SyncRemovals> removals;
    // One for each of these kinds. A sync that didn't reach its end is never done.
    std::vector<SyncReceipt> Receipts(const std::vector<PimKind>& kinds, bool finished = true) const;
    // Stands for the rules in a plan's token.
    std::string Text() const;

   private:
    void Limit(SyncChange& change, const SyncRule* rule) const;
    SyncDecision Choose(const SyncChange& change, SyncDecision usual);
    template <class Answer, class Question>
    Answer Await(const std::function<std::optional<Answer>(const Question&)>& ask, const Question& question);

    std::map<PimKind, SyncReceipt> receipts;
    std::map<std::string, bool> batches;            // allowed or not, by id
    std::map<std::string, SyncDecision> answers;    // for Again
    bool again{false}, asked{false}, stopped{false};
};

}  // namespace frondSync

#endif
