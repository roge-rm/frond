#include <algorithm>

#include "guest_tools/GuestChannel.h"
#include "hplx_machine.h"

// The HP 360LX's side of the guest profiler and channel.
namespace HpLx {
namespace {

using frondTools::ChannelStatus;
using frondTools::ProfileSample;

enum Column : unsigned {
    loadInstructions, storeInstructions, loadWords, storeWords, exceptions, tlbMisses,
    codeFills, dataFills, writeBacks,
    issueCost, stallCost, exceptionCost, fetchCost, dataFillCost, writeBackCost, memoryCost, deviceCost, waitCost,
    columnCount,
};
const std::vector<frondTools::ProfileColumn> columns{
    {"load_instructions", false}, {"store_instructions", false}, {"load_words", false}, {"store_words", false},
    {"exceptions", false}, {"tlb_misses", false},
    {"code_fills", false}, {"data_fills", false}, {"write_backs", false},
    {"issue", true}, {"stall", true}, {"exception", true}, {"fetch", true}, {"data_fill", true},
    {"write_back", true}, {"uncached_memory", true}, {"device", true}, {"bus_wait", true},
};
static_assert(columnCount <= frondTools::maxProfileColumns);

enum Wait : unsigned { asleep, standby, dma };

constexpr uint32_t privilegedBit = 0x40000000;
constexpr uint16_t trapEvent = 0x160, nmiEvent = 0x1c0;

uint32_t spaceOf(uint32_t address, uint8_t asid) { return address >= 0x80000000 ? frondTools::anySpace : asid; }

}  // namespace

struct Machine::Tools {
    explicit Tools(Machine& machine)
        : profiler({"hp-360lx", "sh3", machine.fastOn ? "fast" : "exact", machine.cpuHz, 2, columns,
                    {"sleep", "standby", "dma"}, 25, 32, &machine,
                    [](void* context) { return static_cast<Machine*>(context)->elapsedHalfTicks; },
                    [](void* context) { return static_cast<Machine*>(context)->retiredCount; },
                    [](void* context, uint32_t pc, uint32_t& address) {
                        return static_cast<Machine*>(context)->chip.cpu().mmu().peek(pc, pc >= 0x80000000, address) ==
                               Sh3::Mmu::Peek::ok;
                    },
                    [](void* context) {
                        auto& machine = *static_cast<Machine*>(context);
                        machine.observing = machine.tools->profiler.active();
                    }}),
          singleStep(machine.singleStep), runnerOn(machine.runnerOn) {}

    frondTools::Profiler profiler;
    const bool singleStep, runnerOn;
    std::array<uint64_t, columnCount> bus{};  // This step's transfers, costs in bus cycles

    static void meter(void* context, uint32_t address, unsigned size, bool write, uint64_t waited, uint64_t cycles) {
        auto& machine = *static_cast<Machine*>(context);
        auto& bus = machine.tools->bus;
        bus[waitCost] += waited;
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

    static bool call(void* context, Sh3::Registers& registers) {
        auto& machine = *static_cast<Machine*>(context);
        auto& r = registers.r;
        if (r[0] != frondTools::channelMagic) return false;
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
        const auto result = frondTools::channelCall(machine.tools->profiler, host, r[3], {r[4], r[5], r[6], r[7]});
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
    chip.cpu().setHostCall(this, &Tools::call);
}

void Machine::resetTools() {
    if (tools) tools->profiler.clearJit();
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
    const uint64_t before = elapsedHalfTicks, retiredBefore = retiredCount;
    const auto busRate = chip.clocks().bus;
    tools->bus = {};

    const auto result = plainStep(budgetTicks, batchClocks);
    const Wait wait = wasStandby ? standby : wasAsleep ? asleep : dma;

    part.units = elapsedHalfTicks - before;
    part.instructions = retiredCount - retiredBefore;
    const auto event = cpu.lastEvent();
    profiler.beginStep(part.pc, part.space,
                       every && (result == Step::retired || (result == Step::exception && event == trapEvent)),
                       before, retiredBefore);
    if (result == Step::busFault) {
        if (part.units || part.instructions) profiler.addUnattributed(part);
    } else if (result == Step::halted) {
        profiler.addWait(wait, part.units);
    } else if (!every) {
        profiler.add(part);
    } else {
        const uint64_t cpuUnits = lastRunningHalfTicks, busUnits = busRate ? 2ull * cpuHz / busRate : 0;
        auto& values = part.values;
        for (const auto count : {codeFills, dataFills, writeBacks}) values[count] = tools->bus[count];
        for (const auto cost : {fetchCost, dataFillCost, writeBackCost, memoryCost, deviceCost, waitCost})
            values[cost] = tools->bus[cost] * busUnits;
        if (result == Step::exception) {
            values[exceptions] = 1;
            values[tlbMisses] = event == 0x40 || event == 0x60;
            values[exceptionCost] = cpu.pipelineCycles() * cpuUnits;
            if (event >= nmiEvent) profiler.addInterrupt(part);
            else profiler.add(part);
        } else if (part.instructions > 1) {
            // A skipped ROM loop is one step. Every pass costs the same, and the first instruction takes any stall.
            struct Op { uint8_t cycles, stores; };
            static constexpr Op delayOps[] = {{1, 0}, {1, 0}, {3, 0}};
            static constexpr Op fillOps[] = {{1, 0}, {1, 0}, {1, 0}, {1, 0}, {1, 1}, {1, 0}, {2, 0}, {1, 0}};
            const bool delay = part.pc == delayLoopAddress;
            const auto* ops = delay ? delayOps : fillOps;
            const unsigned count = delay ? std::size(delayOps) : std::size(fillOps);
            const uint64_t passes = part.instructions / count;
            uint64_t stall = part.units;
            for (unsigned i = 0; i < count; ++i) stall -= passes * ops[i].cycles * cpuUnits;
            for (unsigned i = 0; i < count; ++i) {
                ProfileSample op;
                op.pc = part.pc + 2 * i;
                op.space = part.space;
                op.privileged = part.privileged;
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
        profiler.sample(part.pc, part.space, part.privileged, result == Step::halted ? int(wait) : -1);
    }
    profiler.endStep();

    if (!profiler.active()) {
        observing = false;
        singleStep = tools->singleStep;
        runnerOn = tools->runnerOn;
        chip.setBusMeter(nullptr);
    }
    return result;
}

}  // namespace HpLx
