#include "MipsCpu.h"

namespace {
// Hash bits 13 to 24. Entries masking any of those bits stay in every search.
unsigned tlbBucket(uint64_t address) {
    return ((address >> 13) ^ (address >> 19)) & 63;
}

constexpr unsigned IE = 1, EXL = 2, ERL = 4, BEV = 0x400000, SR = 0x100000;
constexpr unsigned exceptionCode[] = {0, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 0, 1, 2, 3, 23};
constexpr uint32_t writable[] = {
    31, 0, 0xfffffff, 0xfffffff, 0xfe000000, 0x7f800, 31, 0,
    0, ~0u, 0xfffff8ff, ~0u, 0x1057ffff, 0x300, ~0u, 0,
    0, 0, 0xfffffffb, 15, 0, 0, 0, 0,
    0, 0, 0xff, 0, 0xffffffc0, 0, ~0u, 0
};
}

void MipsCpu::flushTranslations() {
    for (auto& bits : tlbBuckets) bits = 0;
    unindexed = ~0u;
    clearSoftTranslations();
}

void MipsCpu::clearSoftTranslations() {
    softPresent = 0;
    dispatchCache.changed = true;
    ++cp0.decodeEpoch;
    linked = false;
}

// Config.IC reports 16 KiB. EC encodes PClock/2 as 1, other divisors directly.
void MipsCpu::syncVr4131Config(unsigned vtDiv) {
    if (config.chip != MipsChip::VR4131) return;
    unsigned ec = vtDiv == 2 ? 1 : vtDiv;
    cp0.reg[16] = (cp0.reg[16] & ~0x70000e00u) | (ec << 28) | (4u << 9);
}

void MipsCpu::reset(Reset kind, bool mips16) {
    if (kind == Cold) {
        cp0 = {};
        cost = {};
        retired = jitInstructions = 0;
        pclockHz = config.pclockHz;
        constexpr uint8_t revisions[] = {0, 0x10, 0x50, 0x60, 0x70, 0x80, 0x50, 0x70};
        cp0.reg[15] = 0xc00 | revisions[unsigned(config.chip)];
        cp0.reg[16] = (config.core >= 4120 ? 0x25b00 : 0x24000) | (mips16 << 20);
        syncVr4131Config(3);  // Initial divider before the PMU latches a new value.
        if (config.chip == MipsChip::VR4181A) cp0.reg[16] |= 0x30;
        cp0.reg[1] = 31;
    }
    for (auto& entry : cost.history) entry = {};
    cost.pair = false; cost.previousLoad = 0; cost.load = 0; cost.store = false;
    cost.mdReady = cost.accumulateReady = cost.cycles;
    cp0.reg[30] = int32_t(delay ? branchPc : pc);
    cp0.reg[12] |= BEV | ERL | (kind == Cold ? 0 : SR);
    if (kind != Nmi) cp0.reg[18] &= ~3u;
    cp0.power = Running;
    pc = 0xbfc00000;
    delay = false;
    flushTranslations();
}

bool MipsCpu::kernel() const {
    const unsigned status = cp0.reg[12];
    return (status & (ERL | EXL)) || !(status & 24);
}

void MipsCpu::pending() {
    cp0.reg[13] = (cp0.reg[13] & ~0xfc00u) | (cp0.external << 8) | (cp0.timer << 15);
    if (cp0.power == Suspend && config.chip == MipsChip::VR4131 &&
        !(cp0.reg[12] & cp0.reg[13] & 0xff00)) return;
    if ((cp0.reg[13] & 0xff00) && cp0.power != Hibernate) cp0.power = Running;
}

void MipsCpu::setInterrupt(unsigned line, bool high) {
    if (line < 2 || line > 7) return;
    cp0.external = (cp0.external & ~(1u << line)) | (unsigned(high) << line);
    pending();
}

void MipsCpu::advanceMasterOut(uint32_t ticks) {
    if (cp0.power == Hibernate) return;
    uint32_t distance = cp0.reg[11] - cp0.reg[9];
    cp0.reg[9] = uint32_t(cp0.reg[9] + ticks);
    if (distance && distance <= ticks) {
        cp0.timer = true;
        pending();
    }
}

bool MipsCpu::extended() const {
    return cp0.reg[12] & (kernel() ? 128 : (cp0.reg[12] & 8) ? 64 : 32);
}

int MipsCpu::probe(uint64_t address) const {
    const uint64_t vpnMask = extended() ? 0xc00000fffffff800ULL : 0xfffff800ULL;
    // Resolve overlaps and even invalid matches in TLB slot order.
    uint32_t candidates = tlbBuckets[tlbBucket(address)] | unindexed;
    for (; candidates; candidates &= candidates - 1) {
        unsigned i = __builtin_ctz(candidates);
        const Entry& e = cp0.tlb[i];
        if (((address ^ e.hi) & vpnMask & ~uint64_t(e.mask)) || !e.present) continue;
        if ((e.lo[0] & e.lo[1] & 1) || uint8_t(e.hi) == uint8_t(cp0.reg[10])) return i;
    }
    return -1;
}

int MipsCpu::fillTranslation(uint64_t address) {
    const uint64_t page = address >> 10;
    auto& c = soft[page & 63];
    const auto bit = uint64_t(1) << (page & 63);
    const uint8_t asid = cp0.reg[10];
    int index = probe(address);
    if (index >= 0) {
        const Entry& e = cp0.tlb[index];
        const unsigned size = ((e.mask | 2047) + 1) / 2;
        const unsigned lo = e.lo[!!(address & size)];
        // EntryLo bit 6 is physical bit 10 on the VR4100 series.
        // Preserve maps already used in this grant. A carried map must
        // refill the soft slot on its first access after an eviction.
        if (softPresent & bit) {
            auto& m = dispatchCache.maps[DispatchMap::slot(page)];
            if (m.page == c.page) {
                if (m.grant == dispatchCache.grant) dispatchCache.changed = true;
                else m.page = ~0u;
            }
        }
        softPresent = (lo & 2) ? softPresent | bit : softPresent & ~bit;
        c = {page, ((lo << 4) & ~(size - 1)) | (uint32_t(address) & (size - 1) & ~1023u),
             asid, bool(lo & 2), bool(lo & 4), ((lo >> 3) & 7) == 2};
    }
    return index;
}

MipsCpu::Fault MipsCpu::translate(uint64_t address, bool store, uint32_t& pa) {
    const bool wide = extended();
    uncached = true;
    if (!wide) address = uint32_t(address);
    faultAddress = wide ? address : uint64_t(int32_t(address));
    if (wide && address != uint64_t(int32_t(address))) {
        unsigned region = address >> 62;
        if (region == 2 && kernel() && !(address & 0x07ffffff00000000ULL)) {
            uncached = ((address >> 59) & 7) == 2;
            pa = address;
            return Ok;
        }
        if ((address & 0x3fffff0000000000ULL) || (!kernel() && region &&
             (region != 1 || (cp0.reg[12] & 24) != 8))) {
            badAddress = address;
            return store ? StoreAddress : LoadAddress;
        }
    } else if (address & 0x80000000) {
        if (!kernel() && ((cp0.reg[12] & 24) != 8 || (uint32_t(address) >> 29) != 6)) {
            badAddress = address;
            return store ? StoreAddress : LoadAddress;
        }
        if ((uint32_t(address) >> 30) == 2) {
            pa = address & 0x1fffffff;
            uncached = (address & 0x20000000) || (cp0.reg[16] & 7) == 2;
            return Ok;
        }
    } else if (cp0.reg[12] & ERL) {
        pa = address;
        return Ok;
    }
    const uint64_t page = address >> 10;
    const uint8_t asid = cp0.reg[10];
    auto& c = soft[page & 63];
    const auto bit = uint64_t(1) << (page & 63);
    if (!(softPresent & bit) || c.page != page || c.asid != asid) {
        int index = fillTranslation(address);
        if (index < 0 || !c.valid) {
            refill = index < 0;
            badAddress = address;
            return store ? TlbStore : TlbLoad;
        }
    }
    if (store && !c.dirty) {
        badAddress = address;
        return Modified;
    }
    uncached = c.uncached;
    pa = c.frame | (address & 1023);
    return Ok;
}

MipsCpu::Fault MipsCpu::control(uint32_t op, uint32_t& next) {
    auto& v = cp0.reg;
    if (!kernel() && !(v[12] & (1 << 28))) return Coprocessor;
    const unsigned rs = op >> 21 & 31, rt = op >> 16 & 31, rd = op >> 11 & 31;
    if (rs == 0 || rs == 1) {
        r[rt] = rs ? v[rd] : uint64_t(int32_t(v[rd]));
        return Ok;
    }
    if (rs == 4 || rs == 5) {
        unsigned mask = writable[rd];
        if (rd == 16) mask = config.core == 4130 ? 0x80010037 : config.chip == MipsChip::VR4122 ? 0x80010027 :
                             config.chip == MipsChip::VR4181A ? 0x80010007 : 7;
        v[rd] = (v[rd] & ~mask) | (r[rt] & mask);
        if (rd == 10 && rs == 5) v[10] = r[rt] & 0xc00000fffffff8ffULL;
        if (rd == 20 && rs == 5) v[20] = (r[rt] & ~0x7ffffffffULL) | (v[20] & 0x7ffffffffULL);
        if (rd == 14 || rd == 30) v[rd] = rs == 5 ? r[rt] : uint64_t(int32_t(r[rt]));
        if (rd == 6) v[1] = 31;
        if (rd == 11) cp0.timer = false;
        if (rd == 10 || (rd == 16 && config.core == 4130))
            for (auto& entry : cost.history) entry = {};
        if (rd == 10 || rd == 16) clearSoftTranslations();
        pending();
        return Ok;
    }
    if (rs != 16) return Reserved;
    unsigned index = v[0] & 31;
    switch (op & 63) {
        case 1: {
            const Entry& e = cp0.tlb[index];
            v[10] = e.hi;
            v[2] = e.lo[0];
            v[3] = e.lo[1];
            v[5] = e.mask;
            for (auto& entry : cost.history) entry = {};
            clearSoftTranslations();
            break;
        }
        case 6: index = v[1]; [[fallthrough]];
        case 2: {
            Entry& e = cp0.tlb[index];
            uint32_t bit = 1u << index;
            tlbBuckets[tlbBucket(e.hi)] &= ~bit;
            uint32_t g = v[2] & v[3] & 1;
            e = {v[10] & ~v[5], {(uint32_t(v[2]) & ~1u) | g,
                 (uint32_t(v[3]) & ~1u) | g}, uint32_t(v[5]), true};
            if (e.mask & 0x01ffe000) {
                unindexed |= bit;
            } else {
                tlbBuckets[tlbBucket(e.hi)] |= bit;
                unindexed &= ~bit;
            }
            for (auto& entry : cost.history) entry = {};
            clearSoftTranslations();
            break;
        }
        case 8: {
            int i = probe(v[10]);
            v[0] = i < 0 ? 0x80000000u : unsigned(i);
            break;
        }
        case 24: {
            bool error = v[12] & ERL;
            next = v[error ? 30 : 14];
            v[12] &= ~(error ? ERL : EXL);
            linked = false;
            break;
        }
        case 33: case 34: case 35:
            cp0.power = Power(op & 3);
            if (config.chip == MipsChip::VR4131 || config.chip == MipsChip::VR4181A) v[12] |= IE;
            pending();
            break;
        default: return Reserved;
    }
    return Ok;
}

MipsCpu::Fault MipsCpu::stepSystem() {
    if (cp0.power != Running) return Ok;
    auto& v = cp0.reg;
    refill = false;
    cop = 0;
    bool irq = !delay && (v[12] & 7) == IE && (v[12] & v[13] & 0xff00);
    timed = true;
    ++cost.cycles;
    Fault f = irq ? Interrupt : step();
    return finishSystem(f);
}

MipsCpu::Fault MipsCpu::finishSystem(Fault f) {
    auto& v = cp0.reg;
    timed = false;
    // A fault retries the instruction. Counting the failed attempt can make
    // consecutive TLBWRs evict each other's code and data mappings forever.
    if (f == Ok) {
        ++retired;
        v[1] = v[1] <= v[6] ? 31 : v[1] - 1;
        return Ok;
    }
    cost.pair = false;
    if (f == Modified || f == TlbLoad || f == TlbStore) {
        v[10] = (faultAddress & (extended() ? 0xc00000fffffff800ULL : 0xfffff800ULL)) | (v[10] & 255);
        v[20] = (v[20] & ~0x7ffffffffULL) | ((faultAddress >> 62) << 33) |
                ((faultAddress >> 7) & 0x1fffffff0ULL);
        v[8] = faultAddress;
        v[4] = (v[4] & 0xfe000000) | ((badAddress >> 7) & 0x1fffff0);
    }
    if (f == LoadAddress || f == StoreAddress)
        v[8] = int32_t(badAddress);
    if (!(v[12] & EXL)) {
        v[14] = int32_t(delay ? branchPc : pc);
        v[13] = (v[13] & 0xff00) | (delay ? 0x80000000 : 0);
    } else {
        refill = false;
    }
    v[13] = (v[13] & 0x8000ff00) | (cop << 28) | (exceptionCode[f] << 2);
    const unsigned vector = refill ? (extended() ? 0x80 : 0) : 0x180;
    v[12] |= EXL;
    pc = ((v[12] & BEV) ? 0xbfc00200 : 0x80000000) + vector;
    delay = false;
    linked = false;
    return f;
}
