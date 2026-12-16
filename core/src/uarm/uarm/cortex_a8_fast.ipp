// Cortex-A8 translations use one guest instruction-cache line. The dispatcher
// checks its bytes and permissions again before entering another block.
namespace {

enum class A8FastOp { exact, integer, branch, memory, neon, vfp };

A8FastOp cortexA8FastOp(const CortexA8JitOp& op) {
    uint32_t arm = op.word;
    if (op.thumb) {
        const auto half = op.word;
        const auto second = op.second;
        if (!op.wide) {
            if (half < 0x4400 || (half & 0xf000) == 0xa000 || (half & 0xff00) == 0xb000)
                return A8FastOp::integer;
            if ((half & 0xff00) == 0x4600 && (half & 0x87) != 0x87) return A8FastOp::integer;
            if ((half & 0xff07) == 0x4700 || (half & 0xf500) == 0xb100 ||
                (half & 0xf800) == 0xe000 || ((half & 0xf000) == 0xd000 && half < 0xde00))
                return A8FastOp::branch;
            if (half >= 0x4800 && half < 0xa000) return A8FastOp::memory;
            return A8FastOp::exact;
        }
        if ((half & 0xef00) == 0xef00)
            arm = 0xf2000000 | ((half & 0x1000) << 12) | ((half & 255) << 16) | second;
        else if ((half & 0xec00) == 0xec00)
            arm = 0xe0000000 | ((half & 0xfff) << 16) | second;
        else {
            if ((half & 0xf800) == 0xf000 && (second & 0x8000) && half < 0xf380)
                return A8FastOp::branch;
            if (((half & 0xfe00) == 0xea00 || (half & 0xf800) == 0xf000 ||
                 (half & 0xff00) == 0xfa00 || (half & 0xff00) == 0xfb00) &&
                !(second & 0x8000) && ((second >> 8) & 15) != 15)
                return A8FastOp::integer;
            if (((half & 0xff80) == 0xf880 || (half & 0xfff0) == 0xf990 ||
                 (half & 0xfff0) == 0xf9b0) && (second >> 12) != 15)
                return A8FastOp::memory;
            return A8FastOp::exact;
        }
    }

    if ((arm & 0xfe000000) == 0xf2000000) {
        const auto alu = (arm >> 8) & 15;
        const auto sameLength = arm & 0xff800f10;
        if (sameLength == 0xf2000f10)
            return A8FastOp::exact;  // ARMv7 reciprocal steps round the product first.
        if ((arm & 0xfea00f90) == 0xf2a00f10)
            return A8FastOp::exact;  // Fixed-point overflow must set FPSCR.IOC.
        // Later NEON revisions add fused, maximum-number and crypto instructions.
        if (sameLength == 0xf2000c10 || sameLength == 0xf3000f10 || sameLength == 0xf3000c00)
            return A8FastOp::exact;
        if ((arm & 0xffb00010) == 0xf3b00000) {
            const unsigned group = (arm >> 16) & 3, subop = (arm >> 7) & 31;
            if ((group == 0 && (subop == 6 || subop == 7)) ||
                (group == 2 && subop >= 7 && subop <= 15) || (group == 3 && subop < 8))
                return A8FastOp::exact;
        }
        if ((arm & 0xfe800010) == 0xf2800000 && ((arm >> 20) & 3) != 3) {
            if (arm & 64) {
                if (alu == 3 || alu == 7 || alu == 11) return A8FastOp::exact;
            } else if (alu == 4 || alu == 6 ||
                       (!(arm & (1u << 24)) && (alu == 9 || alu == 11 || alu == 13)) ||
                       (alu == 14 && ((arm >> 20) & 0x13))) {
                return A8FastOp::exact;
            }
        }
        return A8FastOp::neon;
    }
    if ((arm & 0xff000e10) == 0xee000a00) {
        const unsigned opcode = ((arm >> 21) & 4) | ((arm >> 20) & 3);
        const unsigned unary = (arm >> 16) & 15;
        const bool laterVfp = opcode == 7 && (arm & 64) &&
            (unary == 2 || unary == 3 || unary == 6 || (unary == 7 && !(arm & 128)));
        return (opcode <= 4 || opcode == 7) && !laterVfp ? A8FastOp::vfp : A8FastOp::exact;
    }
    if (op.thumb) return A8FastOp::exact;

    const auto encoding = arm & 0x0fffffff;
    if ((arm & 0xfe000000) == 0xfa000000) return A8FastOp::branch;
    if (arm >> 28 == 15) return A8FastOp::exact;
    if ((encoding & 0x0e000000) == 0x0a000000 ||
        ((encoding & 0x0fffffd0) == 0x012fff10 && (encoding & 15) != 15))
        return A8FastOp::branch;
    if (arm >> 28 != 14) return A8FastOp::exact;
    const auto rd = (encoding >> 12) & 15;
    if ((encoding & 0x0d200000) == 0x05000000 && rd != 15 &&
        (!(encoding & (1 << 25)) || !(encoding & 16)))
        return A8FastOp::memory;
    if ((encoding & 0x0fb00000) == 0x03000000 && rd != 15)
        return A8FastOp::integer;
    if ((encoding & 0x0c000000) == 0 && rd != 15) {
        const auto opcode = (encoding >> 21) & 15;
        const bool immediate = encoding & (1 << 25);
        const bool mul = (encoding & 0x0fc000f0) == 0x00000090;
        if (mul || ((immediate || (encoding & 0x90) != 0x90) &&
                    (opcode < 8 || opcode > 11 || (encoding & (1 << 20)))))
            return A8FastOp::integer;
    }
    return A8FastOp::exact;
}

class CortexA8Jit final : public A32::UserCallbacks {
public:
    explicit CortexA8Jit(ArmCpu* cpu) : cpu(cpu), engine(config()) {}

    void clear() {
        engine.ClearCache();
        lines.fill({});
        interpretedHeads.fill(0);
    }

    bool run(uint32_t& elapsed, uint32_t budget) {
        auto state = cpuCortexA8JitState(cpu);
        const auto pc = state.regs[15];
        const bool thumb = state.cpsr & ARM_SR_T;
        if (state.cpsr & (ARM_SR_E | 0x0600fc00u)) return false;
        const uint32_t key = pc | uint32_t(thumb);
        const unsigned blockIndex = ((key ^ (key >> 2)) * 0x9e3779b1u) >> 19;
        const uint64_t head = (1ull << 32) | key;
        if (minimumBlockOps > 1 && interpretedHeads[blockIndex] == head) return false;
        std::array<uint32_t, 16> words;
        if (!cpuCortexA8JitLine(cpu, pc, words.data())) return false;
        const unsigned wordIndex = (pc & 63u) / 4;
        if (!thumb && wordIndex < 15 && words[wordIndex] == cortexA8DelaySubtract &&
            words[wordIndex + 1] == cortexA8DelayBranch && cpuCortexA8FoldDelay(cpu, elapsed, budget))
            return true;

        const uint32_t lineBase = pc & ~63u;
        auto& line = lines[((lineBase >> 6) * 0x9e3779b1u) >> 20];
        if (line.base != lineBase || line.words != words) {
            if (line.base != invalidLine) engine.InvalidateCacheRange(line.base, 64);
            line = {lineBase, ++lineGeneration, words};
        }
        auto& block = blocksByAddress[blockIndex];
        if (block.key != key || block.generation != line.generation) decode(block, line, pc, thumb);
        const bool fp = block.first == A8FastOp::vfp || block.first == A8FastOp::neon;
        if (!block.count || (!fp && block.count < minimumBlockOps)) {
            // The interpreter fetches and executes the current bytes even if code changes at this address.
            if (minimumBlockOps > 1) interpretedHeads[blockIndex] = head;
            return false;
        }
        if (fp && !cpuCortexA8JitFpEnabled(cpu, block.first == A8FastOp::neon)) return false;
        currentLine = &line;
        currentBlock = &block;
        std::copy_n(state.regs, 16, engine.Regs().begin());
        engine.SetCpsr(state.cpsr);
        engine.SetFpscr(fp ? *state.fpscr : 0);
        if (fp) std::copy_n(state.fpRegs, 64, engine.ExtRegs().begin());
        engine.ClearHalt(HaltReason::MemoryAbort | kInterpret);
        retired = 0;
        stopped.reset();
        // Integer instructions in these blocks use at most three issue clocks each.
        // The last instruction can carry its remaining charge into the next slice.
        if ((!fp && budget - elapsed > 3 * (block.count - 1)) ||
            cpuCortexA8JitBlockFits(cpu, block.ops.data(), block.count, elapsed, budget)) engine.Run();
        else engine.Step();
        if (stopped) {
            // Dynarmic's exception callback writes a PC past the instruction.
            // Keep the prefix that ran and resume at the rejected instruction.
            auto it = std::find_if(block.ops.begin(), block.ops.begin() + block.count,
                                   [&](const auto& op) { return op.pc == *stopped; });
            retired = std::distance(block.ops.begin(), it);
            engine.Regs()[15] = *stopped;
        }
        if (!retired) return false;

        std::copy(engine.Regs().begin(), engine.Regs().end(), state.regs);
        cpuCortexA8JitSetCpsr(cpu, engine.Cpsr());
        if (fp) {
            std::copy(engine.ExtRegs().begin(), engine.ExtRegs().end(), state.fpRegs);
            *state.fpscr = engine.Fpscr();
        }
        cpuCortexA8JitCharge(cpu, block.ops.data(), retired, elapsed, budget);
        ++blocks;
        instructions += retired;
        return true;
    }

    uint64_t blocks = 0;
    uint64_t instructions = 0;
    uint64_t clears() const { return engine.GetCompileStats().cache_clears; }

private:
    static constexpr uint32_t invalidLine = 1;
    struct Line {
        uint32_t base = invalidLine;
        uint64_t generation = 0;
        std::array<uint32_t, 16> words{};
    };
    struct Block {
        uint64_t generation = 0;
        uint32_t key = 0;
        unsigned count = 0;
        A8FastOp first = A8FastOp::exact;
        std::array<CortexA8JitOp, 32> ops;
    };

    static void decode(Block& block, const Line& line, uint32_t pc, bool thumb) {
        block.key = pc | uint32_t(thumb);
        block.generation = line.generation;
        block.count = 0;
        for (unsigned offset = pc & 63; offset < 64;) {
            auto& op = block.ops[block.count];
            const uint32_t word = line.words[offset / 4];
            const uint32_t half = thumb ? uint16_t(word >> ((offset & 2) * 8)) : word;
            const bool wide = thumb && half >= 0xe800;
            if (wide && offset == 62) break;
            const uint32_t second = !wide ? 0 : (offset & 2) ? uint16_t(line.words[offset / 4 + 1]) : word >> 16;
            op = {line.base + offset, half, second, thumb, wide};
            const auto kind = cortexA8FastOp(op);
            if (kind == A8FastOp::exact) break;
            if (!block.count) block.first = kind;
            if (kind != block.first && (kind == A8FastOp::neon || kind == A8FastOp::vfp ||
                                        block.first == A8FastOp::neon || block.first == A8FastOp::vfp)) break;
            ++block.count;
            offset += thumb && !wide ? 2 : 4;
            if (kind == A8FastOp::memory || kind == A8FastOp::branch) break;
        }
    }

    A32::UserConfig config() {
        A32::UserConfig cfg{};
        cfg.callbacks = this;
        cfg.arch_version = A32::ArchVersion::v7;
        cfg.code_cache_size = 32 << 20;
        cfg.check_halt_on_memory_access = true;
        cfg.optimizations &= ~(OptimizationFlag::BlockLinking | OptimizationFlag::ReturnStackBuffer |
                               OptimizationFlag::FastDispatch);
        return cfg;
    }

    bool PreCodeReadHook(bool, uint32_t pc, A32::IREmitter& ir) override {
        const auto& ops = currentBlock->ops;
        if (pc == ops[0].pc) stats.NoteTranslated(pc);
        const auto& last = ops[currentBlock->count - 1];
        const unsigned size = last.thumb && !last.wide ? 2 : 4;
        if (pc - ops[0].pc < last.pc - ops[0].pc + size) return true;
        ir.SetTerm(IR::Term::LinkBlock{ir.current_location});
        return false;
    }

    std::optional<uint32_t> MemoryReadCode(uint32_t pc) override {
        if ((pc & ~63u) != currentLine->base) return std::nullopt;
        return currentLine->words[(pc & 63) / 4];
    }

    template<class T, bool write>
    T memory(uint32_t address, T value = {}) {
        if (!cpuCortexA8JitMemory(cpu, address, sizeof(T), &value, write))
            engine.HaltExecution(HaltReason::MemoryAbort);
        return value;
    }

    uint8_t MemoryRead8(uint32_t a) override { return memory<uint8_t, false>(a); }
    uint16_t MemoryRead16(uint32_t a) override { return memory<uint16_t, false>(a); }
    uint32_t MemoryRead32(uint32_t a) override { return memory<uint32_t, false>(a); }
    uint64_t MemoryRead64(uint32_t a) override { return memory<uint64_t, false>(a); }
    void MemoryWrite8(uint32_t a, uint8_t v) override { memory<uint8_t, true>(a, v); }
    void MemoryWrite16(uint32_t a, uint16_t v) override { memory<uint16_t, true>(a, v); }
    void MemoryWrite32(uint32_t a, uint32_t v) override { memory<uint32_t, true>(a, v); }
    void MemoryWrite64(uint32_t a, uint64_t v) override { memory<uint64_t, true>(a, v); }

    void InterpreterFallback(uint32_t pc, size_t) override { stop(pc); }
    void ExceptionRaised(uint32_t pc, A32::Exception) override { stop(pc); }
    void CallSVC(uint32_t) override { stop(engine.Regs()[15] - (currentBlock->ops[0].thumb ? 2 : 4)); }

    void stop(uint32_t pc) {
        stopped = pc;
        engine.HaltExecution(kInterpret);
    }

    void AddTicks(uint64_t ticks) override { retired = ticks; }
    uint64_t GetTicksRemaining() override { return 1; }

    ArmCpu* cpu;
    A32::Jit engine;
    std::array<Line, 4096> lines{};
    std::array<Block, 8192> blocksByAddress{};
    std::array<uint64_t, 8192> interpretedHeads{};
    const unsigned minimumBlockOps = [] {
        const char* value = std::getenv("FROND_N900_JIT_MIN_OPS");
        return value && (value[0] == '2' || value[0] == '3') && !value[1] ? unsigned(value[0] - '0') : 1u;
    }();
    uint64_t lineGeneration = 0;
    const Line* currentLine = nullptr;
    const Block* currentBlock = nullptr;
    std::optional<uint32_t> stopped;
    unsigned retired = 0;
};

}  // namespace
