#include "MipsCpu.h"

#include <algorithm>

void MipsCpu::issue(uint32_t op) {
    auto& c = cost;
    const auto& t = config.core == 4130 ? vr4130Timing : config.core >= 4120 ? vr4120Timing : vr4110Timing;
    unsigned m = op >> 26, rs = op >> 21 & 31, rt = op >> 16 & 31, rd = op >> 11 & 31, f = op & 63;
    if (config.core == 4130 && (m == 16 || (m >= 32 && m <= 47))) {
        bool load = m >= 32 && m <= 39;
        bool store = m >= 40 && m <= 46;
        bool move = m == 16 && (rs == 4 || rs == 5);
        unsigned inputs = (m == 16 ? 0u : 1u << rs) |
                          (move || store || m == 34 || m == 38 ? 1u << rt : 0u);
        inputs &= ~1u;
        // Consecutive loads to the same register wait for writeback.
        bool stall = ((inputs >> c.load) & 1) || (load && rt && rt == c.load && bus.costs);
        c.cycles += stall ? 2 : ((inputs >> c.previousLoad & 1) || (c.store && load));
        if (store && bus.costs && be300ForwardStore(op, c.load)) --c.cycles;
        if (move && (rd == 12 || rd == 16)) ++c.cycles;
        c.pair = false;
        c.pairPc = pc + 4;
        c.pairDest = rt;
        c.previousLoad = stall ? 0 : c.load;
        c.load = (load || (m == 16 && rs < 2)) ? rt : 0;
        c.store = store;
        return;
    }
    bool load = m == 26 || m == 27 || (m >= 32 && m <= 39) || m == 48 || m == 52 || m == 55;
    bool store = (m >= 40 && m <= 46) || m == 56 || m == 60 || m == 63;
    bool useRs = m != 2 && m != 3 && m != 15 && m != 16 && m != 29;
    bool useRt = (!m && f != 8 && f != 9 && (f < 16 || f > 19)) || store ||
                 m == 4 || m == 5 || m == 20 || m == 21 || m == 26 || m == 27 ||
                 m == 34 || m == 38 || (m == 16 && (rs == 4 || rs == 5));
    auto uses = [&](unsigned reg) {
        return reg && ((useRs && rs == reg) || (useRt && rt == reg));
    };
    if (config.core == 4130) {
        // Model independent integer pairs in one fetch group. DC2 adds a load stall.
        bool alu = (m >= 8 && m <= 15) || m == 24 || m == 25 ||
                   (!m && (f < 8 || (f >= 32 && f <= 39) || (f >= 42 && f <= 47)));
        unsigned dest = m ? rt : rd;
        bool paired = c.pair && pc == c.pairPc && alu && !uses(c.pairDest) &&
                      (!dest || dest != c.pairDest) && !uses(c.previousLoad);
        if (paired) --c.cycles;
        c.pair = !paired && alu && !delay && !uncached && !(pc & 5);
        c.pairPc = pc + 4;
        c.pairDest = dest;
        if (uses(c.load)) c.cycles += 2;
        else if (uses(c.previousLoad) || (c.store && load)) ++c.cycles;
        c.previousLoad = paired || uses(c.load) ? 0 : c.load;
    } else if (uses(c.load) || (c.store && load)) ++c.cycles;
    c.store = store;
    c.load = load || (m == 16 && rs < 2) ? rt : 0;
    if (m == 16 && (rs == 4 || rs == 5) && (rd == 12 || rd == 16)) ++c.cycles;
    if (m) return;
    bool mac = f == 40 || f == 41;
    if (mac || (f >= 16 && f <= 19) || (f >= 24 && f <= 31)) {
        // On the BE-300 a MULT result can be read immediately, but after
        // reading it the next MULT starts at least four clocks after the first.
        if (bus.costs && (f == 24 || f == 25) && c.accumulateReady > c.mdReady)
            c.cycles = std::max(c.cycles, c.mdReady + 3);
        c.cycles = std::max(c.cycles, mac ? c.accumulateReady : c.mdReady);
        if (f == 16 || f == 18) {
            c.load = rd;
            c.accumulateReady = c.cycles + t.afterMove + 1;
        } else {
            unsigned hazard[] = {t.mult, t.div, t.dmult, t.ddiv};
            if (bus.costs) hazard[0] = bus.costs->multiply;
            unsigned wait = f >= 24 && !mac ? hazard[(f - 24) / 2] : 0;
            c.mdReady = c.accumulateReady = c.cycles + wait + 1;
        }
    }
}

void MipsCpu::predict(bool taken, uint32_t destination) {
    auto& c = cost;
    const auto& t = config.core == 4130 ? vr4130Timing : config.core >= 4120 ? vr4120Timing : vr4110Timing;
    if (pc & 1) {
        cost.cycles += t.compactTaken;
        return;
    }
    if (taken && bus.costs) c.cycles += bus.costs->redirect(pc, destination);
    unsigned count = (cp0.reg[16] & (1 << 16)) ? 0 : config.branchEntries;
    unsigned i = 0;
    while (i < count && (!c.history[i].valid || c.history[i].pc != pc)) ++i;
    if (!taken) {
        if (i < count) {
            c.cycles += t.taken;
        }
        return;
    }
    if (i == count || c.history[i].target != destination) c.cycles += t.taken - 1;
    if (!count) return;
    if (i == count) --i;
    for (; i; --i) c.history[i] = c.history[i - 1];
    c.history[0] = {pc, destination, true};
}

void MipsCpu::access(MipsBus::Access kind, uint32_t va, uint32_t pa, unsigned bytes, int action) {
    if (action < 0 && uncached) {
        cost.cycles += bus.waitCycles(kind, pa, bytes);
        if (auto x = bus.costs)
            cost.cycles += kind == MipsBus::Write ? x->write(pa, bytes) : x->read(pa, bytes);
        return;
    }
    bool data = kind != MipsBus::Fetch;
    unsigned size = 1024 * (data ? config.dataKiB : config.instructionKiB);
    unsigned line = (cp0.reg[16] & (data ? 16 : 32)) ? 32 : 16;
    constexpr unsigned valid = 512, dirty = 128, mask = ~1023u, lock = 32, lru = 16;
    bool two = config.core == 4130;
    auto tags = data ? cost.data : cost.instruction;
    unsigned span = size / (two ? 2 : 1);
    unsigned shift = line == 32 ? 5 : 4;
    unsigned index = (va & (span - 1)) >> shift;
    cost.recent.invalidate(data, index, shift);
    auto first = tags + index;
    unsigned stride = span >> shift;
    auto matches = [&](unsigned value) {
        return (value & valid) && (value & mask) == (pa & mask);
    };
    unsigned way = 0;
    if (two) {
        if (action >= 0 && action <= 2) way = va >> 31;
        else {
            if (matches(first[stride])) way = 1;
            else if (!matches(*first)) {
                way = (*first & valid) ? ((first[stride] & valid) ? !!(*first & lru) : 1) : 0;
                if (first[way * stride] & lock) way ^= 1;
                if (first[way * stride] & lock) {
                    if (action < 0) cost.cycles += bus.waitCycles(kind, pa, bytes);
                    return;
                }
            }
        }
    }
    auto& tag = first[way * stride];
    bool hit = matches(tag);
    auto touch = [&] {
        if (!two) return;
        for (unsigned i : {0u, stride}) first[i] = (first[i] & ~lru) | (way ? 0 : lru);
    };
    auto writeback = [&] {
        if ((tag & valid) && (!data || (tag & dirty))) {
            cost.cycles += bus.waitCycles(MipsBus::Write, (tag & mask) | (va & 1023 & ~(line - 1)), line);
            if (data && bus.costs) cost.cycles += bus.costs->eviction(kind, bytes);
            tag &= ~dirty;
        }
    };
    switch (action) {
        case 0:
            if (bus.costs) cost.cycles += bus.costs->indexInvalidate;
            if (data) writeback();
            tag = 0;
            return;
        case 1:
            cp0.reg[28] = tag | (two && data && (tag & valid) ? 256 : 0);
            return;
        case 2:
            tag = cp0.reg[28] & (two ? mask | valid | lock | lru | (data ? dirty : 0)
                                     : (data ? ~127u : ~511u));
            if (two) first[(1 - way) * stride] = (first[(1 - way) * stride] & ~lru) | (tag & lru);
            return;
        case 3:
            if (data) {
                if (!hit) writeback();
                tag = (pa & mask) | valid | dirty | (hit && two ? tag & lock : 0);
                touch();
            }
            return;
        case 4: if (hit) tag = 0; return;
        case 5:
            if (data) {
                if (hit) { writeback(); tag = 0; }
                return;
            }
            hit = false;
            break;
        case 6: if (hit) writeback(); return;
        case 7: if (!two) return; break;
    }
    if (!hit) {
        if (data) writeback();
        cost.cycles += bus.waitCycles(data ? MipsBus::Read : kind, pa & ~(line - 1), line);
        if (auto x = bus.costs) cost.cycles += x->refill(kind, pa & ~(line - 1), line, cp0.reg[16]);
        tag = (pa & mask) | valid;
    }
    touch();
    if (action == 7) tag |= lock;
    if (kind == MipsBus::Write) tag |= dirty;
}
