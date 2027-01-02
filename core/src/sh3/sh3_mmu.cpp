#include "sh3_mmu.h"

#include <algorithm>

namespace Sh3 {
namespace {

constexpr uint32_t tlbValid = 0x100;
constexpr uint32_t tlbUser = 0x40;
constexpr uint32_t tlbWritable = 0x20;
constexpr uint32_t tlbLarge = 0x10;
constexpr uint32_t tlbCacheable = 0x08;
constexpr uint32_t tlbDirty = 0x04;
constexpr uint32_t tlbShared = 0x02;
constexpr uint32_t ptelMask = 0xfffffd7e;
constexpr uint32_t mmuHashIndex = 0x02;
constexpr uint32_t mmuFlush = 0x04;
constexpr uint32_t mmuWayMask = 0x30;
constexpr unsigned mmuWayShift = 4;
constexpr uint32_t mmuSingleVirtual = 0x100;
constexpr uint32_t cacheP1WriteThrough = 0x04;
constexpr uint32_t cacheWriteThrough = 0x02;
constexpr uint32_t cacheFlush = 0x08;
constexpr uint32_t ccrMask = 0x27;
constexpr uint32_t cacheLruMask = 0x3f0;

constexpr uint32_t intevt2Address = 0x04000000;
constexpr uint32_t traAddress = 0xffffffd0;
constexpr uint32_t expevtAddress = 0xffffffd4;
constexpr uint32_t intevtAddress = 0xffffffd8;
constexpr uint32_t mmucrAddress = 0xffffffe0;
constexpr uint32_t ccrAddress = 0xffffffec;
constexpr uint32_t ptehAddress = 0xfffffff0;
constexpr uint32_t ptelAddress = 0xfffffff4;
constexpr uint32_t ttbAddress = 0xfffffff8;
constexpr uint32_t teaAddress = 0xfffffffc;

constexpr uint16_t generalVector = 0x100;
constexpr uint16_t missVector = 0x400;

unsigned lineWord(uint32_t address) { return (address >> 2) & 3; }

uint32_t accessMask(uint32_t address, unsigned bytes) {
    if (bytes == 1) return 0xff;
    if (bytes == 2 && !(address & 1)) return 0xffff;
    if (bytes == 4 && !(address & 3)) return 0xffffffff;
    return 0;
}

}  // namespace

void Mmu::reset(bool powerOn) {
    if (powerOn) {
        *this = {};
        return;
    }

    // A manual reset leaves the TLB and cache arrays in place.
    clearSoftTlb();
    mmucr = 0;
    ccr = 0;
    setExceptionEvent(0x20);
}

unsigned Mmu::tlbIndex(uint32_t va) const {
    const auto hash = mmucr & mmuHashIndex ? pteh : 0;
    return ((va >> 12) ^ hash) & 31;
}

unsigned Mmu::replacementWay() const {
    return (mmucr & mmuWayMask) >> mmuWayShift;
}

void Mmu::setReplacementWay(unsigned way) {
    mmucr = (mmucr & ~mmuWayMask) | ((way << mmuWayShift) & mmuWayMask);
}

bool Mmu::tlbMatch(const TlbEntry& entry, uint32_t va, uint32_t asid, bool privileged) const {
    const uint32_t pageBits = entry.data & tlbLarge ? 0xfffe0000 : 0xfffe0c00;
    if ((entry.tag ^ va) & pageBits) return false;

    const bool shared = (entry.data & tlbShared) || (privileged && (mmucr & mmuSingleVirtual));
    return shared || (entry.tag & asidMask) == asid;
}

void Mmu::loadTlb() {
    clearSoftTlb();
    tlb[tlbIndex(pteh)][replacementWay()] = {pteh & tlbTagMask, ptel};
}

void Mmu::addressError(uint32_t va) {
    tea = va;
    pteh = (va & pageMask) | (pteh & asidMask);
}

Translation Mmu::tlbFault(uint32_t va, uint16_t event, uint16_t vector, unsigned way) {
    addressError(va);
    setReplacementWay(way);
    return {0, event, vector};
}

Translation Mmu::translateSlow(uint32_t va, Access access, bool privileged) {
    const bool write = access == Access::write;
    if ((va >= 0x80000000 && !privileged) || (va >= 0xe0000000 && access == Access::fetch)) {
        addressError(va);
        return {0, uint16_t(write ? 0x100 : 0xe0), generalVector};
    }
    if (va >= 0xe0000000 || ramAddress(va)) return {va, 0, 0, true};

    const unsigned region = va >> 29;
    uint32_t address = va & physicalAddressMask;
    bool cacheable = region != 5;
    SoftTranslation* memo = nullptr;
    const uint32_t page = (va & pageMask) | unsigned(privileged);
    if ((mmucr & translateEnabled) && region != 4 && region != 5) {
        memo = &softTlb[unsigned(access)][(va >> 10) & 31];
        const auto& set = tlb[tlbIndex(va)];
        const auto noWay = set.size();
        auto matchedWay = noWay;
        auto invalidWay = noWay;
        auto matchWithoutValid = noWay;
        for (unsigned way = 0; way < set.size(); ++way) {
            const auto& entry = set[way];
            const bool valid = entry.data & tlbValid;
            const bool match = tlbMatch(entry, va, pteh & asidMask, privileged);
            if (valid && match) {
                matchedWay = way;
                break;
            }
            if (!valid && invalidWay == noWay) invalidWay = way;
            if (!valid && match && matchWithoutValid == noWay) matchWithoutValid = way;
        }

        const uint16_t missEvent = write ? 0x60 : 0x40;
        if (matchedWay == noWay && matchWithoutValid != noWay)
            return tlbFault(va, missEvent, generalVector, matchWithoutValid);
        if (matchedWay == noWay) {
            const auto way = invalidWay == noWay ? (replacementWay() + 1) & 3u : invalidWay;
            return tlbFault(va, missEvent, missVector, way);
        }

        const uint32_t data = set[matchedWay].data;
        if ((!privileged && !(data & tlbUser)) || (write && !(data & tlbWritable)))
            return tlbFault(va, write ? 0xc0 : 0xa0, generalVector, matchedWay);
        if (write && !(data & tlbDirty)) return tlbFault(va, 0x80, generalVector, matchedWay);

        const uint32_t offsetMask = data & tlbLarge ? 0xfff : 0x3ff;
        address = (data & physicalAddressMask & ~offsetMask) | (va & offsetMask);
        cacheable = data & tlbCacheable;
    }

    // Physical area 1 is reserved for SH7707 on-chip modules.
    if (access == Access::fetch && address >= 0x04000000 && address < 0x08000000) {
        addressError(va);
        return {0, 0xe0, generalVector};
    }
    const bool internal = address == intevt2Address;
    cacheable = cacheable && !internal && bool(ccr & cacheEnabled);
    if (memo && (address < 0x04000000 || address >= 0x08000000))
        *memo = {page, address & pageMask, cacheable};
    return {address, 0, 0, internal, cacheable};
}

bool Mmu::hotLineSlow(uint32_t va, Access access, bool privileged, uint32_t& physical, bool mru) {
    const auto oldPteh = pteh, oldTea = tea, oldMmucr = mmucr;
    const auto mapping = translateSlow(va, access, privileged);
    if (mapping.event) {
        pteh = oldPteh;
        tea = oldTea;
        mmucr = oldMmucr;
        return false;
    }
    if (!mapping.cacheable || mapping.internal || mapping.address >= 0x1c000000) return false;
    if (!mru) {
        if ((mapping.address & 0x1c000000) == 0x04000000) return false;
        physical = mapping.address;
        return true;
    }
    if (!timingMruHit(va, mapping.address)) return false;
    physical = mapping.address;
    return true;
}

Mmu::Peek Mmu::peek(uint32_t va, bool privileged, uint32_t& physical) {
    const auto oldPteh = pteh, oldTea = tea, oldMmucr = mmucr;
    const auto mapping = translate(va, Access::read, privileged);
    pteh = oldPteh;
    tea = oldTea;
    mmucr = oldMmucr;
    if (mapping.event) return mapping.event == 0x40 ? Peek::absent : Peek::bad;
    if (mapping.internal) return Peek::bad;
    physical = mapping.address;
    return Peek::ok;
}

bool Mmu::isDirectWriteBackHit(uint32_t va, uint32_t codePc) const {
    if (va >> 29 != 4 || !(ccr & cacheEnabled) || (ccr & cacheP1WriteThrough) ||
        cacheIndex(va) == cacheIndex(codePc))
        return false;
    const auto tag = ((va & physicalAddressMask) & ~15u) | cacheValid;
    const auto& set = timingCache[cacheIndex(va)];
    for (unsigned way = 0; way < cacheWayCount(); ++way)
        if ((set.tags[way] & ~cacheUpdated) == tag) return true;
    return false;
}

bool Mmu::quietHit(uint32_t va, unsigned size, Access access, bool privileged, uint32_t& physical) const {
    Translation translated;
    if ((va & (size - 1)) || !translateCached(va, access, privileged, translated) || !translated.cacheable)
        return false;
    const uint32_t address = translated.address;
    if ((address >= 0x04000000 && address < 0x08000000) || address >= 0x1c000000) return false;
    if (access == Access::write && (ccr & ((va >> 29) == 4 ? cacheP1WriteThrough : cacheWriteThrough)))
        return false;
    const auto tag = (address & ~15u) | cacheValid;
    const auto& set = timingCache[cacheIndex(va)];
    for (unsigned way = 0; way < cacheWayCount(); ++way) {
        if ((set.tags[way] & ~cacheUpdated) == tag) {
            physical = address;
            return true;
        }
    }
    return false;
}

void Mmu::accountBusAccessSlow(const Bus& bus, uint32_t va, Translation translated, unsigned size, Access access) {
    const uint32_t address = translated.address;
    const bool write = access == Access::write;
    if (!translated.cacheable) {
        if (access == Access::fetch) {
            if (!(va & 2)) {
                pairedFetch = va + 2;
                pairedPhysical = address + 2;
                size = 4;
            } else {
                const bool paired = va == pairedFetch && address == pairedPhysical;
                clearFetchPair();
                if (paired) return;
            }
        }
        bus.transfer(bus.context, address, size, write);
        return;
    }
    if (access == Access::fetch) clearFetchPair();

    const auto index = cacheIndex(va);
    auto& set = timingCache[index];
    const auto base = address & ~15u;
    const bool writeThrough = write && (ccr & ((va >> 29) == 4 ? cacheP1WriteThrough : cacheWriteThrough));
    const auto ways = cacheWayCount();
    unsigned rank = 0;
    while (rank < ways && (set.tags[set.order[rank]] & ~cacheUpdated) != (base | cacheValid)) ++rank;
    if (rank == ways) {
        if (write && writeThrough) {
            bus.transfer(bus.context, address, size, true);
            return;
        }
        --rank;
        auto& tag = set.tags[set.order[rank]];
        bus.transfer(bus.context, base, 16, false);
        if ((tag & (cacheValid | cacheUpdated)) == (cacheValid | cacheUpdated))
            bus.transfer(bus.context, tag & ~15u, 16, true);
        tag = base | cacheValid;
    }

    const auto way = set.order[rank];
    for (; rank; --rank) set.order[rank] = set.order[rank - 1];
    set.order[0] = way;
    timingMruTags[index] = base | cacheValid;
    if (write) {
        if (writeThrough) bus.transfer(bus.context, address, size, true);
        else set.tags[way] |= cacheUpdated;
    }
}

void Mmu::prefetch(const Bus& bus, uint32_t va, bool privileged) {
    if (!bus.transfer || (va & 3) || !(ccr & cacheEnabled)) return;
    const auto oldPteh = pteh, oldTea = tea, oldMmucr = mmucr;
    const auto result = translate(va, Access::read, privileged);
    if (result.event) {
        pteh = oldPteh;
        tea = oldTea;
        mmucr = oldMmucr;
    } else if (result.cacheable) {
        accountBusAccess(bus, va, result, 4, Access::read);
    }
}

bool Mmu::peekEntry(uint32_t va, bool privileged, uint32_t& physical) const {
    if (va >= 0xe0000000 || ramAddress(va)) return false;
    const unsigned region = va >> 29;
    physical = va & physicalAddressMask;
    if (!(mmucr & translateEnabled) || region == 4 || region == 5) return true;
    for (const auto& entry : tlb[tlbIndex(va)]) {
        if (!(entry.data & tlbValid) || !tlbMatch(entry, va, pteh & asidMask, privileged)) continue;
        const uint32_t offsetMask = entry.data & tlbLarge ? 0xfff : 0x3ff;
        physical = (entry.data & physicalAddressMask & ~offsetMask) | (va & offsetMask);
        return true;
    }
    return false;
}

unsigned Mmu::cacheWayCount() const {
    return ccr & cacheRam ? 2 : 4;
}

const uint32_t& Mmu::ramWord(uint32_t address) const {
    unsigned way = 2 + ((address >> 11) & 1);
    return cache[cacheIndex(address)].ways[way].data[lineWord(address)];
}

uint32_t& Mmu::ramWord(uint32_t address) {
    unsigned way = 2 + ((address >> 11) & 1);
    return cache[cacheIndex(address)].ways[way].data[lineWord(address)];
}

void Mmu::setExceptionEvent(uint16_t event) {
    expevt = event & 0xfff;
}

void Mmu::setInterruptEvent(uint16_t event) {
    setInterruptEvent(event, event);
}

void Mmu::setInterruptEvent(uint16_t event, uint16_t event2) {
    intevt = event & 0xfff;
    intevt2 = event2 & 0xfff;
}

void Mmu::setTrap(uint32_t value) {
    tra = value & 0x3fc;
}

bool Mmu::readInternal(uint32_t address, unsigned bytes, uint32_t& value) const {
    if (ramAddress(address)) {
        const uint32_t mask = accessMask(address, bytes);
        if (!mask) return false;
        value = (ramWord(address) >> ((address & 3) * 8)) & mask;
        return true;
    }
    if (address == intevt2Address && (bytes == 2 || bytes == 4)) {
        value = intevt2;
        return true;
    }
    if (bytes != 4 || (address & 3)) return false;

    switch (address) {
        case traAddress: value = tra; return true;
        case expevtAddress: value = expevt; return true;
        case intevtAddress: value = intevt; return true;
        case mmucrAddress: value = mmucr; return true;
        case ccrAddress: value = ccr; return true;
        case ptehAddress: value = pteh; return true;
        case ptelAddress: value = ptel; return true;
        case ttbAddress: value = ttb; return true;
        case teaAddress: value = tea; return true;
    }

    switch (address >> 24) {
        case 0xf0: {
            const auto& set = cache[cacheIndex(address)];
            const unsigned way = (address >> 11) & (cacheWayCount() - 1);
            value = set.ways[way].tag | set.lru;
            return true;
        }
        case 0xf1: {
            const unsigned way = (address >> 11) & (cacheWayCount() - 1);
            value = cache[cacheIndex(address)].ways[way].data[lineWord(address)];
            return true;
        }
        case 0xf2: {
            const auto& entry = tlb[tlbIndex(address)][(address >> 8) & 3];
            value = entry.tag | (entry.data & tlbValid);
            return true;
        }
        case 0xf3:
            value = tlb[tlbIndex(address)][(address >> 8) & 3].data;
            return true;
    }
    return false;
}

void Mmu::writeTlbAddress(uint32_t address, uint32_t value) {
    auto& set = tlb[tlbIndex(address)];
    auto* entry = &set[(address >> 8) & 3];
    if (address & 0x80) {
        const auto match = std::find_if(set.begin(), set.end(), [&](const TlbEntry& candidate) {
            return (candidate.data & tlbValid) && tlbMatch(candidate, value, value & asidMask, true);
        });
        if (match == set.end()) return;
        entry = &*match;
    }
    clearSoftTlb();
    entry->tag = value & tlbTagMask;
    entry->data = (entry->data & ~tlbValid) | (value & tlbValid);
}

void Mmu::writeCacheAddress(uint32_t address, uint32_t value, const Bus& bus, Translation& fault) {
    constexpr auto cacheTagMask = physicalAddressMask & pageMask;
    const auto index = cacheIndex(address);
    auto& set = cache[index];
    const unsigned ways = cacheWayCount();
    const bool associative = address & 8;
    const bool valid = value & cacheValid;
    uint32_t physicalTag = value & cacheTagMask;
    // Direct invalidation selects the entry by set and way, even with the MMU on.
    if ((mmucr & translateEnabled) && (associative || valid)) {
        const uint32_t va = (value & pageMask) | ((index & 63) << 4);
        const auto translated = translate(va, Access::read, true);
        if (translated.event) {
            fault = translated;
            return;
        }
        physicalTag = translated.address & cacheTagMask;
    }

    auto* line = &set.ways[(address >> 11) & (ways - 1)];
    if (associative) {
        const auto end = set.ways.begin() + ways;
        const auto match = std::find_if(set.ways.begin(), end, [physicalTag](const CacheLine& candidate) {
            return (candidate.tag & (cacheTagMask | cacheValid)) == (physicalTag | cacheValid);
        });
        line = match == end ? nullptr : &*match;
    }

    constexpr uint32_t validAndUpdated = cacheValid | cacheUpdated;
    // The tag supplies PA bit 10 because a 1 KiB page can translate it.
    const uint32_t indexOffset = (index & 63u) << 4;
    const bool writeBack = line && !valid && (line->tag & validAndUpdated) == validAndUpdated;
    const uint32_t writeBackBase = writeBack ? (line->tag & cacheTagMask) | indexOffset : 0;
    if (writeBack) {
        if (bus.transfer) bus.transfer(bus.context, writeBackBase, 16, true);
        for (unsigned word = 0; word < line->data.size(); ++word) {
            if (!bus.write || !bus.write(bus.context, writeBackBase + word * 4, 4, line->data[word])) {
                addressError(address);
                fault = {0, 0x100, generalVector};
                return;
            }
        }
    }

    if (bus.transfer) {
        auto& timing = timingCache[index];
        const uint32_t base = physicalTag | indexOffset;
        const auto update = [&](uint32_t& tag) {
            const auto oldBase = tag & ~15u;
            if (!valid && (tag & validAndUpdated) == validAndUpdated &&
                (!writeBack || oldBase != writeBackBase))
                bus.transfer(bus.context, oldBase, 16, true);
            tag = valid ? base | (value & validAndUpdated) : 0;
        };
        if (associative) {
            for (unsigned way = 0; way < ways; ++way) {
                auto& tag = timing.tags[way];
                if ((tag & ~cacheUpdated) == (base | cacheValid)) {
                    update(tag);
                    break;
                }
            }
        } else {
            update(timing.tags[(address >> 11) & (ways - 1)]);
        }
        timingMruTags[index] = timing.tags[timing.order[0]] & ~cacheUpdated;
    }

    if (!line) return;
    set.lru = value & cacheLruMask;
    const uint32_t flags = valid ? value & validAndUpdated : 0;
    line->tag = physicalTag | flags;
}

bool Mmu::writeInternal(uint32_t address, unsigned bytes, uint32_t value, const Bus& bus, Translation& fault) {
    fault = {};
    if (ramAddress(address)) {
        const uint32_t mask = accessMask(address, bytes);
        if (!mask) return false;
        const unsigned shift = (address & 3) * 8;
        auto& word = ramWord(address);
        word = (word & ~(mask << shift)) | ((value & mask) << shift);
        return true;
    }
    if (address == intevt2Address && (bytes == 2 || bytes == 4)) return true;
    if (bytes != 4 || (address & 3)) return false;

    switch (address) {
        case traAddress: setTrap(value); return true;
        case expevtAddress: setExceptionEvent(value & 0xfff); return true;
        case intevtAddress: intevt = value & 0xfff; return true;
        case mmucrAddress:
            clearSoftTlb();
            mmucr = value & (translateEnabled | mmuHashIndex | mmuWayMask | mmuSingleVirtual);
            if (value & mmuFlush) {
                for (auto& set : tlb)
                    for (auto& entry : set) entry.data &= ~tlbValid;
            }
            return true;
        case ccrAddress:
            if ((ccr ^ value) & (cacheEnabled | cacheRam)) clearSoftTlb();
            clearFetchPair();
            if (bus.transfer && ((ccr ^ value) & cacheRam || (value & cacheFlush))) {
                timingCache = {};
                timingMruTags.fill(0);
            }
            ccr = value & ccrMask;
            if (value & cacheFlush) {
                for (auto& set : cache) {
                    set.lru = 0;
                    for (auto& line : set.ways) line.tag &= ~(cacheValid | cacheUpdated);
                }
            }
            return true;
        case ptehAddress:
            if ((pteh ^ value) & asidMask) clearSoftTlb();
            pteh = value & (pageMask | asidMask);
            return true;
        case ptelAddress: ptel = value & ptelMask; return true;
        case ttbAddress: ttb = value; return true;
        case teaAddress: tea = value; return true;
    }

    switch (address >> 24) {
        case 0xf0: writeCacheAddress(address, value, bus, fault); return true;
        case 0xf1: {
            const unsigned way = (address >> 11) & (cacheWayCount() - 1);
            cache[cacheIndex(address)].ways[way].data[lineWord(address)] = value;
            return true;
        }
        case 0xf2: writeTlbAddress(address, value); return true;
        case 0xf3:
            clearSoftTlb();
            tlb[tlbIndex(address)][(address >> 8) & 3].data = value & ptelMask;
            return true;
    }
    return false;
}

}  // namespace Sh3
