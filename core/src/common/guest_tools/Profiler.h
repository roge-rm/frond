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
constexpr unsigned maxProfileColumns = 32;

enum class ColumnKind {
    count,
    cost,  // Time charged to the instruction, in the target's units. The costs of a step add up to its units.
    work,  // What the hardware did, which may overlap other work and adds up to nothing
};
struct ProfileColumn {
    const char* name;
    ColumnKind kind;
};
// A running total of the machine or the host, reported once a window. Host ones never count as guest waiting.
struct ProfileCounter {
    const char* name;
    bool host;
};

// Only what the CPU model really has goes in: what it can't give is left out, here and in the output.
struct ProfileTarget {
    std::string machine, cpu, engine;  // engine: the one asked for
    std::string timing;                // What the cycles come from
    uint64_t clockHz{};
    unsigned unitsPerCycle{1};  // The clock counts in these, so parts of a cycle stay whole numbers
    std::vector<ProfileColumn> columns;
    std::vector<const char*> waits;  // Time the CPU runs nothing, e.g. "sleep"
    std::vector<const char*> hosted;  // Guest work Frond runs as its own code, which has no guest PC
    std::vector<ProfileCounter> counters;
    const char* instructionUnit = "retired";  // What instructions() and the samples count
    const char* compiledName = "jit";         // What ran the compiled() instructions
    bool estimatedTotals{};                   // The machine's own totals are estimates
    bool totalsOnly{};                        // The machine reports whole batches with no places, whatever mode is asked for
    bool thumb{};                             // Code is ARM or Thumb
    // Windows CE process slots: bits of the address above slotShift, up to slotCount. 0 for none.
    unsigned slotShift{}, slotCount{};
    void* context{};
    uint64_t (*units)(void*){};
    uint64_t (*nanoseconds)(void*){};  // Guest time, which a clock change doesn't bend
    std::optional<uint64_t> (*instructions)(void*){};
    void (*changed)(void*){};  // A window or trigger was set up or ended: the machine must report its next step or needn't
    // The rest may be left out.
    uint64_t (*rate)(void*){};                  // The clock as it is now, where it isn't always clockHz
    uint64_t (*compiled)(void*){};              // Instructions run by compiled code, of instructions()
    uint64_t (*deferred)(void*){};              // Units run up but not on the clock yet
    void (*readCounters)(void*, uint64_t*){};   // In the order of counters
    // An address space's fields, such as asid, or a table base and a process. Each space number keeps one meaning.
    std::vector<std::pair<std::string, std::string>> (*describeSpace)(void*, uint32_t space){};
};

enum class Isa : uint8_t { none, arm, thumb };

// Where an instruction is, as it was when it was fetched. The machine fills in what it saw then, and the profiler
// never translates an address later.
struct ProfilePlace {
    uint32_t pc{};     // Virtual, without the Thumb bit
    uint32_t space{};  // The machine's number for an address space
    bool privileged{};
    Isa isa{};
    std::optional<uint32_t> modified;  // The address after a process ID register, if the CPU has one
    std::optional<uint32_t> physical;
};

struct ProfileSample : ProfilePlace {
    uint64_t units{};
    std::optional<uint64_t> instructions{0};
    std::array<uint64_t, maxProfileColumns> values{};
};

enum class ProfileMode { every, ranges, sampled, totals };  // totals: only what ProfileTarget::totalsOnly gives

struct ProfileTrigger {
    enum class Kind { none, marker, pc } kind{};
    uint32_t value{};  // The marker's id or the PC
    uint32_t space = anySpace;
    Isa isa{};  // none for either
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
    struct Moment {
        uint64_t units{}, ns{};
        std::optional<uint64_t> instructions;
    };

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

    // guest: from inside an instruction, which a window it ends then has as its last. Otherwise it comes between two.
    void marker(uint32_t id, uint32_t value, bool guest = true);
    void log(std::string text);

    // The machine's side. prepare() comes before a step, then after it beginStep(), an add() for each
    // part and endStep().
    bool active() const { return window || beginPending || (armed && options.start.kind == ProfileTrigger::Kind::pc); }
    bool everyInstruction() const;
    void prepare();
    uint64_t unitsToSample() const;
    // executed: the instruction at place ran to its end. A PC trigger's window starts or ends before it, so the
    // machine keeps the moment from before the step.
    void beginStep(const ProfilePlace& place, bool executed, const Moment& before);
    void add(const ProfileSample& part);
    void addInterrupt(const ProfileSample& part);
    void addWait(unsigned wait, uint64_t units);
    void addHosted(unsigned routine, uint64_t units);
    void addUnattributed(const ProfileSample& part);
    // Time that reaches the clock now for work done earlier at an unknown place. Not the settling instruction's.
    void addSettled(uint64_t units);
    void clock(uint64_t hz) { if (window && hz && hz != window->clockHz) window->clockChanged = true; }
    bool sampleDue() const;
    void sample(const ProfilePlace& place, int wait);
    void sampleHosted(unsigned routine) { sample({}, int(target.waits.size() + routine)); }
    void endStep();

    // The last finished window.
    bool save(const std::string& prefix, std::string& error) const;
    bool hasWindow() const { return last.has_value(); }
    void writeJson(std::ostream& out) const;
    void writeCsv(std::ostream& out) const;
    std::string state() const;
    std::string events(uint64_t from) const;
    uint64_t nextEventNumber() const { return nextEvent; }
    std::optional<uint64_t> lastMarker(uint32_t id) const;  // Its event number
    unsigned nextWindow() const { return windows + 1; }
    uint64_t cycles() const { return now() / target.unitsPerCycle; }
    uint64_t cyclesOf(const Moment& moment) const { return moment.units / target.unitsPerCycle; }
    uint64_t milliseconds() const { return target.nanoseconds(target.context) / 1000000; }
    Moment moment() const { return {now(), target.nanoseconds(target.context), target.instructions(target.context)}; }
    // Host time from on to off isn't counted in an open window.
    void hostPaused(bool on);

    // The socket commands and start option, the same for every machine.
    struct Reply {
        bool ok{};
        std::string code, text;
    };
    Reply command(const std::string& name, const std::string& argument);

   private:
    struct Row {
        ProfilePlace place;
        int32_t range{-1};
        uint64_t samples{}, units{};
        std::optional<uint64_t> instructions{0};  // None once a part came without them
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
        uint64_t sequence{};
        Moment at;
        bool text{};
        uint32_t id{}, value{};
        std::string message;
    };
    struct Hit {
        uint64_t units{}, ns{};
        ProfilePlace place;
        uint32_t weight{};
        int32_t range{-1};
        int16_t wait{-1};
    };
    // CPU time in nanoseconds, as far as the host gives it.
    struct HostCpu {
        struct Thread {
            int id{};
            std::string name;
            uint64_t ns{};
        };
        std::optional<uint64_t> guestThread, process;
        std::vector<Thread> threads;  // Linux only. One that ended in a window is only in process.
        static HostCpu now();
        void subtract(const HostCpu& start);
        void add(const HostCpu& from, const HostCpu& to);
    };
    struct Window {
        unsigned id{};
        ProfileOptions options;
        Moment start, end;
        uint64_t clockHz{};
        bool clockChanged{};
        const char* endedBy{};  // Set when the machine was replaced under it
        uint64_t compiledStart{}, compiled{}, deferredIn{}, deferredOut{}, settled{};
        std::vector<uint64_t> counters;
        std::map<uint32_t, std::vector<std::pair<std::string, std::string>>> spaces;  // As the window saw them
        uint64_t wallStart{}, wallNs{}, firstEvent{}, lostEvents{}, lostSamples{}, lostRanges{}, samples{};
        HostCpu cpuStart, cpu;
        std::thread::id thread;
        std::deque<Row> rows;
        std::vector<uint32_t> index;  // Open addressing into rows, row + 1
        Row outside, interrupt, unattributed;
        std::vector<uint64_t> waits, waitSamples;  // The waits, then the hosted routines
        std::vector<RangeRecord> ranges;
        std::vector<Event> events;
        std::vector<Hit> hits;
        uint64_t nextSample{};
        Row running;  // Sampled mode, from the steps
    };
    using Live = std::map<std::pair<uint32_t, uint32_t>, Range>;  // By space and start

   public:
    // The ranges, which a machine's checkpoint keeps. Before it goes back, leaveRun() ends the open window, which
    // gives why as its "ended_by", and a trigger. Window and event numbers go on, so none is used twice.
    class Checkpoint {
        friend class Profiler;
        Live jit, named;
    };
    Checkpoint checkpoint() const;
    void leaveRun(const char* why);
    void restore(const Checkpoint& saved);

   private:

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
    uint64_t pausedWall{};
    HostCpu pausedCpu;

    uint64_t now() const { return target.units(target.context); }
    void notify() { if (target.changed) target.changed(target.context); }
    void begin(const Moment& at);
    void finish(const Moment& at);
    void rearm();
    bool hit(ProfileTrigger& trigger, ProfileTrigger::Kind kind, uint32_t value, const ProfilePlace* place);
    int32_t resolve(uint32_t pc, uint32_t space);
    void look(Live& ranges, uint32_t space, uint32_t pc, Range*& match);
    Row* row(const ProfilePlace& place, int32_t range);
    void retire(Live::iterator range);
    void pushEvent(Event event);
    std::optional<bool> balanced(const Window& window) const;  // None when there is nothing to compare
    Row total(const Window& window) const;
    const char* waitName(size_t wait) const;
    std::string cyclesText(uint64_t units) const;
    std::optional<uint64_t> windowInstructions(const Window& window) const;
    const char* ran(const Window& window) const;
    std::string columnName(const ProfileColumn& column) const;
    std::string columnValue(const ProfileColumn& column, uint64_t value) const;
    std::string costs(const Row& row) const;
    void windowLine(std::ostream& file, bool header) const;
};

}  // namespace frondTools
