#pragma once

#include <array>
#include <cstdint>

namespace M68k32 {

enum class Size : uint8_t { byte = 1, word = 2, longWord = 4 };
enum class Space : uint8_t {
    userData = 1, userProgram = 2, supervisorData = 5, supervisorProgram = 6, cpu = 7,
};
enum class Cycle : uint8_t { data, fetch, acknowledge, breakpoint, stopBroadcast };

// The board transfers big-endian values, including CPU-space transfers.
struct Access {
    uint32_t address;
    uint32_t value;
    Size size;
    Space space;
    Cycle cycle;
    bool write;
};

enum class BusStatus { ok, error, autovector, spurious };
struct BusResult {
    uint32_t value{};
    unsigned waitCycles{};
    BusStatus status{};
};

struct Bus {
    void* context{};
    BusResult (*transfer)(void*, const Access&){};
    void (*resetDevices)(void*){};
};

struct Registers {
    std::array<uint32_t, 8> d{};
    std::array<uint32_t, 8> a{};
    uint32_t pc{};
    // A7 holds the active stack. Only the inactive bank is read from these fields.
    uint32_t usp{};
    uint32_t ssp{};
    uint32_t vbr{};
    uint16_t sr{0x2700};
    uint8_t sfc{};
    uint8_t dfc{};
};

enum class Model { cpu32, cpu32Plus };

enum class StepResult { retired, exception, sleeping, debugStop, halted };
struct Step {
    StepResult result;
    unsigned cycles;
};

class Cpu {
   public:
    explicit Cpu(Bus interface, Model variant = Model::cpu32) : bus(interface), model(variant) {}
    bool reset();
    Step step();
    const Registers& registers() const { return state; }
    void setRegisters(const Registers& registers);
    // The board holds the highest pending level until its source clears.
    void setInterrupt(unsigned level);
    void setCachedFetch(bool enabled) { cachedFetch = enabled; }
    void setBackgroundDebug(bool enabled) { backgroundDebug = enabled; }
    void resumeDebug() { debug = false; }

    template <class Archive> void session(Archive& archive) {
        for (auto& value : state.d) archive.Do32(value);
        for (auto& value : state.a) archive.Do32(value);
        archive.Do32(state.pc).Do32(state.usp).Do32(state.ssp).Do32(state.vbr)
            .Do16(state.sr).Do8(state.sfc).Do8(state.dfc).Do32(interrupt)
            .DoBool(levelSeven).DoBool(stopped).DoBool(debug).DoBool(halted)
            .DoBool(cachedFetch).Require(interrupt <= 7 && state.sfc <= 7 && state.dfc <= 7,
                                         "CPU interrupt level or function code");
    }

   private:
    enum class OperandKind { data, address, memory, immediate };
    struct Operand {
        OperandKind kind;
        uint32_t value;
        unsigned postRegister{8};
        unsigned postAmount{};
        bool programRelative{};
    };
    struct Fault {
        Access access;
        unsigned vector;
    };
    struct Trap {
        unsigned vector;
        unsigned format;
        uint32_t returnPc;
    };

    Bus bus;
    Model model;
    Registers state;
    uint32_t instructionPc{};
    uint16_t instruction{};
    unsigned clocks{};
    unsigned interrupt{};
    bool levelSeven{};
    bool stopped{};
    bool debug{};
    bool backgroundDebug{true};
    bool halted{};
    bool cachedFetch{};
    bool flowChanged{};
    bool returning{};
    bool enteredException{};
    unsigned movemTransfers{};
    bool movemActive{};
    bool modifyCycle{};

    uint32_t transfer(Access access);
    Space dataSpace() const;
    Space programSpace() const;
    uint16_t fetchWord();
    uint32_t fetchLong();
    uint32_t immediate(Size size);
    uint32_t indexedAddress(uint32_t base);
    Operand effectiveAddress(unsigned mode, unsigned reg, Size size);
    uint32_t readOperand(const Operand& op, Size size);
    void writeOperand(const Operand& op, Size size, uint32_t value);
    void finishOperand(const Operand& op);
    uint32_t readEa(unsigned ea, Size size);
    void push(Size size, uint32_t value);
    uint32_t pop(Size size);
    void setStatus(uint16_t sr);
    void branch(uint32_t address);
    void enterException(Trap trap, const Fault* fault = nullptr, unsigned level = 0);
    void takeInterrupt();
    [[noreturn]] void illegal() const;
    void requireSupervisor() const;
    bool condition(unsigned cc) const;
    void logicFlags(uint32_t value, Size size);
    uint32_t arithmetic(uint32_t dst, uint32_t src, Size size, bool subtract,
                        bool extended = false, bool compare = false);
    uint32_t bcd(uint32_t dst, uint32_t src, bool subtract);
    void groupZero(uint16_t op);
    void groupFour(uint16_t op);
    void groupFive(uint16_t op);
    void groupSix(uint16_t op);
    void binary(uint16_t op);
    void shift(uint16_t op);
    void cpu32(uint16_t op);
    struct MovemRestart {
        uint32_t nextAddress;
        uint32_t value;
        unsigned attempted;
        bool write;
    };
    void movem(uint16_t op, const MovemRestart* restart = nullptr);
    void returnFromException();
    void longMultiplyDivide(uint16_t op);
    void execute(uint16_t op);
};

}  // namespace M68k32
