#ifndef _CPU_OBSERVER_H_
#define _CPU_OBSERVER_H_

#include <cstdint>

struct ArmCpu;

// frondTools::channelMagic, in r0 of an instruction for the channel.
constexpr uint32_t armChannelMagic = 0x444e5246;
// The instructions that ask for it, ORR r0, r0, r0 and MOV r12, r12.
constexpr uint32_t armChannelProbe = 0xe1800000;
constexpr uint16_t armChannelProbeThumb = 0x46e4;

// What the guest tools see of the CPU while it runs (arm_tools.cpp). The CPU has none unless a tool is on, and then
// runs the observed copy of its loop, with the same batches, clocks and results.
struct ArmObserver {
    enum class End : uint8_t { ran, skipped, fetchFailed, hosted };  // skipped: its condition failed

    // Charges of the instruction that is running, beside its issue clocks. They add up to its memory charges.
    struct Charges {
        uint64_t busWait, fill, writeBack, writeBuffer, memory, device, staticBus, maintenance;
        uint32_t loads, stores, fills, writeBacks, routines;
    };

    bool steps = false;    // begin() and end() want every instruction
    bool channel = false;  // call() wants the ones with the channel's number in r0
    bool pace = false;     // The batch is PACE's
    Charges charges{};

    virtual void begin(uint32_t pc, bool thumb) = 0;
    // issue: the clocks of the instruction's own slot.
    virtual void end(uint32_t issue, End how) = 0;
    // True if the instruction at pc was for the channel, which then replaces it.
    virtual bool call(uint32_t pc, bool thumb) = 0;

   protected:
    ~ArmObserver() = default;
};

void cpuSetObserver(ArmCpu* cpu, ArmObserver* observer);
// The model's charge for one access, noted by cause. Changes the model exactly as cpuPrvCostAccess does.
void cpuObserveAccess(ArmCpu* cpu, uint32_t va, uint8_t info, bool write);
// cpuCostCacheOp, with its charge noted when there is an observer.
void cpuChargeCacheOp(ArmCpu* cpu, uint32_t crm, uint32_t op2, uint32_t va);

// The CPU as the tools ask about it, with nothing changed by asking.
struct ArmPlace {
    uint32_t table;     // Translation table base, physical
    uint32_t process;   // The FCSE process ID's address bits
    uint32_t modified;  // The address after it
    uint32_t physical;
    bool mmu, mapped;  // mapped: physical is from a live TLB entry
};
ArmPlace cpuObservedPlace(const ArmCpu* cpu, uint32_t pc);
uint32_t cpuTranslationGeneration(const ArmCpu* cpu);
enum class ArmPeek : uint8_t { ok, absent, denied };
// Reads up to size bytes with the rights the CPU has now. missing is the first address that couldn't be read.
ArmPeek cpuPeek(ArmCpu* cpu, uint32_t address, uint8_t* out, uint32_t size, uint32_t& missing);
bool cpuPeekPhysical(ArmCpu* cpu, uint32_t address, uint32_t& word);
bool cpuPrivileged(const ArmCpu* cpu);
bool cpuHasDebugStub(const ArmCpu* cpu);
bool cpuChargesMemory(const ArmCpu* cpu);
uint32_t cpuPaceCost(const ArmCpu* cpu);

#endif  // _CPU_OBSERVER_H_
