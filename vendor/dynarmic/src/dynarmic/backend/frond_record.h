#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <map>
#include <utility>

#include "dynarmic/interface/A32/frond_call_log.h"

namespace Dynarmic::FrondCall {

// Execute a restricted little-endian ARMv5 call on copies. Fetch checks code,
// hooks and instruction timing. Read sees only direct, side-effect-free memory.
// Before replay the caller checks mappings, aliases, page permissions and all
// recorded inputs, including NZCV. Discard the whole recording on failure.
template<class Fetch, class Read>
bool learn(Call& call, Fetch fetch, Read read) {
    using Word = std::uint32_t;
    // Bound the work even on recursive calls, loops and large stack frames.
    constexpr unsigned maxSteps = 5000, maxEvents = 1024, maxWords = 128, maxInputs = 16;
    // Keep six partial returns and one full return. Space them far enough
    // apart in guest ticks to amortize replay and dispatch.
    constexpr unsigned minPartial = 400, minGap = 310, maxPartial = 6;
    constexpr Word N = 1u << 31, Z = 1u << 30, C = 1u << 29, V = 1u << 28;
    // A register or saved word is a constant or an input register plus an
    // offset. Computing a concrete result adds that input to the guard mask.
    std::array<Val, 16> r{};
    for (int i = 0; i < 15; ++i) r[i] = Val{0, i};
    Word pc = call.reg[15], flags = call.flags & 0xf0000000u, cost = 0;
    if (((pc | call.reg[13] | call.reg[14]) & 3) || !call.reg[14]) return false;
    call.mask = call.depth = 0;
    call.first.clear();
    call.log.clear();
    call.cuts.clear();
    std::map<std::int32_t, Val> writes;
    std::map<Word, Word> reads;
    Word subSp = 0;
    bool entered = false;
    auto value = [&](Val x) { return x.add + (x.reg < 0 ? 0u : call.reg[x.reg]); };
    auto fixed = [&](Val x) {
        if (x.reg >= 0) call.mask |= 1u << x.reg;
        return value(x);
    };
    auto save = [&](Val target) {
        Cut c{};
        c.cost = cost;
        c.flags = flags;
        c.count = static_cast<Word>(call.log.size());
        c.reg = r;
        c.reg[15] = target;
        for (const auto& [addr, x] : writes) c.writes.emplace_back(addr, x);
        call.cuts.push_back(std::move(c));
    };
    for (unsigned step = 0; step < maxSteps; ++step) {
        // The log stores a 16-bit initial budget. A skipped ARM condition
        // costs one tick, as checked by the caller before recording.
        Word op, ticks;
        if (!fetch(pc, op, ticks) || !ticks || ticks > 65535 || cost > 65535 - ticks) return false;
        r[15] = Val{pc + 8, -1};
        pc += 4;
        const Word cond = op >> 28;
        if (cond == 15) return false;
        const bool n = flags & N, z = flags & Z, carry = flags & C, v = flags & V;
        const bool pred[] = {z, carry, n, v, carry && !z, n == v, n == v && !z, true};
        if (pred[cond >> 1] == bool(cond & 1)) {
            ++cost;
            continue;
        }
        cost += ticks;
        const unsigned rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        const unsigned rs = (op >> 8) & 15, rm = op & 15;
        const bool bit20 = op & (1u << 20);

        // B and BL use a signed word offset from the pipelined PC.
        if ((op & 0x0e000000) == 0x0a000000) {
            if (op & (1u << 24)) {
                r[14] = Val{pc, -1};
                if (!entered) {
                    entered = true;
                    subSp = value(r[13]);
                }
            }
            pc += 4 + (((op & 0xffffffu) ^ 0x800000u) - 0x800000u) * 4;
            continue;
        }
        // BX LR ends a call only when the original LR and SP are live.
        // A nested return needs a known ARM target to continue recording.
        if ((op & 0x0fffffffu) == 0x012fff1e) {
            if (r[14].reg == 14 && r[14].add == 0) {
                if (r[13].reg != 13 || r[13].add || (call.mask & 0x6000u)) return false;
                if (!call.cuts.empty() && cost - call.cuts.back().cost < minGap) call.cuts.pop_back();
                save(r[14]);
                return true;
            }
            if (r[14].reg >= 0 || (r[14].add & 3)) return false;
            pc = r[14].add;
            if (entered && value(r[13]) == subSp && cost >= minPartial && call.cuts.size() < maxPartial &&
                (call.cuts.empty() || cost - call.cuts.back().cost >= minGap))
                save(r[14]);
            continue;
        }

        // LDM/STM, or LDR/STR and LDRH/STRH with immediate offsets.
        const bool multi = (op & 0x0e000000) == 0x08000000;
        const bool word = (op & 0x0e400000) == 0x04000000;
        const bool half = (op & 0x0e4000f0) == 0x004000b0;
        if (multi || word || half) {
            const bool load = bit20;
            const bool pre = op & (1u << 24), up = op & (1u << 23), wb = op & (1u << 21);
            const bool update = wb || (!multi && !pre);
            const Word list = multi ? (op & 65535) : 1u << rd;
            // Exclude PC transfers, user-bank forms, unprivileged accesses
            // and writeback with the base register in the transfer list.
            if (!list || (list & 0x8000) || (multi && ((op & (1u << 22)) || rn == 15)) ||
                (!multi && !pre && wb) || (update && ((list & (1u << rn)) || rn == 15))) return false;
            const Word size = 4 * std::popcount(list);
            const Word offset = multi ? size : half ? ((op >> 4) & 240) + rm : op & 4095;
            const Word delta = up ? offset : 0u - offset;
            const bool stack = r[rn].reg == 13;
            const Word base = stack ? r[rn].add : fixed(r[rn]);
            const Word start = multi ? (up ? base + (pre ? 4 : 0) : base - size + (pre ? 0 : 4))
                                     : (pre ? base + delta : base);
            // One page per transfer. Negative keys are byte offsets below
            // the incoming SP, nonnegative keys are raw virtual addresses.
            if ((start & (half ? 1 : 3)) || call.log.size() >= maxEvents) return false;
            if (stack) {
                if (0u - start > 4096 || 0u - start < (half ? 2 : size)) return false;
                call.depth = std::max(call.depth, 0u - (start & ~3u));
            } else if (start >= 0x80000000u || (start & 4095) + (half ? 2 : size) > 4096) {
                return false;
            }
            // The worker adds the initial budget to each tag. Grouped
            // transfers give the byte count in the top byte.
            const Word tag = ((multi && size > 4 ? size : 0) << 24) | (load ? 0x200000u : 0x600000u);
            call.log.emplace_back(std::int32_t(start), tag - cost);
            Word addr = start;
            for (unsigned i = 0; i < 15; ++i) {
                if (!(list & (1u << i))) continue;
                const std::int32_t key = std::int32_t(addr & ~3u);
                // Every external store must follow a guarded load. A stack
                // load must have a complete local word, even for a halfword.
                if (!load && writes.size() >= maxWords && !writes.count(key)) return false;
                if (!stack && !reads.count(Word(key))) {
                    Word datum;
                    if (!load || reads.size() >= maxInputs || !read(Word(key), datum)) return false;
                    reads.emplace(Word(key), datum);
                    call.first.emplace_back(Word(key), datum);
                }
                Val x{};
                if (load || half) {
                    auto it = writes.find(key);
                    if (it != writes.end()) x = it->second;
                    else if (!stack) x = Val{reads.at(Word(key)), -1};
                    else return false;
                }
                const unsigned shift = 8 * (addr & 2);
                if (load) {
                    r[i] = half ? Val{(fixed(x) >> shift) & 65535u, -1} : x;
                } else if (half) {
                    const Word old = fixed(x), datum = fixed(r[i]) & 65535u;
                    writes[key] = Val{(old & ~(65535u << shift)) | (datum << shift), -1};
                } else {
                    writes[key] = r[i];
                }
                addr += 4;
            }
            if (update) r[rn] = Val{base + delta, stack ? 13 : -1};
            continue;
        }

        // MUL without accumulation or flag changes. On ARMv5 the result
        // register must differ from the first multiplicand.
        if ((op & 0x0ff0f0f0) == 0x00000090) {
            if (rn == 15 || rs == 15 || rm == 15 || rn == rm) return false;
            const Word lhs = fixed(r[rm]), rhs = fixed(r[rs]);
            r[rn] = Val{lhs * rhs, -1};
            continue;
        }

        // Data processing excludes special instructions in the comparison
        // space and all writes to PC. A plain MOV preserves the input symbol.
        if ((op & 0x0c000000) || rd == 15) return false;
        const bool setFlags = bit20;
        const unsigned alu = (op >> 21) & 15;
        const bool immediate = op & (1u << 25);
        const bool compare = alu >= 8 && alu <= 11;
        if (compare && (!setFlags || rd != 0)) return false;
        if ((alu == 13 || alu == 15) && rn != 0) return false;
        if ((op & 0x0fff0ff0) == 0x01a00000) {
            r[rd] = r[rm];
            continue;
        }
        Word b;
        bool shiftCarry = carry;
        if (immediate) {
            b = std::rotr(op & 255u, 2 * rs);
            if (rs) shiftCarry = b & N;
            if (!setFlags && (alu == 2 || alu == 4) && r[rn].reg == 13) {
                r[rd] = Val{r[rn].add + (alu == 2 ? 0u - b : b), 13};
                continue;
            }
        } else {
            // A register shift uses the low byte. An immediate zero
            // encodes LSL #0, LSR #32, ASR #32 or RRX.
            const bool variable = op & 16;
            if (variable && ((op & 128) || rm == 15 || rs == 15 || rn == 15)) return false;
            const Word x = fixed(r[rm]);
            const unsigned amt = variable ? fixed(r[rs]) & 255 : (op >> 7) & 31;
            const unsigned mode = (op >> 5) & 3;
            if (!amt && (variable || mode == 0)) {
                b = x;
            } else if (mode == 0) {
                b = amt >= 32 ? 0 : x << amt;
                shiftCarry = amt <= 32 && ((x >> (32 - amt)) & 1);
            } else if (mode == 1 || mode == 2) {
                const unsigned count = amt ? amt : 32;
                b = mode == 1 ? (count < 32 ? x >> count : 0)
                              : Word(std::int32_t(x) >> std::min(31u, count));
                shiftCarry = count > 32 ? mode == 2 && (x & N) : (x >> (count - 1)) & 1;
            } else {
                b = amt ? std::rotr(x, amt) : ((carry ? N : 0) | (x >> 1));
                shiftCarry = amt ? b & N : x & 1;
            }
        }
        const Word a = alu == 13 || alu == 15 ? 0u : fixed(r[rn]);
        // Logical operations take carry from the shifter. Subtraction
        // feeds the complemented operand to the same add-with-carry path.
        bool outC = shiftCarry, outV = v;
        auto add = [&](Word lhs, Word rhs, bool in) {
            const std::uint64_t full = std::uint64_t(lhs) + rhs + in;
            outC = full >> 32;
            outV = ((lhs ^ Word(full)) & (rhs ^ Word(full)) & N) != 0;
            return Word(full);
        };
        Word result;
        switch (alu) {
            case 0: case 8: result = a & b; break;
            case 1: case 9: result = a ^ b; break;
            case 2: case 10: result = add(a, ~b, true); break;
            case 3: result = add(b, ~a, true); break;
            case 4: case 11: result = add(a, b, false); break;
            case 5: result = add(a, b, carry); break;
            case 6: result = add(a, ~b, carry); break;
            case 7: result = add(b, ~a, carry); break;
            case 12: result = a | b; break;
            case 13: result = b; break;
            case 14: result = a & ~b; break;
            case 15: result = ~b; break;
            default: return false;
        }
        if (setFlags) flags = (result & N) | (result ? 0 : Z) | (outC ? C : 0) | (outV ? V : 0);
        if (!compare) r[rd] = Val{result, -1};
    }
    return false;
}

}  // namespace Dynarmic::FrondCall
