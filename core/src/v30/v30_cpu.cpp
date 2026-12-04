#include "v30_cpu.h"
#include "v30_cost.h"
#include <algorithm>

namespace v30 {
uint16_t Bus::read16(uint32_t a) {
    unsigned lo = read8(a);
    return lo | (read8((a + 1) & 0xfffff) << 8);
}

void Bus::write16(uint32_t a, uint16_t v) {
    write8(a, v);
    write8((a + 1) & 0xfffff, v >> 8);
}

uint16_t Bus::in16(uint16_t p) {
    unsigned lo = in8(p);
    return lo | (in8(p + 1) << 8);
}

void Bus::out16(uint16_t p, uint16_t v) {
    out8(p, v);
    out8(p + 1, v >> 8);
}

Cpu::Cpu(Bus& b, bool fast) : bus(b) {
    if (fast) blocks = std::make_unique<std::array<Block, 2048>>();
    reset();
}

void Cpu::reset() {
    r.fill(0); s.fill(0); s[CS] = 0xffff;
    ip = start = 0; flags = 0xf002; shadow = none; irqVector = -1;
    halted = polling = nmiPending = false; flush();
    lastClocks = repeatClocks = 0;
    retired = 0;
}

void Cpu::flush() { queue = 0; queueSize = 0; prefetchCredit = 0; }

void Cpu::seedQueue(const uint8_t* bytes, unsigned size) {
    prefetchCredit = 0;
    queueSize = std::min(size, 6u);
    queue = 0;
    for (unsigned i = 0; i < queueSize; ++i) queue |= uint64_t(bytes[i]) << (8 * i);
}

uint8_t Cpu::fetch() {
    // nuV30 queue-limit capture: a word fetch starts with at least two slots free.
    // After an odd redirect the first transfer supplies just the high byte lane.
    while (queueSize <= 4) {
        uint16_t off = ip + queueSize;
        const unsigned address = ((s[CS] << 4) + off) & 0xfffff;
        fetchClocks += cost::busCycle + bus.waitStates(false);
        if (off & 1) {
            queue |= uint64_t(bus.read8(address)) << (8 * queueSize);
            ++queueSize;
        } else {
            queue |= uint64_t(bus.read16(address)) << (8 * queueSize);
            queueSize += 2;
        }
    }
    const uint8_t value = queue;
    queue >>= 8;
    --queueSize; ++ip;
    return value;
}

uint16_t Cpu::fetch16() {
    unsigned lo = fetch();
    return lo | (fetch() << 8);
}

unsigned Cpu::reg(unsigned i, bool w) const {
    return w ? r[i] : (r[i & 3] >> (i & 4 ? 8 : 0)) & 255;
}

void Cpu::setReg(unsigned i, bool w, unsigned v) {
    if (w) r[i] = v;
    else {
        unsigned shift = i & 4 ? 8 : 0;
        r[i & 3] = (r[i & 3] & ~(255u << shift)) | ((v & 255) << shift);
    }
}

Operand Cpu::decode(uint8_t m) {
    unsigned i = m & 7, mod = m >> 6;
    if (mod == 3) return {true, i, 0, 0};
    uint16_t off = 0;
    unsigned seg = DS;
    switch (i) {
        case 0: off = r[BX] + r[SI]; break;
        case 1: off = r[BX] + r[DI]; break;
        case 2: off = r[BP] + r[SI]; seg = SS; break;
        case 3: off = r[BP] + r[DI]; seg = SS; break;
        case 4: off = r[SI]; break;
        case 5: off = r[DI]; break;
        case 6: if (mod) {off = r[BP]; seg = SS; } else off = fetch16(); break;
        case 7: off = r[BX]; break;
    }
    if (mod == 1) off += int8_t(fetch());
    if (mod == 2) off += fetch16();
    return {false, i, off, overrideSeg<0 ? seg : unsigned(overrideSeg)};
}

unsigned Cpu::input(uint16_t port, bool word) {
    dataTransfer(word && (port & 1), true);
    if (!word) return bus.in8(port);
    if (!(port & 1)) return bus.in16(port);
    unsigned lo = bus.in8(port);
    return lo | (bus.in8(uint16_t(port + 1)) << 8);
}

void Cpu::output(uint16_t port, bool word, unsigned value) {
    dataTransfer(word && (port & 1), true);
    if (!word) {
        bus.out8(port, value);
    } else if (!(port & 1)) {
        bus.out16(port, value);
    } else {
        bus.out8(port, value);
        bus.out8(uint16_t(port + 1), value >> 8);
    }
}

bool Cpu::interruptPending() const {
    return (nmiPending && shadow != segmentLoad) ||
           (shadow == none && irqVector >= 0 && (flags & IF));
}

unsigned Cpu::instructionClocks() const {
    // The timings assume prefetched bytes. Refill can use idle bus time from
    // the preceding instruction, since one aligned transfer supplies two bytes.
    const unsigned fetch = fetchClocks - std::min(fetchClocks, prefetchCredit);
    return std::max(coreClocks + prefixClocks + extraClocks, fetch + dataClocks);
}

void Cpu::usePrefetchClocks(unsigned clocks) {
    // Keep up to one pending fetch's worth of bus time while the queue is live.
    const unsigned capacity = cost::busCycle + 1;
    const unsigned spent = fetchClocks + dataClocks;
    prefetchCredit = queueSize ? std::min(capacity, prefetchCredit + clocks - spent) : 0;
}

void Cpu::dataTransfer(bool split, bool io) {
    const unsigned wait = bus.waitStates(io);
    dataClocks += (cost::busCycle + wait) * (1 + unsigned(split));
    extraClocks += wait + (split ? cost::busCycle + wait : 0);
}

void Cpu::finishRepeatIteration() {
    const unsigned clocks = instructionClocks();
    if (bus.advanceRepeat(*this, clocks)) {
        usePrefetchClocks(clocks);
        repeatClocks += clocks;
        coreClocks = prefixClocks = extraClocks = fetchClocks = dataClocks = 0;
    }
}

unsigned Cpu::mem(unsigned seg, uint16_t off, bool word) {
    unsigned a = ((s[seg] << 4) + off) & 0xfffff;
    dataTransfer(word && (a & 1), false);
    if (!word) return bus.read8(a);
    if (!(a & 1)) return bus.read16(a);
    unsigned lo = bus.read8(a);
    return lo | (bus.read8(((s[seg] << 4) + uint16_t(off + 1)) & 0xfffff) << 8);
}

void Cpu::store(unsigned seg, uint16_t off, bool word, unsigned v) {
    unsigned a = ((s[seg] << 4) + off) & 0xfffff;
    dataTransfer(word && (a & 1), false);
    if (!word) bus.write8(a, v);
    else if (!(a & 1)) bus.write16(a, v);
    else { bus.write8(a, v); bus.write8(((s[seg] << 4) + uint16_t(off + 1)) & 0xfffff, v >> 8); }
}

unsigned Cpu::get(Operand o, bool w) { return o.reg ? reg(o.index, w) : mem(o.segment, o.offset, w); }

void Cpu::put(Operand o, bool w, unsigned v) {
    if (o.reg) setReg(o.index, w, v); else store(o.segment, o.offset, w, v);
}

void Cpu::push(uint16_t value) {
    r[SP] -= 2;
    store(SS, r[SP], true, value);
}

uint16_t Cpu::pop() {
    auto value = mem(SS, r[SP], true);
    r[SP] += 2;
    return value;
}

void Cpu::flag(unsigned mask, bool on) { if (on) flags |= mask; else flags &= ~mask; }

void Cpu::szp(unsigned v, bool w) {
    flag(ZF, (v & (w ? 65535 : 255)) == 0); flag(SF, v & (w ? 32768 : 128));
    flag(PF, !__builtin_parity(v & 255));
}

unsigned Cpu::alu(unsigned op, unsigned a, unsigned b, bool w) {
    unsigned mask = w ? 65535 : 255, sign = (mask + 1) / 2, carry = (flags & CF) != 0;
    unsigned v = 0;
    switch (op) {
        case 0: v = a + b; break;
        case 1: v = a | b; break;
        case 2: v = a + b + carry; break;
        case 3: v = a - b - carry; break;
        case 4: v = a & b; break;
        case 5: case 7: v = a - b; break;
        case 6: v = a ^ b; break;
    }
    bool arithmetic = op != 1 && op != 4 && op != 6;
    bool sub = op == 3 || op == 5 || op == 7;
    flag(CF, arithmetic && v > mask);
    flag(AF, arithmetic && ((v ^ a ^ b) & 16));
    flag(OF, arithmetic && ((a ^ v) & (sub ? (a ^ b) : ~(a ^ b)) & sign));
    szp(v, w);
    return v & mask;
}

void Cpu::interrupt(unsigned vector, unsigned clocks) {
    coreClocks += clocks;
    dataTransfer(false, false);
    dataTransfer(false, false);
    // The V30 reads both IVT words before pushing the return frame.
    auto offset = bus.read16(vector * 4);
    auto segment = bus.read16(vector * 4 + 2);
    push(flags);
    flags &= ~(IF | TF);
    push(s[CS]);
    push(polling ? start : ip);
    polling = false;
    ip = offset;
    s[CS] = segment;
    flush();
    halted = false;
    shadow = none;
}

Result Cpu::step() {
    coreClocks = prefixClocks = extraClocks = fetchClocks = dataClocks = repeatClocks = lastClocks = 0;
    if (nmiPending && shadow != segmentLoad) {
        nmiPending = false;
        interrupt(2);
        lastClocks = instructionClocks();
        return Result::ok;
    }
    if (irqVector >= 0) {
        // A masked INT releases HALT without taking its vector.
        halted = false;
        if (shadow == none && (flags & IF)) {
            unsigned vector = irqVector;
            irqVector = -1;
            bus.acknowledgeIrq(vector);
            interrupt(vector, cost::irq);
            lastClocks = instructionClocks();
            return Result::ok;
        }
    }
    if (halted) return Result::halted;
    if (polling) {
        if (bus.busy()) {
            lastClocks = cost::poll;
            return Result::poll;
        }
        polling = false;
        if (flags & TF) interrupt(1);
        lastClocks = instructionClocks();
        return Result::ok;
    }
    shadow = none;
    start = ip;
    overrideSeg = -1;
    bool trap = flags & TF;
    uint8_t repeat = 0;
    do {
        uint8_t op = fetch();
        if ((op & 0xe7) == 0x26) overrideSeg = (op >> 3) & 3;
        else if (op == 0x64 || op == 0x65 || op == 0xf2 || op == 0xf3) repeat = op;
        else if (op != 0xf0 && op != 0xf1) {
            coreClocks = cost::base[op];
            ++retired;
            Result result = execute(op, repeat);
            if (trap && (flags & TF) && (shadow == none || shadow == irqOnly) && result == Result::ok) interrupt(1);
            const unsigned clocks = instructionClocks();
            usePrefetchClocks(clocks);
            lastClocks = repeatClocks + clocks;
            return result;
        }
        prefixClocks += cost::prefix;
    } while (ip != start);
    return Result::unsupported;
}
}
