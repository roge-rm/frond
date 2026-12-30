#pragma once

#include "MipsCpu.h"
#include "machine_state_archive.h"

// Save between system steps. Translations and decoded instructions are host caches.
template<class A>
void MipsCpu::state(A& a) {
    uint32_t version = 2, chip = uint32_t(config.chip);
    auto cfg = config;
    uint32_t accumulate = uint32_t(cfg.accumulate);
    a.Fixed32(version).Fixed32(chip).Fixed32(cfg.core).Fixed32(cfg.instructionKiB)
        .Fixed32(cfg.dataKiB).Fixed32(cfg.branchEntries).Fixed32(accumulate)
        .FixedBool(cfg.llsc).Fixed32(cfg.pclockHz);
    for (auto& v : r) a.Do64(v);
    a.Require(!r[0], "MIPS zero register").Do64(hi).Do64(lo).Do32(pc).Do32(target)
        .Do32(branchPc).Do32(badAddress).DoBool(delay).DoBool(linked).Do32(reservation);
    for (auto& v : cp0.reg) a.Do64(v);
    a.Require(cp0.reg[1] < 32, "TLB random index");
    for (auto& e : cp0.tlb)
        a.Do64(e.hi).Do32(e.lo[0]).Do32(e.lo[1]).Do32(e.mask).DoBool(e.present);
    a.DoEnum(cp0.power, 4).Do8(cp0.external).DoBool(cp0.timer);
    a.Do32(pclockHz).Do64(retired).Do64(cost.cycles).Do64(cost.mdReady)
        .Do64(cost.accumulateReady).Do32(cost.load).Require(cost.load < 32, "load register")
        .DoBool(cost.store).DoBool(cost.pair).Do32(cost.pairPc)
        .Do32(cost.pairDest).Require(cost.pairDest < 32, "pair destination")
        .Do32(cost.previousLoad).Require(cost.previousLoad < 32, "previous load register");
    a.DoBuffer32(cost.instruction, std::size(cost.instruction));
    a.DoBuffer32(cost.data, std::size(cost.data));
    for (auto& p : cost.history) a.Do32(p.pc).Do32(p.target).DoBool(p.valid);
    if constexpr (A::loading) {
        cost.recent = {};
        flushTranslations();
        jitInstructions = 0;
    }
}

inline uint32_t mipsDigest(MipsCpu& cpu) {
    std::vector<uint8_t> bytes;
    StateWriter writer(bytes);
    cpu.state(writer);
    return crc::CRC32(bytes.data(), bytes.size());
}
