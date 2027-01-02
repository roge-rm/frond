#include <algorithm>

#include "CPU_internal.h"
#include "cpu_observer.h"

void cpuSetObserver(ArmCpu* cpu, ArmObserver* observer) { cpu->observer = observer; }

// The charge comes from the model itself. This only says what it was for, from the bus and the line the access was
// about to replace, so the parts always add up to it.
void cpuObserveAccess(ArmCpu* cpu, uint32_t va, uint8_t info, bool write) {
    auto& part = cpu->observer->charges;
    if (!cpu->cyclesInProgress || cpu->modePace) return cpuPrvCostAccess(cpu, va, info, write);
    const auto region = cost::Region(info >> 4);
    const auto core = cost::Core(cpu->costCore);
    const auto& shape = cost::cacheGeometry(core);
    const unsigned set = (va >> 5) & ((1u << shape.setBits) - 1);
    const unsigned way = (shape.setBits > 5 ? cpu->dcache.setVictim[set] : cpu->dcache.victim[set]) & (shape.ways - 1);
    const unsigned dirty = cost::detail::dirtyHalves(cpu->dcache.line[set * shape.ways + way]);
    const uint64_t now = cpu->costClock + *cpu->cyclesInProgress + cpu->jitHint.pending;
    const uint64_t queued = !cpu->costLite && cpu->dcache.busFreeAt > now ? cpu->dcache.busFreeAt - now : 0;
    const auto* mmu = cpu->memorySystem.mmu;
    const auto policy = cost::policyOf(core, mmu->transTablPA != MMU_DISABLED_TTP, mmu->dcOn, info & 1, info & 2, info & 4);
    const uint32_t before = cpu->jitHint.pending;

    cpuPrvCostAccess(cpu, va, info, write);

    ++(write ? part.stores : part.loads);
    uint64_t charge = cpu->jitHint.pending - before;
    if (!charge) return;
    const auto take = [&charge](uint64_t most) {
        const uint64_t taken = std::min(charge, most);
        charge -= taken;
        return taken;
    };
    if (region == cost::staticBus) part.staticBus += charge;
    else if (!cost::regionCached(region)) part.device += charge;
    else if (!cost::policyCached(policy) && !(write && policy == cost::Policy::buffered)) {
        part.busWait += take(queued);
        part.memory += charge;
    } else if (write && policy != cost::Policy::writeBackAllocate) {
        part.writeBuffer += charge;
    } else {
        ++part.fills;
        part.writeBacks += dirty;
        part.fill += take(cpu->cacheCosts[region == cost::sram ? 1 : region == cost::flash ? 2 : 0].fill);
        part.busWait += take(queued);
        part.writeBack += charge;
    }
}

void cpuChargeCacheOp(ArmCpu* cpu, uint32_t crm, uint32_t op2, uint32_t va) {
    if (!cpu->observer) return cpuCostCacheOp(cpu, crm, op2, va);
    const uint32_t before = cpu->jitHint.pending;
    cpuCostCacheOp(cpu, crm, op2, va);
    cpu->observer->charges.maintenance += cpu->jitHint.pending - before;
}

ArmPlace cpuObservedPlace(const ArmCpu* cpu, uint32_t pc) {
    const auto* mmu = cpu->memorySystem.mmu;
    ArmPlace place{};
    place.mmu = mmu->transTablPA != MMU_DISABLED_TTP;
    place.table = place.mmu ? mmu->transTablPA : 0;
    place.process = cpu->pid;
    place.modified = cpuPrvXscaleMva(cpu, pc);
    const auto& entry = mmu->tlb[place.modified >> 12];
    place.mapped = !place.mmu || entry.gen == mmu->gen;
    place.physical = !place.mmu ? place.modified : place.mapped ? (place.modified & 0xfff) | entry.pa << 12 : 0;
    return place;
}

uint32_t cpuTranslationGeneration(const ArmCpu* cpu) { return cpu->memorySystem.mmu->gen; }

ArmPeek cpuPeek(ArmCpu* cpu, uint32_t address, uint8_t* out, uint32_t size, uint32_t& missing) {
    while (size) {
        const uint32_t count = std::min(0x400 - (address & 0x3ff), size);  // The smallest page
        missing = address;
        const auto found = mmuTranslateInspectAccess(cpu->memorySystem.mmu, cpuPrvXscaleMva(cpu, address), cpu->privileged, false);
        if (!MMU_TRANSLATE_RESULT_OK(found)) {
            const unsigned fault = MMU_TRANSLATE_RESULT_FSR(found) & 15;
            return fault == 5 || fault == 7 ? ArmPeek::absent : ArmPeek::denied;
        }
        const uint32_t physical = MMU_TRANSLATE_RESULT_PA(found);
        // A device would notice the read.
        if (!memIsBufferRange(cpu->mem, physical, count, false)) return ArmPeek::denied;
        for (uint32_t i = 0; i < count; ++i)
            if (!memAccess<1, false>(cpu->mem, physical + i, out + i)) return ArmPeek::denied;
        address += count;
        out += count;
        size -= count;
    }
    return ArmPeek::ok;
}

bool cpuPeekPhysical(ArmCpu* cpu, uint32_t address, uint32_t& word) {
    return memIsBufferRange(cpu->mem, address, 4, false) && memAccess<4, false>(cpu->mem, address, &word);
}

bool cpuPrivileged(const ArmCpu* cpu) { return cpu->privileged; }
bool cpuHasDebugStub(const ArmCpu* cpu) { return cpu->debugStub; }
bool cpuChargesMemory(const ArmCpu* cpu) { return cpu->costMemory; }
uint32_t cpuPaceCost(const ArmCpu* cpu) { return cpu->paceCost; }
