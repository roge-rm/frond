#include "dynarmic/interface/SH3/sh3.h"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <unordered_map>

#include "dynarmic/frontend/A32/a32_ir_emitter.h"
#include "sh3_decode.h"
#include "dynarmic/frontend/SH3/translate.h"
#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/ir/basic_block.h"

namespace Dynarmic::SH3 {
namespace {

struct Block {
    Jit::Words words{};
    unsigned count{};
    unsigned readMask{};
    bool operator==(const Block&) const = default;
};

struct BlockHash {
    size_t operator()(const Block& block) const {
        size_t hash = block.count ^ (block.readMask << 5);
        for (unsigned i = 0; i < block.count; ++i) hash = (hash ^ block.words[i]) * 16777619;
        return hash;
    }
};

// These blocks have their own code cache and emit IR directly, through the A32
// backend's existing register storage and dispatch. No ARM opcodes are decoded.
struct Callbacks final : A32::UserCallbacks {
    const Block* block{};
    Jit::Memory memory{};
    bool readFailed{};

    uint32_t readMemory(uint32_t address, unsigned size) {
        uint32_t value;
        if (readFailed) return 0;
        if (memory.read && memory.read(memory.context, address, size, value)) return value;
        readFailed = true;
        return 0;
    }

    bool PreCodeReadHook(bool thumb, uint32_t, A32::IREmitter& ir) override {
        if (thumb || !block) std::abort();
        const unsigned count = block->count;
        const bool delayed = count >= 2 && hasJitDelaySlot(decode(block->words[count - 2]));
        const bool conditional = !delayed && isJitConditional(decode(block->words[count - 1]));
        const unsigned body = delayed ? count - 2 : conditional ? count - 1 : count;
        for (unsigned i = 0; i < body; ++i)
            if (!Translate(ir, block->words[i], i, (block->readMask >> i) & 1)) std::abort();
        TranslateExit(ir, block->words, count);
        ir.current_location = ir.current_location.AdvancePC(4);
        ir.SetTerm(IR::Term::ReturnToDispatch{});
        return false;
    }

    uint8_t MemoryRead8(uint32_t address) override { return uint8_t(readMemory(address, 1)); }
    uint16_t MemoryRead16(uint32_t address) override { return uint16_t(readMemory(address, 2)); }
    uint32_t MemoryRead32(uint32_t address) override { return readMemory(address, 4); }
    uint64_t MemoryRead64(uint32_t) override { std::abort(); }
    void MemoryWrite8(uint32_t, uint8_t) override { std::abort(); }
    void MemoryWrite16(uint32_t, uint16_t) override { std::abort(); }
    void MemoryWrite32(uint32_t, uint32_t) override { std::abort(); }
    void MemoryWrite64(uint32_t, uint64_t) override { std::abort(); }
    void InterpreterFallback(uint32_t, size_t) override { std::abort(); }
    void CallSVC(uint32_t) override { std::abort(); }
    void ExceptionRaised(uint32_t, A32::Exception) override { std::abort(); }
    void AddTicks(uint64_t) override {}
    uint64_t GetTicksRemaining() override { return 1; }
};

A32::UserConfig config(Callbacks& callbacks) {
    A32::UserConfig cfg;
    cfg.callbacks = &callbacks;
    cfg.code_cache_size = 16 * 1024 * 1024;
    cfg.enable_cycle_counting = false;
    return cfg;
}

}  // namespace

struct Jit::Impl {
    Callbacks callbacks;
    A32::Jit backend{config(callbacks)};
    struct BlockEntry {
        uint32_t dispatchPc;
        unsigned literalMask;
    };
    std::unordered_map<Block, BlockEntry, BlockHash> blocks;
    // Map entries stay valid until a whole-cache clear.
    std::array<const decltype(blocks)::value_type*, 1024> recent{};
};

Jit::Jit() : impl(std::make_unique<Impl>()) {}
Jit::~Jit() = default;

bool Jit::Run(const Words& words, const Literals& literals, unsigned count, std::array<uint32_t, 16>& regs,
              uint32_t& pc, uint32_t& sr, uint32_t& mach, uint32_t& macl, uint32_t& pr, uint32_t& gbr,
              unsigned readMask, Memory memory, bool* branchT) {
    if (!count || count > maxInstructions || (readMask >> count)) return false;
    Block block{words, count, readMask};
    std::fill(block.words.begin() + count, block.words.end(), 0);
    auto& cached = impl->recent[(pc >> 1) % impl->recent.size()];
    if (!cached || cached->first != block) {
        auto entry = impl->blocks.find(block);
        if (entry == impl->blocks.end()) {
            unsigned literalMask = 0;
            for (unsigned i = 0; i < count; ++i) {
                const auto op = decode(words[i]);
                if (hasJitDelaySlot(op)) {
                    if (i + 2 != count || !isJitDelaySlot(decode(words[i + 1])) || (readMask >> i))
                        return false;
                    break;
                }
                if (i + 1 == count && isJitConditional(op)) continue;
                if (!isJitBody(op)) return false;
                if (readMask & (1u << i)) {
                    if (!isRegisterLoad(op)) return false;
                } else if (isPcRelative(op) || isRegisterLoad(op)) {
                    literalMask |= 1u << i;
                }
            }
            if (impl->blocks.size() >= 8192) {
                impl->backend.ClearCache();
                impl->recent.fill(nullptr);
                impl->blocks.clear();
            }
            const auto dispatchPc = uint32_t(impl->blocks.size() * 4);
            entry = impl->blocks.emplace(block, Impl::BlockEntry{dispatchPc, literalMask}).first;
        }
        cached = &*entry;
    }
    auto& jit = impl->backend;
    auto& state = jit.ExtRegs();
    std::copy(regs.begin(), regs.end(), state.begin());
    state[16] = sr;
    state[17] = mach;
    state[18] = macl;
    state[19] = pr;
    state[20] = pc;
    state[gbrExtReg] = gbr;
    auto& dispatched = jit.Regs();
    for (unsigned bits = cached->second.literalMask; bits; bits &= bits - 1) {
        const unsigned index = std::countr_zero(bits);
        if (index < literalExtRegs)
            state[firstLiteralExtReg + index] = literals[index];
        else
            dispatched[index - literalExtRegs] = literals[index];
    }
    dispatched[15] = cached->second.dispatchPc;
    impl->callbacks.block = &cached->first;
    if (readMask) {
        impl->callbacks.memory = memory;
        impl->callbacks.readFailed = false;
    }
    jit.Step();
    impl->callbacks.block = nullptr;
    if (readMask) {
        impl->callbacks.memory = {};
        // A rejected read leaves the caller's architectural state untouched.
        if (impl->callbacks.readFailed) return false;
    }
    std::copy_n(state.begin(), regs.size(), regs.begin());
    sr = state[16];
    mach = state[17];
    macl = state[18];
    pr = state[19];
    pc = state[20];
    gbr = state[gbrExtReg];
    if (branchT) *branchT = dispatched[branchTReg] != 0;
    return true;
}

}  // namespace Dynarmic::SH3
