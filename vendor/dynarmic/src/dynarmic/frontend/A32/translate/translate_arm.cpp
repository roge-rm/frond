/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <mcl/assert.hpp>

#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/A32/a32_types.h"
#include "dynarmic/frontend/A32/decoder/arm.h"
#include "dynarmic/frontend/A32/decoder/asimd.h"
#include "dynarmic/frontend/A32/decoder/vfp.h"
#include "dynarmic/frontend/A32/translate/a32_translate.h"
#include "dynarmic/frontend/A32/translate/conditional_state.h"
#include "dynarmic/frontend/A32/translate/impl/a32_translate_impl.h"
#include "dynarmic/frontend/A32/translate/translate_callbacks.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/ir/basic_block.h"

namespace Dynarmic::A32 {

IR::Block TranslateArm(LocationDescriptor descriptor, TranslateCallbacks* tcb, const TranslationOptions& options) {
    const bool single_step = descriptor.SingleStepping();

    IR::Block block{descriptor};
    TranslatorVisitor visitor{block, descriptor, options};

    auto* trace = options.loop_trace;
    bool should_continue = true;
    // Frond: options.max_instructions ends the block with a checked link.
    std::size_t instructions = 0;
    bool capped = false;
    bool frond_accessed = false;
    const bool frond_checked = descriptor.FrondChecked();
    do {
        const u32 arm_pc = visitor.ir.current_location.PC();
        u64 ticks_for_instruction = 1;
        block.frond_cycles_before.emplace_back(arm_pc, block.CycleCount());
        block.frond_pc = arm_pc;
        // Frond: the run may end before this instruction if the one before charged past its deadline.
        if (frond_accessed) visitor.ir.FrondCheckDeadline();
        if (frond_checked && block.frond_cycles_before.size() > 1) visitor.ir.FrondCheckCycles();
        const size_t frond_size = block.size();

        if (!tcb->PreCodeReadHook(false, arm_pc, visitor.ir)) {
            should_continue = false;
            break;
        }

        if (const auto arm_instruction = tcb->MemoryReadCode(arm_pc)) {
            visitor.current_instruction_size = 4;
            // Frond: a fetch that went to memory (a refused one is interpreted, and logs its own).
            if (options.frond_fetch_lines && (instructions == 0 || (arm_pc & 31) == 0)) visitor.ir.FrondFetchLine();

            tcb->PreCodeTranslationHook(false, arm_pc, visitor.ir);
            if (options.frond_plain_head) {
                if (block.size() != frond_size) *options.frond_plain_head = 0;
                else if (arm_pc == descriptor.PC()) *options.frond_plain_head = *arm_instruction;
            }
            if (trace) {
                if (block.size() != frond_size || trace->size == 8) {
                    trace->size = 0;
                    trace = nullptr;
                } else {
                    trace->words[trace->size++] = *arm_instruction;
                }
            }
            ticks_for_instruction = tcb->GetTicksForCode(false, arm_pc, *arm_instruction);

            visitor.branch_ticks_match = ticks_for_instruction == options.condition_failed_ticks;

            if (options.psr_coprocessor && visitor.frond_PSR(*arm_instruction, should_continue)) {
                // Frond: privileged status register access, done by frond_PSR.
            } else if (const auto vfp_decoder = DecodeVFP<TranslatorVisitor>(*arm_instruction)) {
                should_continue = vfp_decoder->get().call(visitor, *arm_instruction);
            } else if (const auto asimd_decoder = DecodeASIMD<TranslatorVisitor>(*arm_instruction)) {
                should_continue = asimd_decoder->get().call(visitor, *arm_instruction);
            } else if (const auto decoder = DecodeArm<TranslatorVisitor>(*arm_instruction)) {
                should_continue = decoder->get().call(visitor, *arm_instruction);
            } else {
                should_continue = visitor.arm_UDF();
            }
        } else {
            visitor.current_instruction_size = 4;

            should_continue = visitor.RaiseException(Exception::NoExecuteFault);
        }

        if (visitor.cond_state == ConditionalState::Break) {
            break;
        }

        visitor.ir.current_location = visitor.ir.current_location.AdvancePC(4);
        if (!visitor.frond_interpreted) block.CycleCount() += ticks_for_instruction;
        frond_accessed = options.frond_deadline_checks && block.FrondAccessesFrom(frond_size);
        capped = options.max_instructions && ++instructions >= options.max_instructions;
    } while (should_continue && CondCanContinue(visitor.cond_state, visitor.ir) && !single_step && !capped);

    if (visitor.cond_state == ConditionalState::Translating || visitor.cond_state == ConditionalState::Trailing || single_step || capped) {
        if (should_continue) {
            if (single_step || capped) {
                visitor.ir.SetTerm(IR::Term::LinkBlock{visitor.ir.current_location});
            } else {
                visitor.ir.SetTerm(IR::Term::LinkBlockFast{visitor.ir.current_location});
            }
        }
    }

    ASSERT_MSG(block.HasTerminal(), "Terminal has not been set");

    block.SetEndLocation(visitor.ir.current_location);

    return block;
}

bool TranslateSingleArmInstruction(IR::Block& block, LocationDescriptor descriptor, u32 arm_instruction) {
    TranslatorVisitor visitor{block, descriptor, {}};

    bool should_continue = true;

    // TODO: Proper cond handling

    visitor.current_instruction_size = 4;

    const u64 ticks_for_instruction = 1;

    if (const auto vfp_decoder = DecodeVFP<TranslatorVisitor>(arm_instruction)) {
        should_continue = vfp_decoder->get().call(visitor, arm_instruction);
    } else if (const auto asimd_decoder = DecodeASIMD<TranslatorVisitor>(arm_instruction)) {
        should_continue = asimd_decoder->get().call(visitor, arm_instruction);
    } else if (const auto decoder = DecodeArm<TranslatorVisitor>(arm_instruction)) {
        should_continue = decoder->get().call(visitor, arm_instruction);
    } else {
        should_continue = visitor.arm_UDF();
    }

    // TODO: Feedback resulting cond status to caller somehow.

    visitor.ir.current_location = visitor.ir.current_location.AdvancePC(4);
    block.CycleCount() += ticks_for_instruction;

    block.SetEndLocation(visitor.ir.current_location);

    return should_continue;
}

}  // namespace Dynarmic::A32
