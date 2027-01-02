#include "GuestJobs.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "ToolText.h"

namespace frondTools {
namespace {

const char* stateName(GuestJobs::State state) {
    static constexpr const char* names[] = {"queued", "starting", "running", "exited", "fault",
                                            "timeout", "killed", "failed", "lost"};
    return names[unsigned(state)];
}

// Cuts the next word off text. Quotes keep spaces in it, and may start after a key=.
bool word(std::string_view& text, std::string& out) {
    out.clear();
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    bool inside = false;
    size_t at = 0;
    for (; at < text.size() && (inside || text[at] != ' '); ++at) {
        if (text[at] == '"') inside = !inside;
        else out += text[at];
    }
    text.remove_prefix(at);
    return !inside;
}

bool printable(std::string_view text) {
    return std::none_of(text.begin(), text.end(), [](char c) { return uint8_t(c) < 0x20 || c == 0x7f; });
}

// Whole UTF-8 characters up to U+FFFF, as the guest's own text may be UTF-16.
bool utf8(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        const auto lead = uint8_t(text[i]);
        const unsigned size = lead < 0x80 ? 1 : lead >= 0xc2 && lead < 0xe0 ? 2 : lead >= 0xe0 && lead < 0xf0 ? 3 : 0;
        if (!size || size > text.size() - i) return false;
        for (unsigned j = 1; j < size; ++j)
            if ((uint8_t(text[i + j]) & 0xc0) != 0x80) return false;
        const auto second = size == 3 ? uint8_t(text[i + 1]) : 0;
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0)) return false;
        i += size;
    }
    return true;
}

bool resultName(std::string_view name) {
    return !name.empty() && name.size() <= Profiler::maxName &&
           std::all_of(name.begin(), name.end(), [](char c) { return c > ' ' && c < 0x7f && c != '"' && c != '\\'; });
}

bool fullPath(const std::string& path) { return path.front() == '/' || (path.size() > 2 && path[1] == ':'); }

// Text from the host, which is already plain.
std::string shown(const std::string& text) {
    std::string out = "\"";
    for (const char value : text) {
        if (value == '"' || value == '\\') out += '\\';
        out += value;
    }
    return out + '"';
}

}  // namespace

GuestJobs::Job* GuestJobs::active() { return !jobs.empty() && !over(jobs.back()) ? &jobs.back() : nullptr; }

const GuestJobs::Job* GuestJobs::find(uint32_t id) const {
    for (const auto& job : jobs)
        if (job.id == id) return &job;
    return nullptr;
}

GuestJobs::Result* GuestJobs::openResult(uint32_t number) {
    for (auto& result : results)
        if (result.open && result.guestNumber == number) return &result;
    return nullptr;
}

bool GuestJobs::over(const Job& job) const { return job.state > State::running; }

GuestJobs::Answer GuestJobs::answer(uint32_t first, uint64_t waitMs) {
    heardMs = now();
    promisedMs = uint32_t(waitMs);
    return {first, promisedMs};
}

void GuestJobs::askScreen(Job& job) {
    if (!job.screen.empty() && job.screenState == Job::Screen::none) wantScreen = true;
}

void GuestJobs::screenTaken(bool saved) {
    if (wantScreen) jobs.back().screenState = saved ? Job::Screen::saved : Job::Screen::failed;
    wantScreen = false;
}

// Ends the job for the host. guest: inside a call from the guest, whose instruction is then the window's last.
void GuestJobs::end(Job& job, State state, std::string reason, bool guest) {
    job.state = state;
    job.reason = std::move(reason);
    job.ended = profiler.moment();
    job.lastEvent = profiler.nextEventNumber();
    if (state != State::exited) askScreen(job);
    for (auto& result : results)
        if (result.job == job.id && result.open) {
            result.open = false;
            result.ended = job.ended;
        }
    if (job.window && profiler.running()) profiler.stop(guest);
}

bool GuestJobs::hello(uint32_t version, Answer& out) {
    if (version != helperVersion) return false;
    // A new helper knows nothing of the job the last one had.
    if (auto* job = active(); job && launched(*job)) end(*job, State::lost, "helper-restarted", true);
    out = answer(0, 0);
    return true;
}

GuestJobs::Answer GuestJobs::next() {
    service();
    auto* job = active();
    if (job && launched(*job)) {
        end(*job, State::lost, "helper-restarted", true);
        job = nullptr;
    }
    if (!job) return answer(0, idleWaitMs);
    job->state = State::starting;
    return answer(job->guestId, 0);
}

bool GuestJobs::text(uint32_t id, uint32_t field, uint32_t offset, std::array<uint8_t, 8>& bytes) const {
    const auto found = std::find_if(jobs.rbegin(), jobs.rend(), [&](const auto& job) { return job.guestId == id; });
    const auto* job = found == jobs.rend() ? nullptr : &*found;
    if (!job || field >= uint32_t(Field::count)) return false;
    const auto& text = Field(field) == Field::program ? job->program : job->arguments;
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = offset < text.size() && i < text.size() - offset ? uint8_t(text[offset + i]) : 0;
    return true;
}

GuestJobs::Answer GuestJobs::orders(Job& job) {
    const auto passed = now() - job.launchedMs;
    if (job.limitMs && !job.reached && passed >= job.limitMs && !job.overTime) {
        job.overTime = true;
        askScreen(job);
    }
    if (job.killAsked || job.overTime) {
        // The host takes the screen between two of the guest's slices.
        if (wantScreen) return answer(uint32_t(Action::carryOn), 20);
        job.killSent = true;
        return answer(uint32_t(Action::end), 0);
    }
    uint64_t wait = job.pollMs;
    if (job.limitMs && !job.reached) wait = std::min(wait, job.limitMs - passed);
    return answer(uint32_t(Action::carryOn), std::max<uint64_t>(wait, 1));
}

GuestJobs::Answer GuestJobs::started(uint32_t id, uint32_t process, uint32_t slot) {
    auto* job = active();
    if (!job || job->guestId != id || job->state != State::starting) return answer(uint32_t(Action::end), 0);
    job->state = State::running;
    job->process = process;
    job->slot = slot;
    job->launched = profiler.moment();
    job->launchedMs = now();
    job->firstEvent = profiler.nextEventNumber();
    if (job->profile) {
        const auto window = profiler.nextWindow();
        if (profiler.start(*job->profile) == Profiler::Status::ok) job->window = window;
        else job->profileState = "busy";
    }
    return orders(*job);
}

GuestJobs::Answer GuestJobs::poll(uint32_t id) {
    auto* job = active();
    // One the host gave up on. The helper ends the program and asks for the next job.
    if (!job || job->guestId != id || job->state != State::running) return answer(uint32_t(Action::end), 0);
    return orders(*job);
}

void GuestJobs::done(uint32_t id, uint32_t outcome, uint32_t code) {
    answer(0, 0);
    auto* job = active();
    if (!job || job->guestId != id || !launched(*job)) return;
    const auto stopped = job->overTime ? State::timeout : State::killed;
    switch (Outcome(outcome)) {
        case Outcome::exited:
            job->code = code;
            job->hasCode = true;
            end(*job, job->fault && job->fault->process == job->process ? State::fault : State::exited, {}, true);
            break;
        case Outcome::notStarted:
            job->code = code;
            job->hasCode = true;
            end(*job, State::failed, "launch", true);
            break;
        case Outcome::ended: end(*job, stopped, {}, true); break;
        default:
            job->leftRunning = true;
            end(*job, stopped, "still-running", true);
    }
}

GuestJobs::Status GuestJobs::resultBegin(std::string name, uint32_t& number) {
    if (!resultName(name)) return Status::argument;
    if (results.size() >= maxResults || resultBytes >= maxResultBytes) return Status::limit;
    Result result;
    result.number = nextResult++;
    number = result.guestNumber = nextGuestResult++;
    const auto* job = active();
    result.job = job && job->state == State::running ? job->id : 0;
    result.event = profiler.nextEventNumber();
    result.name = std::move(name);
    result.begun = profiler.moment();
    results.push_back(std::move(result));
    return Status::ok;
}

GuestJobs::Status GuestJobs::resultData(uint32_t number, std::string_view data) {
    auto* result = openResult(number);
    if (!result) return Status::argument;
    if (data.size() > maxResult - result->data.size() || data.size() > maxResultBytes - resultBytes) return Status::limit;
    result->data += data;
    resultBytes += data.size();
    return Status::ok;
}

GuestJobs::Status GuestJobs::resultEnd(uint32_t number) {
    auto* result = openResult(number);
    if (!result) return Status::argument;
    result->open = false;
    result->complete = true;
    result->ended = profiler.moment();
    return Status::ok;
}

// The program carries on with no time limit, until it ends or is killed.
void GuestJobs::reach(Job& job) {
    if (--job.until.hit == 0) job.reached = profiler.moment();
}

void GuestJobs::marker(uint32_t id) {
    auto* job = active();
    if (job && job->state == State::running && !job->reached && job->until.kind == Condition::Kind::marker && job->until.marker == id) reach(*job);
}

void GuestJobs::log(std::string_view text) {
    auto* job = active();
    if (job && job->state == State::running && !job->reached && job->until.kind == Condition::Kind::log &&
        text.find(job->until.text) != text.npos) reach(*job);
}

// The first in the program itself counts. One in another process working for it, such as the window system, is only
// shown, as it needn't end the program.
void GuestJobs::fault(Fault fault) {
    auto* job = active();
    if (!job || job->state != State::running) return;
    const bool own = fault.process == job->process;
    if (!own && (job->slot >= 32 || !(fault.slots >> job->slot & 1))) return;
    if (job->fault && (!own || job->fault->process == job->process)) return;
    fault.at = profiler.moment();
    job->fault = std::move(fault);
    if (own) askScreen(*job);
}

// For one more job, from the oldest results.
void GuestJobs::makeRoom() {
    while (!results.empty() && (results.size() > maxResults / 2 || resultBytes > maxResultBytes / 2)) {
        resultBytes -= results.front().data.size();
        results.pop_front();
    }
    if (jobs.size() >= maxJobs) jobs.pop_front();
}

GuestJobs::Checkpoint GuestJobs::checkpoint() const {
    Checkpoint saved;
    if (!jobs.empty() && !over(jobs.back())) saved.job = jobs.back();
    for (const auto& result : results)
        if (result.open || (saved.job && result.job == saved.job->id)) saved.results.push_back(result);
    saved.nextGuestJob = nextGuestJob;
    saved.nextGuestResult = nextGuestResult;
    saved.heardMs = heardMs;
    saved.promisedMs = promisedMs;
    return saved;
}

void GuestJobs::leaveRun() {
    if (wantScreen) screenTaken(false);
    if (auto* job = active()) end(*job, State::lost, "restored", false);
    // The screen is about to be another run's.
    wantScreen = false;
    for (auto& result : results) {
        if (!result.open) continue;
        result.open = false;
        result.ended = profiler.moment();
    }
}

void GuestJobs::restore(const Checkpoint& saved) {
    nextGuestJob = saved.nextGuestJob;
    nextGuestResult = saved.nextGuestResult;
    heardMs = saved.heardMs;
    promisedMs = saved.promisedMs;
    makeRoom();
    const auto event = profiler.nextEventNumber();
    const auto before = saved.job ? saved.job->id : 0;
    for (auto result : saved.results) {
        result.number = nextResult++;
        if (result.job && result.job == before) result.job = nextJob;
        result.event = event;
        resultBytes += result.data.size();
        results.push_back(std::move(result));
    }
    if (!saved.job) return;
    auto job = *saved.job;
    job.id = nextJob++;
    job.firstEvent = event;
    if (job.window) job.profileState = "restored";
    job.window = 0;
    jobs.push_back(std::move(job));
}

void GuestJobs::machineReset() {
    heardMs.reset();
    if (auto* job = active(); job && launched(*job)) end(*job, State::lost, "reset", false);
}

void GuestJobs::machineStopped() {
    if (auto* job = active()) end(*job, State::lost, "machine-stopped", false);
}

void GuestJobs::service() {
    auto* job = active();
    if (!job) return;
    const auto at = now();
    if (job->state == State::queued) {
        if (at - job->queuedMs >= job->startMs) end(*job, State::failed, "no-helper", false);
        return;
    }
    if (job->state == State::running && job->limitMs && !job->reached && !job->overTime && at - job->launchedMs >= job->limitMs) {
        job->overTime = true;
        askScreen(*job);
    }
    // The helper itself was ended or never gets to run.
    if (!heardMs || at - *heardMs > promisedMs + answerMs) {
        job->leftRunning = true;
        end(*job, job->killAsked ? State::killed : job->overTime ? State::timeout : State::lost, "no-answer", false);
    }
}

bool GuestJobs::settled(uint32_t id) const {
    const auto* job = find(id);
    if (!job) return true;
    return (over(*job) || (job->reached && !job->killAsked)) && !(wantScreen && job == &jobs.back());
}

std::string GuestJobs::line(const Job& job) const {
    std::ostringstream text;
    const auto moment = [&](const char* name, const Profiler::Moment& at) {
        text << ' ' << name << "_cycle=" << profiler.cyclesOf(at) << ' ' << name << "_ns=" << at.ns;
    };
    text << "job=" << job.id << " state=" << stateName(job.state);
    if (!job.reason.empty()) text << " reason=" << job.reason;
    if (job.hasCode) text << (job.state == State::failed ? " error=" : " code=") << job.code;
    if (job.fault)
        text << " exception=" << hex(job.fault->code) << " pc=" << hex(job.fault->pc) << " address=" << hex(job.fault->address)
             << " process=" << quoted(job.fault->name), moment("fault", job.fault->at);
    if (job.killAsked && job.state == State::exited) text << " kill=late";
    if (job.leftRunning) text << " program_ended=0";
    if (job.until.kind != Condition::Kind::none) text << " reached=" << (job.reached ? 1 : 0);
    if (job.reached) moment("reached", *job.reached);
    moment("queued", job.queued);
    if (job.launched) {
        moment("launch", *job.launched);
        text << " first_event=" << job.firstEvent;
    }
    if (over(job)) {
        moment("end", job.ended);
        if (job.launched) {
            text << " ran_cycles=" << profiler.cyclesOf(job.ended) - profiler.cyclesOf(*job.launched)
                 << " ran_ns=" << job.ended.ns - job.launched->ns;
            if (job.ended.instructions && job.launched->instructions)
                text << " ran_instructions=" << *job.ended.instructions - *job.launched->instructions;
        }
        text << " end_event=" << job.lastEvent;
    }
    text << " results=" << std::count_if(results.begin(), results.end(), [&](const auto& result) { return result.job == job.id; });
    if (job.window) text << " window=" << job.window;
    if (!job.profileState.empty()) text << " profile=" << job.profileState;
    if (job.screenState != Job::Screen::none)
        text << " screen=" << (job.screenState == Job::Screen::saved ? shown(job.screen) : "failed");
    text << " label=" << shown(job.label) << " program=" << shown(job.program) << " arguments=" << shown(job.arguments);
    return text.str();
}

GuestJobs::Reply GuestJobs::state(uint32_t id) const {
    const auto* job = find(id);
    if (!job) return {{false, "unknown-job", "This Frond has no job " + std::to_string(id) + "."}};
    return {{true, stateName(job->state), line(*job)}};
}

GuestJobs::Reply GuestJobs::launch(const std::string& argument) {
    const auto bad = [](const std::string& text) -> Reply { return {{false, "argument", text}}; };
    if (active()) return {{false, "busy", "Job " + std::to_string(jobs.back().id) + " hasn't ended."}};
    if (wantScreen) screenTaken(false);
    if (!utf8(argument) || !printable(argument)) return bad("Use plain text.");
    Job job;
    bool wait = false;
    ProfileOptions profile;
    bool profiling = false, interval = false;
    std::string_view rest = argument;
    std::string part;
    for (;;) {
        while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
        const bool name = !rest.empty() && rest.front() == '"';
        if (!word(rest, part)) return bad("A quote is open.");
        const auto equals = part.find('=');
        if (name || (equals == part.npos && part != "wait")) break;
        if (part == "wait") {
            wait = true;
            continue;
        }
        const auto key = part.substr(0, equals), text = part.substr(equals + 1);
        uint64_t value;
        if (key == "limit" && number(text, value, maxTimeMs)) job.limitMs = value;
        else if (key == "start" && number(text, value, maxTimeMs) && value) job.startMs = value;
        else if (key == "poll" && number(text, value, 3600000) && value >= 10) job.pollMs = uint32_t(value);
        else if (key == "label" && text.size() <= Profiler::maxName) job.label = text;
        else if (key == "screen" && !text.empty() && fullPath(text) && text.size() <= maxPath) job.screen = text;
        else if (key == "profile" && parseMode(text, profile.mode)) profiling = true;
        else if (key == "interval" && number(text, value, UINT32_MAX) && value >= Profiler::minInterval) profile.interval = value, interval = true;
        else if (key == "until" && text.rfind("marker:", 0) == 0) {
            auto id = text.substr(7);
            if (const auto hit = id.find('#'); hit != id.npos) {
                if (!number(id.substr(hit + 1), job.until.hit) || !job.until.hit) return bad("Check until=.");
                id.resize(hit);
            }
            if (!number(id, value, UINT32_MAX)) return bad("Check until=.");
            job.until.kind = Condition::Kind::marker;
            job.until.marker = uint32_t(value);
        } else if (key == "until" && text.rfind("log:", 0) == 0 && text.size() > 4 && text.size() - 4 <= maxConditionText) {
            job.until.kind = Condition::Kind::log;
            job.until.text = text.substr(4);
        } else return bad("Check " + key + "=.");
    }
    if (interval && !(profiling && profile.mode == ProfileMode::sampled)) return bad("interval= is for profile=sampled.");
    if (part.empty()) return bad("Name a program.");
    if (!rest.empty()) rest.remove_prefix(1);
    if (part.size() > maxProgram || rest.size() > maxArguments) return bad("That is too long.");
    job.program = part;
    job.arguments = rest;
    job.id = nextJob++;
    job.guestId = nextGuestJob++;
    if (job.label.empty()) job.label = "job-" + std::to_string(job.id);
    if (profiling) {
        if (profiler.running()) return {{false, "busy", "A profile is already running."}};
        profile.label = job.label;
        job.profile = profile;
    }
    job.queued = profiler.moment();
    job.queuedMs = now();
    job.firstEvent = profiler.nextEventNumber();
    makeRoom();
    jobs.push_back(std::move(job));
    auto reply = state(jobs.back().id);
    if (wait) reply.waitFor = jobs.back().id;
    return reply;
}

// An event number, the last marker with an ID, or where a job began.
std::optional<uint64_t> GuestJobs::since(const std::string& text) const {
    uint64_t value;
    if (text.empty()) return 0;
    if (text.rfind("marker:", 0) == 0) return number(text.substr(7), value, UINT32_MAX) ? profiler.lastMarker(uint32_t(value)) : std::nullopt;
    if (text.rfind("job:", 0) == 0) {
        const auto* job = number(text.substr(4), value, UINT32_MAX) ? find(uint32_t(value)) : nullptr;
        return job ? std::optional(job->firstEvent) : std::nullopt;
    }
    return number(text, value) ? std::optional(value) : std::nullopt;
}

GuestJobs::Reply GuestJobs::command(const std::string& name, const std::string& argument) {
    service();
    const auto bad = [](const char* text) -> Reply { return {{false, "argument", text}}; };
    if (name == "job-launch") return launch(argument);
    if (name == "guest-log") {
        const auto from = since(argument);
        if (!from) return bad("Use an event number, or marker:ID or job:N that is known.");
        return {profiler.command(name, std::to_string(*from))};
    }
    if (name == "job-helper") {
        const bool ready = heardMs && now() - *heardMs <= promisedMs + answerMs;
        return {{true, ready ? "ready" : "none", "now_ms=" + std::to_string(now())}};
    }
    uint64_t value;
    if (name == "job-results") {
        const auto from = since(argument);
        if (!from) return bad("Use an event number, or marker:ID or job:N that is known.");
        std::string lines;
        for (const auto& result : results) {
            if (result.event < *from) continue;
            lines += std::to_string(result.number) + ' ' + std::to_string(profiler.cyclesOf(result.begun)) + " job=" +
                     std::to_string(result.job) + " event=" + std::to_string(result.event) + " ns=" + std::to_string(result.begun.ns) +
                     " size=" + std::to_string(result.data.size()) + " complete=" + (result.complete ? "1" : "0") + ' ' + result.name + '\n';
        }
        return {{true, name, "next_event=" + std::to_string(profiler.nextEventNumber()) + '\n' + lines}};
    }
    if (name == "job-result") {
        std::istringstream words(argument);
        std::string id;
        words >> id;
        std::string rest;
        std::getline(words >> std::ws, rest);
        if (!number(id, value, UINT32_MAX)) return bad("Use NUMBER [OFFSET] or NUMBER FILE.");
        const auto found = std::find_if(results.begin(), results.end(), [&](const auto& result) { return result.number == value; });
        if (found == results.end()) return {{false, "unknown-result", "There is no such result."}};
        const auto about = "number=" + id + " job=" + std::to_string(found->job) + " size=" + std::to_string(found->data.size()) +
                           " complete=" + (found->complete ? "1" : "0");
        uint64_t offset = 0;
        if (!rest.empty() && !number(rest, offset)) {
            if (!fullPath(rest)) return bad("Use a full path.");
            std::ofstream file(rest, std::ios::binary | std::ios::trunc);
            file.write(found->data.data(), std::streamsize(found->data.size()));
            file.close();
            if (!file) return {{false, "file", "Can't write " + rest + '.'}};
            return {{true, name, about}};
        }
        if (offset > found->data.size()) return bad("The offset is past the end.");
        const auto part = found->data.substr(size_t(offset), 12000);
        return {{true, name, about + " next=" + std::to_string(offset + part.size()) + '\n' + part}};
    }
    if (name != "job-state" && name != "job-kill" && name != "job-wait") return {{false, "unsupported", "Unknown job command."}};
    if (argument.empty()) {
        if (jobs.empty()) return {{false, "unknown-job", "No job was launched."}};
        value = jobs.back().id;
    } else if (!number(argument, value, UINT32_MAX)) return bad("Use a job number.");
    const auto id = uint32_t(value);
    if (name == "job-kill") {
        auto* job = active();
        if (!find(id)) return state(id);
        if (!job || job->id != id) return {{false, "ended", line(*find(id))}};
        if (job->state == State::queued) end(*job, State::killed, "not-started", false);
        else if (!job->killAsked) {
            job->killAsked = true;
            askScreen(*job);
        }
        return state(id);
    }
    auto reply = state(id);
    if (reply.ok && name == "job-wait" && !settled(id)) reply.waitFor = id;
    return reply;
}

}  // namespace frondTools
