#include <algorithm>
#include <cstdio>

#include "guest_tools/GuestChannel.h"
#include "hplx_machine.h"

// The HP 360LX's side of the guest profiler and channel.
namespace HpLx {
namespace {

using frondTools::ChannelStatus;
using frondTools::ColumnKind;
using frondTools::ProfileSample;

enum Column : unsigned {
    loadInstructions, storeInstructions, loadWords, storeWords, exceptions, tlbMisses,
    codeFills, dataFills, writeBacks,
    issueCost, stallCost, exceptionCost, fetchCost, dataFillCost, writeBackCost, memoryCost, deviceCost, waitCost,
    busClocks,
    columnCount,
};
const std::vector<frondTools::ProfileColumn> columns{
    {"load_instructions", ColumnKind::count}, {"store_instructions", ColumnKind::count}, {"load_words", ColumnKind::count}, {"store_words", ColumnKind::count},
    {"exceptions", ColumnKind::count}, {"tlb_misses", ColumnKind::count},
    {"code_fills", ColumnKind::count}, {"data_fills", ColumnKind::count}, {"write_backs", ColumnKind::count},
    {"issue", ColumnKind::cost}, {"stall", ColumnKind::cost}, {"exception", ColumnKind::cost}, {"fetch", ColumnKind::cost}, {"data_fill", ColumnKind::cost},
    {"write_back", ColumnKind::cost}, {"uncached_memory", ColumnKind::cost}, {"device", ColumnKind::cost}, {"bus_wait", ColumnKind::cost},
    {"bus_clocks", ColumnKind::work},
};
static_assert(columnCount <= frondTools::maxProfileColumns);

enum Wait : unsigned { asleep, standby, dma };

constexpr uint32_t privilegedBit = 0x40000000;
constexpr uint16_t trapEvent = 0x160, nmiEvent = 0x1c0;

uint32_t spaceOf(uint32_t address, uint8_t asid) { return address >= 0x80000000 ? frondTools::anySpace : asid; }

}  // namespace

struct Machine::Tools {
    explicit Tools(Machine& machine)
        : profiler(target(machine)), input(profiler, machine.cpuHz),
          singleStep(machine.singleStep), runnerOn(machine.runnerOn) {}

    frondTools::Profiler profiler;
    frondTools::GuestJobs jobs{profiler};
    frondTools::TimedInput input;
    bool channelOn{};
    std::string debugLine, faultLine;  // From the kernel's debug port
    const bool singleStep, runnerOn;
    std::array<uint64_t, columnCount> bus{};  // This step's transfers, costs in bus cycles

    static frondTools::ProfileTarget target(Machine& machine) {
        frondTools::ProfileTarget target;
        target.machine = "hp-360lx";
        target.cpu = "sh3";
        target.engine = machine.fastOn ? "fast" : "exact";
        target.timing = "sh7707 cost model";
        target.clockHz = machine.cpuHz;
        target.unitsPerCycle = 2;
        target.columns = columns;
        target.waits = {"sleep", "standby", "dma"};
        target.counters = {{"block_instructions", false}, {"short_block_instructions", false},
                           {"skipped_loop_instructions", false}, {"skipped_idle_steps", false}};
        target.compiledName = "blocks";  // Decoded blocks, not host code
        target.slotShift = 25;
        target.slotCount = 32;
        target.context = &machine;
        target.units = [](void* context) { return static_cast<Machine*>(context)->elapsedHalfTicks; };
        // The clock counts at the full CPU rate whatever rate the CPU runs at.
        target.nanoseconds = [](void* context) {
            const auto& machine = *static_cast<Machine*>(context);
            const uint64_t second = 2ull * machine.cpuHz, units = machine.elapsedHalfTicks;
            return units / second * 1000000000 + units % second * 1000000000 / second;
        };
        target.instructions = [](void* context) { return std::optional(static_cast<Machine*>(context)->retiredCount); };
        target.changed = [](void* context) { static_cast<Machine*>(context)->updateObserving(); };
        target.compiled = [](void* context) {
            const auto& machine = *static_cast<Machine*>(context);
            return machine.jitInstructions + machine.shortInstructions;
        };
        target.readCounters = [](void* context, uint64_t* out) {
            const auto& machine = *static_cast<Machine*>(context);
            for (const auto count : {machine.jitInstructions, machine.shortInstructions, machine.loopInstructions,
                                     machine.idleSteps})
                *out++ = count;
        };
        target.describeSpace = [](void*, uint32_t space) {
            return std::vector<std::pair<std::string, std::string>>{{"asid", std::to_string(space)}};
        };
        return target;
    }

    static void meter(void* context, uint32_t address, unsigned size, bool write, uint64_t waited, uint64_t cycles) {
        auto& machine = *static_cast<Machine*>(context);
        auto& bus = machine.tools->bus;
        bus[waitCost] += waited;
        bus[busClocks] += waited + cycles;
        if (size == 16 && write) {
            bus[writeBackCost] += cycles;
            ++bus[writeBacks];
        } else if (machine.chip.cpu().fetching()) {
            bus[fetchCost] += cycles;
            bus[codeFills] += size == 16;
        } else if (size == 16) {
            bus[dataFillCost] += cycles;
            ++bus[dataFills];
        } else {
            uint32_t value;
            bus[machine.readPhysical(address, size, value) ? memoryCost : deviceCost] += cycles;
        }
    }

    static bool call(void* context, uint16_t instruction, Sh3::Registers& registers) {
        auto& machine = *static_cast<Machine*>(context);
        auto& r = registers.r;
        if (r[0] != frondTools::channelMagic) return false;
        if (instruction != Sh3::Cpu::hostCallWord) {
            r[0] = frondTools::channelVersion;
            return true;
        }
        const frondTools::ChannelHost host{&machine,
            [](void* context, uint32_t address, uint8_t* out, uint32_t size, uint32_t& missing) {
                switch (static_cast<Machine*>(context)->chip.cpu().peek(address, out, size, missing)) {
                    case Sh3::Mmu::Peek::ok: return ChannelStatus::ok;
                    case Sh3::Mmu::Peek::absent: return ChannelStatus::notPresent;
                    default: return ChannelStatus::badPointer;
                }
            },
            [](void* context, uint32_t address) {
                return spaceOf(address, static_cast<Machine*>(context)->chip.cpu().mmu().asid());
            }};
        const auto result = frondTools::channelCall(machine.tools->profiler, machine.tools->jobs, machine.tools->input, host, r[3], {r[4], r[5], r[6], r[7]});
        r[0] = uint32_t(result.status);
        r[1] = uint32_t(result.value);
        r[2] = uint32_t(result.value >> 32);
        return true;
    }
};

frondTools::Profiler& Machine::profiler() {
    if (!tools) tools = std::make_shared<Tools>(*this);
    return tools->profiler;
}

void Machine::enableGuestChannel() {
    profiler();
    tools->channelOn = true;
    chip.cpu().setHostCall(this, &Tools::call);
}

frondTools::GuestJobs* Machine::guestJobs() {
    if (!tools || !tools->channelOn) return nullptr;
    if (chip.busFault()) tools->jobs.machineStopped();
    return &tools->jobs;
}

// Windows CE ends a program that faults without telling anyone who waits for it, but its kernel prints two lines to the
// debug port first, and only for a fault that no handler took:
//   Exception 040 Thread=8c7fd248 Proc=2c779bae 'program.exe'
//   AKY=00000081 PC=000111c0 RA=0001115e TEA=7ffffff0
// Proc is the process ID. AKY has a bit for each process slot the thread may use.
void Machine::readDebugPort(char value) {
    if (!tools->channelOn) return;
    auto& line = tools->debugLine;
    if (value != '\n') {
        if (line.size() < 256) line += value;
        return;
    }
    unsigned code, keys, pc, address, thread, process;
    int used = 0;
    constexpr const char* first = "Exception %x Thread=%x Proc=%x '%n";
    if (sscanf(line.c_str(), first, &code, &thread, &process, &used) == 3 && used) {
        tools->faultLine = line;
    } else if (!tools->faultLine.empty() && sscanf(line.c_str(), "AKY=%x PC=%x RA=%*x TEA=%x", &keys, &pc, &address) == 3) {
        sscanf(tools->faultLine.c_str(), first, &code, &thread, &process, &used);
        auto name = tools->faultLine.substr(size_t(used));
        name.resize(std::min(name.find('\''), name.size()));
        tools->jobs.fault({process, keys, code, pc, address, std::move(name), {}});
        tools->faultLine.clear();
    }
    line.clear();
}

frondTools::TimedInput& Machine::timedInput() {
    profiler();
    return tools->input;
}

void Machine::hostMarker(uint32_t id, uint32_t value) {
    profiler();
    frondTools::toolMarker(tools->profiler, tools->jobs, tools->input, id, value, false);
}

struct Machine::Checkpoint {
    MachineState board;
    Sh7707::Soc::Checkpoint chip;
    std::vector<uint8_t> ram;
    frondTools::Profiler::Checkpoint ranges;
    frondTools::GuestJobs::Checkpoint jobs;
    frondTools::TimedInput input;
    std::string debugLine, faultLine;
};

std::shared_ptr<const Machine::Checkpoint> Machine::checkpoint(std::string& why) {
    flushClocks();
    if (chip.busFault()) why = "the HP 360LX has stopped";
    else if (cards[pcCardSocket].io.access) why = "take the PC Card out first";
    else {
        const auto& profiler = this->profiler();
        return std::make_shared<Checkpoint>(Checkpoint{*this, chip.checkpoint(), ram, profiler.checkpoint(),
                                                       tools->jobs.checkpoint(), tools->input, tools->debugLine, tools->faultLine});
    }
    return nullptr;
}

bool Machine::restore(const Checkpoint& saved, std::string& why) {
    if (cards[pcCardSocket].io.access) {
        why = "take the PC Card out first";
        return false;
    }
    flushClocks();
    tools->profiler.leaveRun("restore");
    tools->jobs.leaveRun();
    static_cast<MachineState&>(*this) = saved.board;
    chip.restore(saved.chip);
    // The CPU keeps pointers into RAM.
    std::copy(saved.ram.begin(), saved.ram.end(), ram.begin());
    tools->profiler.restore(saved.ranges);
    tools->jobs.restore(saved.jobs);
    tools->input.restore(saved.input);
    tools->debugLine = saved.debugLine;
    tools->faultLine = saved.faultLine;
    return true;
}

// Called between steps too, when the control socket ends a window.
void Machine::updateObserving() {
    observing = tools->profiler.active();
    if (observing) return;
    singleStep = tools->singleStep;
    runnerOn = tools->runnerOn;
    chip.setBusMeter(nullptr);
}

void Machine::hostPaused(bool on) {
    if (tools) tools->profiler.hostPaused(on);
}

void Machine::resetTools() {
    if (!tools) return;
    tools->profiler.clearJit();
    tools->jobs.machineReset();
    tools->debugLine.clear();
    tools->faultLine.clear();
}

Sh7707::Soc::Step Machine::observedStep(uint64_t budgetTicks, bool batchClocks) {
    using Step = Sh7707::Soc::Step;
    auto& profiler = tools->profiler;
    auto& cpu = chip.cpu();
    profiler.prepare();
    const bool every = profiler.everyInstruction();
    singleStep = tools->singleStep || every;
    runnerOn = tools->runnerOn && !singleStep;
    chip.setBusMeter(every ? &Tools::meter : nullptr);
    if (const auto limit = profiler.unitsToSample(); limit != UINT64_MAX)
        budgetTicks = std::min(budgetTicks, (limit + 1) / 2);

    ProfileSample part;
    part.pc = cpu.registers().pc;
    part.space = cpu.mmu().asid();
    part.privileged = cpu.registers().sr & privilegedBit;
    const bool wasAsleep = cpu.sleeping(), wasStandby = powerSleeping() || chip.settlingLimits();
    // The mapping the fetch will see. Without an entry the fetch misses, and the address stays unknown.
    if (uint32_t physical; cpu.mmu().peekEntry(part.pc, part.privileged, physical)) part.physical = physical;
    const auto before = profiler.moment();
    const auto rates = chip.clocks();
    const auto busRate = rates.bus;
    profiler.clock(rates.cpu);
    tools->bus = {};

    const auto result = plainStep(budgetTicks, batchClocks);
    const Wait wait = wasStandby ? standby : wasAsleep ? asleep : dma;

    part.units = elapsedHalfTicks - before.units;
    const uint64_t retired = retiredCount - *before.instructions;
    part.instructions = retired;
    const auto event = cpu.lastEvent();
    profiler.beginStep(part, every && (result == Step::retired || (result == Step::exception && event == trapEvent)), before);
    if (result == Step::busFault) {
        if (part.units || retired) profiler.addUnattributed(part);
    } else if (result == Step::halted) {
        profiler.addWait(wait, part.units);
    } else if (!every) {
        profiler.add(part);
    } else {
        const uint64_t cpuUnits = lastRunningHalfTicks, busUnits = busRate ? 2ull * cpuHz / busRate : 0;
        auto& values = part.values;
        for (const auto count : {codeFills, dataFills, writeBacks, busClocks}) values[count] = tools->bus[count];
        for (const auto cost : {fetchCost, dataFillCost, writeBackCost, memoryCost, deviceCost, waitCost})
            values[cost] = tools->bus[cost] * busUnits;
        if (result == Step::exception) {
            values[exceptions] = 1;
            values[tlbMisses] = event == 0x40 || event == 0x60;
            values[exceptionCost] = cpu.pipelineCycles() * cpuUnits;
            if (event >= nmiEvent) profiler.addInterrupt(part);
            else profiler.add(part);
        } else if (retired > 1) {
            // A skipped ROM loop is one step. Every pass costs the same, and the first instruction takes any stall.
            struct Op { uint8_t cycles, stores; };
            static constexpr Op delayOps[] = {{1, 0}, {1, 0}, {3, 0}};
            static constexpr Op fillOps[] = {{1, 0}, {1, 0}, {1, 0}, {1, 0}, {1, 1}, {1, 0}, {2, 0}, {1, 0}};
            const bool delay = part.pc == delayLoopAddress;
            const auto* ops = delay ? delayOps : fillOps;
            const unsigned count = delay ? std::size(delayOps) : std::size(fillOps);
            const uint64_t passes = retired / count;
            uint64_t stall = part.units;
            for (unsigned i = 0; i < count; ++i) stall -= passes * ops[i].cycles * cpuUnits;
            for (unsigned i = 0; i < count; ++i) {
                ProfileSample op;
                op.pc = part.pc + 2 * i;
                op.space = part.space;
                op.privileged = part.privileged;
                if (part.physical) op.physical = *part.physical + 2 * i;
                op.instructions = passes;
                op.values[issueCost] = passes * ops[i].cycles * cpuUnits;
                op.values[stallCost] = i ? 0 : stall;
                op.units = op.values[issueCost] + op.values[stallCost];
                op.values[storeInstructions] = op.values[storeWords] = passes * ops[i].stores;
                profiler.add(op);
            }
        } else {
            const auto last = cpu.lastInstruction();
            values[loadInstructions] = last.loads != 0;
            values[storeInstructions] = last.stores != 0;
            values[loadWords] = last.loads;
            values[storeWords] = last.stores;
            values[issueCost] = last.issueCycles * cpuUnits;
            values[stallCost] = (cpu.pipelineCycles() - last.issueCycles) * cpuUnits;
            profiler.add(part);
        }
    }
    if (profiler.sampleDue()) {
        // The runner leaves the instruction that crosses the sample point to a step by itself.
        profiler.sample(part, result == Step::halted ? int(wait) : -1);
    }
    profiler.endStep();

    updateObserving();
    return result;
}

}  // namespace HpLx
