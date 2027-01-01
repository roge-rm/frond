#pragma once

#include "MipsCpu.h"
#include "machine_state_archive.h"

// Save between system steps. Translations and decoded instructions are host caches.
template<class A>
void MipsCpu::state(A& a) {
    uint32_t version = cost.chain.pages[0] ? 4 : cost.word.page ? 3 : 2, chip = uint32_t(config.chip);
    auto cfg = config;
    uint32_t accumulate = uint32_t(cfg.accumulate);
    a.Do32(version).Require(version >= 2 && version <= 4, "MIPS version").Fixed32(chip).Fixed32(cfg.core).Fixed32(cfg.instructionKiB)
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
    if constexpr (A::loading) {
        cost.word = {};
        cost.chain = {};
    }
    if (version >= 3) {
        auto valid = [](uint32_t p) { return p && p <= 0x100000 && ((p - 1) >> 18) != 2; };
        a.Do32(cost.word.page).Require(config.chip == MipsChip::VR4131 &&
            (cost.word.page ? cost.load && valid(cost.word.page) : version == 4), "MIPS pending word page");
        if (version == 4) {
            auto& pages = cost.chain.pages;
            a.DoBuffer32(pages, 4).Do32(cost.chain.next).Do32(cost.word.remaining);
            for (unsigned i = 0; i < 4; ++i)
                a.Require(pages[i] ? valid(pages[i]) && (!i || pages[i-1]) : i >= 2, "MIPS chain page");
            a.Require(!cost.chain.next || valid(cost.chain.next), "MIPS chain link");
            a.Require(!cost.word.remaining || (cost.word.remaining <= 4 && pages[3] &&
                      cost.word.page == pages[0]), "MIPS load stall");
        }
    }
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
