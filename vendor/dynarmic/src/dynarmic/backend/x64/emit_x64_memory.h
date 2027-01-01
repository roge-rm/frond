/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <mcl/bit_cast.hpp>
#include <xbyak/xbyak.h>

#include "dynarmic/backend/x64/a32_emit_x64.h"
#include "dynarmic/backend/x64/a64_emit_x64.h"
#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/exclusive_monitor_friend.h"
#include "dynarmic/backend/x64/stack_layout.h"
#include "dynarmic/common/spin_lock_x64.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/ir/acc_type.h"

namespace Dynarmic::Backend::X64 {

namespace {

using namespace Xbyak::util;

constexpr size_t page_bits = 12;
constexpr size_t page_size = 1 << page_bits;
constexpr size_t page_mask = (1 << page_bits) - 1;

template<typename EmitContext>
void EmitDetectMisalignedVAddr(BlockOfCode& code, EmitContext& ctx, size_t bitsize, Xbyak::Label& abort, Xbyak::Reg64 vaddr, Xbyak::Reg64 tmp) {
    if (bitsize == 8 || (ctx.conf.detect_misaligned_access_via_page_table & bitsize) == 0) {
        return;
    }

    const u32 align_mask = [bitsize]() -> u32 {
        switch (bitsize) {
        case 16:
            return 0b1;
        case 32:
            return 0b11;
        case 64:
            return 0b111;
        case 128:
            return 0b1111;
        default:
            UNREACHABLE();
        }
    }();

    code.test(vaddr, align_mask);

    if (!ctx.conf.only_detect_misalignment_via_page_table_on_page_boundary) {
        code.jnz(abort, code.T_NEAR);
        return;
    }

    const u32 page_align_mask = static_cast<u32>(page_size - 1) & ~align_mask;

    SharedLabel detect_boundary = GenSharedLabel(), resume = GenSharedLabel();

    code.jnz(*detect_boundary, code.T_NEAR);
    code.L(*resume);

    Xbyak::Label* const fallback = &abort;
    ctx.deferred_emits.emplace_back([=, &code] {
        code.L(*detect_boundary);
        code.mov(tmp, vaddr);
        code.and_(tmp, page_align_mask);
        code.cmp(tmp, page_align_mask);
        code.jne(*resume, code.T_NEAR);
        code.jmp(*fallback, code.T_NEAR);
    });
}

// write: the lookup is for a store (Frond: page_table_write_protect_bit sends stores to
// entries with bit 0 set to abort).
template<typename EmitContext>
Xbyak::RegExp EmitVAddrLookup(BlockOfCode& code, EmitContext& ctx, size_t bitsize, Xbyak::Label& abort, Xbyak::Reg64 vaddr, bool write = false);

static Xbyak::RegExp EmitA32Lookup(BlockOfCode& code, A32EmitContext& ctx, size_t bitsize, Xbyak::Label& abort,
                                  Xbyak::Reg64 vaddr, bool write, Xbyak::Reg64 bias = Xbyak::Reg64{}, Xbyak::Label* direct = nullptr) {
    const Xbyak::Reg64 page = ctx.reg_alloc.ScratchGpr();
    const Xbyak::Reg32 tmp = ctx.conf.absolute_offset_page_table ? page.cvt32() : ctx.reg_alloc.ScratchGpr().cvt32();

    if (!direct) EmitDetectMisalignedVAddr(code, ctx, bitsize, abort, vaddr, tmp.cvt64());

    // Frond: the data cache hint (A32::UserConfig::frond_cost_hint), in page and t.
    // Frond: late charges (A32::UserConfig::frond_late_log): no hint check, a log record once the table took the access.
    const bool late = ctx.conf.frond_late_log && ctx.conf.frond_cost_hint && ctx.conf.frond_cost_hint_on && *ctx.conf.frond_cost_hint_on && ctx.conf.enable_cycle_counting;
    const bool hint = !late && ctx.conf.frond_cost_hint && ctx.conf.frond_cost_hint_entries && ctx.conf.frond_cost_hint_on && *ctx.conf.frond_cost_hint_on && ctx.conf.enable_cycle_counting;
    const u32 late_word = (1u << 21) + (write ? 1u << 22 : 0) + (bitsize == 64 ? 1u << 23 : 0) - static_cast<u32>(ctx.frond_through);
    // Frond: with frond_fcse_mva the hint and the table are by MVA below 32 MiB, in key; the offset in the page is
    // the address's.
    Xbyak::Reg32 key = vaddr.cvt32();
    const bool key_mva = (hint || late) && ctx.conf.frond_fcse_mva;
    const Xbyak::Reg64 late_ptr = late ? ctx.reg_alloc.ScratchGpr() : Xbyak::Reg64{};
    const Xbyak::Reg32 late_time = !late ? Xbyak::Reg32{} : ctx.conf.frond_fcse_mva ? Xbyak::Reg32{} : ctx.reg_alloc.ScratchGpr().cvt32();
    if (key_mva) {
        key = ctx.reg_alloc.ScratchGpr().cvt32();
        // Both paths need any spills from allocating the lookup registers. A nonzero bias
        // already covers this word's permissions and its entry in the memory log.
        if (direct) {
            ASSERT(late);
            code.test(bias, bias);
            code.jnz(*direct, code.T_NEAR);
            EmitDetectMisalignedVAddr(code, ctx, bitsize, abort, vaddr, tmp.cvt64());
        }
        // The carry selects the FCSE PID for addresses below 32 MiB.
        const auto* const start = code.getCurr<const u8*>();
        code.cmp(vaddr.cvt32(), 0x02000000);
        code.sbb(key, key);
        // Charge the cache for CMP key, imm32 and a short branch. MOV and OR have equal lengths,
        // as do the two operations on the PID. The deadline stub adds a near jump and widens Jcc.
        const size_t cmp = key == eax ? 5 : key.isExtIdx() ? 7 : 6;
        ctx.frond_stub_bytes += static_cast<size_t>(code.getCurr<const u8*>() - start) + 5 + 4 - cmp - 2;
        code.and_(key, dword[r15 + offsetof(A32JitState, frond_fcse_pid)]);
        code.or_(key, vaddr.cvt32());
    }
    if (hint) {
        const Xbyak::Reg32 t = ctx.conf.absolute_offset_page_table ? ctx.reg_alloc.ScratchGpr().cvt32() : tmp;
        code.mov(page, mcl::bit_cast<u64>(ctx.conf.frond_cost_hint));
        code.mov(t, dword[page + 3072 * 4]);
        code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], t.cvt64());
        if (key_mva) {
            // Keep the common case in line. A run past its budget can still finish a transfer.
            const SharedLabel check = GenSharedLabel(), resume = GenSharedLabel();
            Xbyak::Label* const fallback = &abort;
            code.jle(*check, code.T_NEAR);
            code.L(*resume);
            ctx.deferred_emits.emplace_back([=, &code] {
                code.L(*check);
                code.cmp(dword[page + 12296], 0);
                code.je(*fallback, code.T_NEAR);
                code.jmp(*resume, code.T_NEAR);
            });
        } else {
            Xbyak::Label left;
            code.jg(left);
            code.cmp(dword[page + 12296], 0);
            code.je(abort, code.T_NEAR);
            code.L(left);
        }
        code.mov(t, key);
        if (write) {
            // A store: a dirty half (store) or a write buffer entry it joins (join, joinStart[i] at or after
            // its clock runBase - cycles_remaining + pending, with cycles_remaining at most budget).
            const auto remaining = qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)];
            // A store that neither hits nor joins goes to the store thunk (A32EmitX64::GenFrondStoreThunk) when
            // there is one, and to the callbacks when that leaves it.
            const SharedLabel hit = GenSharedLabel();
            Xbyak::Label* miss = &abort;
            if (ctx.frond_store_thunk && bitsize <= 32) {
                const SharedLabel thunk_entry = GenSharedLabel();
                miss = thunk_entry.get();
                Xbyak::Label* const fallback = &abort;
                // The thunk takes the block's guard above the cycles through the store (GenFrondStoreThunk).
                const u64 through = ctx.frond_through | u64(ctx.frond_guard) << 32;
                const void* const thunk = ctx.frond_store_thunk;
                size_t* const stub_bytes = &ctx.frond_stub_bytes;
                ctx.deferred_emits.emplace_back([=, &code] {
                    const u8* const before = code.getCurr<const u8*>();
                    code.L(*thunk_entry);
                    code.push(rdi);
                    code.push(rsi);
                    code.mov(edi, key);
                    code.mov(rsi, through);
                    code.call(thunk);
                    code.pop(rsi);
                    code.pop(rdi);
                    code.jnz(*fallback, code.T_NEAR);
                    code.jmp(*hit, code.T_NEAR);
                    *stub_bytes += static_cast<size_t>(code.getCurr<const u8*>() - before);
                });
            }
            code.shr(t, 2);
            code.and_(t, 0x1ffc);
            code.mov(t, dword[page + t.cvt64() + 1024 * 4]);
            code.xor_(t, key);
            code.cmp(t, 15);
            // On a dirty hit go straight to the page lookup. Only a miss needs the write buffer.
            const u32 through = static_cast<u32>(ctx.frond_through);
            Xbyak::Label* const fallback = &abort;
            const auto join = [=, &code] {
                code.mov(t, key);
                code.shr(t, 2);
                code.and_(t, 0x1ffc);
                code.mov(t, dword[page + t.cvt64() + 12320]);
                code.xor_(t, key);
                code.cmp(t, 15);
                code.ja(*miss, code.T_NEAR);
                code.mov(t, key);
                code.shr(t, 1);
                code.and_(t, 0x3ff8);
                code.mov(t.cvt64(), qword[page + t.cvt64() + 20512]);
                code.add(t.cvt64(), remaining);
                code.sub(t.cvt64(), qword[page + 12288]);
                // The store's clock counts this block's cycles through its instruction, as the interpreter's does.
                if (through) code.sub(t.cvt64(), static_cast<u32>(through));
                code.cmp(t.cvt64(), qword[page + 12304]);
                code.jl(*miss, code.T_NEAR);
                code.mov(t.cvt64(), remaining);
                code.cmp(t.cvt64(), qword[page + 12312]);
                code.jg(*fallback, code.T_NEAR);
            };
            if (key_mva) {
                const SharedLabel check = GenSharedLabel();
                code.ja(*check, code.T_NEAR);
                ctx.frond_stub_bytes += 5;  // near jump back from the write buffer check
                ctx.deferred_emits.emplace_back([=, &code] {
                    code.L(*check);
                    join();
                    code.jmp(*hit, code.T_NEAR);
                });
            } else {
                code.jbe(*hit, code.T_NEAR);
                join();
            }
            code.L(*hit);
        } else {
            // With the lite cost model a load whose entry misses goes to the load thunk (GenFrondLoadThunk)
            // first, and to the callbacks when that leaves it.
            Xbyak::Label* miss = &abort;
            const SharedLabel hit = GenSharedLabel();
            const bool lite = ctx.frond_load_thunk && ctx.conf.frond_cost_lite && *ctx.conf.frond_cost_lite && bitsize <= 32;
            if (lite) {
                const SharedLabel thunk_entry = GenSharedLabel();
                miss = thunk_entry.get();
                Xbyak::Label* const fallback = &abort;
                const u64 guard = u64(ctx.frond_guard) << 32;
                const void* const thunk = ctx.frond_load_thunk;
                size_t* const stub_bytes = &ctx.frond_stub_bytes;
                ctx.deferred_emits.emplace_back([=, &code] {
                    const u8* const before = code.getCurr<const u8*>();
                    code.L(*thunk_entry);
                    code.push(rdi);
                    code.push(rsi);
                    code.mov(edi, key);
                    code.mov(rsi, guard);
                    code.call(thunk);
                    code.pop(rsi);
                    code.pop(rdi);
                    code.jnz(*fallback, code.T_NEAR);
                    code.jmp(*hit, code.T_NEAR);
                    *stub_bytes += static_cast<size_t>(code.getCurr<const u8*>() - before);
                });
            }
            code.shr(t, 3);
            code.and_(t, 0xffc);
            code.mov(t, dword[page + t.cvt64()]);
            code.xor_(t, key);
            code.cmp(t, 31);
            code.ja(*miss, code.T_NEAR);
            if (lite) code.L(*hit);
        }
    }

    // TODO: This code assumes vaddr has been zext from 32-bits to 64-bits.

    const auto page_index = [&code, &ctx, tmp, key, key_mva] {
        code.mov(tmp, key);
        if (ctx.conf.frond_fcse_mva && !key_mva) {
            // Frond: below 32 MiB the table is kept by MVA (A32::UserConfig::frond_fcse_mva).
            Xbyak::Label above;
            code.cmp(tmp, 0x02000000);
            code.jae(above);
            code.or_(tmp, dword[r15 + offsetof(A32JitState, frond_fcse_pid)]);
            code.L(above);
        }
        code.shr(tmp, static_cast<int>(page_bits));
    };
    page_index();

    code.mov(page, qword[r14 + tmp.cvt64() * sizeof(void*)]);
    // An ARM1136 bus page accepts only byte, halfword and word reads.
    if (bitsize > 32 && ctx.conf.page_table_pointer_mask_bits == 2 &&
        ctx.conf.arch_version == A32::ArchVersion::v6K && ctx.conf.frond_instruction_line_guard) {
        code.test(page.cvt8(), 2);
        code.jnz(abort, code.T_NEAR);
    }
    if (write && ctx.conf.page_table_write_protect_bit) {
        code.test(page.cvt8(), 1);
        // Frond: a store the hint let through to a read-only page may still go there by the page's store word
        // mask (A32::UserConfig::frond_hint_write_words): its word's bit clear, the host page with bit 0 off.
        if ((hint || late) && ctx.conf.frond_hint_write_words && bitsize <= 32 && ctx.conf.page_table_pointer_mask_bits >= 1 &&
            !ctx.conf.absolute_offset_page_table) {
            const SharedLabel masked = GenSharedLabel(), resume = GenSharedLabel();
            code.jnz(*masked, code.T_NEAR);
            code.L(*resume);
            Xbyak::Label* const fallback = &abort;
            const u64 words = mcl::bit_cast<u64>(ctx.conf.frond_hint_write_words);
            ctx.deferred_emits.emplace_back([=, &code] {
                code.L(*masked);
                code.mov(page, words);
                code.mov(page, qword[page + tmp.cvt64() * sizeof(void*)]);
                code.test(page, page);
                code.jz(*fallback, code.T_NEAR);
                code.mov(tmp, vaddr.cvt32());
                code.shr(tmp, 2);
                code.and_(tmp, 1023);
                code.bt(qword[page], tmp.cvt64());
                code.jc(*fallback, code.T_NEAR);
                page_index();
                code.mov(page, qword[r14 + tmp.cvt64() * sizeof(void*)]);
                code.jmp(*resume, code.T_NEAR);
            });
        } else {
            code.jnz(abort, code.T_NEAR);
        }
    }
    if (ctx.conf.page_table_pointer_mask_bits == 0) {
        code.test(page, page);
    } else {
        code.and_(page, ~u32(0) << ctx.conf.page_table_pointer_mask_bits);
    }
    code.jz(abort, code.T_NEAR);
    if (late) {
        // The record: the address (key), then the cycles left with late_word added, in one 64-bit store so the
        // model thread never sees half of it. key is free after it when it holds the MVA.
        const Xbyak::Reg32 time = key_mva ? key : late_time;
        // The code cache counts the record as the two 32-bit stores it replaced, so blocks fill it as before: the
        // bytes of the new MOV, SHL, OR and 64-bit store are extra, less MOV [late_ptr], key and
        // MOV [late_ptr + 4], time (REX for a high register, SIB for an r12 base, disp8 for r13).
        size_t added = 0;
        const auto measure = [&](auto&& emit) {
            const auto* const at = code.getCurr<const u8*>();
            emit();
            added += static_cast<size_t>(code.getCurr<const u8*>() - at);
        };
        measure([&] { code.mov(late_ptr.cvt32(), key); });
        // With clocks << 32 | instructions ticks, the clocks left are the high word.
        code.mov(time, dword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining) + (ctx.conf.frond_late_high_ticks ? 4 : 0)]);
        code.add(time, late_word);
        measure([&] {
            code.shl(time.cvt64(), 32);
            code.or_(time.cvt64(), late_ptr);
        });
        code.mov(late_ptr, qword[r15 + offsetof(A32JitState, frond_late_log)]);
        measure([&] { code.mov(qword[late_ptr], time.cvt64()); });
        code.add(qword[r15 + offsetof(A32JitState, frond_late_log)], 8);
        const int base = late_ptr.getIdx();
        const size_t sib = (base & 7) == 4 ? 1 : 0, disp = (base & 7) == 5 ? 1 : 0;
        const size_t replaced = (2 + (key.getIdx() >= 8 || base >= 8 ? 1 : 0) + sib + disp) +
                                (3 + (time.getIdx() >= 8 || base >= 8 ? 1 : 0) + sib);
        ctx.frond_stub_bytes += added - replaced;
    }
    if (ctx.conf.absolute_offset_page_table) {
        return page + vaddr;
    }
    code.mov(tmp, vaddr.cvt32());
    code.and_(tmp, static_cast<u32>(page_mask));
    return page + tmp.cvt64();
}

template<>
[[maybe_unused]] Xbyak::RegExp EmitVAddrLookup<A32EmitContext>(BlockOfCode& code, A32EmitContext& ctx, size_t bitsize, Xbyak::Label& abort, Xbyak::Reg64 vaddr, bool write) {
    return EmitA32Lookup(code, ctx, bitsize, abort, vaddr, write);
}

template<>
[[maybe_unused]] Xbyak::RegExp EmitVAddrLookup<A64EmitContext>(BlockOfCode& code, A64EmitContext& ctx, size_t bitsize, Xbyak::Label& abort, Xbyak::Reg64 vaddr, bool) {
    const size_t valid_page_index_bits = ctx.conf.page_table_address_space_bits - page_bits;
    const size_t unused_top_bits = 64 - ctx.conf.page_table_address_space_bits;

    const Xbyak::Reg64 page = ctx.reg_alloc.ScratchGpr();
    const Xbyak::Reg64 tmp = ctx.conf.absolute_offset_page_table ? page : ctx.reg_alloc.ScratchGpr();

    EmitDetectMisalignedVAddr(code, ctx, bitsize, abort, vaddr, tmp);

    if (unused_top_bits == 0) {
        code.mov(tmp, vaddr);
        code.shr(tmp, int(page_bits));
    } else if (ctx.conf.silently_mirror_page_table) {
        if (valid_page_index_bits >= 32) {
            if (code.HasHostFeature(HostFeature::BMI2)) {
                const Xbyak::Reg64 bit_count = ctx.reg_alloc.ScratchGpr();
                code.mov(bit_count, unused_top_bits);
                code.bzhi(tmp, vaddr, bit_count);
                code.shr(tmp, int(page_bits));
                ctx.reg_alloc.Release(bit_count);
            } else {
                code.mov(tmp, vaddr);
                code.shl(tmp, int(unused_top_bits));
                code.shr(tmp, int(unused_top_bits + page_bits));
            }
        } else {
            code.mov(tmp, vaddr);
            code.shr(tmp, int(page_bits));
            code.and_(tmp, u32((1 << valid_page_index_bits) - 1));
        }
    } else {
        ASSERT(valid_page_index_bits < 32);
        code.mov(tmp, vaddr);
        code.shr(tmp, int(page_bits));
        code.test(tmp, u32(-(1 << valid_page_index_bits)));
        code.jnz(abort, code.T_NEAR);
    }
    code.mov(page, qword[r14 + tmp * sizeof(void*)]);
    if (ctx.conf.page_table_pointer_mask_bits == 0) {
        code.test(page, page);
    } else {
        code.and_(page, ~u32(0) << ctx.conf.page_table_pointer_mask_bits);
    }
    code.jz(abort, code.T_NEAR);
    if (ctx.conf.absolute_offset_page_table) {
        return page + vaddr;
    }
    code.mov(tmp, vaddr);
    code.and_(tmp, static_cast<u32>(page_mask));
    return page + tmp;
}

template<typename EmitContext>
Xbyak::RegExp EmitFastmemVAddr(BlockOfCode& code, EmitContext& ctx, Xbyak::Label& abort, Xbyak::Reg64 vaddr, bool& require_abort_handling, std::optional<Xbyak::Reg64> tmp = std::nullopt);

template<>
[[maybe_unused]] Xbyak::RegExp EmitFastmemVAddr<A32EmitContext>(BlockOfCode&, A32EmitContext&, Xbyak::Label&, Xbyak::Reg64 vaddr, bool&, std::optional<Xbyak::Reg64>) {
    return r13 + vaddr;
}

template<>
[[maybe_unused]] Xbyak::RegExp EmitFastmemVAddr<A64EmitContext>(BlockOfCode& code, A64EmitContext& ctx, Xbyak::Label& abort, Xbyak::Reg64 vaddr, bool& require_abort_handling, std::optional<Xbyak::Reg64> tmp) {
    const size_t unused_top_bits = 64 - ctx.conf.fastmem_address_space_bits;

    if (unused_top_bits == 0) {
        return r13 + vaddr;
    } else if (ctx.conf.silently_mirror_fastmem) {
        if (!tmp) {
            tmp = ctx.reg_alloc.ScratchGpr();
        }
        if (unused_top_bits < 32) {
            code.mov(*tmp, vaddr);
            code.shl(*tmp, int(unused_top_bits));
            code.shr(*tmp, int(unused_top_bits));
        } else if (unused_top_bits == 32) {
            code.mov(tmp->cvt32(), vaddr.cvt32());
        } else {
            code.mov(tmp->cvt32(), vaddr.cvt32());
            code.and_(*tmp, u32((1 << ctx.conf.fastmem_address_space_bits) - 1));
        }
        return r13 + *tmp;
    } else {
        if (ctx.conf.fastmem_address_space_bits < 32) {
            code.test(vaddr, u32(-(1 << ctx.conf.fastmem_address_space_bits)));
            code.jnz(abort, code.T_NEAR);
            require_abort_handling = true;
        } else {
            // TODO: Consider having TEST as above but coalesce 64-bit constant in register allocator
            if (!tmp) {
                tmp = ctx.reg_alloc.ScratchGpr();
            }
            code.mov(*tmp, vaddr);
            code.shr(*tmp, int(ctx.conf.fastmem_address_space_bits));
            code.jnz(abort, code.T_NEAR);
            require_abort_handling = true;
        }
        return r13 + vaddr;
    }
}

template<std::size_t bitsize>
const void* EmitReadMemoryMov(BlockOfCode& code, int value_idx, const Xbyak::RegExp& addr, bool ordered) {
    if (ordered) {
        if constexpr (bitsize != 128) {
            code.xor_(Xbyak::Reg32{value_idx}, Xbyak::Reg32{value_idx});
        } else {
            code.xor_(eax, eax);
            code.xor_(ebx, ebx);
            code.xor_(ecx, ecx);
            code.xor_(edx, edx);
        }

        const void* fastmem_location = code.getCurr();
        switch (bitsize) {
        case 8:
            code.lock();
            code.xadd(code.byte[addr], Xbyak::Reg32{value_idx}.cvt8());
            break;
        case 16:
            code.lock();
            code.xadd(word[addr], Xbyak::Reg16{value_idx});
            break;
        case 32:
            code.lock();
            code.xadd(dword[addr], Xbyak::Reg32{value_idx});
            break;
        case 64:
            code.lock();
            code.xadd(qword[addr], Xbyak::Reg64{value_idx});
            break;
        case 128:
            code.lock();
            code.cmpxchg16b(xword[addr]);
            if (code.HasHostFeature(HostFeature::SSE41)) {
                code.movq(Xbyak::Xmm{value_idx}, rax);
                code.pinsrq(Xbyak::Xmm{value_idx}, rdx, 1);
            } else {
                code.movq(Xbyak::Xmm{value_idx}, rax);
                code.movq(xmm0, rdx);
                code.punpcklqdq(Xbyak::Xmm{value_idx}, xmm0);
            }
            break;
        default:
            ASSERT_FALSE("Invalid bitsize");
        }
        return fastmem_location;
    }

    const void* fastmem_location = code.getCurr();
    switch (bitsize) {
    case 8:
        code.movzx(Xbyak::Reg32{value_idx}, code.byte[addr]);
        break;
    case 16:
        code.movzx(Xbyak::Reg32{value_idx}, word[addr]);
        break;
    case 32:
        code.mov(Xbyak::Reg32{value_idx}, dword[addr]);
        break;
    case 64:
        code.mov(Xbyak::Reg64{value_idx}, qword[addr]);
        break;
    case 128:
        code.movups(Xbyak::Xmm{value_idx}, xword[addr]);
        break;
    default:
        ASSERT_FALSE("Invalid bitsize");
    }
    return fastmem_location;
}

template<std::size_t bitsize>
const void* EmitWriteMemoryMov(BlockOfCode& code, const Xbyak::RegExp& addr, int value_idx, bool ordered) {
    if (ordered) {
        if constexpr (bitsize == 128) {
            code.xor_(eax, eax);
            code.xor_(edx, edx);
            if (code.HasHostFeature(HostFeature::SSE41)) {
                code.movq(rbx, Xbyak::Xmm{value_idx});
                code.pextrq(rcx, Xbyak::Xmm{value_idx}, 1);
            } else {
                code.movaps(xmm0, Xbyak::Xmm{value_idx});
                code.movq(rbx, xmm0);
                code.punpckhqdq(xmm0, xmm0);
                code.movq(rcx, xmm0);
            }
        }

        const void* fastmem_location = code.getCurr();
        switch (bitsize) {
        case 8:
            code.xchg(code.byte[addr], Xbyak::Reg64{value_idx}.cvt8());
            break;
        case 16:
            code.xchg(word[addr], Xbyak::Reg16{value_idx});
            break;
        case 32:
            code.xchg(dword[addr], Xbyak::Reg32{value_idx});
            break;
        case 64:
            code.xchg(qword[addr], Xbyak::Reg64{value_idx});
            break;
        case 128: {
            Xbyak::Label loop;
            code.L(loop);
            code.lock();
            code.cmpxchg16b(xword[addr]);
            code.jnz(loop);
            break;
        }
        default:
            ASSERT_FALSE("Invalid bitsize");
        }
        return fastmem_location;
    }

    const void* fastmem_location = code.getCurr();
    switch (bitsize) {
    case 8:
        code.mov(code.byte[addr], Xbyak::Reg64{value_idx}.cvt8());
        break;
    case 16:
        code.mov(word[addr], Xbyak::Reg16{value_idx});
        break;
    case 32:
        code.mov(dword[addr], Xbyak::Reg32{value_idx});
        break;
    case 64:
        code.mov(qword[addr], Xbyak::Reg64{value_idx});
        break;
    case 128:
        code.movups(xword[addr], Xbyak::Xmm{value_idx});
        break;
    default:
        ASSERT_FALSE("Invalid bitsize");
    }
    return fastmem_location;
}

template<typename UserConfig>
void EmitExclusiveLock(BlockOfCode& code, const UserConfig& conf, Xbyak::Reg64 pointer, Xbyak::Reg32 tmp) {
    if (conf.HasOptimization(OptimizationFlag::Unsafe_IgnoreGlobalMonitor)) {
        return;
    }

    code.mov(pointer, mcl::bit_cast<u64>(GetExclusiveMonitorLockPointer(conf.global_monitor)));
    EmitSpinLockLock(code, pointer, tmp);
}

template<typename UserConfig>
void EmitExclusiveUnlock(BlockOfCode& code, const UserConfig& conf, Xbyak::Reg64 pointer, Xbyak::Reg32 tmp) {
    if (conf.HasOptimization(OptimizationFlag::Unsafe_IgnoreGlobalMonitor)) {
        return;
    }

    code.mov(pointer, mcl::bit_cast<u64>(GetExclusiveMonitorLockPointer(conf.global_monitor)));
    EmitSpinLockUnlock(code, pointer, tmp);
}

template<typename UserConfig>
void EmitExclusiveTestAndClear(BlockOfCode& code, const UserConfig& conf, Xbyak::Reg64 vaddr, Xbyak::Reg64 pointer, Xbyak::Reg64 tmp) {
    if (conf.HasOptimization(OptimizationFlag::Unsafe_IgnoreGlobalMonitor)) {
        return;
    }

    code.mov(tmp, 0xDEAD'DEAD'DEAD'DEAD);
    const size_t processor_count = GetExclusiveMonitorProcessorCount(conf.global_monitor);
    for (size_t processor_index = 0; processor_index < processor_count; processor_index++) {
        if (processor_index == conf.processor_id) {
            continue;
        }
        Xbyak::Label ok;
        code.mov(pointer, mcl::bit_cast<u64>(GetExclusiveMonitorAddressPointer(conf.global_monitor, processor_index)));
        code.cmp(qword[pointer], vaddr);
        code.jne(ok);
        code.mov(qword[pointer], tmp);
        code.L(ok);
    }
}

inline bool IsOrdered(IR::AccType acctype) {
    return acctype == IR::AccType::ORDERED || acctype == IR::AccType::ORDEREDRW || acctype == IR::AccType::LIMITEDORDERED;
}

}  // namespace

}  // namespace Dynarmic::Backend::X64
