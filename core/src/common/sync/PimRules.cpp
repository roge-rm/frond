#include "PimRules.h"
#include "Sha256.h"

#include <algorithm>
#include <stdexcept>

namespace frondSync {

namespace {
using What = SyncChange::What;
using Why = SyncChange::Why;

bool There(const std::optional<PimRecord>& r) { return r && !r->deleted && !r->archived; }

// Its id and flags without anything it says.
void Blank(std::optional<PimRecord>& r) {
    if (!r) return;
    PimRecord left;
    left.id = r->id;
    left.kind = r->kind;
    left.revision = r->revision;
    left.deleted = r->deleted;
    left.archived = r->archived;
    left.secret = true;
    r = left;
}
}  // namespace

void RedactSyncChange(SyncChange& change) {
    if ((!change.computer || !change.computer->secret) && (!change.device || !change.device->secret)) return;
    Blank(change.computer);
    Blank(change.device);
}

bool PossiblePimMatch(const PimRecord& local, const PimRecord& device) {
    if (local.kind != device.kind) return false;
    const auto keys = PimMatchKeys(local);
    for (const auto& key : PimMatchKeys(device))
        if (std::find(keys.begin(), keys.end(), key) != keys.end()) return true;
    return false;
}

SyncChange PossibleChange(const PimRecord& local, const PimRecord& device, uint32_t id) {
    SyncChange c;
    c.kind = local.kind;
    c.what = SyncChange::What::conflict;
    c.possibleMatch = true;
    c.computer = local;
    c.device = device;
    std::string data;
    const auto append = [&](const auto& value) {
        data += std::to_string(value.size()) + ":";
        data.append(value.begin(), value.end());
    };
    append(device.category);
    data += device.secret ? "1" : "0";
    for (const auto& [key, value] : device.fields) append(key), append(value);
    data += "|";
    for (const auto& [key, value] : device.extras) append(key), append(value);
    c.id = std::string(PimKindName(c.kind)) + ":match:" + std::to_string(local.id) + ":" + std::to_string(local.revision) +
           ":" + std::to_string(id) + ":" + Sha256Hex(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    return c;
}

std::string SyncRemovalsId(PimKind kind, SyncSide from) {
    return std::string(PimKindName(kind)) + (from == SyncSide::device ? ":remove-device" : ":remove-computer");
}

const char* SyncWhyName(Why why) {
    switch (why) {
        case Why::none: return "none";
        case Why::direction: return "direction";
        case Why::deletes: return "deletes";
        case Why::privateRecord: return "private";
        case Why::oneWayConflict: return "one-way-conflict";
        case Why::unsupported: return "unsupported";
    }
    return "none";
}

bool SyncChange::Allows(SyncDecision d) const {
    return d == SyncDecision::defer || std::find(allowed.begin(), allowed.end(), d) != allowed.end();
}

bool SyncRulesAgree(const SyncRuleSet& rules, const std::vector<PimKind>& store, std::string& error) {
    std::vector<const SyncRule*> on;  // null for none
    for (const PimKind kind : store) {
        const auto r = rules.find(kind);
        if (r == rules.end()) on.push_back(nullptr);
        else if (r->second.direction != SyncDirection::off) on.push_back(&r->second);
    }
    for (const auto* r : on) {
        const auto* first = on.front();
        if (r == first || (r && first && r->direction == first->direction && r->deletes == first->deletes &&
                           r->privates == first->privates))
            continue;
        error = "This device keeps ";
        for (size_t i = 0; i < store.size(); i++) error += (i ? " and " : "") + std::string(PimKindName(store[i]));
        error += " together. Give them the same rule, or turn one off.";
        return false;
    }
    return true;
}

const SyncRule* SyncJudge::Rule(PimKind kind) const {
    const auto r = rules.find(kind);
    return r == rules.end() ? nullptr : &r->second;
}

PimAction SyncJudge::Action(PimKind kind, PimAction profile) const {
    const SyncRule* r = Rule(kind);
    if (!r) return profile;
    return r->direction == SyncDirection::off ? PimAction::skip : PimAction::synchronize;
}

bool SyncJudge::Protects(const PimRecord& computer) const {
    const SyncRule* rule = Rule(computer.kind);
    return rule && !rule->privates && computer.secret;
}

// Takes out every decision that would write what the rule doesn't allow.
void SyncJudge::Limit(SyncChange& c, const SyncRule* rule) const {
    const bool conflict = c.what == What::conflict;
    c.allowed = {SyncDecision::defer};
    if (c.computer && Protects(*c.computer)) {
        c.why = Why::privateRecord;
        return;
    }
    if (conflict && rule && rule->direction != SyncDirection::both) {
        c.why = Why::oneWayConflict;
        return;
    }
    auto offer = [&](SyncDecision d, bool toDevice, bool toComputer, bool removes) {
        Why why = Why::none;
        if (rule) {
            if ((toDevice && !rule->To(SyncSide::device)) || (toComputer && !rule->To(SyncSide::computer))) why = Why::direction;
            else if (removes && !rule->deletes) why = Why::deletes;
        }
        if (why == Why::none) c.allowed.push_back(d);
        else if (c.why == Why::none) c.why = why;
    };
    if (!conflict) {
        offer(SyncDecision::apply, c.to == SyncSide::device, c.to == SyncSide::computer, c.what == What::remove);
        return;
    }
    offer(SyncDecision::handheld, false, true, !There(c.device));
    offer(SyncDecision::computer, true, false, !There(c.computer));
    if (There(c.computer) && There(c.device)) offer(SyncDecision::both, true, true, false);
}

template <class Answer, class Question>
Answer SyncJudge::Await(const std::function<std::optional<Answer>(const Question&)>& ask, const Question& question) {
    asked = true;
    for (;;) {
        const auto answer = ask(question);
        if (wait && !wait(answer.has_value())) {
            stopped = true;
            throw std::runtime_error("The sync was stopped.");
        }
        if (answer) return *answer;
    }
}

void SyncJudge::Removals(PimKind kind, SyncSide from, unsigned count, unsigned linked, bool complete, bool held) {
    const SyncRule* rule = Rule(kind);
    if (!count || again || (rule && (!rule->deletes || !rule->To(from)))) return;
    SyncRemovals r{SyncRemovalsId(kind, from), kind, from, count, linked, complete, held};
    batches.erase(r.id);
    if (!r.Large() && !held && !askAllRemovals) return;
    removals.push_back(r);
    if (planOnly) return;
    const auto given = decisions.find(r.id);
    if (given != decisions.end()) batches[r.id] = given->second == SyncDecision::apply;
    else if (decideRemovals) batches[r.id] = Await(decideRemovals, r);
    else if (rule) batches[r.id] = false;
}

SyncDecision SyncJudge::Choose(const SyncChange& c, SyncDecision usual) {
    if (c.allowed.size() == 1) return SyncDecision::defer;
    if (again) {
        const auto same = answers.find(c.id);
        return same == answers.end() ? SyncDecision::defer : same->second;
    }
    const SyncRule* rule = Rule(c.kind);
    const bool wanted = previewAll || (rule && rule->preview);
    if (planOnly) return usual;
    bool agreed = false;
    if (c.what == What::remove) {
        const auto batch = batches.find(SyncRemovalsId(c.kind, c.to));
        if (batch != batches.end() && !batch->second) return SyncDecision::defer;
        agreed = batch != batches.end();
        if (!agreed && (askAllRemovals || c.held)) return SyncDecision::defer;  // nobody said yes to it
    }
    const auto given = decisions.find(c.id);
    if (given != decisions.end()) return given->second;
    if (agreed) return usual;
    if (c.possibleMatch && decideMatch) return Await(decideMatch, c);
    if (decide && (wanted || c.what == What::conflict)) return Await(decide, c);
    return wanted ? SyncDecision::defer : usual;
}

SyncDecision SyncJudge::Ask(SyncChange change, SyncDecision usual) {
    if (change.possibleMatch) usual = SyncDecision::defer;
    Limit(change, Rule(change.kind));
    if ((change.computer && change.computer->secret) || (change.device && change.device->secret)) {
        if (change.possibleMatch) {
            for (auto d : {SyncDecision::handheld, SyncDecision::computer})
                change.allowed.erase(std::remove(change.allowed.begin(), change.allowed.end(), d), change.allowed.end());
        }
        RedactSyncChange(change);
    }
    SyncDecision d = Choose(change, usual);
    if (!change.Allows(d)) d = SyncDecision::defer;
    answers[change.id] = d;
    if (d == SyncDecision::defer) {
        auto& r = receipts[change.kind];
        const Why why = change.allowed.size() == 1 ? change.why : Why::none;
        if (why == Why::privateRecord) r.privates++;
        else if (why == Why::direction || why == Why::deletes) r.skipped++;
        else r.deferred++;
    }
    changes.push_back(std::move(change));
    return d;
}

void SyncJudge::Unsupported(PimKind kind, const std::string& id) {
    receipts[kind].unsupported++;
    for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
        if (it->id != id) continue;
        it->why = Why::unsupported;
        const bool handheld = it->what == What::conflict && it->Allows(SyncDecision::handheld);
        it->allowed = {SyncDecision::defer};
        if (handheld) it->allowed.push_back(SyncDecision::handheld);
        return;
    }
}

void SyncJudge::Again() {
    again = true;
    planOnly = false;
    receipts.clear();
    changes.clear();
}

std::vector<SyncReceipt> SyncJudge::Receipts(const std::vector<PimKind>& kinds, bool finished) const {
    using State = SyncReceipt::State;
    std::vector<SyncReceipt> all;
    for (const PimKind kind : kinds) {
        const auto found = receipts.find(kind);
        SyncReceipt r = found == receipts.end() ? SyncReceipt{} : found->second;
        r.kind = kind;
        const bool some = !r.touched.empty() || r.unconfirmed;
        if (found == receipts.end()) r.state = State::notStarted;
        else if (!finished) r.state = some ? State::partly : State::notStarted;
        else if (!r.deferred && !r.unconfirmed) r.state = State::done;
        else r.state = some ? State::partly : State::deferred;
        all.push_back(r);
    }
    return all;
}

std::string SyncJudge::Text() const {
    std::string text = previewAll ? "p" : "";
    if (askAllRemovals) text += "a";
    for (const auto& [kind, r] : rules)
        text += "|" + std::to_string(int(kind)) + std::to_string(int(r.direction)) + (r.deletes ? "d" : "") +
                (r.privates ? "s" : "") + (r.preview ? "p" : "");
    return text;
}

}  // namespace frondSync
