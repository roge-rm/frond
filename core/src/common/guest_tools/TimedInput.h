#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Profiler.h"

// Pen, keys and markers delivered to the guest at exact cycles, counted from now, from a cycle or from a marker. The
// machine stops at nextCycle() and delivers what due() gives, so the same guest gets them at the same instruction.
// Everything runs on the emulation thread, and the whole object is part of a checkpoint.
namespace frondTools {

class TimedInput {
   public:
    static constexpr size_t maxEvents = 4096;
    struct Event {
        enum class Kind { pen, key, marker } kind{};
        bool down{};
        int x{}, y{};
        uint32_t id{}, value{};  // A key or a marker
        uint64_t at{};           // From the start, in milliseconds or cycles
    };
    struct Start {
        enum class Kind { now, cycle, marker } kind{};
        uint64_t cycle{};  // From now with Kind::now
        uint32_t marker{};
        uint64_t hit = 1, seen{};
        bool cycles{};  // Event times are cycles
    };

    TimedInput(const Profiler& profiler, uint64_t clockHz) : profiler(&profiler), clockHz(clockHz) {}

    // "WHEN [unit=cycles|ms] FILE". WHEN is now, +CYCLES, cycle:N or marker:ID[#HIT].
    static bool parse(const std::string& argument, Start& start, std::string& file, std::string& error);
    // False with the reason in error, and nothing changes.
    bool arm(const Start& start, std::vector<Event> events, std::string& error);
    void drop() { events.clear(); }
    // Called as a marker or arm() sets the next event, so a run in progress can stop for it.
    void setChanged(void* context, void (*changed)(void*)) { changedContext = context; changedCall = changed; }

    void marker(uint32_t id);
    bool pending() const { return next < events.size(); }
    uint64_t nextCycle() const { return pending() && based ? requested(next) : UINT64_MAX; }
    // The next event once its cycle has come, or null. The caller delivers it, and it counts as delivered now.
    const Event* due();

    // One line for the replay and one for each event, FROM a given one.
    Profiler::Reply state(const std::string& argument) const;
    // Goes back to what a checkpoint held. Replay numbers aren't used again.
    void restore(const TimedInput& saved);

   private:
    const Profiler* profiler;
    uint64_t clockHz;
    std::vector<Event> events;
    std::vector<uint64_t> delivered;
    size_t next{};
    Start start;
    bool based{};
    uint64_t base{};
    unsigned id{}, lastId{};
    void* changedContext{};
    void (*changedCall)(void*){};

    uint64_t requested(size_t index) const;
    void begin(uint64_t cycle);
};

}  // namespace frondTools
