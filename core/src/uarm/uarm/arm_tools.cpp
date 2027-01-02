#include "arm_tools.h"

#include <cstdio>

#include "CPU.h"
#include "cpu_diagnostics.h"

using frondTools::ChannelStatus;
using frondTools::ColumnKind;
using frondTools::ProfileSample;

namespace {

static_assert(armChannelMagic == frondTools::channelMagic);

// UDF #0xfacf and UDF #0xcf.
constexpr uint32_t armCall = 0xe7ffacff;
constexpr uint16_t thumbCall = 0xdecf;
constexpr size_t maxSpaces = 65536;
constexpr uint32_t supervisorMode = 0x13;
constexpr uint64_t longStep = 512;  // Only a routine run as one instruction, or a long uncached transfer, takes more clocks

enum Column : unsigned {
    loadInstructions, storeInstructions, loadWords, storeWords, skipped, exceptionCount, hostRoutines, dataFills, writeBacks,
    issueCost, exceptionCost, fillCost, writeBackCost, writeBufferCost, memoryCost, staticBusCost, deviceCost, busWaitCost,
    maintenanceCost, otherCost,
    columnCount,
};
const std::vector<frondTools::ProfileColumn> columns{
    {"load_instructions", ColumnKind::count}, {"store_instructions", ColumnKind::count}, {"load_words", ColumnKind::count},
    {"store_words", ColumnKind::count}, {"failed_conditions", ColumnKind::count}, {"exceptions", ColumnKind::count},
    {"host_routines", ColumnKind::count}, {"data_fills", ColumnKind::count}, {"write_backs", ColumnKind::count},
    {"issue", ColumnKind::cost}, {"exception", ColumnKind::cost}, {"data_fill", ColumnKind::cost}, {"write_back", ColumnKind::cost},
    {"write_buffer", ColumnKind::cost}, {"uncached_memory", ColumnKind::cost}, {"static_bus", ColumnKind::cost},
    {"device", ColumnKind::cost}, {"bus_wait", ColumnKind::cost}, {"cache_maintenance", ColumnKind::cost},
    {"other", ColumnKind::cost},
};
static_assert(columnCount <= frondTools::maxProfileColumns);

std::string hex(uint32_t value) {
    char text[11];
    std::snprintf(text, sizeof(text), "0x%08x", unsigned(value));
    return text;
}

}  // namespace

bool ArmTools::supported(const ArmCpu* cpu) { return !cpuHasDebugStub(cpu) && (cpuJitOn(cpu) || cpuChargesMemory(cpu)); }

ArmTools::ArmTools(ArmCpu* cpu, Machine machine)
    : cpu(cpu), machine(std::move(machine)), fast(cpuJitOn(cpu)), profile(target()), input(profile, uint32_t(this->machine.rate(this->machine.context))) {
    exceptions = cpuExceptionSequence(cpu);
}

bool ArmTools::enableChannel() {
    uint64_t blocks = 0, clocks = 0;
    if (!channelOn && cpuJitExecutionCounts(cpu, &blocks, &clocks) && (blocks || clocks)) return false;
    channelOn = channel = true;
    cpuSetObserver(cpu, this);
    return true;
}

frondTools::ProfileTarget ArmTools::target() {
    frondTools::ProfileTarget target;
    target.machine = machine.name;
    target.cpu = machine.cpu;
    target.engine = fast ? "fast" : "exact";
    target.timing = fast ? "xscale cost model, fast engine" : "xscale cost model";
    target.totalsOnly = fast;
    target.clockHz = machine.rate(machine.context);
    if (!fast) target.columns = columns;
    target.waits = {"idle", "sleep", "idle_loop"};
    target.hosted = {"pace", "gles", "guest_call"};
    target.counters = {{"pace_instructions", false}};
    target.thumb = true;
    if (machine.windowsCe) target.slotShift = 25, target.slotCount = 32;
    target.context = this;
    // The board's own clocks, so a batch that was never reported leaves the window's parts short of its cycles.
    target.units = [](void* context) {
        const auto& tools = *static_cast<ArmTools*>(context);
        return tools.machine.clocks(tools.machine.context) + tools.ahead();
    };
    target.nanoseconds = [](void* context) {
        const auto& tools = *static_cast<ArmTools*>(context);
        return tools.machine.nanoseconds(tools.machine.context, uint32_t(tools.ahead()));
    };
    target.instructions = [](void* context) {
        const auto& tools = *static_cast<ArmTools*>(context);
        return tools.fast ? std::nullopt : std::optional(tools.instructions);
    };
    target.changed = [](void* context) {
        auto& tools = *static_cast<ArmTools*>(context);
        tools.steps = !tools.fast && tools.profile.active();
        tools.quietUntil = 0;
    };
    target.rate = [](void* context) {
        const auto& machine = static_cast<ArmTools*>(context)->machine;
        return machine.rate(machine.context);
    };
    target.readCounters = [](void* context, uint64_t* out) { *out = static_cast<ArmTools*>(context)->paceOps; };
    target.describeSpace = [](void* context, uint32_t number) -> std::vector<std::pair<std::string, std::string>> {
        const auto& tools = *static_cast<ArmTools*>(context);
        if (number >= tools.spaces.size()) return {{"spaces", "too many"}};
        const auto& space = tools.spaces[number];
        if (!space.mmu) return {{"mmu", "off"}};
        std::vector<std::pair<std::string, std::string>> fields{{"table", hex(space.table)}};
        if (space.process) fields.emplace_back("fcse", std::to_string(space.process >> 25));
        if (space.slot) fields.emplace_back("slot0", hex(space.slot));
        return fields;
    };
    return target;
}

// Clocks run that aren't on the board's clock yet.
uint64_t ArmTools::ahead() const { return outerClocks + cpuCyclesInProgress(cpu); }
uint64_t ArmTools::now() const { return finished + ahead(); }

// Windows CE runs every process under one table and maps the running one at address 0, so that entry tells them apart.
// It only takes effect with a TLB flush.
uint32_t ArmTools::spaceNow(const ArmPlace& place) {
    const auto generation = cpuTranslationGeneration(cpu);
    if (last.valid && last.space.mmu == place.mmu && last.space.table == place.table && last.space.process == place.process &&
        (!machine.windowsCe || last.generation == generation))
        return last.number;
    Space space{place.mmu, place.table, place.process, 0};
    if (machine.windowsCe && place.mmu) cpuPeekPhysical(cpu, place.table, space.slot);
    uint32_t number = maxSpaces;
    if (const auto found = numbers.find(space); found != numbers.end()) {
        number = found->second;
    } else if (spaces.size() < maxSpaces) {
        number = uint32_t(spaces.size());
        numbers.emplace(space, number);
        spaces.push_back(space);
    }
    last = {true, number, generation, space};
    return number;
}

// Clocks since the last report that no instruction or wait took, and the instructions that were only counted.
void ArmTools::sweep(uint64_t at) {
    if (at > seen || counted) {
        ProfileSample gap;
        gap.units = at - seen;
        if (fast) gap.instructions.reset();
        else gap.instructions = counted;
        profile.addUnattributed(gap);
    }
    seen = at;
    counted = 0;
}

// Exceptions between two instructions are interrupts. The entry costs nothing in the model.
void ArmTools::interrupts() {
    const auto taken = cpuExceptionSequence(cpu);
    if (taken > exceptions && profile.everyInstruction()) {
        ProfileSample entry;
        entry.values[exceptionCount] = taken - exceptions;
        profile.addInterrupt(entry);
    }
    exceptions = taken;
}

void ArmTools::hosted(Hosted routine, uint64_t units) {
    profile.addHosted(routine, units);
    if (profile.sampleDue()) profile.sampleHosted(routine);
}

void ArmTools::marker(uint32_t id, uint32_t value) { frondTools::toolMarker(profile, jobs, input, id, value, false); }

void ArmTools::before() {
    const auto progress = cpuCyclesInProgress(cpu);
    if (!progress && !outer.empty()) {  // A call that failed never came back to after()
        outer.clear();
        outerClocks = 0;
        seen = finished;
    }
    steps = !fast && profile.active();
    cpuSetObserver(cpu, profile.active() || channelOn ? this : nullptr);
    channel = channelOn;
    if (!profile.active()) {
        seen = now();
        exceptions = cpuExceptionSequence(cpu);
    } else {
        profile.prepare();
        profile.clock(machine.rate(machine.context));
    }
    outer.push_back({progress, ArmObserver::pace});
    outerClocks += progress;
    ArmObserver::pace = false;
}

void ArmTools::after(uint64_t clocks, Wait wait, bool injected) {
    finished += clocks;
    open = false;
    const bool wasPace = ArmObserver::pace;
    if (!outer.empty()) {
        outerClocks -= outer.back().clocks;
        ArmObserver::pace = outer.back().pace;
        outer.pop_back();
    }
    const auto at = now();
    if (wait != Wait::none) {
        seen = at;
        profile.addWait(unsigned(wait), clocks);
        if (profile.sampleDue()) profile.sample({}, int(wait));
    } else if (injected || wasPace) {
        if (wasPace) paceOps += clocks / cpuPaceCost(cpu);
        interrupts();
        if (at > seen) hosted(injected ? guestCall : Hosted::pace, at - seen);
        seen = at;
    } else {
        sweep(at);
    }
    profile.endStep();
}

void ArmTools::beforeStateReplaced(const char* why) {
    // What a failed call ran is in the window but never gets on the clock.
    if (!outer.empty()) outerClocks = seen > finished ? seen - finished : 0;
    profile.leaveRun(why);
}

void ArmTools::stateReplaced() {
    outer.clear();
    outerClocks = 0;
    seen = finished;
    jobs.machineReset();
    profile.clearJit();
    last.valid = false;
    exceptions = cpuExceptionSequence(cpu);
}

void ArmTools::place(frondTools::ProfilePlace& at, uint32_t pc, bool thumb) {
    at.pc = pc;
    at.isa = thumb ? frondTools::Isa::thumb : frondTools::Isa::arm;
    at.privileged = cpuPrivileged(cpu);
    const auto place = cpuObservedPlace(cpu, pc);
    at.space = spaceNow(place);
    if (place.modified != pc) at.modified = place.modified;
    if (place.mapped) at.physical = place.physical;
}

void ArmTools::begin(uint32_t pc, bool thumb) {
    interrupts();
    const auto at = now();
    quiet = at + longStep < quietUntil;
    if (quiet) {
        from = at;
        part.pc = pc;
        part.isa = thumb ? frondTools::Isa::thumb : frondTools::Isa::arm;
        return;
    }
    sweep(at);
    profile.prepare();
    part = {};
    place(part, pc, thumb);
    from = at;
    start = profile.moment();
    charges = {};
    open = true;
}

void ArmTools::end(uint32_t issue, End how) {
    if (quiet) {
        quiet = false;
        const auto taken = cpuExceptionSequence(cpu);
        const bool executed = how != End::fetchFailed && how != End::hosted &&
                              (taken == exceptions || (cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) & 0x1f) == supervisorMode);
        exceptions = taken;
        instructions += executed;
        counted += executed;
        const auto at = now();
        if (how != End::hosted && at < quietUntil) return;
        quietUntil = 0;
        if (how == End::hosted) {
            sweep(from);
            seen = at;
            hosted(gles, at - from);
        } else {
            sweep(at);
            ProfileSample routine;
            place(routine, part.pc, part.isa == frondTools::Isa::thumb);
            if (profile.sampleDue()) profile.sample(routine, -1);
        }
        profile.endStep();
        return;
    }
    if (!open) return;
    open = false;
    // The fetch filled the entry if it wasn't there before.
    if (!part.physical && how != End::fetchFailed)
        if (const auto place = cpuObservedPlace(cpu, part.pc); place.mapped && place.modified == part.modified.value_or(part.pc))
            part.physical = place.physical;
    const auto at = now(), taken = cpuExceptionSequence(cpu);
    part.units = at - from;
    seen = at;
    const bool exception = taken != exceptions;
    exceptions = taken;
    // A software interrupt runs to its end, a fault doesn't.
    const bool executed = how != End::fetchFailed && (!exception || (cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) & 0x1f) == supervisorMode);
    profile.beginStep(part, executed, start);
    if (how == End::hosted) {
        part.instructions = 0;
        hosted(gles, part.units);
    } else {
        instructions += executed;
        part.instructions = executed;
        if (profile.everyInstruction()) {
            auto& values = part.values;
            values[loadInstructions] = charges.loads != 0;
            values[storeInstructions] = charges.stores != 0;
            values[loadWords] = charges.loads;
            values[storeWords] = charges.stores;
            values[skipped] = how == End::skipped;
            values[exceptionCount] = exception;
            values[hostRoutines] = charges.routines;
            values[dataFills] = charges.fills;
            values[writeBacks] = charges.writeBacks;
            values[fillCost] = charges.fill;
            values[writeBackCost] = charges.writeBack;
            values[writeBufferCost] = charges.writeBuffer;
            values[memoryCost] = charges.memory;
            values[staticBusCost] = charges.staticBus;
            values[deviceCost] = charges.device;
            values[busWaitCost] = charges.busWait;
            values[maintenanceCost] = charges.maintenance;
            uint64_t left = part.units;
            for (unsigned cost = fillCost; cost < otherCost; ++cost) left -= values[cost];
            // A routine that runs as one host instruction has its own issue clocks.
            const uint64_t own = charges.routines ? left : issue;
            values[executed ? issueCost : exceptionCost] = own;
            values[otherCost] = left - own;
        }
        profile.add(part);
        if (profile.sampleDue()) profile.sample(part, -1);
    }
    profile.endStep();
    if (!profile.everyInstruction())
        if (const auto left = profile.unitsToSample(); left != UINT64_MAX) quietUntil = now() + left;
}

bool ArmTools::call(uint32_t pc, bool thumb) {
    uint8_t word[4]{};
    uint32_t missing;
    if (cpuPeek(cpu, pc, word, thumb ? 2 : 4, missing) != ArmPeek::ok) return false;
    auto* r = cpuGetRegisters(cpu);
    const uint32_t instruction = word[0] | word[1] << 8 | word[2] << 16 | uint32_t(word[3]) << 24;
    if (instruction == (thumb ? armChannelProbeThumb : armChannelProbe)) {
        r[0] = frondTools::channelVersion;
        return true;
    }
    if (instruction != (thumb ? thumbCall : armCall)) return false;
    if (quiet) {
        quietUntil = 0;
        begin(pc, thumb);  // The call may end the window
    }
    const frondTools::ChannelHost host{this,
        [](void* context, uint32_t address, uint8_t* out, uint32_t size, uint32_t& missing) {
            switch (cpuPeek(static_cast<ArmTools*>(context)->cpu, address, out, size, missing)) {
                case ArmPeek::ok: return ChannelStatus::ok;
                case ArmPeek::absent: return ChannelStatus::notPresent;
                default: return ChannelStatus::badPointer;
            }
        },
        [](void* context, uint32_t address) {
            auto& tools = *static_cast<ArmTools*>(context);
            return address >= tools.machine.sharedFrom ? frondTools::anySpace
                                                       : tools.spaceNow(cpuObservedPlace(tools.cpu, address));
        }};
    const auto result = frondTools::channelCall(profile, jobs, input, host, r[1], {r[2], r[3], r[4], r[5]});
    r[0] = uint32_t(result.status);
    r[1] = uint32_t(result.value);
    r[2] = uint32_t(result.value >> 32);
    return true;
}
