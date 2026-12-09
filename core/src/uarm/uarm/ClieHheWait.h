#ifndef FROND_CLIE_HHE_WAIT_H
#define FROND_CLIE_HHE_WAIT_H

#include <algorithm>
#include <array>

#include "CPU.h"
#include "clie_hhe_import.h"
#include "mem.h"
#include "soc_HHE.h"

namespace clieHheWait {

constexpr uint32_t wfi = 0x20044bdc;
constexpr uint32_t timerDrain = 0x20006214, timerDelay = 0x20006224;
constexpr uint32_t uartDrain = 0x20e54500;
constexpr uint32_t timerDrainFor(clieHheFirmware::Model model) {
    return model == clieHheFirmware::Model::th55 ? 0x20006304 :
           model == clieHheFirmware::Model::vz90 ? 0x200065c0 : timerDrain;
}
constexpr uint32_t timerDelayFor(clieHheFirmware::Model model) {
    return model == clieHheFirmware::Model::th55 ? 0x20006314 :
           model == clieHheFirmware::Model::vz90 ? 0x200065d0 : timerDelay;
}
constexpr uint32_t uartDrainFor(clieHheFirmware::Model model) {
    return (model == clieHheFirmware::Model::th55 || model == clieHheFirmware::Model::vz90) ? UINT32_MAX :
           model == clieHheFirmware::Model::ux40 ? 0x20e226fc : uartDrain;
}
constexpr std::array<uint32_t, 3> timerDrainWords{0xe596000c, 0xe1500005, 0x8afffffc};
constexpr std::array<uint32_t, 5> timerDelayWords{0xe596000c, 0xe1500001, 0x8a000001, 0xe1500005, 0x2afffffa};
constexpr std::array<uint32_t, 3> uartDrainWords{0xe5940018, 0xe3100008, 0x1afffffc};
constexpr std::array<uint32_t, 1> wfiWords{0xee070f90};

// Keep the board on the old clock through the instruction that changed it.
struct BoardClock {
    HheSoc& soc;
    const bool defer;
    const bool batchUart = false;
    uint32_t boardHz = soc.cpuHz(), hz = boardHz;
    uint32_t runLimit = UINT32_MAX;
    uint32_t multiplierNum = 1, multiplierDen = 1;
    bool followBoard = true;
    uint64_t fraction = 0, elapsed = 0;
    uint64_t pending = 0, deadline = 0;
    ArmExactRun* run = nullptr;
    uint32_t synced = 0;
    bool irqDirty = true;
    bool busTouched = false;

    static constexpr uint64_t secondNs = 1000000000;

    void updateRate() {
        boardHz = soc.cpuHz();
        const uint32_t next = followBoard
            ? uint32_t(std::min<uint64_t>(runLimit, uint64_t(boardHz) * multiplierNum / multiplierDen))
            : runLimit;
        if (next != hz) {
            fraction = fraction * next / hz;
            hz = next;
        }
    }

    void setRate(uint32_t limit, bool follow, uint32_t num, uint32_t den) {
        if (runLimit == limit && followBoard == follow && multiplierNum == num && multiplierDen == den)
            return;
        sync();
        runLimit = limit;
        followBoard = follow;
        multiplierNum = num;
        multiplierDen = den;
        deadline = 0;
        updateRate();
    }

    uint64_t cyclesTo(uint64_t ns) const {
        return ns ? (ns * hz - fraction + secondNs - 1) / secondNs : 1;
    }

    uint64_t nsAfter(uint64_t cycles) const { return (fraction + cycles * secondNs) / hz; }

    // A zero board deadline needs one charge per instruction.
    uint64_t eventCycles() {
        if (!deadline) deadline = cyclesTo(soc.idleAdvanceLimitNs(batchUart));
        return deadline - pending;
    }

    void sync() {
        if (!pending) return;
        fraction += pending * secondNs;
        const uint64_t ns = fraction / hz;
        fraction %= hz;
        soc.advance(ns);
        irqDirty = true;
        elapsed += ns;
        pending = deadline = 0;
        if (boardHz != soc.cpuHz()) updateRate();
    }

    void advance(uint64_t cycles) {
        const auto remaining = defer ? eventCycles() : 0;
        pending += cycles;
        if (cycles >= remaining || boardHz != soc.cpuHz()) sync();
    }

    static void beforeBus(void* context) {
        auto& clock = *static_cast<BoardClock*>(context);
        if (clock.run) {
            if (clock.run->stopAfter) return;
            clock.run->stopAfter = true;
            clock.synced = clock.run->accBefore;
            clock.pending += clock.synced;
        }
        clock.sync();
        clock.deadline = 0;
        clock.irqDirty = clock.busTouched = true;
    }
};

template <size_t n>
bool matches(ArmCpu* cpu, ArmMem* mem, uint32_t pc, const std::array<uint32_t, n>& words) {
    for (const auto expected : words) {
        uint32_t word, pa, backing, dataPa;
        bool cached;
        if (!cpuArm920ExactPeekFetch(cpu, pc, &word, &pa) || word != expected ||
            !memIsMemory(mem, pa, 4) || !memAccess<4, false>(mem, pa, &backing) || backing != expected)
            return false;
        if (cpuArm920ExactPeekRead(cpu, pc, &dataPa, &word, &cached) && cached && word != expected)
            return false;
        pc += 4;
    }
    return true;
}

inline uint64_t idleCycles(clieHheFirmware::Model model, ArmCpu* cpu, ArmMem* mem,
                           const ArmCpuStepView& view, BoardClock& clock, uint64_t left) {
    const uint32_t waitPc = model == clieHheFirmware::Model::th55 ? 0x20043018 :
                            model == clieHheFirmware::Model::ux40 ? 0x20044bf8 :
                            model == clieHheFirmware::Model::vz90 ? 0x20049ba0 : wfi;
    if (view.regs[15] != waitPc + 4 || !*view.waiting ||
        *view.t || *view.waitingIrqs || *view.waitingFiqs)
        return 1;
    const auto cycles = std::min(left, clock.eventCycles());
    return cycles > 1 && matches(cpu, mem, waitPc, wfiWords) ? cycles : 1;
}

inline uint32_t compareFlags(uint32_t a, uint32_t b) {
    const uint32_t difference = a - b;
    return (difference & ARM_SR_N) | (difference == 0 ? ARM_SR_Z : 0) | (a >= b ? ARM_SR_C : 0) |
           ((((a ^ b) & (a ^ difference)) >> 31) << 28);
}

// HALDelay uses two timer passes around a possible wrap. The serial driver waits for
// TX busy to clear. Leave any partial pass or pass that exits to the interpreter.
inline uint32_t pollCycles(clieHheFirmware::Model model, ArmCpu* cpu, ArmMem* mem,
                           const ArmCpuStepView& view, BoardClock& clock, uint32_t left) {
    const uint32_t pc = view.regs[15];
    const bool uart = pc == uartDrainFor(model);
    const bool timerWrap = pc == timerDrainFor(model);
    if ((!uart && !timerWrap && pc != timerDelayFor(model)) ||
        *view.t || *view.waiting || *view.waitingIrqs || *view.waitingFiqs)
        return 0;
    const unsigned width = uart || timerWrap ? 3 : 5;
    if (left < 2 * width) return 0;

    const uint32_t va = uart ? view.regs[4] + 0x18 : view.regs[6] + 0xc;
    uint32_t pa, unused;
    bool cached;
    if (!cpuArm920ExactPeekRead(cpu, va, &pa, &unused, &cached) || cached) return 0;
    if (uart ? (pa < 0x80060018 || pa > 0x80090018 || (pa & 0xffff) != 0x18) : pa != 0x8001000c)
        return 0;
    if (!(uart ? matches(cpu, mem, pc, uartDrainWords)
               : timerWrap ? matches(cpu, mem, pc, timerDrainWords) : matches(cpu, mem, pc, timerDelayWords)))
        return 0;

    clock.sync();
    if (clock.soc.irq()) return 0;
    const auto budget = std::min<uint64_t>(left, clock.cyclesTo(clock.soc.idleAdvanceLimitNs(true)));
    uint32_t passes = uint32_t(budget / width);
    if (passes < 2) return 0;

    uint32_t value, nzcv;
    if (uart) {
        value = clock.soc.uartFlags((pa >> 16) - 0x8006);
        if (!(value & 8)) return 0;
        // TST r0,#8 has no rotate, so C and V keep their values.
        nzcv = *view.flags & (ARM_SR_C | ARM_SR_V);
    } else {
        // The load is the first instruction of each pass. Stop before the count
        // wraps or the comparison exits, so the passes that stay are consecutive.
        const auto countAt = [&](uint32_t pass) { return clock.soc.timerCountAfter(clock.nsAfter(pass * width)); };
        const auto stays = [&](uint64_t value) {
            return value <= UINT32_MAX &&
                   (timerWrap ? value > view.regs[5] : value >= view.regs[5] && value <= view.regs[1]);
        };
        if (!stays(countAt(0))) return 0;
        if (!stays(countAt(passes - 1))) {
            uint32_t low = 1, high = passes - 1;
            while (low < high) {
                const auto middle = low + (high - low) / 2;
                if (stays(countAt(middle))) low = middle + 1;
                else high = middle;
            }
            passes = low;
        }
        if (passes < 2) return 0;
        value = uint32_t(countAt(passes - 1));
        nzcv = compareFlags(value, view.regs[5]);
    }

    const uint32_t cycles = passes * width;
    if (!cpuArm926CommitExactPoll(cpu, cycles, pc + (width - 1) * 4, value, nzcv)) return 0;
    clock.pending = cycles;
    clock.sync();
    return cycles;
}

}  // namespace clieHheWait

#endif
