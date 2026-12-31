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
    struct FlatRam { uint8_t* base; unsigned size; bool zeroWait; };
    virtual FlatRam flatRam() { return {}; }
    virtual ~MipsBus() = default;
    enum Access { Fetch, Read, Write };
    // Additional PClock cycles for an uncached transfer, refill or writeback.
    virtual unsigned waitCycles(Access, uint32_t, unsigned) { return 0; }
#if FROND_BE300_NAND_TIMING
#if !FROND_BE300_READS
#error "NAND probes need the Fast read timing runner"
#endif
    bool timeNand{};
    virtual uint64_t nandPollClocks(uint32_t) const { return 0; }
#endif
#if FROND_BE300_POLL
    // Remaining PClocks for which an uncached word read returns 1.
    virtual uint64_t pollClocks(uint32_t) const { return 0; }
#endif
#if FROND_BE300_READS
#if !FROND_BE300_SDRAM
#error "BE-300 read timing needs the SDRAM runner"
#endif
    // Fast uncached reads. A dispatched word or smaller takes at most 22 extra PClocks.
    virtual unsigned readStall(uint32_t, unsigned) const { return 0; }
#endif
#if FROND_BE300_SDRAM
    using FillCost = unsigned (*)(const MipsBus&, Access, uint32_t, unsigned, uint32_t);
    virtual FillCost fillCost() const { return nullptr; }
#endif
#if FROND_BE300_MODEL
#if !FROND_BE300_READS || !FROND_BE300_POLL
#error "The BE-300 timing model needs the read and drawing timing"
#endif
    // Extra PClocks fitted to a real BE-300. Fixed during a run.
    // The Fast grants below are sized from these.
    struct Costs {
        unsigned fetchLine{}, dataLine{};  // 32-byte instruction and 16-byte data refills.
        unsigned writeback{};  // One dirty 16-byte line.
        unsigned portWrite{};  // One uncached ASIC write of a word or less.
        unsigned tlbRefill{};  // Each exception to the TLB refill vector.
        unsigned multiply = 1;  // Clocks between MULT or MULTU and its MFLO.
    } costs;
    virtual unsigned writeStall(uint32_t, unsigned) const { return 0; }
#endif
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
#if FROND_BE300_SDRAM
    MipsBus::FillCost fillCost{};
#endif
    bool linked{};
    uint32_t reservation{};
    Fault execute(uint32_t op, uint32_t& next);
    Fault transfer(unsigned op, uint64_t address, unsigned rt);
};
