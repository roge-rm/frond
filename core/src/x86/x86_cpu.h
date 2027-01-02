#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <cstddef>
#include <vector>

namespace frond::x86 {

enum Register { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
enum SegmentIndex { ES, CS, SS, DS, FS, GS };
enum Flag { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, TF = 256, IF = 512,
            DF = 1024, OF = 2048, IOPL = 0x3000, NT = 0x4000, RF = 0x10000,
            VM = 0x20000, AC = 0x40000 };
enum class Model { i386, i486 };
enum class Engine { exact, fast };
enum class StepResult { executed, halted, unsupported, fault };

struct CodeView {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

struct Bus {
    virtual ~Bus() = default;
    virtual uint32_t read(uint32_t address, unsigned bytes) = 0;
    // Return the current side-effect-free bytes in this mapping, or an empty span.
    virtual CodeView codeBytes(uint32_t address);
    virtual void write(uint32_t address, unsigned bytes, uint32_t value) = 0;
    virtual uint32_t in(uint16_t port, unsigned bytes);
    virtual void out(uint16_t port, unsigned bytes, uint32_t value);
};

struct Segment {
    uint16_t selector = 0;
    uint32_t base = 0;
    uint32_t limit = 0xffff;
    uint16_t attr = 0x93;
    bool wide() const { return (attr & 0x4000) != 0; }
};

struct Table {
    uint32_t base = 0;
    uint16_t limit = 0;
};

struct State {
    std::array<uint32_t, 8> regs{};
    std::array<Segment, 6> segments{};
    Segment ldtr{}, tr{};
    Table gdtr{}, idtr{0, 0x3ff};
    std::array<uint32_t, 8> dr{};
    uint32_t eip = 0xfff0, eflags = 2, cr0 = 0, cr2 = 0, cr3 = 0;
    // CPU clocks exclude board wait states. Instruction costs are provisional.
    uint64_t cycles = 0, instructions = 0;
    uint8_t interruptShadow = 0;
    bool halted = false, nmiBlocked = false;
};

class Cpu {
public:
    explicit Cpu(Bus& bus, Model model = Model::i486, Engine engine = Engine::exact);
    void reset();
    StepResult step();
    bool interrupt(uint8_t vector);
    // The board retains a pending edge when the CPU cannot take it.
    bool nmi();
    const State& state() const { return s; }
    bool restore(const State& state);
    uint32_t linearIp() const { return s.segments[CS].base + s.eip; }
    uint16_t lastOpcode() const { return opcode; }
    std::string disassembleLast() const;
    uint8_t lastFault() const { return faultVector; }
    uint64_t fastSteps() const { return fastInstructions; }

private:
    enum Shadow : uint8_t { unshadowed, afterSti, afterSs };
    struct Operand {
        unsigned index;
        unsigned segment;
        uint32_t offset;
        bool reg;
    };
    struct Fault {
        uint8_t vector;
        uint16_t error;
        uint32_t address = 0;
    };
    struct Decoded {
        uint32_t address = 0;
        std::array<uint8_t, 15> bytes{};
        uint8_t length = 0, prefixLength = 0;
        uint8_t width = 0, addressWidth = 0;
        bool wide = false;
    };
    Bus& bus;
    Model model;
    State s;
    std::vector<Decoded> decodedCache;
    uint64_t fastInstructions = 0;
    bool fastFetching = false;
    bool shutdown = false;
    static Decoded decodeFast(CodeView bytes, bool wide);
    bool tryFast(unsigned& firstByte);
    unsigned operandBytes = 2, addressBytes = 2, stackBytes = 2;
    int segmentOverride = -1;
    std::array<uint8_t, 15> instructionBytes{};
    unsigned fetched = 0;
    bool instructionWide = false;
    uint32_t instructionAddress = 0;
    uint32_t start = 0;
    uint16_t opcode = 0;
    uint8_t faultVector = 0;
    unsigned repeat = 0;
    bool lock = false;

    bool protectedMode() const { return s.cr0 & 1; }
    unsigned cpl() const {
        if (!protectedMode()) return 0;
        // The real-mode CS cache has DPL 0 at entry. Only conforming code can run above its DPL.
        const auto& cs = s.segments[CS];
        return cs.attr & 4 ? cs.selector & 3 : (cs.attr >> 5) & 3;
    }
    bool paging() const { return s.cr0 & 0x80000000; }
    uint32_t translate(uint32_t linear, bool write, bool system) const;
    uint32_t readPaged(uint32_t address, unsigned bytes, bool system, bool modify) const;
    void writePaged(uint32_t address, unsigned bytes, uint32_t value, bool system);
    uint32_t readLinear(uint32_t address, unsigned bytes, bool system = false, bool modify = false) const {
        return paging() ? readPaged(address, bytes, system, modify) : bus.read(address, bytes);
    }
    void writeLinear(uint32_t address, unsigned bytes, uint32_t value, bool system = false) {
        if (paging()) writePaged(address, bytes, value, system);
        else bus.write(address, bytes, value);
    }
    void checkWrite(uint32_t address, unsigned bytes) const;
    StepResult raiseFault(const State& entry, Fault fault);
    uint32_t fetch(unsigned bytes = 1);
    uint32_t getReg(unsigned index, unsigned bytes) const;
    void setReg(unsigned index, unsigned bytes, uint32_t value);
    Operand decode(unsigned modrm);
    uint32_t memoryAddress(const Operand& operand, unsigned bytes, bool write, bool instruction = false) const;
    uint32_t get(Operand operand, unsigned bytes, bool modify = false);
    void put(Operand operand, unsigned bytes, uint32_t value);
    void push(unsigned bytes, uint32_t value);
    uint32_t pop(unsigned bytes);
    Segment descriptor(uint16_t selector) const;
    void loadSegment(unsigned index, uint16_t selector);
    void jump(uint32_t offset, unsigned bytes);
    void farJump(uint16_t selector, uint32_t offset);
    bool deliverExternal(uint8_t number);
    void vector(uint8_t number, bool software, bool hasError = false, uint16_t error = 0);
    void flagsFromStack(uint32_t value, unsigned bytes);
    void setFlag(uint32_t flag, bool value);
    void setSzp(uint32_t value, unsigned bytes);
    bool condition(unsigned code) const;
    uint32_t alu(unsigned op, unsigned bytes, uint32_t lhs, uint32_t rhs);
    uint32_t shift(unsigned op, unsigned bytes, uint32_t value, unsigned count);
    void string(unsigned op);
    bool extended(unsigned op);
    bool execute(unsigned op);
};

}
