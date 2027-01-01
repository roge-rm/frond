/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <array>
#include <initializer_list>
#include <tuple>
#include <utility>

#include <fmt/format.h>
#include <fmt/ostream.h>
#include <mcl/type_traits/integer_of_size.hpp>
#include <xbyak/xbyak.h>

#include "dynarmic/backend/x64/a32_emit_x64.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/devirtualize.h"
#include "dynarmic/backend/x64/emit_x64_memory.h"
#include "dynarmic/backend/x64/exclusive_monitor_friend.h"
#include "dynarmic/backend/x64/perf_map.h"
#include "dynarmic/common/x64_disassemble.h"
#include "dynarmic/interface/exclusive_monitor.h"

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

void A32EmitX64::GenFastmemFallbacks() {
    const std::initializer_list<int> idxes{0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
    const std::array<std::pair<size_t, ArgCallback>, 4> read_callbacks{{
        {8, Devirtualize<&A32::UserCallbacks::MemoryRead8>(conf.callbacks)},
        {16, Devirtualize<&A32::UserCallbacks::MemoryRead16>(conf.callbacks)},
        {32, Devirtualize<&A32::UserCallbacks::MemoryRead32>(conf.callbacks)},
        {64, Devirtualize<&A32::UserCallbacks::MemoryRead64>(conf.callbacks)},
    }};
    const std::array<std::pair<size_t, ArgCallback>, 4> write_callbacks{{
        {8, Devirtualize<&A32::UserCallbacks::MemoryWrite8>(conf.callbacks)},
        {16, Devirtualize<&A32::UserCallbacks::MemoryWrite16>(conf.callbacks)},
        {32, Devirtualize<&A32::UserCallbacks::MemoryWrite32>(conf.callbacks)},
        {64, Devirtualize<&A32::UserCallbacks::MemoryWrite64>(conf.callbacks)},
    }};
    const std::array<std::pair<size_t, ArgCallback>, 4> exclusive_write_callbacks{{
        {8, Devirtualize<&A32::UserCallbacks::MemoryWriteExclusive8>(conf.callbacks)},
        {16, Devirtualize<&A32::UserCallbacks::MemoryWriteExclusive16>(conf.callbacks)},
        {32, Devirtualize<&A32::UserCallbacks::MemoryWriteExclusive32>(conf.callbacks)},
        {64, Devirtualize<&A32::UserCallbacks::MemoryWriteExclusive64>(conf.callbacks)},
    }};

    for (bool ordered : {false, true}) {
        for (int vaddr_idx : idxes) {
            for (int value_idx : idxes) {
                for (const auto& [bitsize, callback] : read_callbacks) {
                    code.align();
                    read_fallbacks[std::make_tuple(ordered, bitsize, vaddr_idx, value_idx)] = code.getCurr<void (*)()>();
                    ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocRegIdx(value_idx));
                    if (vaddr_idx != code.ABI_PARAM2.getIdx()) {
                        code.mov(code.ABI_PARAM2, Xbyak::Reg64{vaddr_idx});
                    }
                    if (ordered) {
                        code.mfence();
                    }
                    callback.EmitCall(code);
                    if (value_idx != code.ABI_RETURN.getIdx()) {
                        code.mov(Xbyak::Reg64{value_idx}, code.ABI_RETURN);
                    }
                    ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocRegIdx(value_idx));
                    code.ZeroExtendFrom(bitsize, Xbyak::Reg64{value_idx});
                    code.ret();
                    PerfMapRegister(read_fallbacks[std::make_tuple(ordered, bitsize, vaddr_idx, value_idx)], code.getCurr(), fmt::format("a32_read_fallback_{}", bitsize));
                }

                for (const auto& [bitsize, callback] : write_callbacks) {
                    code.align();
                    write_fallbacks[std::make_tuple(ordered, bitsize, vaddr_idx, value_idx)] = code.getCurr<void (*)()>();
                    if (conf.frond_write_words && conf.page_table && !conf.fastmem_pointer && !ordered && bitsize <= 32 &&
                        vaddr_idx != 14 && value_idx != 14) {
                        // Left out of the cache's space like the store thunk, so the cache clears where it would without it.
                        code.FrondPreludeExtra(EmitFrondWriteWords(bitsize, vaddr_idx, value_idx));
                    }
                    ABI_PushCallerSaveRegistersAndAdjustStack(code);
                    if (vaddr_idx == code.ABI_PARAM3.getIdx() && value_idx == code.ABI_PARAM2.getIdx()) {
                        code.xchg(code.ABI_PARAM2, code.ABI_PARAM3);
                    } else if (vaddr_idx == code.ABI_PARAM3.getIdx()) {
                        code.mov(code.ABI_PARAM2, Xbyak::Reg64{vaddr_idx});
                        if (value_idx != code.ABI_PARAM3.getIdx()) {
                            code.mov(code.ABI_PARAM3, Xbyak::Reg64{value_idx});
                        }
                    } else {
                        if (value_idx != code.ABI_PARAM3.getIdx()) {
                            code.mov(code.ABI_PARAM3, Xbyak::Reg64{value_idx});
                        }
                        if (vaddr_idx != code.ABI_PARAM2.getIdx()) {
                            code.mov(code.ABI_PARAM2, Xbyak::Reg64{vaddr_idx});
                        }
                    }
                    code.ZeroExtendFrom(bitsize, code.ABI_PARAM3);
                    callback.EmitCall(code);
                    if (ordered) {
                        code.mfence();
                    }
                    ABI_PopCallerSaveRegistersAndAdjustStack(code);
                    code.ret();
                    PerfMapRegister(write_fallbacks[std::make_tuple(ordered, bitsize, vaddr_idx, value_idx)], code.getCurr(), fmt::format("a32_write_fallback_{}", bitsize));
                }

                for (const auto& [bitsize, callback] : exclusive_write_callbacks) {
                    code.align();
                    exclusive_write_fallbacks[std::make_tuple(ordered, bitsize, vaddr_idx, value_idx)] = code.getCurr<void (*)()>();
                    ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLoc::RAX);
                    if (vaddr_idx == code.ABI_PARAM3.getIdx() && value_idx == code.ABI_PARAM2.getIdx()) {
                        code.xchg(code.ABI_PARAM2, code.ABI_PARAM3);
                    } else if (vaddr_idx == code.ABI_PARAM3.getIdx()) {
                        code.mov(code.ABI_PARAM2, Xbyak::Reg64{vaddr_idx});
                        if (value_idx != code.ABI_PARAM3.getIdx()) {
                            code.mov(code.ABI_PARAM3, Xbyak::Reg64{value_idx});
                        }
                    } else {
                        if (value_idx != code.ABI_PARAM3.getIdx()) {
                            code.mov(code.ABI_PARAM3, Xbyak::Reg64{value_idx});
                        }
                        if (vaddr_idx != code.ABI_PARAM2.getIdx()) {
                            code.mov(code.ABI_PARAM2, Xbyak::Reg64{vaddr_idx});
                        }
                    }
                    code.ZeroExtendFrom(bitsize, code.ABI_PARAM3);
                    code.mov(code.ABI_PARAM4, rax);
                    code.ZeroExtendFrom(bitsize, code.ABI_PARAM4);
                    callback.EmitCall(code);
                    ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLoc::RAX);
                    code.ret();
                    PerfMapRegister(exclusive_write_fallbacks[std::make_tuple(ordered, bitsize, vaddr_idx, value_idx)], code.getCurr(), fmt::format("a32_exclusive_write_fallback_{}", bitsize));
                }
            }
        }
    }

    // Frond: the plain ones up to 32 bits again, for blocks that keep nothing in XMM registers. Left out of the
    // cache's space like the store thunk.
    if (!conf.page_table) {
        return;
    }
    const u8* const before = code.getCurr<const u8*>();
    for (int vaddr_idx : idxes) {
        for (int value_idx : idxes) {
            for (const auto& [bitsize, callback] : read_callbacks) {
                if (bitsize > 32) continue;
                code.align();
                const auto fn = code.getCurr<void (*)()>();
                frond_gpr_fallbacks[read_fallbacks[std::make_tuple(false, bitsize, vaddr_idx, value_idx)]] = fn;
                ABI_PushCallerSaveGprsAndAdjustStackExcept(code, HostLocRegIdx(value_idx));
                if (vaddr_idx != code.ABI_PARAM2.getIdx()) {
                    code.mov(code.ABI_PARAM2, Xbyak::Reg64{vaddr_idx});
                }
                callback.EmitCall(code);
                if (value_idx != code.ABI_RETURN.getIdx()) {
                    code.mov(Xbyak::Reg64{value_idx}, code.ABI_RETURN);
                }
                ABI_PopCallerSaveGprsAndAdjustStackExcept(code, HostLocRegIdx(value_idx));
                code.ZeroExtendFrom(bitsize, Xbyak::Reg64{value_idx});
                code.ret();
                PerfMapRegister(fn, code.getCurr(), fmt::format("a32_read_fallback_gpr_{}", bitsize));
            }
            for (const auto& [bitsize, callback] : write_callbacks) {
                if (bitsize > 32) continue;
                code.align();
                const auto fn = code.getCurr<void (*)()>();
                frond_gpr_fallbacks[write_fallbacks[std::make_tuple(false, bitsize, vaddr_idx, value_idx)]] = fn;
                if (conf.frond_write_words && !conf.fastmem_pointer && vaddr_idx != 14 && value_idx != 14) {
                    EmitFrondWriteWords(bitsize, vaddr_idx, value_idx);
                }
                // RSP is never pushed, so this leaves nothing out.
                ABI_PushCallerSaveGprsAndAdjustStackExcept(code, HostLoc::RSP);
                if (vaddr_idx == code.ABI_PARAM3.getIdx() && value_idx == code.ABI_PARAM2.getIdx()) {
                    code.xchg(code.ABI_PARAM2, code.ABI_PARAM3);
                } else if (vaddr_idx == code.ABI_PARAM3.getIdx()) {
                    code.mov(code.ABI_PARAM2, Xbyak::Reg64{vaddr_idx});
                    if (value_idx != code.ABI_PARAM3.getIdx()) {
                        code.mov(code.ABI_PARAM3, Xbyak::Reg64{value_idx});
                    }
                } else {
                    if (value_idx != code.ABI_PARAM3.getIdx()) {
                        code.mov(code.ABI_PARAM3, Xbyak::Reg64{value_idx});
                    }
                    if (vaddr_idx != code.ABI_PARAM2.getIdx()) {
                        code.mov(code.ABI_PARAM2, Xbyak::Reg64{vaddr_idx});
                    }
                }
                code.ZeroExtendFrom(bitsize, code.ABI_PARAM3);
                callback.EmitCall(code);
                ABI_PopCallerSaveGprsAndAdjustStackExcept(code, HostLoc::RSP);
                code.ret();
                PerfMapRegister(fn, code.getCurr(), fmt::format("a32_write_fallback_gpr_{}", bitsize));
            }
        }
    }
    size_t bytes = static_cast<size_t>(code.getCurr<const u8*>() - before);
    for (; bytes % 16; bytes++) {
        code.int3();
    }
    code.FrondPreludeExtra(bytes);
}

// Frond: a write fallback's first part with A32::UserConfig::frond_write_words. An aligned store to a page whose
// word mask is set and has the store's word clear is made to the page table's host page (bit 0, the write protect
// bit, masked off) and returns; anything else falls through to the callback with every register as it was.
// Returns its size, padded to 16 bytes with int3 before the slow path's pops so the rest of the fallback lies as
// it would without it.
size_t A32EmitX64::EmitFrondWriteWords(size_t bitsize, int vaddr_idx, int value_idx) {
    const u8* const start = code.getCurr<const u8*>();
    int picks[2], n = 0;
    for (int idx : {0, 1, 2, 3}) {
        if (n < 2 && idx != vaddr_idx && idx != value_idx) picks[n++] = idx;
    }
    const Xbyak::Reg64 a{picks[0]}, b{picks[1]}, vaddr{vaddr_idx}, value{value_idx};
    Xbyak::Label slow, slow_popped;
    if (bitsize > 8) {
        code.test(vaddr.cvt32(), static_cast<u32>(bitsize / 8 - 1));
        code.jnz(slow_popped, code.T_NEAR);
    }
    // The page index, by MVA below 32 MiB with frond_fcse_mva.
    const auto page_index = [&] {
        code.mov(a.cvt32(), vaddr.cvt32());
        if (conf.frond_fcse_mva) {
            Xbyak::Label above;
            code.cmp(a.cvt32(), 0x02000000);
            code.jae(above);
            code.or_(a.cvt32(), dword[r15 + offsetof(A32JitState, frond_fcse_pid)]);
            code.L(above);
        }
        code.shr(a.cvt32(), 12);
    };
    code.push(a);
    code.push(b);
    page_index();
    code.mov(b, mcl::bit_cast<u64>(conf.frond_write_words));
    code.mov(b, qword[b + a * 8]);
    code.test(b, b);
    code.jz(slow, code.T_NEAR);
    code.mov(a.cvt32(), vaddr.cvt32());
    code.shr(a.cvt32(), 2);
    code.and_(a.cvt32(), 1023);
    code.bt(qword[b], a);
    code.jc(slow, code.T_NEAR);
    page_index();
    code.mov(b, qword[r14 + a * 8]);
    code.and_(b, -2);
    code.jz(slow, code.T_NEAR);
    code.mov(a.cvt32(), vaddr.cvt32());
    code.and_(a.cvt32(), 0xfff);
    switch (bitsize) {
    case 8:
        code.mov(byte[b + a], value.cvt8());
        break;
    case 16:
        code.mov(word[b + a], value.cvt16());
        break;
    default:
        code.mov(dword[b + a], value.cvt32());
        break;
    }
    code.pop(b);
    code.pop(a);
    code.ret();
    // The slow path's two pops take one byte each (a and b are rax to rbx).
    constexpr size_t tail = 2;
    while ((static_cast<size_t>(code.getCurr<const u8*>() - start) + tail) % 16)
        code.int3();
    code.L(slow);
    code.pop(b);
    code.pop(a);
    code.L(slow_popped);
    const size_t bytes = static_cast<size_t>(code.getCurr<const u8*>() - start);
    ASSERT(bytes % 16 == 0);
    return bytes;
}

// Frond: the lite cost model's parts of the thunks (A32::UserConfig::frond_cost_lite). Both run with the hint in r8,
// the address (MVA with frond_fcse_mva) in edi, the block's guard in the top half of rsi and the cycles left at
// remaining above rsp.

// The page's entry in edx, from the table at offset; to fail unless it holds the page.
static void FrondLitePage(BlockOfCode& code, u32 offset, Xbyak::Label& fail) {
    code.mov(eax, edi);
    code.shr(eax, 12);
    code.and_(eax, 1023);
    code.mov(edx, dword[r8 + rax * 4 + offset]);
    code.mov(ecx, edx);
    code.xor_(ecx, edi);
    code.shr(ecx, 12);
    code.jnz(fail, code.T_NEAR);
}

// In a charged run (runBase real), the charge in the entry's bits 2-11 comes off the cycles left when they stay
// above the block's guard, as the callback's charge would leave the run going; to fail otherwise. To free when
// the entry has no charge, to done when it took one.
static void FrondLiteCharge(BlockOfCode& code, size_t remaining, Xbyak::Label& fail, Xbyak::Label& free, Xbyak::Label& done) {
    code.mov(r10, qword[r8 + 12304]);
    code.mov(rcx, u64(INT64_MAX / 4));
    code.cmp(r10, rcx);
    code.jge(fail, code.T_NEAR);
    code.mov(ecx, edx);
    code.shr(ecx, 2);
    code.and_(ecx, 1023);
    code.jz(free, code.T_NEAR);
    code.mov(r9, qword[rsp + remaining]);
    code.sub(r9, rcx);
    code.mov(rax, rsi);
    code.shr(rax, 32);
    code.cmp(r9, rax);
    code.jle(fail, code.T_NEAR);
    code.mov(qword[rsp + remaining], r9);
    code.jmp(done, code.T_NEAR);
}

// Looks the address's line up through the way index (set_bits of set, 1024 lines): to found with the line's address in r9 + rax * 4,
// to missing when it isn't cached, to fail without a state or index.
static void FrondLiteFind(BlockOfCode& code, int set_bits, Xbyak::Label& found, Xbyak::Label& missing, Xbyak::Label& fail) {
    Xbyak::Label scan;
    code.mov(r9, qword[r8 + 40992]);
    code.test(r9, r9);
    code.jz(fail, code.T_NEAR);
    code.mov(r11, qword[r8 + 41000]);
    code.test(r11, r11);
    code.jz(fail, code.T_NEAR);
    code.mov(eax, edi);
    code.shr(eax, 5 + set_bits);
    code.mov(ecx, edi);
    code.shr(ecx, 10 + set_bits);
    code.xor_(eax, ecx);
    code.mov(ecx, edi);
    code.shr(ecx, 16 + set_bits);
    code.xor_(eax, ecx);
    code.and_(eax, (1 << (10 - set_bits)) - 1);
    code.shl(eax, set_bits);
    code.mov(ecx, edi);
    code.shr(ecx, 5);
    code.and_(ecx, (1 << set_bits) - 1);
    code.or_(eax, ecx);
    code.mov(r11, qword[r11 + rax * 8]);
    code.mov(ebx, edi);
    code.shr(ebx, 5);
    code.or_(ebx, 0x80000000);
    code.shl(ecx, 10 - set_bits);
    code.L(scan);
    code.test(r11, r11);
    code.jz(missing, code.T_NEAR);
    code.bsf(rax, r11);
    code.add(eax, ecx);
    code.mov(edx, dword[r9 + rax * 4]);
    code.and_(edx, 0x87ffffff);
    code.cmp(edx, ebx);
    code.je(found, code.T_NEAR);
    code.lea(rdx, ptr[r11 - 1]);
    code.and_(r11, rdx);
    code.jmp(scan);
}

// Frond: the store thunk's check that the page table entry in r9 (the page index in ecx, the address in edi) takes
// the store: writable, or read-only with a store word mask (A32::UserConfig::frond_hint_write_words) that has the
// store's word clear. To fail otherwise. Uses r11 and ebx.
static void FrondThunkStoreAllowed(BlockOfCode& code, const A32::UserConfig& conf, Xbyak::Label& fail) {
    code.test(r9b, 1);
    if (!conf.frond_hint_write_words) {
        code.jnz(fail, code.T_NEAR);
        return;
    }
    Xbyak::Label writable;
    code.jz(writable);
    code.mov(r11, mcl::bit_cast<u64>(conf.frond_hint_write_words));
    code.mov(r11, qword[r11 + rcx * 8]);
    code.test(r11, r11);
    code.jz(fail, code.T_NEAR);
    code.mov(ebx, edi);
    code.shr(ebx, 2);
    code.and_(ebx, 1023);
    code.bt(qword[r11], rbx);
    code.jc(fail, code.T_NEAR);
    code.L(writable);
}

// Frond: the write buffer store thunk (A32::UserConfig::frond_cost_hint's page, state and index). Called from a
// store whose hint entries missed, with the address in edi and the block's cycles through the store in esi, it
// runs the XScale write buffer model's store (Frond's cpuPrvBufferedStore) when the store's page is noted there,
// is mapped writable, the run joins (runBase is real, cycles left at most budget), the line isn't in the
// data cache and the store doesn't stall: the store joins an entry or takes one, and the join entries follow,
// as the callback would leave them. ZF set when it did, clear (nothing changed) for the callback to do it.
// Keeps every register.
void A32EmitX64::GenFrondStoreThunk() {
    // With frond_fcse_mva blocks pass it the MVA, by which its page entries and the page table are kept.
    if (!conf.frond_cost_hint || !conf.enable_cycle_counting || !conf.page_table) return;
    code.align();
    frond_store_thunk = code.getCurr();
    const Xbyak::Reg64 saved[] = {rax, rbx, rcx, rdx, r8, r9, r10, r11};
    for (const auto& r : saved) code.push(r);
    // The stub's two pushes and the return address sit above these.
    const size_t remaining = sizeof(saved) + 8 + 16 + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining);
    Xbyak::Label fail, done, buffered, scan, new_entry, no_old, lite, uncached;

    code.mov(r8, mcl::bit_cast<u64>(conf.frond_cost_hint));
    code.cmp(dword[r8 + 41016], 0);
    code.jne(lite, code.T_NEAR);
    // The page entry: the page, then policy (bits 0-1) and drain (bits 2-11).
    code.mov(eax, edi);
    code.shr(eax, 12);
    code.and_(eax, 1023);
    code.mov(edx, dword[r8 + rax * 4 + 36896]);
    code.mov(ecx, edx);
    code.xor_(ecx, edi);
    code.shr(ecx, 12);
    code.jnz(fail, code.T_NEAR);
    code.mov(eax, edx);
    code.and_(eax, 3);
    // Mapped writable (page_table_write_protect_bit, page_table_pointer_mask_bits 1), or allowed by a store word mask.
    code.mov(ecx, edi);
    code.shr(ecx, 12);
    code.mov(r9, qword[r14 + rcx * 8]);
    FrondThunkStoreAllowed(code, conf, fail);
    code.test(r9, r9);
    code.jz(fail, code.T_NEAR);
    // now = runBase - cycles left + pending + through, in r10.
    code.mov(r9, qword[rsp + remaining]);
    code.cmp(r9, qword[r8 + 12312]);
    code.jg(fail, code.T_NEAR);
    code.mov(r10, qword[r8 + 12304]);
    code.mov(rcx, u64(INT64_MAX / 4));
    code.cmp(r10, rcx);
    code.jge(fail, code.T_NEAR);
    code.sub(r10, r9);
    code.add(r10, qword[r8 + 12288]);
    code.mov(ecx, esi);
    code.add(r10, rcx);
    code.mov(r9, qword[r8 + 40992]);
    code.test(r9, r9);
    code.jz(fail, code.T_NEAR);
    code.test(eax, eax);
    code.jz(uncached, code.T_NEAR);
    code.cmp(eax, 1);
    code.je(buffered, code.T_NEAR);
    // Write-through or write-back: the line mustn't be in the cache (the way index's candidates).
    const int set_bits = conf.frond_cost_set_bits;
    code.mov(r11, qword[r8 + 41000]);
    code.test(r11, r11);
    code.jz(fail, code.T_NEAR);
    code.mov(eax, edi);
    code.shr(eax, 5 + set_bits);
    code.mov(ecx, edi);
    code.shr(ecx, 10 + set_bits);
    code.xor_(eax, ecx);
    code.mov(ecx, edi);
    code.shr(ecx, 16 + set_bits);
    code.xor_(eax, ecx);
    code.and_(eax, (1 << (10 - set_bits)) - 1);
    code.shl(eax, set_bits);
    code.mov(ecx, edi);
    code.shr(ecx, 5);
    code.and_(ecx, (1 << set_bits) - 1);
    code.or_(eax, ecx);
    code.mov(r11, qword[r11 + rax * 8]);
    code.mov(ebx, edi);
    code.shr(ebx, 5);
    code.or_(ebx, 0x80000000);
    code.shl(ecx, 10 - set_bits);
    code.L(scan);
    code.test(r11, r11);
    code.jz(buffered, code.T_NEAR);
    code.bsf(rax, r11);
    code.add(eax, ecx);
    code.mov(eax, dword[r9 + rax * 4]);
    code.and_(eax, 0x87ffffff);
    code.cmp(eax, ebx);
    code.je(fail, code.T_NEAR);
    code.lea(rax, ptr[r11 - 1]);
    code.and_(r11, rax);
    code.jmp(scan);

    // The write buffer: the latest drain start of the slots holding the block in r11, al set if any.
    code.L(buffered);
    code.mov(ebx, edi);
    code.shr(ebx, 4);
    code.or_(ebx, 0x80000000);
    code.xor_(r11d, r11d);
    code.xor_(eax, eax);
    for (int i = 0; i < 8; i++) {
        Xbyak::Label next;
        code.cmp(dword[r9 + 4144 + i * 4], ebx);
        code.jne(next);
        code.mov(al, 1);
        code.mov(rcx, qword[r9 + 4176 + i * 8]);
        code.cmp(rcx, r11);
        code.cmova(r11, rcx);
        code.L(next);
    }
    code.test(al, al);
    code.jz(new_entry, code.T_NEAR);
    code.cmp(r11, r10);
    code.jb(new_entry, code.T_NEAR);
    // Joins a slot that hasn't started draining: only the join entry, when it isn't the block's yet.
    code.mov(ecx, edi);
    code.shr(ecx, 4);
    code.and_(ecx, 2047);
    code.mov(eax, edi);
    code.and_(eax, ~15u);
    code.cmp(dword[r8 + rcx * 4 + 12320], eax);
    code.je(done, code.T_NEAR);
    code.mov(dword[r8 + rcx * 4 + 12320], eax);
    code.mov(qword[r8 + rcx * 8 + 20512], r11);
    code.jmp(done, code.T_NEAR);

    // Takes the next slot, starting when the bus is free; a stall goes to the callback.
    code.L(new_entry);
    code.shr(edx, 2);
    code.and_(edx, 1023);
    code.mov(ecx, dword[r9 + 4132]);
    code.and_(ecx, 7);
    code.mov(rax, qword[r9 + 4136]);
    code.cmp(rax, r10);
    code.cmovb(rax, r10);
    code.lea(r11, ptr[rax + rdx]);
    code.shl(edx, 3);
    code.mov(rsi, r11);
    code.sub(rsi, r10);
    code.cmp(rsi, rdx);
    code.ja(fail, code.T_NEAR);
    code.mov(edx, dword[r9 + rcx * 4 + 4144]);
    code.mov(rsi, qword[r9 + rcx * 8 + 4176]);
    code.mov(qword[r9 + 4136], r11);
    code.mov(dword[r9 + rcx * 4 + 4144], ebx);
    code.mov(qword[r9 + rcx * 8 + 4176], rax);
    code.lea(r11d, ptr[rcx + 1]);
    code.and_(r11d, 7);
    code.mov(dword[r9 + 4132], r11d);
    // The slot's old block loses its join entry when that slot was its latest.
    code.test(edx, edx);
    code.jz(no_old);
    code.shl(edx, 4);
    code.mov(r11d, edx);
    code.shr(r11d, 4);
    code.and_(r11d, 2047);
    code.cmp(dword[r8 + r11 * 4 + 12320], edx);
    code.jne(no_old);
    code.cmp(qword[r8 + r11 * 8 + 20512], rsi);
    code.jne(no_old);
    code.lea(edx, ptr[r11 + 1]);
    code.and_(edx, 2047);
    code.shl(edx, 4);
    code.mov(dword[r8 + r11 * 4 + 12320], edx);
    code.L(no_old);
    code.mov(ecx, edi);
    code.shr(ecx, 4);
    code.and_(ecx, 2047);
    code.mov(edx, edi);
    code.and_(edx, ~15u);
    code.mov(dword[r8 + rcx * 4 + 12320], edx);
    code.mov(qword[r8 + rcx * 8 + 20512], rax);
    code.jmp(done, code.T_NEAR);

    // An uncached page (policy 0, the store's bus time in edx's bits 2-11): fillStall's charge, start when the bus
    // is free, comes off the cycles left when the run goes on past the block's guard, as the callback's Charged would.
    code.L(uncached);
    code.shr(edx, 2);
    code.and_(edx, 1023);
    code.mov(rax, qword[r9 + 4136]);
    code.cmp(rax, r10);
    code.cmovb(rax, r10);
    code.lea(r11, ptr[rax + rdx]);
    code.mov(rcx, r11);
    code.sub(rcx, r10);
    code.mov(rbx, qword[rsp + remaining]);
    code.sub(rbx, rcx);
    code.mov(rax, rsi);
    code.shr(rax, 32);
    code.cmp(rbx, rax);
    code.jle(fail, code.T_NEAR);
    code.mov(qword[r9 + 4136], r11);
    code.mov(qword[rsp + remaining], rbx);
    code.jmp(done, code.T_NEAR);

    // The lite model: the page's charge on an uncached or buffered page; on a write-back page the store's half
    // goes dirty when its line is cached, and nothing else changes either way.
    {
        Xbyak::Label free, found;
        code.L(lite);
        FrondLitePage(code, 36896, fail);
        code.mov(ecx, edi);
        code.shr(ecx, 12);
        code.mov(r9, qword[r14 + rcx * 8]);
        FrondThunkStoreAllowed(code, conf, fail);
        code.test(r9, r9);
        code.jz(fail, code.T_NEAR);
        FrondLiteCharge(code, remaining, fail, free, done);
        code.L(free);
        code.mov(eax, edx);
        code.and_(eax, 3);
        code.cmp(eax, 3);
        code.jne(done, code.T_NEAR);
        FrondLiteFind(code, conf.frond_cost_set_bits, found, done, fail);
        code.L(found);
        code.mov(ecx, edi);
        code.shr(ecx, 4);
        code.and_(ecx, 1);
        code.mov(edx, 1u << 29);
        code.shl(edx, cl);
        code.or_(dword[r9 + rax * 4], edx);
        code.mov(ecx, edi);
        code.shr(ecx, 4);
        code.and_(ecx, 2047);
        code.mov(edx, edi);
        code.and_(edx, ~15u);
        code.mov(dword[r8 + rcx * 4 + 4096], edx);
    }

    code.L(done);
    code.inc(qword[r8 + 41008]);  // thunkHits
    code.xor_(eax, eax);
    Xbyak::Label out;
    code.jmp(out);
    code.L(fail);
    code.mov(eax, 1);
    code.test(eax, eax);
    code.L(out);
    for (int i = 7; i >= 0; i--) code.pop(saved[i]);
    code.ret();
    PerfMapRegister(frond_store_thunk, code.getCurr(), "a32_frond_store_thunk");
}

// Frond: the lite cost model's load thunk (A32::UserConfig::frond_cost_lite). Called from a load whose hint entry
// missed, with the address in edi and the block's guard in the top half of rsi: on a page noted in the load pages
// and mapped, in a charged run, an uncached or buffered page's charge comes off the cycles left (FrondLiteCharge),
// and a cached page's line found through the way index goes into the load entries, a hit at no charge. ZF set when
// it did, clear (nothing changed) for the callback to do it: a miss fills there. Keeps every register.
void A32EmitX64::GenFrondLoadThunk() {
    if (!conf.frond_cost_hint || !conf.frond_cost_lite || !conf.enable_cycle_counting || !conf.page_table) return;
    code.align();
    frond_load_thunk = code.getCurr();
    const Xbyak::Reg64 saved[] = {rax, rbx, rcx, rdx, r8, r9, r10, r11};
    for (const auto& r : saved) code.push(r);
    const size_t remaining = sizeof(saved) + 8 + 16 + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining);
    Xbyak::Label fail, done, out, free, cached, found;

    code.mov(r8, mcl::bit_cast<u64>(conf.frond_cost_hint));
    code.cmp(dword[r8 + 41016], 0);
    code.je(fail, code.T_NEAR);
    FrondLitePage(code, 41024, fail);
    // Mapped (page_table_pointer_mask_bits 1).
    code.mov(ecx, edi);
    code.shr(ecx, 12);
    code.mov(r9, qword[r14 + rcx * 8]);
    code.and_(r9, -2);
    code.jz(fail, code.T_NEAR);
    code.mov(eax, edx);
    code.and_(eax, 3);
    code.cmp(eax, 2);
    code.jae(cached, code.T_NEAR);
    FrondLiteCharge(code, remaining, fail, free, done);
    code.L(free);
    code.jmp(done, code.T_NEAR);
    code.L(cached);
    code.mov(r10, qword[r8 + 12304]);
    code.mov(rcx, u64(INT64_MAX / 4));
    code.cmp(r10, rcx);
    code.jge(fail, code.T_NEAR);
    FrondLiteFind(code, conf.frond_cost_set_bits, found, fail, fail);
    code.L(found);
    code.mov(ecx, edi);
    code.shr(ecx, 5);
    code.and_(ecx, 1023);
    code.mov(edx, edi);
    code.and_(edx, ~31u);
    code.mov(dword[r8 + rcx * 4], edx);

    code.L(done);
    code.inc(qword[r8 + 45120]);  // load thunk hits
    code.xor_(eax, eax);
    code.jmp(out);
    code.L(fail);
    code.mov(eax, 1);
    code.test(eax, eax);
    code.L(out);
    for (int i = 7; i >= 0; i--) code.pop(saved[i]);
    code.ret();
    PerfMapRegister(frond_load_thunk, code.getCurr(), "a32_frond_load_thunk");
}

// Frond: with the cost hint, the data cache model's clock in a memory callback counts the block's cycles
// through the accessing instruction, as the interpreter's clock does (Jit::FrondCyclesInBlockNow). The
// count is noted for the access's lookup (frond_through) and stored around its callback calls.
static u32 FrondNoteThrough(A32EmitContext& ctx, IR::Inst* inst) {
    ctx.frond_through = 0;
    // ARM1136 refuses timed device accesses before invoking a device callback.
    if (ctx.conf.arch_version == A32::ArchVersion::v6K && ctx.conf.frond_instruction_line_guard &&
        !ctx.conf.frond_deadline_check) return 0;
    if (!ctx.conf.enable_cycle_counting || !ctx.conf.frond_cost_hint) return 0;
    const A32::LocationDescriptor location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const u64 through = ctx.block.FrondCyclesThrough(location.PC());
    // Late charges on clocks << 32 | instructions ticks: the clocks.
    ctx.frond_through = static_cast<u32>(ctx.conf.frond_late_log && ctx.conf.frond_late_high_ticks ? through >> 32 : through);
    return ctx.frond_through;
}

static void FrondNoteDone(A32EmitContext& ctx) { ctx.frond_through = 0; }

// With UserConfig::frond_access_pc, the accessing instruction's PC with bit 32 set, stored before its callback
// calls (FrondCyclesNow); 0 without.
static u64 FrondAccessPcOf(A32EmitContext& ctx, IR::Inst* inst) {
    if (!ctx.conf.frond_access_pc) return 0;
    const A32::LocationDescriptor location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    return (u64(1) << 32) | location.PC();
}

// With deadline checks the block's guard goes with it (Jit::FrondBlockGuardNow).
static void FrondCyclesNow(BlockOfCode& code, A32EmitContext& ctx, u32 through, bool set, u64 access_pc = 0) {
    if (set && access_pc) code.mov(dword[r15 + offsetof(A32JitState, frond_access_pc)], static_cast<u32>(access_pc));
    if (!through) return;
    code.mov(dword[r15 + offsetof(A32JitState, frond_cycles_in_block)], set ? through : 0);
    if (set && ctx.conf.FrondDeadlineChecks()) code.mov(dword[r15 + offsetof(A32JitState, frond_block_guard)], ctx.frond_guard);
}

#define Axx A32
#include "dynarmic/backend/x64/emit_x64_memory.cpp.inc"
#undef Axx

void A32EmitX64::EmitA32ReadMemory8(A32EmitContext& ctx, IR::Inst* inst) {
    EmitMemoryRead<8, &A32::UserCallbacks::MemoryRead8>(ctx, inst);
}

void A32EmitX64::EmitA32ReadMemory16(A32EmitContext& ctx, IR::Inst* inst) {
    EmitMemoryRead<16, &A32::UserCallbacks::MemoryRead16>(ctx, inst);
}

void A32EmitX64::EmitA32ReadMemory32(A32EmitContext& ctx, IR::Inst* inst) {
    EmitMemoryRead<32, &A32::UserCallbacks::MemoryRead32>(ctx, inst);
}

void A32EmitX64::EmitA32ReadMemory64(A32EmitContext& ctx, IR::Inst* inst) {
    EmitMemoryRead<64, &A32::UserCallbacks::MemoryRead64>(ctx, inst);
}

void A32EmitX64::EmitA32WriteMemory8(A32EmitContext& ctx, IR::Inst* inst) {
    EmitMemoryWrite<8, &A32::UserCallbacks::MemoryWrite8>(ctx, inst);
}

void A32EmitX64::EmitA32WriteMemory16(A32EmitContext& ctx, IR::Inst* inst) {
    EmitMemoryWrite<16, &A32::UserCallbacks::MemoryWrite16>(ctx, inst);
}

void A32EmitX64::EmitA32WriteMemory32(A32EmitContext& ctx, IR::Inst* inst) {
    EmitMemoryWrite<32, &A32::UserCallbacks::MemoryWrite32>(ctx, inst);
}

void A32EmitX64::EmitA32WriteMemory64(A32EmitContext& ctx, IR::Inst* inst) {
    EmitMemoryWrite<64, &A32::UserCallbacks::MemoryWrite64>(ctx, inst);
}

// Frond: LDM and STM runs (A32::UserConfig::frond_memory_runs). The run's bias is the host address of its first
// word less that word's address. A zero bias retries each word through the page tables for XScale late
// charges and goes to the callbacks otherwise.
static bool FrondRunTable(A32EmitContext& ctx) {
    return ctx.conf.frond_memory_runs && ctx.conf.page_table && !ctx.conf.fastmem_pointer &&
           !ctx.conf.page_table_writes_via_callbacks && !ctx.conf.absolute_offset_page_table;
}

static bool FrondLateRuns(A32EmitContext& ctx) {
    return FrondRunTable(ctx) && ctx.conf.frond_late_log && ctx.conf.frond_fcse_mva && !ctx.conf.frond_late_high_ticks &&
           ctx.conf.frond_cost_hint && ctx.conf.frond_cost_hint_on && *ctx.conf.frond_cost_hint_on && ctx.conf.enable_cycle_counting;
}

static bool FrondRunsOn(A32EmitContext& ctx) {
    const bool hint = ctx.conf.frond_cost_hint && ctx.conf.frond_cost_hint_entries && ctx.conf.frond_cost_hint_on &&
                      *ctx.conf.frond_cost_hint_on && ctx.conf.enable_cycle_counting;
    return FrondRunTable(ctx) && (!hint || FrondLateRuns(ctx));
}

void A32EmitX64::EmitA32FrondMemoryRun(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const u32 bytes = args[1].GetImmediateU32();
    const bool write = args[2].GetImmediateU1();
    const bool late = FrondLateRuns(ctx);
    if (!FrondRunsOn(ctx) || bytes == 0 || bytes > page_size || (late && (bytes < 8 || bytes > 64 || (bytes & 3)))) {
        const Xbyak::Reg64 bias = ctx.reg_alloc.ScratchGpr();
        code.xor_(bias.cvt32(), bias.cvt32());
        ctx.reg_alloc.DefineValue(inst, bias);
        return;
    }
    const Xbyak::Reg64 vaddr = ctx.reg_alloc.UseGpr(args[0]);
    const Xbyak::Reg64 bias = ctx.reg_alloc.ScratchGpr();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr().cvt32();
    const auto miss = late ? code.T_NEAR : code.T_AUTO;
    const auto key = late ? ctx.reg_alloc.ScratchGpr().cvt32() : Xbyak::Reg32{};
    const auto log = late ? ctx.reg_alloc.ScratchGpr() : Xbyak::Reg64{};
    Xbyak::Label none, end;
    code.test(vaddr.cvt32(), 3);
    code.jnz(none, miss);
    code.mov(tmp, vaddr.cvt32());
    code.and_(tmp, static_cast<u32>(page_mask));
    code.cmp(tmp, static_cast<u32>(page_size - bytes));
    code.ja(none, miss);
    code.mov(tmp, vaddr.cvt32());
    if (conf.frond_fcse_mva) {
        Xbyak::Label above;
        code.cmp(tmp, 0x02000000);
        code.jae(above);
        code.or_(tmp, dword[r15 + offsetof(A32JitState, frond_fcse_pid)]);
        code.L(above);
    }
    if (late) code.mov(key, tmp);
    code.shr(tmp, static_cast<int>(page_bits));
    code.mov(bias, qword[r14 + tmp.cvt64() * sizeof(void*)]);
    if (write && conf.page_table_write_protect_bit) {
        code.test(bias.cvt8(), 1);
        code.jnz(none, miss);
    }
    if (conf.page_table_pointer_mask_bits == 0) {
        code.test(bias, bias);
    } else {
        code.and_(bias, ~u32(0) << conf.page_table_pointer_mask_bits);
    }
    code.jz(none, miss);
    code.mov(tmp, vaddr.cvt32());
    code.and_(tmp, ~static_cast<u32>(page_mask));
    code.sub(bias, tmp.cvt64());
    if (late) {
        // The model charges each word at the transfer's clock. Publish the MVA and time in one store.
        code.jz(none);
        const u32 flags = (bytes << 24) | (1u << 21) | (write ? 1u << 22 : 0);
        const u32 through = static_cast<u32>(ctx.block.FrondCyclesThrough(inst->frond_pc));
        code.mov(tmp, dword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)]);
        code.add(tmp, flags - through);
        code.shl(tmp.cvt64(), 32);
        code.or_(tmp.cvt64(), key.cvt64());
        code.mov(log, qword[r15 + offsetof(A32JitState, frond_late_log)]);
        code.mov(qword[log], tmp.cvt64());
        code.add(qword[r15 + offsetof(A32JitState, frond_late_log)], 8);
    }
    code.jmp(end);
    code.L(none);
    code.xor_(bias.cvt32(), bias.cvt32());
    code.L(end);
    ctx.reg_alloc.DefineValue(inst, bias);
}

void A32EmitX64::EmitA32FrondReadRun32(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool ordered = IsOrdered(args[3].GetImmediateAccType());
    const u32 through = FrondNoteThrough(ctx, inst);
    const u64 apc = FrondAccessPcOf(ctx, inst);
    const Xbyak::Reg64 vaddr = ctx.reg_alloc.UseGpr(args[1]);
    const Xbyak::Reg64 bias = ctx.reg_alloc.UseGpr(args[2]);
    const int value_idx = ctx.reg_alloc.ScratchGpr().getIdx();
    const auto wrapped_fn = read_fallbacks[std::make_tuple(ordered, size_t(32), vaddr.getIdx(), value_idx)];
    SharedLabel abort = GenSharedLabel(), end = GenSharedLabel();
    if (FrondLateRuns(ctx)) {
        Xbyak::Label direct;
        const auto mem = EmitA32Lookup(code, ctx, 32, *abort, vaddr, false, bias, &direct);
        code.mov(Xbyak::Reg32{value_idx}, dword[mem]);
        code.jmp(*end, code.T_NEAR);
        code.L(direct);
    } else {
        code.test(bias, bias);
        code.jz(*abort, code.T_NEAR);
    }
    code.mov(Xbyak::Reg32{value_idx}, dword[bias + vaddr]);
    FrondNoteDone(ctx);
    ctx.deferred_emits.emplace_back([=, this, &ctx] {
        code.L(*abort);
        FrondCyclesNow(code, ctx, through, true, apc);
        code.call(FrondFallback(ctx.reg_alloc, wrapped_fn));
        FrondCyclesNow(code, ctx, through, false);
        EmitCheckMemoryAbort(ctx, inst, end.get());
        code.jmp(*end, code.T_NEAR);
    });
    code.L(*end);
    ctx.reg_alloc.DefineValue(inst, Xbyak::Reg64{value_idx});
}

void A32EmitX64::EmitA32FrondWriteRun32(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const u32 through = FrondNoteThrough(ctx, inst);
    const u64 apc = FrondAccessPcOf(ctx, inst);
    const Xbyak::Reg64 vaddr = ctx.reg_alloc.UseGpr(args[1]);
    const Xbyak::Reg64 value = ctx.reg_alloc.UseGpr(args[2]);
    const Xbyak::Reg64 bias = ctx.reg_alloc.UseGpr(args[3]);
    const auto wrapped_fn = write_fallbacks[std::make_tuple(false, size_t(32), vaddr.getIdx(), value.getIdx())];
    SharedLabel abort = GenSharedLabel(), end = GenSharedLabel();
    if (FrondLateRuns(ctx)) {
        Xbyak::Label direct;
        const auto mem = EmitA32Lookup(code, ctx, 32, *abort, vaddr, true, bias, &direct);
        code.mov(dword[mem], value.cvt32());
        code.jmp(*end, code.T_NEAR);
        code.L(direct);
    } else {
        code.test(bias, bias);
        code.jz(*abort, code.T_NEAR);
    }
    code.mov(dword[bias + vaddr], value.cvt32());
    FrondNoteDone(ctx);
    ctx.deferred_emits.emplace_back([=, this, &ctx] {
        code.L(*abort);
        FrondCyclesNow(code, ctx, through, true, apc);
        code.call(FrondFallback(ctx.reg_alloc, wrapped_fn));
        FrondCyclesNow(code, ctx, through, false);
        EmitCheckMemoryAbort(ctx, inst, end.get());
        code.jmp(*end, code.T_NEAR);
    });
    code.L(*end);
}

void A32EmitX64::EmitA32ClearExclusive(A32EmitContext&, IR::Inst*) {
    code.mov(code.byte[r15 + offsetof(A32JitState, exclusive_state)], u8(0));
}

void A32EmitX64::EmitA32ExclusiveReadMemory8(A32EmitContext& ctx, IR::Inst* inst) {
    if (conf.fastmem_exclusive_access) {
        EmitExclusiveReadMemoryInline<8, &A32::UserCallbacks::MemoryRead8>(ctx, inst);
    } else {
        EmitExclusiveReadMemory<8, &A32::UserCallbacks::MemoryRead8>(ctx, inst);
    }
}

void A32EmitX64::EmitA32ExclusiveReadMemory16(A32EmitContext& ctx, IR::Inst* inst) {
    if (conf.fastmem_exclusive_access) {
        EmitExclusiveReadMemoryInline<16, &A32::UserCallbacks::MemoryRead16>(ctx, inst);
    } else {
        EmitExclusiveReadMemory<16, &A32::UserCallbacks::MemoryRead16>(ctx, inst);
    }
}

void A32EmitX64::EmitA32ExclusiveReadMemory32(A32EmitContext& ctx, IR::Inst* inst) {
    if (conf.fastmem_exclusive_access) {
        EmitExclusiveReadMemoryInline<32, &A32::UserCallbacks::MemoryRead32>(ctx, inst);
    } else {
        EmitExclusiveReadMemory<32, &A32::UserCallbacks::MemoryRead32>(ctx, inst);
    }
}

void A32EmitX64::EmitA32ExclusiveReadMemory64(A32EmitContext& ctx, IR::Inst* inst) {
    if (conf.fastmem_exclusive_access) {
        EmitExclusiveReadMemoryInline<64, &A32::UserCallbacks::MemoryRead64>(ctx, inst);
    } else {
        EmitExclusiveReadMemory<64, &A32::UserCallbacks::MemoryRead64>(ctx, inst);
    }
}

void A32EmitX64::EmitA32ExclusiveWriteMemory8(A32EmitContext& ctx, IR::Inst* inst) {
    if (conf.fastmem_exclusive_access) {
        EmitExclusiveWriteMemoryInline<8, &A32::UserCallbacks::MemoryWriteExclusive8>(ctx, inst);
    } else {
        EmitExclusiveWriteMemory<8, &A32::UserCallbacks::MemoryWriteExclusive8>(ctx, inst);
    }
}

void A32EmitX64::EmitA32ExclusiveWriteMemory16(A32EmitContext& ctx, IR::Inst* inst) {
    if (conf.fastmem_exclusive_access) {
        EmitExclusiveWriteMemoryInline<16, &A32::UserCallbacks::MemoryWriteExclusive16>(ctx, inst);
    } else {
        EmitExclusiveWriteMemory<16, &A32::UserCallbacks::MemoryWriteExclusive16>(ctx, inst);
    }
}

void A32EmitX64::EmitA32ExclusiveWriteMemory32(A32EmitContext& ctx, IR::Inst* inst) {
    if (conf.fastmem_exclusive_access) {
        EmitExclusiveWriteMemoryInline<32, &A32::UserCallbacks::MemoryWriteExclusive32>(ctx, inst);
    } else {
        EmitExclusiveWriteMemory<32, &A32::UserCallbacks::MemoryWriteExclusive32>(ctx, inst);
    }
}

void A32EmitX64::EmitA32ExclusiveWriteMemory64(A32EmitContext& ctx, IR::Inst* inst) {
    if (conf.fastmem_exclusive_access) {
        EmitExclusiveWriteMemoryInline<64, &A32::UserCallbacks::MemoryWriteExclusive64>(ctx, inst);
    } else {
        EmitExclusiveWriteMemory<64, &A32::UserCallbacks::MemoryWriteExclusive64>(ctx, inst);
    }
}

void A32EmitX64::EmitCheckMemoryAbort(A32EmitContext& ctx, IR::Inst* inst, Xbyak::Label* end) {
    EmitCheckMemoryAbortAt(ctx, A32::LocationDescriptor{IR::LocationDescriptor{inst->GetArg(0).GetU64()}}, end);
}

// Frond: LDC and STC carry their location as argument 2. A callback that faults halts with
// MemoryAbort and the run ends on the instruction, before the base writeback.
void A32EmitX64::EmitCheckCoprocessorAbort(A32EmitContext& ctx, IR::Inst* inst) {
    EmitCheckMemoryAbortAt(ctx, A32::LocationDescriptor{IR::LocationDescriptor{inst->GetArg(2).GetU64()}}, nullptr);
}

void A32EmitX64::EmitCheckMemoryAbortAt(A32EmitContext& ctx, const A32::LocationDescriptor& current_location, Xbyak::Label* end, u32 halt_mask) {
    if (!conf.check_halt_on_memory_access) {
        return;
    }

    Xbyak::Label skip;

    code.test(dword[r15 + offsetof(A32JitState, halt_reason)], halt_mask);
    if (end) {
        code.jz(*end, code.T_NEAR);
    } else {
        code.jz(skip, code.T_NEAR);
    }
    EmitSetUpperLocationDescriptor(current_location, ctx.Location());
    code.mov(dword[r15 + offsetof(A32JitState, Reg) + sizeof(u32) * 15], current_location.PC());
    // Frond: the block's instructions before this one ran; the interpreter charges this one.
    if (conf.enable_cycle_counting) {
        if (const size_t before = ctx.block.FrondCyclesBefore(current_location.PC())) {
            EmitAddCycles(before);
        }
    }
    code.ForceReturnFromRunCode();
    code.L(skip);
}

}  // namespace Dynarmic::Backend::X64
