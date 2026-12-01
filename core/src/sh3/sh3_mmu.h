#pragma once

#include <array>
#include <cstdint>

namespace Sh3 {

struct Bus {
    void* context{};
    bool (*read)(void*, uint32_t address, unsigned bytes, uint32_t& value){};
    bool (*write)(void*, uint32_t address, unsigned bytes, uint32_t value){};
    void (*transfer)(void*, uint32_t address, unsigned bytes, bool write){};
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
    Translation translate(uint32_t va, Access access, bool privileged);
    void accountBusAccess(const Bus& bus, uint32_t va, Translation translated, unsigned size, Access access);
    void prefetch(const Bus& bus, uint32_t va, bool privileged);
    void clearFetchPair() { pairedFetch = 0; }
    void loadTlb();
    void addressError(uint32_t va);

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

    unsigned tlbIndex(uint32_t va) const;
    unsigned replacementWay() const;
    void setReplacementWay(unsigned way);
    bool tlbMatch(const TlbEntry& entry, uint32_t va, uint32_t asid, bool privileged) const;
    Translation tlbFault(uint32_t va, uint16_t event, uint16_t vector, unsigned way);
    bool ramAddress(uint32_t address) const;
    unsigned cacheWayCount() const;
    uint32_t& ramWord(uint32_t address);
    const uint32_t& ramWord(uint32_t address) const;
    void writeTlbAddress(uint32_t address, uint32_t value);
    void writeCacheAddress(uint32_t address, uint32_t value, const Bus& bus, Translation& fault);

    std::array<TlbSet, 32> tlb{};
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
