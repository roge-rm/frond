#ifndef _ARM710_COST_H_
#define _ARM710_COST_H_

#include <algorithm>
#include <cstdint>
#include <cstring>

// The ARM710's unified cache and write buffer, for Exact's cost model only. The cache is write-through
// and allocates on reads, so it keeps tags and no data: memory always holds what the guest wrote, and
// fetches and loads share it. 8 KB as 4 ways of 128 sets with 16-byte lines, tagged by VA, random
// replacement. The write buffer holds 4 stores and drains them one at a time.
//
// Charges are clocks on top of the instruction table's (xscale_cost.h kArm710).
// The ARM710A runs at one core clock per bus clock. The memory charges are estimates.

namespace cost {

constexpr uint32_t kArm7100Hz = 18'432'000;

struct Arm710Charges {
    uint8_t fill;          // a line fill on a cacheable miss: four words from memory
    uint8_t uncachedLoad;  // one read that bypasses the cache
    uint8_t store;         // one write to memory, from the buffer or straight
};

constexpr Arm710Charges kArm710Charges = {10, 4, 4};

// ARM610 can queue eight words from two addresses. Sequential words of one instruction share an address.
struct Arm610WriteBuffer {
    static constexpr unsigned kWords = 8, kAddresses = 2;
    uint64_t words[kWords], addresses[kAddresses], lastIssue;
    uint32_t nextAddress;
    unsigned wordSlot, addressSlot;

    uint64_t lastDrain() const { return words[(wordSlot + kWords - 1) % kWords]; }

    uint32_t emptyWait(uint64_t now) const {
        const uint64_t last = lastDrain();
        return last > now ? uint32_t(last - now) : 0;
    }

    uint32_t write(uint32_t va, bool bufferable, uint64_t issue, uint64_t now, uint32_t clocks) {
        if (!bufferable) return emptyWait(now) + clocks;
        const bool sequential = lastIssue == issue && nextAddress == va && (va & 0xfff);
        const unsigned slot = sequential ? addressSlot ^ 1 : addressSlot;
        const uint64_t ready = std::max(now, std::max(words[wordSlot], sequential ? 0 : addresses[slot]));
        const uint64_t done = std::max(ready, lastDrain()) + clocks;
        words[wordSlot] = addresses[slot] = done;
        wordSlot = (wordSlot + 1) % kWords;
        addressSlot = slot ^ 1;
        lastIssue = issue;
        nextAddress = va + 4;
        return uint32_t(ready - now);
    }

    template <class A> void state(A& a) {
        for (auto& word : words) a.Do64(word);
        for (auto& address : addresses) a.Do64(address);
        a.Do64(lastIssue).Do32(nextAddress);
        uint32_t word = wordSlot, address = addressSlot;
        a.Do32(word).Do32(address).Require(word < kWords && address < kAddresses, "ARM610 write buffer");
        wordSlot = word;
        addressSlot = address;
    }
};

struct Arm710Cache {
    static constexpr unsigned kSets = 128, kWays = 4, kBuffer = 4;
    static constexpr uint32_t kValid = 1u << 31;

    uint32_t tag[kSets][kWays];  // VA >> 4 | kValid
    uint32_t random;
    uint64_t drain[kBuffer];  // when each buffer slot's write is done
    unsigned next;            // the slot the next buffered store takes
    Arm610WriteBuffer arm610;
    // Host lookup hint only. Check the full tag after replacement, invalidation or a state load.
    uint8_t arm610Way[256];

    void reset() {
        std::memset(tag, 0, sizeof(tag));
        random = 1;
        std::memset(drain, 0, sizeof(drain));
        next = 0;
        arm610 = {};
        std::memset(arm610Way, 0, sizeof(arm610Way));
    }

    void invalidate() { std::memset(tag, 0, sizeof(tag)); }

    // Clocks until every buffered write is done.
    uint32_t emptyWait(uint64_t now) const {
        uint64_t last = 0;
        for (uint64_t d : drain) last = d > last ? d : last;
        return last > now ? uint32_t(last - now) : 0;
    }

    // A fetch or load. Misses and uncached reads wait for the write buffer first.
    uint32_t read(uint32_t va, bool cacheable, uint64_t now, const Arm710Charges& k) {
        if (!cacheable) return emptyWait(now) + k.uncachedLoad;
        const uint32_t want = (va >> 4) | kValid;
        uint32_t* set = tag[(va >> 4) & (kSets - 1)];
        for (unsigned w = 0; w < kWays; w++)
            if (set[w] == want) return 0;
        random = random * 1664525u + 1013904223u;
        set[(random >> 30) & (kWays - 1)] = want;
        return emptyWait(now) + k.fill;
    }

    // ARM610 has four sets of 64 ways. Use the same tag storage with transposed sets.
    uint32_t readArm610(uint32_t va, bool cacheable, uint64_t now, const Arm710Charges& k) {
        if (!cacheable) return arm610.emptyWait(now) + k.uncachedLoad;
        const uint32_t line = va >> 4, want = line | kValid;
        const unsigned set = line & 3;
        auto& hint = arm610Way[line & 255];
        if (tag[hint][set] == want) return 0;
        for (unsigned way = 0; way < 64; ++way) {
            if (tag[way][set] == want) {
                hint = way;
                return 0;
            }
        }
        random = random * 1664525u + 1013904223u;
        hint = random >> 26;
        tag[hint][set] = want;
        return arm610.emptyWait(now) + k.fill;
    }

    // A store: never allocates; a bufferable one waits only for a free slot, the rest for the whole buffer.
    uint32_t write(bool bufferable, uint64_t now, const Arm710Charges& k) {
        if (!bufferable) return emptyWait(now) + k.store;
        uint64_t last = 0;
        for (uint64_t d : drain) last = d > last ? d : last;
        const uint64_t freeAt = drain[next];
        const uint32_t wait = freeAt > now ? uint32_t(freeAt - now) : 0;
        const uint64_t start = now + wait > last ? now + wait : last;
        drain[next] = start + k.store;
        next = (next + 1) % kBuffer;
        return wait;
    }
};

}  // namespace cost

// The ARM710T cost model between two run calls, for a saved machine: the cache tags, the write buffer and the
// clock its drain times count from (cpuArm710CostCapture, cpuArm710CostApply).
struct Arm710CostState {
    static constexpr uint32_t stateVersion = 1;
    cost::Arm710Cache cache{};
    uint64_t clock = 0;
    template <class A> void state(A& a, bool arm610 = false) {
        for (auto& set : cache.tag) a.DoBuffer32(set, cost::Arm710Cache::kWays);
        a.Do32(cache.random);
        for (auto& d : cache.drain) a.Do64(d);
        uint32_t next = cache.next;
        a.Do32(next);
        cache.next = next;
        a.Do64(clock).Require(cache.next < cost::Arm710Cache::kBuffer, "write buffer");
        if (arm610) cache.arm610.state(a);
    }
};

#endif
