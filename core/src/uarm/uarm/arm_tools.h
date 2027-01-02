#ifndef _ARM_TOOLS_H_
#define _ARM_TOOLS_H_

#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "cpu_observer.h"
#include "guest_tools/GuestChannel.h"

// The ARM side of the guest profiler and channel, for a SoC that runs the CPU in batches with cpuCycle. The SoC calls
// before() and ran() around each batch and waited() for time the CPU doesn't run. None of it changes the guest. The CPU
// must not run after this is gone.
class ArmTools final : private ArmObserver {
   public:
    enum Wait : unsigned { idle, powerSleep };
    struct Machine {
        void* context;
        std::string name, cpu;
        uint64_t (*nanoseconds)(void*, uint32_t inProgress);  // Guest time, that many clocks into a batch
        uint64_t (*rate)(void*);                              // Clocks a second now
        bool windowsCe;
        uint64_t sharedFrom;  // Addresses from here on are the same in every process
    };

    // Not with the ARM GDB stub, which has a loop of its own. In Fast nothing here sees what translated code does, so a
    // window has only its totals, and starts and ends with a batch.
    static bool supported(const ArmCpu* cpu);
    ArmTools(ArmCpu* cpu, Machine machine);
    ArmTools(const ArmTools&) = delete;
    ArmTools& operator=(const ArmTools&) = delete;

    frondTools::Profiler& profiler() { return profile; }
    // Before the JIT has run anything, as the channel's words are left out of what it translates. False if it has.
    bool enableChannel();
    void marker(uint32_t id, uint32_t value);  // From the host, between batches

    void before();
    void ran(uint32_t clocks, bool injected);
    void waited(Wait wait, uint64_t clocks);
    void beforeLoad() { profile.leaveRun(); }  // While the old state's time still holds
    void stateReplaced();

   private:
    struct Space {
        bool mmu;
        uint32_t table, process, slot;
        bool operator<(const Space& other) const {
            return std::tie(mmu, table, process, slot) < std::tie(other.mmu, other.table, other.process, other.slot);
        }
    };
    enum Hosted : unsigned { pace, gles, guestCall };

    frondTools::ProfileTarget target();
    uint64_t now() const;
    uint32_t spaceNow(const ArmPlace& place);
    void place(frondTools::ProfilePlace& at, uint32_t pc, bool thumb);
    void sweep(uint64_t at);
    void interrupts();
    void hosted(Hosted routine, uint64_t units);
    void begin(uint32_t pc, bool thumb) override;
    void end(uint32_t issue, End how) override;
    bool call(uint32_t pc, bool thumb) override;

    ArmCpu* cpu;
    Machine machine;
    const bool fast;
    bool channelOn{};
    uint64_t finished{};      // Clocks of the batches and waits that are over
    uint64_t seen{};          // now() up to which everything was reported
    uint64_t instructions{};  // Since the tools began, while they looked
    uint64_t paceOps{};
    uint64_t exceptions{};    // The CPU's count when last looked at

    // Sampling needs no place for an instruction that ends well before the next sample, so those are only counted.
    uint64_t quietUntil{};
    uint64_t counted{};  // Instructions since seen
    bool quiet{};        // The running instruction is one of them

    // The running instruction
    bool open{};
    frondTools::ProfileSample part;
    frondTools::Profiler::Moment start;

    std::map<Space, uint32_t> numbers;
    std::vector<Space> spaces;  // By number
    struct { bool valid; uint32_t number, generation; Space space; } last{};

    frondTools::Profiler profile;
    frondTools::GuestJobs jobs{profile};
    frondTools::TimedInput input;
};

#endif  // _ARM_TOOLS_H_
