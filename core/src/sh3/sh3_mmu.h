#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace Sh3 {

struct BusFault {
    uint32_t address;
    unsigned size;
    bool write;
    bool dma;
};

struct ReadRegion {
    const uint8_t* bytes;
    uint32_t base;
    uint32_t size;       // Guest address window in bytes.
    uint32_t mirrorMask; // Contiguous low bits of the backing offset.
    bool writable{};     // CPU writes reach the same bytes with no other effect.

    bool contains(uint32_t address, unsigned width) const {
        const auto offset = address - base;
        return offset < size && size - offset >= width && mirrorMask - (offset & mirrorMask) >= width - 1;
    }
    // The caller checks the access width and alignment.
    bool read(uint32_t address, unsigned width, uint32_t& value) const {
        if (!contains(address, width)) return false;
        const auto* data = bytes + ((address - base) & mirrorMask);
        if (width == 4) {
            value = uint32_t{data[0]} | (uint32_t{data[1]} << 8) |
                    (uint32_t{data[2]} << 16) | (uint32_t{data[3]} << 24);
        } else {
            value = data[0];
            if (width == 2) value |= uint32_t{data[1]} << 8;
        }
        return true;
    }
};

// The board keeps these backing buffers in place for the lifetime of the SoC.
// CPU reads can use them directly, so they cannot have read side effects.
struct ReadMap {
    std::array<ReadRegion, 2> regions;

    bool read(uint32_t address, unsigned width, uint32_t& value) const {
        for (const auto& region : regions) {
            if (region.read(address, width, value)) return true;
        }
        return false;
    }
    // The backing bytes of a range inside one region, or null.
    const uint8_t* bytesAt(uint32_t address, unsigned width) const {
        for (const auto& region : regions) {
            if (region.contains(address, width)) return region.bytes + ((address - region.base) & region.mirrorMask);
        }
        return nullptr;
    }
    // The backing bytes of a range the CPU can write directly, or null.
    const uint8_t* writableAt(uint32_t address, unsigned width) const {
        for (const auto& region : regions) {
            if (region.writable && region.contains(address, width))
                return region.bytes + ((address - region.base) & region.mirrorMask);
        }
        return nullptr;
    }
    bool write(uint32_t address, unsigned width, uint32_t value) const {
        for (const auto& region : regions) {
            if (region.writable && region.contains(address, width)) {
                auto* data = const_cast<uint8_t*>(region.bytes) + ((address - region.base) & region.mirrorMask);
                for (unsigned i = 0; i < width; ++i) data[i] = uint8_t(value >> (i * 8));
                return true;
            }
        }
        return false;
    }
    bool contains(uint32_t address, unsigned width, bool write) const {
        for (const auto& region : regions) {
            if ((region.writable || !write) && region.contains(address, width)) return true;
        }
        return false;
    }
};

struct Bus {
    using CodeLine = std::array<uint16_t, 8>;

    void* context{};
    bool (*read)(void*, uint32_t address, unsigned bytes, uint32_t& value){};
    bool (*write)(void*, uint32_t address, unsigned bytes, uint32_t value){};
    void (*transfer)(void*, uint32_t address, unsigned bytes, bool write){};
    // A successful peek reads ordinary memory with the same contents as read().
    bool (*peekCode)(void*, uint32_t address, unsigned bytes, uint32_t& value){};
    bool (*fillWords)(void*, uint32_t address, unsigned words, uint32_t value){};
    bool (*peekCodeLine)(void*, uint32_t alignedAddress, CodeLine& words){};
    // A direct CPU fetch requires both the backing map and the current bus fault.
    // CPU reads and writes outside the on-chip areas use it directly too.
    const ReadMap* readMap{};
    const std::optional<BusFault>* fault{};
};

enum class Access { fetch, read, write };

struct Translation {
    uint32_t address{};
    uint16_t event{};
    uint16_t vector{};
    bool internal{};
    bool cacheable{};
};

class Mmu {
   public:
    void reset(bool powerOn = true);
    Translation translate(uint32_t va, Access access, bool privileged) {
        Translation result;
        return translateCached(va, access, privileged, result) ? result : translateSlow(va, access, privileged);
    }
    void accountBusAccess(const Bus& bus, uint32_t va, Translation translated, unsigned size, Access access) {
        const auto address = translated.address;
        if (!bus.transfer || (address >= 0x04000000 && address < 0x08000000) || address >= 0x1c000000)
            return;
        if (translated.cacheable && access != Access::write && timingMruHit(va, address)) {
            if (access == Access::fetch) clearFetchPair();
            return;
        }
        accountBusAccessSlow(bus, va, translated, size, access);
    }
    void prefetch(const Bus& bus, uint32_t va, bool privileged);
    // Where a debugger finds an address now: page rights are ignored and no fault, TLB or cache state changes.
    bool peekEntry(uint32_t va, bool privileged, uint32_t& physical) const;
    // Speculation can fill the soft TLB but leaves fault, replacement and bus state untouched.
    template <Access access>
    [[gnu::always_inline]] bool hotLine(uint32_t va, bool privileged, uint32_t& physical) {
        static_assert(access == Access::fetch || access == Access::read);
        if constexpr (access == Access::fetch) {
            if (va & 1) return false;
        }
        if (!(ccr & cacheEnabled)) return false;
        const unsigned region = va >> 29;
        if ((va >= 0x80000000 && !privileged) || region == 5 || region == 7) return false;

        uint32_t address = va & physicalAddressMask;
        if (region != 4) {
            if (ramAddress(va)) return false;
            if (mmucr & translateEnabled) {
                const auto& memo = softTlb[unsigned(access)][(va >> 10) & 31];
                if (memo.page != ((va & pageMask) | unsigned(privileged)))
                    return hotLineSlow(va, access, privileged, physical);
                if (!memo.cacheable) return false;
                address = memo.physical | (va & ~pageMask);
            }
        }
        if ((address & 0x1c000000) == 0x04000000) {
            if constexpr (access == Access::fetch) return false;
            else return hotLineSlow(va, access, privileged, physical);
        }
        if (address >= 0x1c000000 || !timingMruHit(va, address)) return false;
        physical = address;
        return true;
    }
    // The translation of a cached access that can hit without a bus transfer: no fault, cacheable,
    // outside area 1 and the on-chip areas, and for a store, write-back. The caller checks alignment.
    template <Access access>
    [[gnu::always_inline]] bool quietLine(uint32_t va, bool privileged, uint32_t& physical) {
        if constexpr (access == Access::fetch) {
            if (va & 1) return false;
        }
        if (!(ccr & cacheEnabled)) return false;
        const unsigned region = va >> 29;
        if ((va >= 0x80000000 && !privileged) || region == 5 || region == 7) return false;
        if constexpr (access == Access::write) {
            if (ccr & (region == 4 ? p1WriteThroughBit : writeThroughBit)) return false;
        }
        uint32_t address = va & physicalAddressMask;
        if (region != 4) {
            if (ramAddress(va)) return false;
            if (mmucr & translateEnabled) {
                const auto& memo = softTlb[unsigned(access)][(va >> 10) & 31];
                if (memo.page != ((va & pageMask) | unsigned(privileged)))
                    return hotLineSlow(va, access, privileged, physical, false);
                if (!memo.cacheable) return false;
                address = memo.physical | (va & ~pageMask);
            }
        }
        if ((address & 0x1c000000) == 0x04000000 || address >= 0x1c000000) return false;
        physical = address;
        return true;
    }
    // A set's order before touchHit changed it, so a fetch whose instruction then can't run quietly
    // can be taken back.
    struct TouchUndo {
        unsigned set;
        uint32_t mru;
        std::array<uint8_t, 4> order;
    };
    // accountBusAccess for a cache hit in any way: the line moves to the front and a store marks it
    // updated. Returns 0 on a miss (nothing changes), 1 for an MRU hit and 2 when the order changed,
    // in which case undo (if given) gets the order before.
    unsigned touchHit(uint32_t va, uint32_t physical, bool write, TouchUndo* undo = nullptr) {
        const auto index = cacheIndex(va);
        const auto line = (physical & ~15u) | cacheValid;
        auto& set = timingCache[index];
        if (timingMruTags[index] == line) {
            if (write) set.tags[set.order[0]] |= cacheUpdated;
            return 1;
        }
        const auto ways = cacheWayCount();
        unsigned rank = 1;
        while (rank < ways && (set.tags[set.order[rank]] & ~cacheUpdated) != line) ++rank;
        if (rank >= ways) return 0;
        const auto way = set.order[rank];
        if (undo) *undo = {index, timingMruTags[index], set.order};
        for (; rank; --rank) set.order[rank] = set.order[rank - 1];
        set.order[0] = way;
        timingMruTags[index] = line;
        if (write) set.tags[way] |= cacheUpdated;
        return 2;
    }
    // Takes back a fetch's touchHit that changed the order (no store flags are involved).
    void undoTouch(const TouchUndo& undo) {
        timingCache[undo.set].order = undo.order;
        timingMruTags[undo.set] = undo.mru;
    }
    // The timing cache tags and way order, for tests.
    bool sameTimingCache(const Mmu& other) const {
        for (unsigned set = 0; set < timingCache.size(); ++set) {
            if (timingCache[set].tags != other.timingCache[set].tags ||
                timingCache[set].order != other.timingCache[set].order)
                return false;
        }
        return timingMruTags == other.timingMruTags;
    }
    // This is the P1 case of translate() and accountBusAccess() when no transfer is needed.
    // The caller checks alignment and clears the fetch pair.
    bool directFetchHit(uint32_t va, bool privileged, uint32_t& physical) const {
        if (va >> 29 != 4 || !privileged || !(ccr & cacheEnabled)) return false;
        const auto address = va & physicalAddressMask;
        if ((address & 0x1c000000) == 0x04000000 || address >= 0x1c000000 ||
            !timingMruHit(va, address))
            return false;
        physical = address;
        return true;
    }
    bool isDirectWriteBackHit(uint32_t va, uint32_t codePc) const;
    // A cached translation and timing cache hit, so the access makes no bus transfer.
    bool quietHit(uint32_t va, unsigned size, Access access, bool privileged, uint32_t& physical) const;
    // A fetch from the most recently used line only clears the fetch pair in accountBusAccess.
    bool mruLine(uint32_t va, uint32_t physical) const { return timingMruHit(va, physical); }
    // accountBusAccess for a write-back store to the MRU line: the set order stays and the line is updated.
    bool storeMru(uint32_t va, uint32_t physical) {
        auto& set = timingCache[cacheIndex(va)];
        auto& tag = set.tags[set.order[0]];
        if ((tag & ~cacheUpdated) != ((physical & ~15u) | cacheValid)) return false;
        tag |= cacheUpdated;
        return true;
    }
    void clearFetchPair() { pairedFetch = 0; }
    // A host read's translation: no fault, timing or replacement state changes. absent has no TLB entry loaded.
    enum class Peek { ok, absent, bad };
    Peek peek(uint32_t va, bool privileged, uint32_t& physical);
    uint8_t asid() const { return uint8_t(pteh & asidMask); }
    void loadTlb();
    void addressError(uint32_t va);

    // The exception and MMU registers whose reads and writes only change this state (not CCR,
    // which changes the cache timing).
    static bool stateRegister(uint32_t address, unsigned bytes) {
        switch (address) {
            case 0xffffffd0: case 0xffffffd4: case 0xffffffd8: case 0xffffffe0:  // TRA, EXPEVT, INTEVT, MMUCR
            case 0xfffffff0: case 0xfffffff4: case 0xfffffff8: case 0xfffffffc:  // PTEH, PTEL, TTB, TEA
                return bytes == 4;
            default: return false;
        }
    }
    bool readInternal(uint32_t address, unsigned bytes, uint32_t& value) const;
    bool writeInternal(uint32_t address, unsigned bytes, uint32_t value, const Bus& bus, Translation& fault);

    void setExceptionEvent(uint16_t event);
    void setInterruptEvent(uint16_t event);
    void setInterruptEvent(uint16_t event, uint16_t event2);
    void setTrap(uint32_t value);

   private:
    struct TlbEntry {
        uint32_t tag{};
        uint32_t data{};
    };
    using TlbSet = std::array<TlbEntry, 4>;

    struct CacheLine {
        uint32_t tag{};
        std::array<uint32_t, 4> data{};
    };
    struct CacheSet {
        std::array<CacheLine, 4> ways{};
        uint32_t lru{};
    };

    struct TimingSet {
        std::array<uint32_t, 4> tags{};
        std::array<uint8_t, 4> order{0, 1, 2, 3};
    };

    static constexpr uint32_t p1WriteThroughBit = 0x04;
    static constexpr uint32_t writeThroughBit = 0x02;
    static constexpr uint32_t cacheValid = 0x01;
    static constexpr uint32_t cacheUpdated = 0x02;
    static unsigned cacheIndex(uint32_t address) { return (address >> 4) & 127; }
    bool timingMruHit(uint32_t va, uint32_t physical) const {
        return timingMruTags[cacheIndex(va)] == ((physical & ~15u) | cacheValid);
    }
    void accountBusAccessSlow(const Bus& bus, uint32_t va, Translation translated, unsigned size, Access access);
    unsigned tlbIndex(uint32_t va) const;
    unsigned replacementWay() const;
    void setReplacementWay(unsigned way);
    bool tlbMatch(const TlbEntry& entry, uint32_t va, uint32_t asid, bool privileged) const;
    Translation tlbFault(uint32_t va, uint16_t event, uint16_t vector, unsigned way);
    static constexpr uint32_t physicalAddressMask = 0x1fffffff;
    static constexpr uint32_t pageMask = 0xfffffc00;
    static constexpr uint32_t asidMask = 0xff;
    static constexpr uint32_t tlbTagMask = (pageMask | asidMask) & ~0x1f000u;
    static constexpr uint32_t translateEnabled = 0x01;
    static constexpr uint32_t cacheEnabled = 0x01;
    static constexpr uint32_t cacheRam = 0x20;
    bool ramAddress(uint32_t address) const { return (ccr & cacheRam) && (address >> 24) == 0x7f; }
    bool translateCached(uint32_t va, Access access, bool privileged, Translation& result) const {
        if ((va >= 0x80000000 && !privileged) || va >= 0xe0000000 || ramAddress(va))
            return false;

        const unsigned region = va >> 29;
        if ((mmucr & translateEnabled) && region != 4 && region != 5) {
            const auto& memo = softTlb[unsigned(access)][(va >> 10) & 31];
            if (memo.page != ((va & pageMask) | unsigned(privileged))) return false;
            result = {memo.physical | (va & ~pageMask), 0, 0, false, memo.cacheable};
            return true;
        }

        const uint32_t address = va & physicalAddressMask;
        if (address >= 0x04000000 && address < 0x08000000)
            return false;
        result = {address, 0, 0, false, region != 5 && bool(ccr & cacheEnabled)};
        return true;
    }
    Translation translateSlow(uint32_t va, Access access, bool privileged);
    bool hotLineSlow(uint32_t va, Access access, bool privileged, uint32_t& physical, bool mru = true);
    unsigned cacheWayCount() const;
    uint32_t& ramWord(uint32_t address);
    const uint32_t& ramWord(uint32_t address) const;
    void writeTlbAddress(uint32_t address, uint32_t value);
    void writeCacheAddress(uint32_t address, uint32_t value, const Bus& bus, Translation& fault);

    struct SoftTranslation {
        uint32_t page = UINT32_MAX;
        uint32_t physical{};
        bool cacheable{};
    };
    void clearSoftTlb() { for (auto& entries : softTlb) entries.fill({}); }

    // Clean tags of the most recently used timing line in each set.
    std::array<uint32_t, 128> timingMruTags{};
    std::array<TlbSet, 32> tlb{};
    std::array<std::array<SoftTranslation, 32>, 3> softTlb{};
    std::array<CacheSet, 128> cache{};
    // The timing tags leave architectural cache-array data and bus side effects to the interpreter.
    std::array<TimingSet, 128> timingCache{};
    uint32_t pairedFetch{};
    uint32_t pairedPhysical{};
    uint32_t pteh{};
    uint32_t ptel{};
    uint32_t ttb{};
    uint32_t tea{};
    uint32_t mmucr{};
    uint32_t ccr{};
    uint32_t tra{};
    uint32_t expevt{};
    uint32_t intevt{};
    uint32_t intevt2{};
};

}  // namespace Sh3
