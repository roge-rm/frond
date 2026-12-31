// SPDX-License-Identifier: 0BSD
#pragma once

#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/A32/translate/a32_translate.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/ir/basic_block.h"

namespace Dynarmic::A32 {

inline bool TraceLoop(const UserConfig& conf, const TranslationOptions& options, LocationDescriptor loc) {
    return conf.frond_learn_loops && options.frond_deadline_checks && !conf.frond_late_log &&
           !conf.frond_instruction_line_guard && conf.arch_version == ArchVersion::v5TE &&
           !loc.TFlag() && !loc.EFlag() && !loc.FrondChecked() && !loc.SingleStepping();
}

inline IR::Block::FrondLoop MatchLoop(const LoopTrace& trace, IR::Block& block, TranslateCallbacks* tcb,
                                      const UserConfig& conf) {
    using Op = IR::Block::FrondLoop;
    const u32 pc = LocationDescriptor{block.Location()}.PC();
    const u32 end = LocationDescriptor{block.EndLocation()}.PC();
    const auto& w = trace.words;
    if ((trace.size != 2 && trace.size != 7) || (pc & 4095) + 4 * trace.size > 4096 ||
        end - pc != (trace.size - 1) * 4 || block.GetCondition() != IR::Cond::AL ||
        tcb->GetTicksForCode(false, end, w[trace.size - 1]) != 4)
        return {};
    const auto rn = [](u32 op) { return (op >> 16) & 15; };
    const auto rd = [](u32 op) { return (op >> 12) & 15; };
    if (trace.size == 2) {
        // SUBS Rn, Rn, #1 followed by BHI or BNE to the subtract.
        const u32 n = rn(w[0]);
        if (n < 15 && w[0] == (0xe2500001 | n << 16 | n << 12) &&
            (w[1] == 0x8afffffd || w[1] == 0x1afffffd) && block.CycleCount() == 1)
            return {Op::Countdown, n};
        return {};
    }
    // A byte updates a running checksum through a 256-word guest table.
    if (w[6] != 0x5afffff8 || block.CycleCount() != 8 || !conf.page_table || conf.fastmem_pointer ||
        conf.absolute_offset_page_table || !conf.page_table_write_protect_bit || conf.frond_fcse_mva ||
        conf.page_table_pointer_mask_bits != 1 || !conf.frond_cost_hint_entries)
        return {};
    const u32 src = rn(w[0]), idx = rd(w[0]), sum = rn(w[1]), table = rn(w[3]), val = rd(w[3]), n = rn(w[4]);
    unsigned used = 0;
    for (u32 r : {src, idx, sum, table, val, n}) {
        if (r == 15 || (used & (1u << r))) return {};
        used |= 1u << r;
    }
    if (w[0] != (0xe4d00001 | src << 16 | idx << 12) || w[1] != (0xe0200000 | sum << 16 | idx << 12 | idx) ||
        w[2] != (0xe20000ff | idx << 16 | idx << 12) || w[3] != (0xe7900100 | table << 16 | val << 12 | idx) ||
        w[4] != (0xe2500001 | n << 16 | n << 12) || w[5] != (0xe0200420 | val << 16 | sum << 12 | sum))
        return {};
    return {Op::Checksum, n, src, table, sum, idx, val};
}

}  // namespace Dynarmic::A32
