#pragma once
// Breakpoints, watchpoints, fault stops, an instruction history and a GDB server for one emulated CPU. The CPU and
// its board supply a Target and call the debugger around each step, all on the emulation thread.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "GdbPacket.h"

namespace Debug {

struct MemoryAccess {
    uint32_t address{};
    uint8_t size{};
    bool write{};
};

// One step of the CPU, as it was before the instruction ran, and how it ended.
struct Instruction {
    uint64_t cycle{};
    uint32_t pc{}, stack{}, status{}, addressSpace{};
    std::optional<uint32_t> opcode;
    std::array<MemoryAccess, 2> accesses{};
    unsigned accessCount{};
    // The exception or interrupt the step took, or 0, and its fault address.
    uint32_t event{}, faultAddress{};
    bool retired{};
    // An earlier fault whose quick handler passed it on at this step, event 0 for none.
    struct { uint32_t event, pc, address; } passedOn{};
};

struct FaultClass {
    const char* name;
    const char* meaning;
    uint8_t signal;  // GDB's number for the stop
};

class Target {
   public:
    virtual ~Target() = default;
    virtual const char* architecture() const = 0;  // GDB's name
    // Registers in GDB's order, 32 bits each and little-endian. One the CPU lacks reads as nullopt.
    virtual unsigned registerCount() const = 0;
    virtual std::optional<uint32_t> readRegister(unsigned number) const = 0;
    virtual bool writeRegister(unsigned number, uint32_t value) = 0;
    virtual uint32_t pc() const = 0;
    virtual void setPc(uint32_t value) = 0;
    virtual uint32_t stack() const = 0;
    virtual uint32_t addressSpace() const = 0;
    virtual uint64_t cycles() const = 0;
    virtual uint64_t instructions() const = 0;
    // Guest virtual memory without side effects. Both return the bytes done before the first one that isn't
    // mapped memory; a write with any such byte changes nothing.
    virtual size_t readMemory(uint32_t address, uint8_t* bytes, size_t size) const = 0;
    virtual size_t writeMemory(uint32_t address, const uint8_t* bytes, size_t size) = 0;
    virtual bool validBreakpoint(uint32_t address, uint32_t kind) const = 0;
    virtual std::string disassemble(uint32_t opcode, uint32_t pc) const = 0;
    // At most 32 classes. classify gives a bit for each one the step's event is in.
    virtual const std::vector<FaultClass>& faults() const = 0;
    virtual uint32_t classify(const Instruction& instruction) = 0;
    // The host starts or ends waiting for GDB with the guest stopped.
    virtual void waiting(bool) {}
};

// The last instructions, oldest overwritten first.
class History {
   public:
    static constexpr size_t capacity = 4096;
    void add(const Instruction& instruction);
    // Instructions ran without being recorded.
    void gap() { missed = true; }
    void clear();
    size_t size() const { return used; }
    // The newest count entries, one line each, oldest first.
    std::string text(const Target& target, size_t count) const;

   private:
    struct Entry {
        uint64_t cycle;
        uint32_t pc, status, addressSpace, event, faultAddress, opcode;
        bool fetched, gap;
    };
    std::vector<Entry> entries;
    size_t next{}, used{};
    bool missed{};
};

struct Options {
    std::optional<unsigned> port;  // GDB server on 127.0.0.1
    // Write the history when the guest takes one of these faults (names with commas between), to file or stderr.
    std::string historyFaults, historyFile;
};

class Debugger {
   public:
    explicit Debugger(Target& target) : target(target) {}
    ~Debugger();
    Debugger(const Debugger&) = delete;
    Debugger& operator=(const Debugger&) = delete;

    bool start(const Options& options, std::string& error);
    // Call before each step. Waits here while the guest is stopped; idle is a sleeping CPU.
    void boundary(bool idle);
    // The next step must be one instruction, passed to completed() after it.
    bool needsSteps() const {
        return writeFaults || (attached() && (state == State::stepping || historyOn || stopFaults ||
                                              !breakpoints.empty() || !watchpoints.empty()));
    }
    void completed(const Instruction& instruction);
    void unrecorded() { history.gap(); }
    // The guest's clock went back, so what ran before isn't its history.
    void restored() {
        history.clear();
        retries.clear();
        steppingOver = false;
        // A stop that was due was for the run that's gone. A step stops where the guest went back to.
        pendingStop = state == State::stepping ? "S05" : "";
    }
    // The guest can't run any more. Returns when no debugger is connected.
    void halted(const std::string& why);

   private:
    enum class State { stopped, running, stepping };
    struct Breakpoint {
        uint32_t address, kind;
        uint8_t type;
    };
    struct Watchpoint {
        uint32_t address, size;
        uint8_t type;  // 2 write, 3 read, 4 either
    };
    struct SpaceLimit {
        uint32_t address, space;
    };
    // An instruction already stopped at that an exception will run again.
    struct Retry {
        uint32_t pc, space, stack;
        uint64_t cycle;
    };

    bool attached() const { return client >= 0; }
    bool listenOn(unsigned port, std::string& error);
    void accept(bool wait);
    void disconnect();
    bool send(std::string_view data);
    void reply(std::string_view data);
    void console(std::string_view text);
    void receive(bool wait);
    void serve();
    void stop(std::string reason);
    void command(std::string_view in);
    std::string breakpointCommand(std::string_view in);
    std::string monitor(std::string_view text);
    std::string addressSpaceCommand(std::string_view text);
    bool resume(std::string_view in);
    bool parseFaults(std::string_view names, uint32_t& set) const;
    std::string faultNames(uint32_t set) const;
    bool inSpace(uint32_t address, uint32_t space) const;
    bool breakpointHit();
    void writeHistory(const Instruction& instruction, uint32_t classes);

    Target& target;
    History history;
    int listener{-1}, client{-1};
    bool waitForClient{};
    State state{State::stopped};
    std::string stopReason{"S05"}, pendingStop, lastReply;
    Gdb::PacketReader reader;
    unsigned polls{};
    std::vector<Breakpoint> breakpoints;
    std::vector<Watchpoint> watchpoints;
    std::optional<uint32_t> onlySpace;
    std::vector<SpaceLimit> spaceLimits;
    std::vector<Retry> retries;
    uint32_t stopPc{};
    bool steppingOver{};  // The next step starts at the address just stopped at
    bool historyOn{};
    uint32_t stopFaults{}, writeFaults{};
    std::string historyFile;
    unsigned historiesWritten{};
};

}  // namespace Debug
