#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Profiler.h"

// Programs started in the guest from the host. A helper in the guest asks the guest channel for a job, runs it and
// reports how it ended, and this keeps the jobs, their results and the time limits. Nothing here knows the CPU or the
// OS: the helper does the OS's part, and the machine reports faults and resets.
// Everything runs on the emulation thread.
namespace frondTools {

class GuestJobs {
   public:
    static constexpr uint32_t helperVersion = 1;
    static constexpr size_t maxProgram = 259, maxArguments = 1023, maxConditionText = 255, maxPath = 4095;
    static constexpr size_t maxJobs = 256;
    // What a job may send, and what is sent outside jobs may come to from one job's start to the next.
    static constexpr size_t maxResults = 1024, maxResult = 4u << 20, maxResultBytes = 32u << 20;
    // What is kept for the host: a full job and as much from outside it. Past that the oldest from earlier runs go.
    static constexpr size_t maxStored = 2 * maxResults, maxStoredBytes = 2 * maxResultBytes;
    static constexpr uint32_t idleWaitMs = 250;    // Between a helper's questions with nothing to do
    static constexpr uint32_t screenMs = 20;       // For the host to take the screen before a program is ended
    static constexpr uint64_t answerMs = 10000;    // A helper is late after this, on top of its wait
    static constexpr uint64_t maxTimeMs = 7 * 86400000ull;

    enum class State { queued, starting, running, exited, fault, timeout, killed, failed, lost };
    enum class Outcome : uint32_t { exited, notStarted, ended, stillRunning, count };
    enum class Field : uint32_t { program, arguments, count };
    enum class Action : uint32_t { carryOn, end };
    enum class Status { ok, argument, limit };

    explicit GuestJobs(Profiler& profiler) : profiler(profiler) {}

    // The guest's calls.
    struct Answer {
        uint32_t first{}, waitMs{};  // A job number or an Action, and how long until the helper's next call
    };
    bool hello(uint32_t version, Answer& answer);  // A helper started. It runs nothing yet.
    Answer next();
    bool text(uint32_t job, uint32_t field, uint32_t offset, std::array<uint8_t, 8>& bytes) const;  // Zeros past the end
    // process is the OS's number for it and slot the address space it's in, if the OS has those. A fault the machine
    // reports is matched with them.
    Answer started(uint32_t job, uint32_t process, uint32_t slot);
    Answer poll(uint32_t job);
    void done(uint32_t job, uint32_t outcome, uint32_t code);
    Status resultBegin(std::string name, uint32_t& number);
    Status resultData(uint32_t number, std::string_view data);
    Status resultEnd(uint32_t number);
    void marker(uint32_t id);
    void log(std::string_view text);

    // The machine's side. A fault is one no program handled, which ends the process.
    struct Fault {
        uint32_t process{}, slots{};  // Where it happened, and a bit for each slot its thread works for
        uint32_t code{}, pc{}, address{};
        std::string name;  // As the OS names the process
        Profiler::Moment at;
    };
    void fault(Fault fault);
    void machineReset();
    void machineStopped();

    // What a checkpoint keeps: the job in progress, its results and the guest's numbers for both. Before the machine
    // goes back, leaveRun() ends a job in progress as lost. restore() then goes on with the checkpoint's job under a
    // new number, as the host's numbers aren't used twice.
    struct Checkpoint;
    Checkpoint checkpoint() const;
    void leaveRun();
    void restore(const Checkpoint& saved);
    uint32_t current() { const auto* job = active(); return job ? job->id : 0; }

    // The host's side. service() ends a job whose helper doesn't come or answer and is cheap. Call it when the guest gets
    // to nextCycle(), so the job ends at the same cycle in each run from a checkpoint. clockHz is the profiler's.
    void service();
    uint64_t nextCycle(uint64_t clockHz) const;  // UINT64_MAX for never
    bool settled(uint32_t job) const;  // Ended, or its condition came true and nobody killed it since
    // A file the screen should be saved to now, or null. Answer with screenTaken().
    const std::string* screenWanted() const { return wantScreen ? &jobs.back().screen : nullptr; }
    void screenTaken(bool saved);

    struct Reply : Profiler::Reply {
        uint32_t waitFor{};  // Answer with state() once this job is settled instead
    };
    Reply command(const std::string& name, const std::string& argument);
    Reply state(uint32_t job) const;

   private:
    struct Condition {
        enum class Kind { none, marker, log } kind{};
        uint32_t marker{};
        std::string text;
        uint64_t hit = 1;
    };
    struct Job {
        uint32_t id{};
        uint32_t guestId{};  // What the helper knows it as, which a restore takes back
        State state{};
        std::string program, arguments, label, screen, reason;
        uint64_t limitMs = 300000, startMs = 60000;
        uint32_t pollMs = 1000;
        std::optional<ProfileOptions> profile;
        std::string profileState;
        unsigned window{};
        Condition until;
        std::optional<Profiler::Moment> reached;
        Profiler::Moment queued, ended;
        std::optional<Profiler::Moment> launched;
        uint64_t queuedMs{}, launchedMs{};
        uint64_t firstEvent{}, lastEvent{};
        uint32_t process{}, slot = UINT32_MAX, code{};
        bool hasCode{}, killAsked{}, leftRunning{}, overTime{};
        std::optional<Fault> fault;
        enum class Screen { none, saved, failed } screenState{};
        uint32_t dropped{};  // Of its results
    };
    struct Result {
        uint32_t number{}, guestNumber{}, job{};
        uint64_t event{};
        std::string name, data;
        Profiler::Moment begun, ended;
        bool open = true, complete{};
        bool kept = true;  // Counts in this run's use, so it isn't dropped
    };
    struct Use { size_t results{}, bytes{}; };

    Profiler& profiler;
    std::deque<Job> jobs;  // Only the last can still be going
    std::deque<Result> results;
    size_t resultBytes{};
    Use jobUse, looseUse;  // What the running job sent, and what came from outside jobs. Depends only on the guest.
    uint32_t dropped{};
    uint32_t nextJob = 1, nextResult = 1, nextGuestJob = 1, nextGuestResult = 1;
    std::optional<uint64_t> heardMs;  // The helper's last call
    uint32_t promisedMs{};            // and how long it was told to wait after it
    bool wantScreen{};

    uint64_t now() const { return profiler.milliseconds(); }
    Job* active();
    const Job* find(uint32_t id) const;
    Result* openResult(uint32_t guestNumber);
    void startRun();
    void closeResults();
    void makeRoom(size_t count, size_t bytes);
    void addJob(Job job);
    bool pastLimit(const Job& job) const;
    Answer answer(uint32_t first, uint64_t waitMs);
    Answer orders(Job& job);
    bool launched(const Job& job) const { return job.state == State::starting || job.state == State::running; }
    bool over(const Job& job) const;
    void askScreen(Job& job);
    void end(Job& job, State state, std::string reason, bool guest);
    void reach(Job& job);
    Reply launch(const std::string& argument);
    std::optional<uint64_t> since(const std::string& text) const;
    std::string line(const Job& job) const;
};

struct GuestJobs::Checkpoint {
    std::optional<Job> job;
    std::vector<Result> results;  // The job's, and open ones
    Use jobUse, looseUse;
    uint32_t nextGuestJob{}, nextGuestResult{};
    std::optional<uint64_t> heardMs;
    uint32_t promisedMs{};
};

}  // namespace frondTools
