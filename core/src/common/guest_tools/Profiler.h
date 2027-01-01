#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Guest profiler shared by every CPU. A machine describes its CPU in ProfileTarget and reports each
// step, and this keeps the rows, ranges, markers and windows and writes them out.
// Everything runs on the emulation thread.
namespace frondTools {

// The output's format number, in both files.
constexpr unsigned profileSchema = 1;
constexpr uint32_t anySpace = UINT32_MAX;
constexpr unsigned maxProfileColumns = 20;

struct ProfileColumn {
    const char* name;
    bool cost;  // Time, in the target's units. The costs of a step add up to its units.
};

// Only what the CPU model really has goes in: a column it can't give is left out.
struct ProfileTarget {
    std::string machine, cpu, engine;
    uint64_t clockHz{};
    unsigned unitsPerCycle{1};  // The clock counts in these, so parts of a cycle stay whole numbers
    std::vector<ProfileColumn> columns;
    std::vector<const char*> waits;  // Time the CPU runs nothing, e.g. "sleep"
    // Windows CE process slots: bits of the address above slotShift, up to slotCount. 0 for none.
    unsigned slotShift{}, slotCount{};
    void* context{};
    uint64_t (*units)(void*){};
    uint64_t (*instructions)(void*){};
    bool (*physical)(void*, uint32_t pc, uint32_t& address){};
    void (*changed)(void*){};  // A window or trigger was set up: the machine must report its next step
};

struct ProfileSample {
    uint32_t pc{}, space{};
    bool privileged{};
    uint64_t units{}, instructions{};
    std::array<uint64_t, maxProfileColumns> values{};
};

enum class ProfileMode { every, ranges, sampled };

struct ProfileTrigger {
    enum class Kind { none, marker, pc } kind{};
    uint32_t value{};  // The marker's id or the PC
    uint32_t space = anySpace;
    uint64_t hit = 1;  // Counted from when it was set up
    uint64_t seen{};
};

struct ProfileOptions {
    std::string label;
    ProfileMode mode{};
    uint64_t interval = 10000;  // Cycles between samples
    uint64_t length{};          // Cycles until it stops by itself, 0 for no limit
    ProfileTrigger start, stop;
    uint64_t repeat = 1;  // Windows a start trigger makes
};

class Profiler {
   public:
    static constexpr size_t maxLiveRanges = 16384, maxNamedRanges = 1024, maxRangeRecords = 262144;
    static constexpr size_t maxRows = 1u << 20, maxSamples = 1000000, maxEvents = 65536, maxEventText = 4u << 20;
    static constexpr size_t maxName = 63, maxLog = 1024;
    static constexpr uint64_t minInterval = 64;

    enum class Status { ok, argument, busy, limit, stopped };

    explicit Profiler(ProfileTarget target) : target(std::move(target)) {}

    // Files go to PREFIX-1.json, PREFIX-1.csv and so on, with a line a window in PREFIX-windows.csv.
    void setOutput(std::string prefix) { output = std::move(prefix); }

    // The window opens with the machine's next step. guest: called from inside an instruction, which the
    // open window then ends with.
    Status start(ProfileOptions options);
    Status stop(bool guest);
    Status lap(std::string label, bool guest);  // Ends the window and starts another with the same options
    void disarm();
    bool running() const { return window.has_value() || beginPending; }

    // JIT ranges stay known with no window open. A new one retires every live one it overlaps.
    Status addJit(uint32_t space, uint32_t start, uint32_t length, uint32_t tag, uint32_t generation);
    Status retireJit(uint32_t tag, uint32_t generation);
    Status retireSpan(uint32_t space, uint32_t start, uint32_t length);
    Status addNamed(const std::string& name, uint32_t start, uint32_t length, uint32_t space);
    void clearNamed();
    void clearJit();
    size_t liveJit() const { return jit.size(); }

    void marker(uint32_t id, uint32_t value);
    void log(std::string text);

    // The machine's side. prepare() comes before a step, then after it beginStep(), an add() for each
    // part and endStep().
    bool active() const { return window || beginPending || (armed && options.start.kind == ProfileTrigger::Kind::pc); }
    bool everyInstruction() const;
    void prepare();
    uint64_t unitsToSample() const;
    // executed: the instruction at pc ran to its end.
    void beginStep(uint32_t pc, uint32_t space, bool executed, uint64_t units, uint64_t instructions);
    void add(const ProfileSample& part);
    void addInterrupt(const ProfileSample& part);
    void addWait(unsigned wait, uint64_t units);
    void addUnattributed(const ProfileSample& part);
    bool sampleDue() const;
    void sample(uint32_t pc, uint32_t space, bool privileged, int wait);
    void endStep();

    // The last finished window.
    bool save(const std::string& prefix, std::string& error) const;
    bool hasWindow() const { return last.has_value(); }
    void writeJson(std::ostream& out) const;
    void writeCsv(std::ostream& out) const;
    std::string state() const;
    std::string events(uint64_t from) const;
    uint64_t cycles() const { return now() / target.unitsPerCycle; }
    uint64_t milliseconds() const;

    // The socket commands and start option, the same for every machine.
    struct Reply {
        bool ok{};
        std::string code, text;
    };
    Reply command(const std::string& name, const std::string& argument);

   private:
    struct Row {
        uint32_t pc{}, space{};
        int32_t range{-1};
        bool privileged{}, hasPhysical{};
        uint32_t physical{};
        uint64_t samples{}, units{}, instructions{};
        std::array<uint64_t, maxProfileColumns> values{};
        void add(const ProfileSample& part);
        void add(const Row& other);
    };
    struct Range {
        uint32_t start{}, length{}, space{}, tag{}, generation{};
        bool jit{};
        std::string name;
        uint64_t added{};
        int32_t record{-1};  // In the open window's list, once its code has run
    };
    struct RangeRecord {
        Range range;
        std::optional<uint64_t> retired;
    };
    struct Event {
        uint64_t sequence{}, units{}, instructions{};
        bool text{};
        uint32_t id{}, value{};
        std::string message;
    };
    struct Hit {
        uint64_t units{};
        uint32_t pc{}, space{}, weight{};
        int32_t range{-1};
        int16_t wait{-1};
        bool privileged{};
    };
    struct Window {
        unsigned id{};
        ProfileOptions options;
        uint64_t start{}, end{}, startInstructions{}, endInstructions{};
        uint64_t wallStart{}, wallNs{}, firstEvent{}, lostEvents{}, lostSamples{}, lostRanges{}, samples{};
        std::optional<uint64_t> cpuStart, cpuNs;
        std::thread::id thread;
        std::deque<Row> rows;
        std::vector<uint32_t> index;  // Open addressing into rows, row + 1
        Row outside, interrupt, unattributed;
        std::vector<uint64_t> waits, waitSamples;
        std::vector<RangeRecord> ranges;
        std::vector<Event> events;
        std::vector<Hit> hits;
        uint64_t nextSample{};
        uint64_t runningUnits{}, runningInstructions{};  // Sampled mode, from the steps
    };
    using Live = std::map<std::pair<uint32_t, uint32_t>, Range>;  // By space and start

    ProfileTarget target;
    std::string output, outputError;
    std::optional<Window> window, last;
    bool beginPending{}, finishPending{}, armed{};
    ProfileOptions options;  // Of the open window or the trigger
    uint64_t repeatsLeft{};
    unsigned windows{}, files{};
    uint64_t pendingEvent{};
    Live jit, named;
    struct {
        bool valid{};
        uint32_t space{};
        uint64_t low{}, high{};
        Range* range{};
    } found;
    std::deque<Event> eventList;
    size_t eventText{};
    uint64_t nextEvent{}, lostEvents{};

    uint64_t now() const { return target.units(target.context); }
    uint64_t retired() const { return target.instructions(target.context); }
    void notify() { if (target.changed) target.changed(target.context); }
    void begin(uint64_t units, uint64_t instructions);
    void finish(uint64_t units, uint64_t instructions);
    void rearm();
    bool hit(ProfileTrigger& trigger, ProfileTrigger::Kind kind, uint32_t value, uint32_t space);
    int32_t resolve(uint32_t pc, uint32_t space);
    void look(Live& ranges, uint32_t space, uint32_t pc, Range*& match);
    Row* row(uint32_t pc, uint32_t space, bool privileged, int32_t range);
    void retire(Live::iterator range);
    void pushEvent(Event event);
    bool balanced(const Window& window) const;
    Row total(const Window& window) const;
    std::string cyclesText(uint64_t units) const;
    uint64_t nanoseconds(uint64_t units) const;
    std::string costs(const Row& row) const;
    std::string windowFields(const Window& window) const;
    void appendWindowLine(const std::string& path) const;
};

}  // namespace frondTools
