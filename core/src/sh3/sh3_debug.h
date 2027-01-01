#pragma once
// The debugger's view of an SH-3: registers in GDB's order, memory through the TLB and each instruction's accesses.

#include "debug/Debugger.h"
#include "sh3_cpu.h"

namespace Sh3 {

class DebugTarget : public Debug::Target {
   public:
    explicit DebugTarget(Cpu& cpu) : cpu(cpu) {}

    const char* architecture() const override { return "sh3"; }
    unsigned registerCount() const override { return 59; }
    std::optional<uint32_t> readRegister(unsigned number) const override;
    bool writeRegister(unsigned number, uint32_t value) override;
    uint32_t pc() const override { return cpu.registers().pc; }
    void setPc(uint32_t value) override { writeRegister(16, value); }
    uint32_t stack() const override { return cpu.registers().r[15]; }
    uint32_t addressSpace() const override;
    size_t readMemory(uint32_t address, uint8_t* bytes, size_t size) const override;
    size_t writeMemory(uint32_t address, const uint8_t* bytes, size_t size) override;
    bool validBreakpoint(uint32_t address, uint32_t kind) const override { return kind == 2 && !(address & 1); }
    std::string disassemble(uint32_t opcode, uint32_t pc) const override;
    const std::vector<Debug::FaultClass>& faults() const override;
    uint32_t classify(const Debug::Instruction& instruction) override;

    // The instruction the next step runs, and after the step how it went.
    Debug::Instruction before() const;
    void after(Debug::Instruction& instruction, bool exception);
    // Instructions ran that before and after didn't see.
    void unseen() { miss = {}; }

   protected:
    // RAM and ROM only, so a read has no side effects.
    virtual bool readPhysical(uint32_t address, uint8_t& value) const = 0;
    virtual bool writePhysical(uint32_t address, uint8_t value) = 0;
    virtual bool writablePhysical(uint32_t address) const = 0;

   private:
    Cpu& cpu;
    // A TLB miss whose handler hasn't loaded an entry yet
    decltype(Debug::Instruction::passedOn) miss{};
    bool physical(uint32_t address, uint32_t& result) const;
};

}  // namespace Sh3
