#pragma once

#include "MipsCpu.h"
#include "mips16_decode.h"
#include <cstdlib>
#include <cstring>
#include <vector>

class MipsRunner {
    struct Op {
        uint32_t bits{}, expanded{};
        unsigned kind{}, size{};
        bool quiet{};
    };
    struct Block {
        uint32_t key{};
        unsigned visits{}, count{}, successor{};
        Op ops[32];
    };
    std::vector<Block> blocks{1024};
    bool single;

    static bool hit(const MipsCpu& c, uint32_t va, uint32_t pa, bool data) {
        const unsigned shift = c.cp0.reg[16] & (data ? 16 : 32) ? 5 : 4;
        bool two = c.config.core == 4130;
        unsigned span = (data ? c.config.dataKiB : c.config.instructionKiB) * (two ? 512 : 1024);
        auto tags = (data ? c.cost.data : c.cost.instruction) + ((va & (span - 1)) >> shift);
        auto matches = [pa](unsigned tag) { return (tag & (~1023u | 512)) == ((pa & ~1023u) | 512); };
        return matches(*tags) || (two && matches(tags[span >> shift]));
    }

    // No refill or register changes on a failed guard.
    static const uint8_t* guard(MipsCpu& c, uint32_t va, uint32_t& pa, unsigned size, bool data, bool store) {
        if (c.extended() || (va & (size - 1))) return nullptr;
        if (va >> 29 == 4 && c.kernel() && (c.cp0.reg[16] & 7) != 2)
            pa = va & 0x1fffffff;
        else if (!(va >> 31) && !(c.cp0.reg[12] & 4)) {
            auto& page = c.soft[(va >> 10) & 63];
            if (!(c.softPresent & (uint64_t(1) << ((va >> 10) & 63))) ||
                page.page != va >> 10 || page.asid != uint8_t(c.cp0.reg[10]) ||
                page.uncached || (store && !page.dirty)) return nullptr;
            pa = page.frame | (va & 1023);
        } else return nullptr;
        return hit(c, va, pa, data) ? c.bus.direct(pa, size) : nullptr;
    }

    static bool quiet(uint32_t op) {
        unsigned m = op >> 26, f = op & 63;
        if (!m) return f < 12 || (f >= 16 && f < 48) || f >= 56;
        return m <= 15 || (m >= 20 && m <= 25) || m == 29 ||
               (m >= 32 && m <= 43 && m != 34 && m != 38 && m != 42) || m == 55 || m == 63;
    }

    static bool dataHit(MipsCpu& c, const Op& op) {
        unsigned m = op.expanded >> 26;
        if (m < 32) return true;
        if (op.kind != mips16::Normal) return false;
        uint32_t va = c.r[op.expanded >> 21 & 31] + int16_t(op.expanded);
        uint32_t pa;
        unsigned size = m >= 55 ? 8 : 1u << ((m & 3) == 3 ? 2 : (m & 3));
        return guard(c, va, pa, size, true, m >= 40 && m != 55);
    }

   public:
    struct Stats {
        uint64_t blocks{}, decoded{}, redirect{}, fetch{}, data{}, other{};
    } stats;
    bool profile = std::getenv("FROND_MIPS_STATS") != nullptr;

    explicit MipsRunner(bool reference = false) : single(reference) {
        const char* env = std::getenv("FROND_MIPS_SINGLE_STEP");
        single |= env && !std::strcmp(env, "1");
    }

    // The callback advances devices and may stop at any instruction boundary.
    template<class After>
    unsigned run(MipsCpu& c, unsigned limit, After after, uint64_t deadline = UINT64_MAX) {
        unsigned done = 0;
        Block* block = nullptr;
        unsigned index = 0, branches = 0;
        uint32_t base = 0, firstLine = 0;
        Block* previous = nullptr;
        while (done < limit && c.cp0.power == MipsCpu::Running && c.cost.cycles < deadline) {
            auto before = c.cost.cycles;
            uint32_t pc = c.pc, pa = 0, va = pc & ~1u;
            bool compact = pc & 1, slot = c.delay;
            unsigned size = compact ? 2 : 4;
            auto& v = c.cp0.reg;
            bool irq = !slot && (v[12] & 7) == 1 && (v[12] & v[13] & 0xff00);
            auto p = single || c.trace || irq || (compact && !(v[16] & (1 << 20))) ?
                nullptr : guard(c, va, pa, size, false, false);
            Op* decoded = nullptr;
            bool dataMiss = false;
            if (p) {
                uint32_t bits = p[0] | p[1] << 8;
                if (compact && mips16::pair(bits)) {
                    size = 4;
                    if (slot || (va & 15) == 14) p = nullptr;
                    else p = c.bus.direct(pa, 4);
                }
                if (p && size == 4) bits |= uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
                unsigned line = pa >> ((v[16] & 32) ? 5 : 4);
                if (!block || pa != base || index == 32 || branches >= 4 || line - firstLine >= 5) {
                    firstLine = line;
                    auto& b = blocks[((pa >> 1) ^ (pa >> 11) ^ compact) & 1023];
                    if (previous) previous->successor = unsigned(&b - blocks.data());
                    previous = &b;
#if defined(__GNUC__)
                    __builtin_prefetch(&blocks[b.successor]);
#endif
                    if (b.key != (pa | compact)) {
                        b.key = pa | compact;
                        b.count = b.visits = 0;
                    }
                    if (b.visits < 2) ++b.visits;
                    block = &b;
                    branches = index = 0;
                }
                if (p && block->visits == 2) {
                    auto& op = block->ops[index];
                    if (index >= block->count || op.bits != bits || op.size != size) {
                        auto d = compact ? mips16::decode(bits) : mips16::Decoded{mips16::Normal, bits};
                        op = {bits, d.op, d.kind, size, d.kind != mips16::Invalid && quiet(d.op)};
                        block->count = index + 1;
                    }
                    // Allow both branch outcomes and any outstanding multiply interlock.
                    bool fits = deadline == UINT64_MAX ||
                        (deadline - before >= 8 && c.cost.mdReady <= deadline - 8 &&
                         c.cost.accumulateReady <= deadline - 8);
                    if (fits && op.quiet) {
                        if (dataHit(c, op)) decoded = &op;
                        else dataMiss = true;
                    }
                }
            }
            if (profile) {
                if (decoded) {
                    stats.blocks += index == 0;
                    ++stats.decoded;
                } else if (!p) ++stats.fetch;
                else if (dataMiss) ++stats.data;
                else ++stats.other;
            }
            MipsCpu::Fault f;
            if (!decoded) {
                block = nullptr;
                f = c.stepSystem();
            } else {
                c.refill = c.uncached = false;
                c.cop = 0;
                c.timed = true;
                ++c.cost.cycles;
                c.access(MipsBus::Fetch, va, pa, compact ? 2 : 4);
                if (compact && size == 4) c.access(MipsBus::Fetch, va + 2, pa + 2, 2);
                f = c.finishSystem(c.decodedStep(decoded->bits, size, decoded->expanded, decoded->kind));
                ++c.jitInstructions;
                ++index;
                base = pa + size;
                branches += slot;
                if (f || c.pc != pc + size) {
                    if (profile) ++stats.redirect;
                    block = nullptr;
                }
            }
            ++done;
            if (!after(pc, f, c.cost.cycles - before)) break;
        }
        return done;
    }
};
