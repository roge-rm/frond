// SPDX-License-Identifier: 0BSD

#include "dynarmic/interface/MIPS/mips.h"

#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include <mcl/scope_exit.hpp>

#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/MIPS/translate.h"
#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/ir/basic_block.h"

namespace Dynarmic::MIPS {

struct Jit::Impl final : A32::UserCallbacks {
    std::array<u8*, A32::UserConfig::NUM_PAGE_TABLE_ENTRIES> pages{};
    std::vector<u32> mapped;
    std::unordered_map<u32, std::vector<u32>> blocks;
    u32 budget{};
    A32::Jit jit{Config()};

    A32::UserConfig Config() {
        A32::UserConfig config{};
        config.callbacks = this;
        config.page_table = &pages;
        config.frond_translate = TranslateBlock;
        config.optimizations = OptimizationFlag::BlockLinking | OptimizationFlag::GetSetElimination |
                               OptimizationFlag::ConstProp;
        config.code_cache_size = 16 * 1024 * 1024;
        return config;
    }

    static IR::Block TranslateBlock(IR::LocationDescriptor location, A32::UserCallbacks* callbacks) {
        const auto& self = *static_cast<Impl*>(callbacks);
        const auto pc = A32::LocationDescriptor{location}.PC();
        const auto& words = self.blocks.at(pc);
        IR::Block block{location};
        if (Translate(block, pc, words.data(), words.size())) {
            // The caller validates the whole block by entry PC. Track only
            // that word for invalidation, including when the end PC wraps.
            block.SetEndLocation(A32::LocationDescriptor{location}.SetPC(pc + 4));
            return block;
        }

        // Cache the rejection. A partial translation must never touch the guest.
        IR::Block rejected{location};
        rejected.SetEndLocation(A32::LocationDescriptor{location}.SetPC(pc + 4));
        rejected.SetTerminal(IR::Term::ReturnToDispatch{});
        return rejected;
    }

    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return budget; }

    // The runner guards all accesses before entry. Retrying after a store
    // could repeat a guest side effect.
    u8 MemoryRead8(u32) override { std::abort(); }
    u16 MemoryRead16(u32) override { std::abort(); }
    u32 MemoryRead32(u32) override { std::abort(); }
    u64 MemoryRead64(u32) override { std::abort(); }
    void MemoryWrite8(u32, u8) override { std::abort(); }
    void MemoryWrite16(u32, u16) override { std::abort(); }
    void MemoryWrite32(u32, u32) override { std::abort(); }
    void MemoryWrite64(u32, u64) override { std::abort(); }
    void InterpreterFallback(u32, size_t) override { std::abort(); }
    void CallSVC(u32) override { std::abort(); }
    void ExceptionRaised(u32, A32::Exception) override { std::abort(); }
};

Jit::Jit() : impl(std::make_unique<Impl>()) {}
Jit::~Jit() = default;

void Jit::MapPage(u32 virtual_address, u8* page_base) {
    const u32 index = virtual_address >> A32::UserConfig::PAGE_BITS;
    if (!impl->pages[index] && page_base) {
        impl->mapped.push_back(index);
    }
    impl->pages[index] = page_base;
}

void Jit::ClearCache() {
    impl->jit.ClearCache();
    impl->blocks.clear();
}

u32 Jit::Run(u32 pc, const u32* words, std::size_t count, u64* gpr, u32 budget, u32& next_pc, bool& taken) {
    SCOPE_EXIT {
        for (u32 index : impl->mapped) {
            impl->pages[index] = nullptr;
        }
        impl->mapped.clear();
    };
    if (!budget || !count || count > 64 || (pc & 3)) {
        return 0;
    }

    // The host cache is indexed by PC. Keep its source words bounded even
    // when Dynarmic recycles the native code buffer.
    if (impl->blocks.size() >= 8192) {
        ClearCache();
    }
    auto& jit = impl->jit;
    auto& cached = impl->blocks[pc];
    if (cached.size() != count || std::memcmp(cached.data(), words, count * sizeof(u32))) {
        if (!cached.empty()) {
            jit.InvalidateCacheRange(pc, 1);
        }
        cached.assign(words, words + count);
    }

    impl->budget = budget;
    auto& regs = jit.Regs();
    regs[15] = pc;
    regs[2] = 0;
    auto& ext = jit.ExtRegs();
    std::memcpy(ext.data(), gpr, sizeof(ext));
    jit.Run();
    if (regs[2]) {
        std::memcpy(gpr, ext.data(), sizeof(ext));
        next_pc = regs[1];
        taken = regs[0] != 0;
    }
    return regs[2];
}

}  // namespace Dynarmic::MIPS
