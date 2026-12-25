#ifndef FROND_PXA3XX_GCU_H
#define FROND_PXA3XX_GCU_H

#include "CPU.h"
#include "reschedule.h"
#include "savestate/ChunkTypeUarm.h"

#include <array>
#include <cstdint>

template <typename T> class Savestate;
template <typename T> class SavestateLoader;

namespace pxa3xxGcu2d { struct Surface; }
struct PxaIc;
class Pxa3xxRegisters;

// The PXA31x 2D graphics controller: registers, ring and batch buffers, and the control instructions. The pixels are
// pxa3xx_gcu_2d's, all drawn once an instruction's time is up.
class Pxa3xxGcu {
public:
    Pxa3xxGcu(ArmMem* memory, PxaIc* ic, Reschedule reschedule, const Pxa3xxRegisters& system);
    ~Pxa3xxGcu();
    Pxa3xxGcu(const Pxa3xxGcu&) = delete;
    Pxa3xxGcu& operator=(const Pxa3xxGcu&) = delete;

    static constexpr uint32_t base = 0x54000000, size = 0x100000;
    static constexpr unsigned irq = 39, clockLine = 42;

    // Steps until the work under way next changes something, 0 with none.
    uint32_t StepsToDue() const;
    void Step(uint32_t steps);
    // The clock enables or the power mode changed.
    void PowerChanged();
    // The LCD controller finished a frame.
    void LcdFrame();
    // Words written to memory, not saved.
    uint64_t MemoryWrites() const { return memoryWrites; }

    template <typename T> void Save(T& state);
    void Load(SavestateLoader<ChunkType>& loader);

private:
    template <typename T> void DoSaveLoad(T& state, uint32_t version);
    struct Buffer {
        uint32_t base = 0, step = 8, stride = 0, format = 0xb;
    };
    enum class Access { ring, batch };

    static bool Transfer(void* self, uint32_t address, uint_fast8_t size, bool write, void* buffer);
    bool Register(uint32_t offset, bool write, uint32_t& value);
    void WriteControl(uint32_t value);
    void Reset();
    bool Runnable() const;
    void Fetch();
    void Execute();
    void Finish();
    void Wait(unsigned event);
    void Latch(uint32_t events);
    void Memory(unsigned opcode);
    bool Draw();
    pxa3xxGcu2d::Surface SurfaceOf(unsigned index) const;
    unsigned Destination() const;
    void CheckBuffer(Buffer& buffer);
    void CheckFormat(uint32_t& format);
    bool Word(uint32_t address, uint32_t& value, Access kind);
    void MasterAbort(uint32_t address);
    void Settle();
    void Update();
    uint32_t Steps(uint64_t busClocks, uint64_t memoryClocks) const;
    uint32_t DrawingSteps() const;
    uint32_t ErrorSteps() const;
    void Unsupported(uint32_t word, const char* why);

    ArmMem* memory;
    PxaIc* ic;
    Reschedule reschedule;
    const Pxa3xxRegisters& system;

    uint32_t control, status, interruptId, enable, nopId, alphaSet, transparencySet;
    struct {
        uint32_t base, length, head, tail, executing;
    } ring;
    struct {
        uint32_t base, next, executing;
    } batch;
    bool inBatch;
    std::array<Buffer, 5> buffers;  // destinations 0-2, sources 0 and 1
    std::array<uint32_t, 16> scratch;
    std::array<uint32_t, 3> badAddress;  // register, target abort, master abort

    // The instruction being read or carried out.
    std::array<uint32_t, 16> packet;
    uint32_t have;
    bool busy, waiting;
    bool stalled;      // the instruction ran out of source pixels, until the unit's error counter ends it
    bool running;      // Runnable() when last looked at, not saved
    uint32_t delay;    // steps left in it
    uint32_t debt;     // steps an instruction finished early by sleep still owes, taken by the next one
    uint32_t latches;  // LCD events seen and not yet waited for, by event number

    uint64_t memoryWrites = 0;
    std::array<uint32_t, 2> reported{};  // opcodes already logged, by type
};

#endif
