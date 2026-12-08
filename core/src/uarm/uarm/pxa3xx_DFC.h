#ifndef FROND_PXA3XX_DFC_H
#define FROND_PXA3XX_DFC_H

#include "CPU.h"
#include "ipaq210_nand_image.h"
#include "nand.h"
#include "savestate/ChunkTypeUarm.h"

template <typename T> class Savestate;
template <typename T> class SavestateLoader;

struct PxaDma;
struct PxaIc;

// The caller keeps the raw NAND store and the chip's page buffer alive.
class Pxa3xxDfc {
public:
    Pxa3xxDfc() = default;
    Pxa3xxDfc(const Pxa3xxDfc&) = delete;
    Pxa3xxDfc& operator=(const Pxa3xxDfc&) = delete;

    bool Init(ArmMem* mem, PxaIc* ic, PxaDma* dma, Reschedule reschedule, uint8_t* raw,
              size_t size, const MemoryBuffer* pageBuffer);
    ~Pxa3xxDfc();

    NAND* Flash() const { return flash; }
    static constexpr uint32_t base = 0x43100000;
    static constexpr unsigned irq = 45;
    static constexpr unsigned dataDma = 97;
    static constexpr unsigned commandDma = 99;

    template <typename T> void Save(T& state);
    void Load(SavestateLoader<ChunkType>& loader);

private:
    template <typename T> void DoSaveLoad(T& state);
    enum class Phase : uint8_t { stopped, command, readBusy, readData, writeData, writeBusy, eraseBusy };
    enum class Command { read, program, erase, id, status, reset };

    static bool Access(void* self, uint32_t address, uint_fast8_t size, bool write, void* buffer);
    static void Ready(void* self, bool ready);
    bool Register(uint32_t offset, bool write, uint32_t& value);
    bool Execute();
    bool Transfer(uint_fast8_t width, bool write, uint32_t& value);
    size_t ReadLimit() const;
    bool BeginPage(Command kind);
    bool NextPage(Command kind);
    bool NandCommand(uint8_t cmd);
    bool SendAddress(unsigned cycles);
    void StartData(Phase direction, size_t size);
    void Finish(bool page, bool failed = false);
    void UpdateSignals();
    bool DmaRequest(bool command) const;
    void OnReady();
    bool FillPage();
    bool ProgramPage();
    void CheckEcc();

    ArmMem* mem = nullptr;
    PxaIc* ic = nullptr;
    PxaDma* dma = nullptr;
    NAND* flash = nullptr;

    Phase phase = Phase::stopped;
    uint32_t control = 0x00020fff;
    uint32_t status = 0;
    uint32_t timing0 = 0, timing1 = 0, readDelay = 0, badAddress = 0;
    unsigned pagesLeft = 0;
    uint8_t pageCount = 0;
    std::array<uint32_t, 3> command{};
    unsigned words = 0;
    size_t cursor = 0, length = 0, dataBytes = 0;
    std::array<uint8_t, ipaq210Nand::pageSize> data{};
};

#endif
