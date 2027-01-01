#pragma once

#include <cstdint>
#include "mips_cost.h"

enum class MipsChip { VR4101, VR4102, VR4111, VR4121, VR4122, VR4131, VR4181, VR4181A };
enum class Accumulate { None, Madd16, Macc };

struct MipsCoreConfig {
    MipsChip chip;
    unsigned core, instructionKiB, dataKiB, branchEntries;
    Accumulate accumulate;
    bool llsc = false;
    uint32_t pclockHz{};  // Machine strap, zero until configured.
};

struct MipsBus {
    // Side-effect-free physical memory, valid until the next bus operation.
    virtual const uint8_t* direct(uint32_t, unsigned) const { return nullptr; }
    // Zero-based RAM with no bus side effects, stable for one quiet CPU batch.
    // zeroWait covers cache refills and writebacks, including evicted lines outside RAM.
    // Any stall in costs comes on top.
    struct FlatRam { uint8_t* base; unsigned size; bool zeroWait; };
    virtual FlatRam flatRam() { return {}; }
    virtual ~MipsBus() = default;
    enum Access { Fetch, Read, Write };
    // Additional PClock cycles for an uncached transfer, refill or writeback.
    virtual unsigned waitCycles(Access, uint32_t, unsigned) { return 0; }
    // Extra PClocks of a board with slower RAM and I/O, null for none. Fixed during
    // a run, MipsRunner sizes its batches from these. RAM starts at address zero.
    struct Costs {
        unsigned ramSize, ports, portSize;
        unsigned fetchLine, dataLine;  // 32-byte instruction and 16-byte data refills.
        unsigned writeback;  // One dirty 16-byte line.
        unsigned ramRead, ramWord;  // Uncached RAM read, then each further bus word.
        unsigned portRead, portWord, portWrite;  // Uncached I/O. A write costs the same per word.
        unsigned tlbRefill;  // Each exception to the TLB refill vector.
        unsigned multiply;  // Clocks between MULT or MULTU and its MFLO.
        unsigned ramWrite{};  // First word of an uncached RAM store.

        unsigned pageChange{}, pageReplace{};  // Dependent mapped word loads.
        unsigned indexInvalidate{};  // CACHE index operation, before any dirty writeback.
        unsigned exceptionEntry{};  // General vector, outside a nested exception.
        bool directJumps{}, subwordOverlap{};
        unsigned redirect(uint32_t pc, uint32_t target) const {
            // Keep the taken penalty including redirection within DispatchStalls::branch.
            return directJumps && ((pc >> 30 == 2) != (target >> 30 == 2)) ? 3 : 0;
        }
        unsigned pageLimit() const { return pageReplace > pageChange ? pageReplace : pageChange; }

        // Approximate overlap on dirty evictions from byte and halfword stores.
        // Estimate one bus clock per extra store needed to fill a word.
        unsigned eviction(Access kind, unsigned bytes) const {
            if (!subwordOverlap || kind != Write) return writeback;
            const unsigned overlap = (bytes == 1 ? 3 : bytes == 2 ? 1 : 0) * ramWord;
            return writeback > overlap ? writeback - overlap : 0;
        }
        unsigned refill(Access kind, uint32_t pa, unsigned bytes, uint32_t config) const {
            if (uint64_t(pa) + bytes > ramSize) return 0;
            if (kind != Fetch) return dataLine + (bytes - 16) / 2;
            // Without streaming the CPU waits for the whole line.
            return fetchLine + (config >> 31 ? (bytes - 4) / 2 : 0);
        }
        bool port(uint32_t pa, unsigned bytes) const {
            return pa >= ports && uint64_t(pa) + bytes <= uint64_t(ports) + portSize;
        }
        unsigned read(uint32_t pa, unsigned bytes) const {
            unsigned extra = ((pa & 3) + bytes - 1) / 4;
            if (uint64_t(pa) + bytes <= ramSize) return ramRead + extra * ramWord;
            return port(pa, bytes) ? portRead + extra * portWord : 0;
        }
        unsigned write(uint32_t pa, unsigned bytes) const {
            if (ramWrite && uint64_t(pa) + bytes <= ramSize)
                return ramWrite + ((pa & 3) + bytes - 1) / 4 * ramWord;
            return port(pa, bytes) ? portWrite * (((pa & 3) + bytes + 3) / 4) : 0;
        }
    };
    const Costs* costs{};
    // PClocks for which an uncached word read keeps returning its busy value.
    virtual uint64_t pollClocks(uint32_t) const { return 0; }
    // Little endian, physical addresses. Partial stores write only the selected bytes.
    virtual bool read(uint32_t address, unsigned bytes, uint64_t& value) = 0;
    virtual bool write(uint32_t address, unsigned bytes, uint64_t value) = 0;
};

class MipsCpu {
   public:
    enum Fault { Ok, LoadAddress, StoreAddress, InstructionBus, DataBus, Syscall, Break,
                 Reserved, Coprocessor, Overflow, Trap, Interrupt, Modified, TlbLoad, TlbStore, Watch };

    explicit MipsCpu(MipsBus& bus, MipsChip chip);
    MipsCpu(MipsBus& bus, MipsCoreConfig config) : config(config), bus(bus) { reset(); }
    enum Power { Running, Standby, Suspend, Hibernate };
    enum Reset { Cold, Soft, Nmi };
    struct Entry {
        uint64_t hi{};
        uint32_t lo[2]{}, mask{};
        bool present{};
    };
    struct Control {
        uint64_t reg[32]{};
        Entry tlb[32]{};
        Power power{};
        uint32_t decodeEpoch{};
        uint8_t external{};
        bool timer{};
    } cp0;

    void reset(Reset kind = Cold, bool mips16 = true);
    void syncVr4131Config(unsigned vtDiv);
    void advanceMasterOut(uint32_t ticks);
    void setInterrupt(unsigned line, bool high);
    void flushTranslations();
    template<class A> void state(A& a);
    uint64_t retired{}, jitInstructions{};
    void (*trace)(const MipsCpu&, uint32_t bits){};
    // step leaves faults pending for probes. Machine callers use stepSystem.
    Fault step();
    Fault stepSystem();
    void invalidateReservation() { linked = false; }

    const MipsCoreConfig config;
    MipsCost cost;
    uint32_t pclockHz{};
    uint64_t r[32]{}, hi{}, lo{};
    // Bit zero selects MIPS16 in PC, branch targets and return addresses.
    uint32_t pc{0xbfc00000}, target{}, branchPc{}, badAddress{};
    bool delay{};

   private:
    friend class MipsRunner;
    Fault finishFault(Fault f);
    Fault finishSystem(Fault f) {
        auto& v = cp0.reg;
        timed = false;
        // A fault retries the instruction. Counting the failed attempt can make
        // consecutive TLBWRs evict each other's code and data mappings forever.
        if (f == Ok) {
            ++retired;
            v[1] = v[1] <= v[6] ? 31 : v[1] - 1;
            return Ok;
        }
        return finishFault(f);
    }
    Fault decodedStep(uint32_t instruction, unsigned size, uint32_t expanded, unsigned kind);
    struct Cached {
        uint64_t page{};
        uint32_t frame{};
        uint8_t asid{};
        bool valid{}, dirty{}, uncached{};
    } soft[64]{};
    uint64_t softPresent{};  // Clear all cached translations in one store.
    // Zero-based offsets only. The board supplies a new RAM view each grant.
    struct DispatchMap {
        unsigned page = ~0u;
        unsigned frame;
        bool writable, bypass, port;
        uint8_t grant{};
        static unsigned slot(unsigned page) { return (page ^ page >> 3) & 7; }
    };
    struct {
        DispatchMap maps[8]{};
        unsigned context{}, size{};
        uint8_t grant{};
        bool changed = true;
    } dispatchCache;
    // Host lookup only. Scan each slot until its first indexed write after a flush.
    uint32_t tlbBuckets[64]{}, unindexed = ~0u;
    void clearSoftTranslations();
    bool refill{};
    bool timed{}, uncached{};
    void issue(uint32_t op);
    void predict(bool taken, uint32_t destination);
    void access(MipsBus::Access kind, uint32_t va, uint32_t pa, unsigned bytes, int action = -1);
    unsigned cop{};
    uint64_t faultAddress{};
    bool extended() const {
        return cp0.reg[12] & (kernel() ? 128 : (cp0.reg[12] & 8) ? 64 : 32);
    }
    bool kernel() const {
        const unsigned status = cp0.reg[12];
        return (status & (4 | 2)) || !(status & 24);  // ERL or EXL forces kernel mode.
    }
    int probe(uint64_t address) const;
    Cached translation(uint64_t address, const Entry& e) const {
        const unsigned size = ((e.mask | 2047) + 1) / 2;
        const unsigned lo = e.lo[!!(address & size)];
        // EntryLo bit 6 is physical bit 10 on the VR4100 series.
        const unsigned frame = ((lo << 4) & ~(size - 1)) | (uint32_t(address) & (size - 1) & ~1023u);
        return {address >> 10, frame, uint8_t(cp0.reg[10]), bool(lo & 2), bool(lo & 4), ((lo >> 3) & 7) == 2};
    }
    int fillTranslation(uint64_t address);
    Fault translate(uint64_t address, bool store, uint32_t& physical);
    Fault control(uint32_t op, uint32_t& next);
    void pending();
    MipsBus& bus;
    bool linked{};
    uint32_t reservation{};
    Fault execute(uint32_t op, uint32_t& next);
    Fault transfer(unsigned op, uint64_t address, unsigned rt);
};
