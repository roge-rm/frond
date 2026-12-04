#pragma once
#include <array>
#include <cstdint>
#include <memory>

namespace v30 {
enum Reg { AX, CX, DX, BX, SP, BP, SI, DI };
enum Segment { ES, CS, SS, DS };
enum Flag { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, TF = 256, IF = 512, DF = 1024, OF = 2048 };
enum class Result { ok, halted, poll, brkem, unsupported };
class Cpu;
struct Bus {
    virtual uint8_t read8(uint32_t address) = 0;
    virtual void write8(uint32_t address, uint8_t value) = 0;
    virtual uint16_t read16(uint32_t address);
    virtual void write16(uint32_t address, uint16_t value);
    virtual uint8_t in8(uint16_t port) = 0;
    virtual void out8(uint16_t port, uint8_t value) = 0;
    virtual uint16_t in16(uint16_t port);
    virtual void out16(uint16_t port, uint16_t value);
    virtual void acknowledgeIrq(unsigned) {}
    virtual unsigned waitStates(bool io) const { (void)io; return 0; }
    virtual bool advanceRepeat(Cpu&, unsigned) { return false; }
    virtual const uint8_t* romPage(uint32_t) const { return nullptr; }
    // Only allow ports that preserve code mappings, waits and interrupt lines.
    virtual bool blockIoSafe(uint16_t, bool) const { return false; }
    virtual void advanceBlock(unsigned) {}
    virtual bool busy() { return false; }
    virtual ~Bus() = default;
};
struct Operand { bool reg; unsigned index; uint16_t offset; unsigned segment; };
class Cpu {
public:
    explicit Cpu(Bus& b, bool fast = false);
    Bus& bus;
    std::array<uint16_t, 8> r{};
    std::array<uint16_t, 4> s{};
    uint16_t ip = 0, flags = 0xf002, start = 0;
    void reset();
    Result step();
    bool runRomBlocks(unsigned budget, unsigned fetchWait, unsigned ioWait, bool writable);
    uint64_t instructions() const { return retired; }
    unsigned clocks() const { return lastClocks; }
    unsigned clocksAdvanced() const { return repeatClocks; }
    bool sleeping() const { return halted; }
    // Supply a pending vector, or -1 to withdraw the interrupt request.
    void irq(int vector) { irqVector = vector; }
    void nmi() { nmiPending = true; }
    void flush();
    void seedQueue(const uint8_t* bytes, unsigned size);
private:
    enum class BlockOp : uint8_t {
        stop, alu, adjust, move, immediate, exchange, address, push, pop, call, ret,
        jcc, loop, jump, lods, xlat, scas, unary, shift, input, output
    };
    struct Decoded {
        BlockOp op = BlockOp::stop;
        uint8_t length = 0, clocks = 0;
        uint8_t dst = 0, src = 0, group = 0, modrm = 0, segment = DS;
        bool word = false, immediate = false, memory = false, toMemory = false, writes = false;
        uint16_t value = 0, displacement = 0;
    };
    struct Block {
        const uint8_t* code = nullptr;
        unsigned count = 0, span = 0;
        std::array<Decoded, 12> instructions{};
    };
    std::unique_ptr<std::array<Block, 2048>> blocks;
    static Decoded decodeRom(const uint8_t* code);
    unsigned romOffset(const Decoded& d) const;
    void consumeRom(unsigned length, unsigned fetchWait, unsigned base);
    bool condition(unsigned opcode) const;
    unsigned incdec(unsigned value, bool decrement, bool word);
    uint64_t retired = 0;
    unsigned queueSize = 0;
    unsigned coreClocks = 0, prefixClocks = 0, extraClocks = 0;
    unsigned fetchClocks = 0, dataClocks = 0, repeatClocks = 0, lastClocks = 0;
    unsigned prefetchCredit = 0;
    unsigned instructionClocks() const;
    void usePrefetchClocks(unsigned clocks);
    void dataTransfer(bool split, bool io);
    void finishRepeatIteration();
    uint64_t queue = 0;
    bool halted = false, polling = false, nmiPending = false;
    int irqVector = -1, overrideSeg = -1;
    enum Shadow { none, irqOnly, segmentRead, segmentLoad };
    Shadow shadow = none;
    uint8_t fetch();
    uint16_t fetch16();
    unsigned reg(unsigned index, bool word) const;
    void setReg(unsigned index, bool word, unsigned value);
    Operand decode(uint8_t modrm);
    unsigned get(Operand op, bool word);
    void put(Operand op, bool word, unsigned value);
    unsigned input(uint16_t port, bool word);
    void output(uint16_t port, bool word, unsigned value);
    bool interruptPending() const;
    unsigned mem(unsigned seg, uint16_t off, bool word);
    void store(unsigned seg, uint16_t off, bool word, unsigned value);
    unsigned alu(unsigned operation, unsigned a, unsigned b, bool word);
    void szp(unsigned value, bool word);
    void flag(unsigned mask, bool value);
    void push(uint16_t value);
    uint16_t pop();
    void interrupt(unsigned vector, unsigned clocks = 38);
    unsigned adjustPacked(unsigned value, bool subtract);
    void decimal(uint8_t opcode);
    void shift(uint8_t opcode);
    unsigned shiftValue(unsigned value, unsigned kind, bool word, unsigned count);
    void multiplyDivide(uint8_t opcode);
    void decimalString(uint8_t opcode);
    Result bitField(uint8_t opcode);
    Result extended(uint8_t opcode);
    Result execute(uint8_t opcode, uint8_t repeat);
};
}
