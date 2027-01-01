#pragma once

#include <cstring>
#include <functional>
#include <memory>

#include <boost/icl/interval_set.hpp>
#include <mcl/stdint.hpp>

#include "dynarmic/backend/frond_record.h"
#include "dynarmic/frontend/A32/a32_ir_emitter.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/ir/basic_block.h"

namespace Dynarmic::FrondCall {

struct Memory {
    std::array<u32, 16>& reg;
    u32 flags;
    u32 pid;
    u8*& log;
    const volatile u32* halt;
    u64 ticks;
    const A32::UserConfig& conf;

    u32 Key(u32 va) const {
        return va < 0x02000000 ? va | pid : va;
    }

    // ARM64 uses separate load and store tables biased by the guest page.
    u8* ReadPage(u32 page) const {
#ifdef __aarch64__
        auto* bias = (*conf.frond_read_page_table)[page];
        return bias ? reinterpret_cast<u8*>(uintptr_t(bias) + (uintptr_t(page) << 12)) : nullptr;
#else
        return reinterpret_cast<u8*>(uintptr_t((*conf.page_table)[page]) & ~uintptr_t(1));
#endif
    }

    u8* Writable(u32 va, u32 bytes) const {
        if ((va & 3) || (va & 4095) > 4096 - bytes) return nullptr;
        const u32 page = Key(va) >> 12;
#ifdef __aarch64__
        auto* bias = (*conf.frond_write_page_table)[page];
        if (!bias || bias != (*conf.frond_read_page_table)[page]) return nullptr;
        return reinterpret_cast<u8*>(uintptr_t(bias) + Key(va));
#else
        auto* base = (*conf.page_table)[page];
        if (!base || (uintptr_t(base) & 1)) return nullptr;
        return base + (va & 4095);
#endif
    }
};

// Emission allocates a stable site under the code lock. Only the guest thread
// touches its recordings and the per-emitter count after installation.
struct Site {
    struct Recording {
        FrondCall::Call call{};
        u32 pid = 0;
        std::vector<u32> pages;
        std::vector<u32> writable;
    };

    const A32::UserConfig& conf;
    unsigned& learned_count;
    std::function<bool(u32)> covered;
    const u32 pc;
    const u8* const guard;
    u64 visits = 0;
    u64 retry = 1024;
    unsigned failures = 0;
    std::array<u64, 8> recent{};
    std::vector<Recording> recordings;

    Site(const A32::UserConfig& config, unsigned& count, std::function<bool(u32)> covered, u32 pc, u32 fpscr)
            : conf(config), learned_count(count), covered(std::move(covered)), pc(pc), guard(conf.FrondPageGuard(fpscr)) {}

    static bool Supported(const A32::UserConfig& conf) {
        return conf.frond_learn_calls && conf.frond_fcse_mva && conf.frond_late_log && conf.frond_memory_runs &&
               conf.max_unchecked_instructions && conf.max_unchecked_instructions <= 1024 && conf.FrondDeadlineChecks() &&
               conf.page_table && conf.page_table_write_protect_bit && conf.page_table_pointer_mask_bits == 1 &&
               !conf.page_table_writes_via_callbacks && !conf.fastmem_pointer && !conf.absolute_offset_page_table &&
               !conf.frond_instruction_line_guard && !conf.frond_late_high_ticks && !conf.frond_late_fetch_lines &&
               conf.arch_version == A32::ArchVersion::v5TE;
    }

    bool Guarded(u32 page) const {
        return guard && page < (conf.frond_page_guard_end >> 12) && guard[page];
    }

    // All stack accesses are below the incoming SP. Other addresses are raw VAs.
    // Reject physical aliases between distinct guest pages before the first write.
    u8* CheckMemory(const Recording& path, const Memory& mem) const {
        const auto& call = path.call;
        const u32 va = mem.reg[13];
        if ((va & 4095) < call.depth) return nullptr;
        auto* base = mem.Writable(va - call.depth, call.depth);
        if (!base) return nullptr;
        auto* sp = base + call.depth;
        auto* stack = sp - (va & 4095);
        std::array<std::pair<u8*, u32>, 16> seen;
        size_t count = 0;
        if (call.first.size() > seen.size()) return nullptr;
        for (const auto& [addr, expected] : call.first) {
            auto* page = mem.ReadPage(mem.Key(addr) >> 12);
            if (!page || page == stack) return nullptr;
            for (size_t i = 0; i < count; ++i) {
                if (page == seen[i].first && addr >> 12 != seen[i].second) return nullptr;
            }
            seen[count++] = {page, addr >> 12};
            u32 value;
            std::memcpy(&value, page + (addr & 4095), 4);
            if (value != expected) return nullptr;
        }
        for (u32 addr : path.writable) {
            if (!mem.Writable(addr, 4)) return nullptr;
        }
        // The page table write protects aliases of code even without a direct read mapping.
        for (u32 page : path.pages) {
            if (Guarded(page) || page == (mem.Key(va) >> 12)) return nullptr;
            auto* code = mem.ReadPage(page);
            if (code == stack) return nullptr;
            for (u32 addr : path.writable) {
                const u32 data = mem.Key(addr) >> 12;
                if (page == data || code == mem.ReadPage(data)) return nullptr;
            }
        }
        return sp;
    }

    u64 Replay(const Recording& path, Memory& mem) const {
        const auto& call = path.call;
        if (mem.ticks <= call.cuts.front().cost) return 0;
        auto* sp = CheckMemory(path, mem);
        if (!sp || __atomic_load_n(mem.halt, __ATOMIC_ACQUIRE)) return 0;

        // A cut ends at a nested return or at the live caller. Leave at least one tick.
        size_t k = call.cuts.size() - 1;
        while (mem.ticks <= call.cuts[k].cost) --k;
        const auto& cut = call.cuts[k];
        const auto in = mem.reg;
        const auto value = [&](FrondCall::Val v) { return v.add + (v.reg < 0 ? 0 : in[v.reg]); };
        for (const auto& [offset, source] : cut.writes) {
            const u32 word = value(source);
            auto* dest = offset < 0 ? sp + offset : mem.Writable(u32(offset), 4);
            std::memcpy(dest, &word, 4);
        }
        for (unsigned i = 0; i < 16; ++i) mem.reg[i] = value(cut.reg[i]);
        mem.flags = cut.flags;
        FrondCall::publish(call, cut, mem.Key(in[13]), u32(mem.ticks), mem.log);
        return cut.cost;
    }

    bool Record(const Memory& mem, u32 flags) {
        Recording path;
        path.pid = mem.pid;
        auto& call = path.call;
        call.reg = mem.reg;
        call.reg[15] = pc;
        call.flags = flags;
        auto* cb = conf.callbacks;
        auto fetch = [&](u32 addr, u32& op, u32& ticks) {
            // Stay in compiled code above the FCSE window. The JIT already tracks
            // writes to these words, including writes through a physical alias.
            if ((addr & 3) || addr < 0x02000000 || addr >= 0x80000000 || Guarded(addr >> 12) ||
                !covered(addr) || !covered(addr + 3)) return false;
            const IR::LocationDescriptor loc{u64(addr)};
            IR::Block block{loc};
            A32::IREmitter ir{block, A32::LocationDescriptor{loc}, conf.arch_version};
            if (!cb->PreCodeReadHook(false, addr, ir)) return false;
            const auto word = cb->MemoryReadCode(addr);
            if (!word) return false;
            cb->PreCodeTranslationHook(false, addr, ir);
            if (!block.empty() || block.HasTerminal()) return false;
            op = *word;
            const u64 cost = cb->GetTicksForCode(false, addr, op);
            if (!cost || cost > 65535) return false;
            ticks = u32(cost);
            auto& pages = path.pages;
            if (std::find(pages.begin(), pages.end(), addr >> 12) == pages.end()) pages.push_back(addr >> 12);
            return pages.size() <= 48;
        };
        auto read = [&](u32 addr, u32& val) {
            auto* page = mem.ReadPage(mem.Key(addr) >> 12);
            if (!page || (addr & 3)) return false;
            std::memcpy(&val, page + (addr & 4095), 4);
            return true;
        };
        if (cb->GetTicksForConditionFailed() != 1 || !FrondCall::learn(call, fetch, read)) return false;
        if (call.cuts.empty() || call.cuts.back().cost < 350 || !call.depth || call.depth > 4092 ||
            (call.mask & 0x6000) || call.cuts.back().reg[15].reg != 14 || call.cuts.back().reg[15].add) return false;
        for (const auto& cut : call.cuts) {
            for (const auto& write : cut.writes) {
                const auto addr = write.first;
                if ((addr & 3) || addr < -int(call.depth)) return false;
                if (addr < 0) continue;
                if (std::none_of(call.first.begin(), call.first.end(), [addr](auto w) { return w.first == u32(addr); }))
                    return false;
                auto& list = path.writable;
                if (std::find(list.begin(), list.end(), u32(addr)) == list.end()) list.push_back(u32(addr));
            }
        }
        if (!CheckMemory(path, mem) || !FrondCall::prepare(call, path.pid)) return false;
        recordings.emplace_back(std::move(path));
        ++learned_count;
        return true;
    }

    u64 Visit(Memory& mem) {
        if (++visits < 1024 || mem.ticks < 350 || mem.ticks > 65535 || !mem.log ||
            __atomic_load_n(mem.halt, __ATOMIC_ACQUIRE)) return 0;
        const auto& r = mem.reg;
        if ((r[13] & 3) || (r[14] & 3) || !r[14]) return 0;
        const u32 flags = mem.flags;
        for (const auto& path : recordings) {
            const auto& call = path.call;
            if (path.pid != mem.pid || flags != call.flags) continue;
            u32 mask = call.mask & 0x7fff;
            while (mask) {
                const unsigned i = std::countr_zero(mask);
                if (call.reg[i] != r[i]) break;
                mask &= mask - 1;
            }
            if (!mask) return Replay(path, mem);
        }
        // Sample repeated arguments before trying a shadow run. Back off on unsupported calls.
        if (recordings.size() >= 4 || learned_count >= 16 || visits < retry) return 0;
        const u64 key = r[0] | (u64(r[1]) << 32);
        auto& prev = recent[((r[0] >> 4) ^ (r[1] >> 20) ^ (flags >> 28)) & 7];
        if (std::exchange(prev, key) != key) return 0;
        retry = visits + 128;
        if (!Record(mem, flags)) {
            failures = std::min(failures + 1, 7u);
            retry = visits + (128u << failures);
        }
        return 0;
    }
};

template<class Sites>
void Invalidate(Sites& learned_sites, const boost::icl::interval_set<u32>& ranges) {
    for (auto& site : learned_sites) {
        std::erase_if(site->recordings, [&](const auto& path) {
            // Retiring a block through its other page can leave a recorded word
            // untracked. Limit blocks to 4 KiB and include both neighbours.
            for (u32 page : path.pages) {
                const auto span = boost::icl::discrete_interval<u32>::closed((page - 1) << 12, ((page + 2) << 12) - 1);
                if (boost::icl::intersects(ranges, span)) {
                    --site->learned_count;
                    site->retry = site->visits + 1024;
                    return true;
                }
            }
            return false;
        });
    }
}

}  // namespace Dynarmic::FrondCall
