#include "tc6393.h"

#include <array>
#include <cstdlib>
#include <cstring>

#include "mem.h"
#include "nand.h"
#include "savestate/savestateAll.h"
#include "spitz_nand.h"

namespace {
constexpr uint32_t chipBase = 0x10000000;
constexpr uint32_t chipSize = 0x200;
constexpr uint32_t nandBase = chipBase + 0x1000;
constexpr uint32_t nandSize = 0x1000;

constexpr unsigned revision = 0x08;
constexpr unsigned interruptStatus = 0x50;
constexpr unsigned interruptMask = 0x52;
constexpr unsigned gpioStatus = 0x64;
constexpr unsigned gpioData = 0x78;
constexpr unsigned gpioOutputEnable = 0x7c;
constexpr unsigned gpioBanks = 3;

constexpr uint8_t chipEnable = 0x10;
constexpr uint8_t writeEnable = 0x80;
constexpr uint8_t commandLatch = 1;
constexpr uint8_t addressLatch = 2;
constexpr uint8_t eccMask = 0x60;
constexpr uint8_t eccCount = 0x20;
constexpr uint8_t eccResult = 0x40;
constexpr uint8_t eccReset = 0x60;
constexpr uint8_t resetCommand = 0xff;
constexpr uint8_t statusCommand = 0x70;
constexpr uint8_t readyInterrupt = 1;

struct EccStep {
    uint16_t lines{};
    uint8_t columns{};

    void Add(uint8_t position, uint8_t value) {
        columns ^= value;
        if (__builtin_parity(value)) {
            for (unsigned bit = 0; bit < 8; ++bit)
                lines ^= 1u << (2 * bit + ((position >> bit) & 1));
        }
    }

    uint8_t ColumnCode() const {
        constexpr uint8_t masks[] = {0x55, 0xaa, 0x33, 0xcc, 0x0f, 0xf0};
        uint8_t parity = 0;
        for (unsigned bit = 0; bit < 6; ++bit)
            parity |= __builtin_parity(columns & masks[bit]) << bit;
        return uint8_t((parity << 2) ^ 0xff);
    }
};
}

struct Tc6393 {
    ArmMem* mem{};
    NAND* flash{};
    void (*irq)(void*, bool){};
    void* irqContext{};
    void (*registerObserver)(void*, unsigned, unsigned){};
    void* registerContext{};
    std::array<uint8_t, chipSize> registers{};
    std::array<uint8_t, gpioBanks> gpioInputs{};
    uint8_t irqSources{};
    uint8_t mode{};
    uint8_t lastCommand{};
    uint8_t nandInterrupt{};
    uint8_t nandInterruptMask{0xff};
    uint8_t resultOffset{};
    uint16_t eccPosition{};
    std::array<EccStep, 2> ecc{};

    void UpdateIrq() const {
        if (irq) irq(irqContext, (irqSources & ~registers[interruptMask]) != 0);
    }

    void UpdateNandIrq() {
        tc6393SetIrq(this, Tc6393Irq::nand, (nandInterrupt & ~nandInterruptMask) != 0);
    }

    void AddEcc(uint8_t value) {
        if ((mode & eccMask) != eccCount || eccPosition >= 512) return;
        ecc[eccPosition / 256].Add(uint8_t(eccPosition), value);
        ++eccPosition;
    }

    uint8_t ReadEcc() {
        // The second step's line parity is split across words 1 and 2.
        const uint16_t first = ecc[0].lines ^ 0xffff;
        const uint16_t second = ecc[1].lines ^ 0xffff;
        const uint8_t result[] = {uint8_t(first), uint8_t(first >> 8), ecc[0].ColumnCode(),
                                  uint8_t(second), uint8_t(second >> 8), ecc[1].ColumnCode()};
        if (resultOffset >= sizeof(result)) return 0xff;
        return result[resultOffset++];
    }

    uint8_t ReadData() {
        if (!(mode & chipEnable) || (mode & eccMask) == eccReset) return 0xff;
        if ((mode & eccMask) == eccResult) return ReadEcc();
        uint8_t value;
        if (!nandRead(flash, mode & commandLatch, mode & addressLatch, &value)) return 0xff;
        if (lastCommand == statusCommand)
            return value | ((mode & writeEnable) ? 0x80 : 0);
        AddEcc(value);
        return value;
    }

    void WriteData(uint8_t value) {
        if (!(mode & chipEnable)) return;
        const bool cle = mode & commandLatch;
        const bool ale = mode & addressLatch;
        if (cle && !ale) {
            if (!nandIsReady(flash) && value != resetCommand && value != statusCommand) return;
            lastCommand = value;
            if ((value == 0x10 || value == 0xd0) && !(mode & writeEnable)) {
                nandWrite(flash, true, false, resetCommand);
                nandSetLastOperationFailed(flash, true);
                return;
            }
        } else if (!nandIsReady(flash)) {
            return;
        }
        if (nandWrite(flash, cle, ale, value) && !cle && !ale) AddEcc(value);
    }

    void SetMode(uint8_t value) {
        mode = value;
        if ((mode & eccMask) == eccReset) {
            ecc = {};
            eccPosition = 0;
        }
        if ((mode & eccMask) == eccResult) resultOffset = 0;
    }

    template <typename T>
    void State(T& helper) {
        helper.DoBuffer(registers.data(), registers.size())
            .DoBuffer(gpioInputs.data(), gpioInputs.size())
            .Do(typename T::Pack8() << irqSources << mode << lastCommand << nandInterrupt)
            .Do(typename T::Pack8() << nandInterruptMask << resultOffset << ecc[0].columns << ecc[1].columns)
            .Do16(eccPosition)
            .Do16(ecc[0].lines)
            .Do16(ecc[1].lines);
    }
};

namespace {
bool ChipAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* buffer) {
    const uint32_t offset = pa - chipBase;
    if ((size != 1 && size != 2 && size != 4) || offset + size > chipSize) return false;
    auto& chip = *static_cast<Tc6393*>(context);
    auto* data = static_cast<uint8_t*>(buffer);
    bool changed = false;
    for (unsigned i = 0; i < size; ++i) {
        const unsigned reg = offset + i;
        if (write) {
            if (reg == revision || reg == interruptStatus ||
                (reg >= gpioStatus && reg < gpioStatus + gpioBanks)) continue;
            changed |= chip.registers[reg] != data[i];
            chip.registers[reg] = data[i];
            if (reg == interruptMask) chip.UpdateIrq();
        } else if (reg == interruptStatus) {
            data[i] = chip.irqSources;
        } else if (reg >= gpioStatus && reg < gpioStatus + gpioBanks) {
            const unsigned bank = reg - gpioStatus;
            const uint8_t outputs = chip.registers[gpioOutputEnable + bank];
            data[i] = (chip.gpioInputs[bank] & ~outputs) | (chip.registers[gpioData + bank] & outputs);
        } else {
            data[i] = reg == revision ? 3 : chip.registers[reg];
        }
    }
    if (changed && chip.registerObserver) chip.registerObserver(chip.registerContext, offset, size);
    return true;
}

bool NandAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* buffer) {
    if (size != 1 && size != 2 && size != 4) return false;
    auto& chip = *static_cast<Tc6393*>(context);
    auto* bytes = static_cast<uint8_t*>(buffer);
    const uint32_t reg = pa - nandBase;
    if (reg == 0) {
        const unsigned transfers = write && (chip.mode & (commandLatch | addressLatch)) ? 1 : size;
        for (unsigned i = 0; i < transfers; ++i) {
            if (write)
                chip.WriteData(bytes[i]);
            else
                bytes[i] = chip.ReadData();
        }
        return true;
    }
    if (write) {
        switch (reg) {
            case 4: chip.SetMode(bytes[0]); break;
            case 6:
                chip.nandInterrupt &= ~bytes[0];
                chip.UpdateNandIrq();
                break;
            case 7:
                chip.nandInterruptMask = bytes[0];
                chip.UpdateNandIrq();
                break;
        }
    } else {
        std::memset(bytes, 0, size);
        switch (reg) {
            case 4: bytes[0] = chip.mode; break;
            case 5: bytes[0] = nandIsReady(chip.flash) ? 0 : 0x80; break;
            case 6: bytes[0] = chip.nandInterrupt; break;
            case 7: bytes[0] = chip.nandInterruptMask; break;
        }
    }
    return true;
}

void NandReady(void* context, bool ready) {
    if (!ready) return;
    auto& chip = *static_cast<Tc6393*>(context);
    chip.nandInterrupt |= readyInterrupt;
    chip.UpdateNandIrq();
}
}

Tc6393* tc6393Init(ArmMem* mem, Reschedule reschedule, uint8_t* raw, size_t size,
                  const MemoryBuffer* pageBuffer, void (*irq)(void*, bool), void* context) {
    if (size != spitzTosaRawSize) return nullptr;
    auto* chip = new Tc6393;
    chip->mem = mem;
    chip->irq = irq;
    chip->irqContext = context;
    chip->registers[interruptMask] = 0xff;
    constexpr NandSpecs specs{528, 4096, 5, NAND_FLAG_SAMSUNG_ADDRESSED_VIA_AREAS, 2, {0x98, 0x76}};
    chip->flash = nandInit(raw, pageBuffer, reschedule, size, &specs, NandReady, chip);
    if (!chip->flash || !memRegionAdd(mem, chipBase, chipSize, ChipAccess, chip) ||
        !memRegionAdd(mem, nandBase, nandSize, NandAccess, chip)) {
        tc6393Destroy(chip);
        return nullptr;
    }
    return chip;
}

void tc6393Destroy(Tc6393* chip) {
    if (!chip) return;
    memRegionRemove(chip->mem, chipBase, chipSize, chip);
    memRegionRemove(chip->mem, nandBase, nandSize, chip);
    if (chip->flash) nandDestroy(chip->flash);
    delete chip;
}

NAND* tc6393GetNand(Tc6393* chip) { return chip->flash; }

void tc6393SetRegisterObserver(Tc6393* chip, void (*notify)(void*, unsigned, unsigned), void* context) {
    chip->registerObserver = notify;
    chip->registerContext = context;
}

uint8_t tc6393Register8(const Tc6393* chip, unsigned offset) {
    return offset < chip->registers.size() ? chip->registers[offset] : 0;
}

void tc6393SetIrq(Tc6393* chip, Tc6393Irq source, bool raised) {
    const uint8_t bit = 1 << unsigned(source);
    if (raised)
        chip->irqSources |= bit;
    else
        chip->irqSources &= ~bit;
    chip->UpdateIrq();
}

void tc6393SetGpioInput(Tc6393* chip, unsigned pin, bool high) {
    if (pin >= gpioBanks * 8) return;
    const uint8_t bit = 1 << (pin % 8);
    auto& bank = chip->gpioInputs[pin / 8];
    if (high)
        bank |= bit;
    else
        bank &= ~bit;
}

bool tc6393GpioOutput(const Tc6393* chip, unsigned pin) {
    if (pin >= gpioBanks * 8) return false;
    const unsigned bank = pin / 8;
    const uint8_t bit = 1 << (pin % 8);
    return (chip->registers[gpioData + bank] & chip->registers[gpioOutputEnable + bank] & bit) != 0;
}

template <typename T>
void tc6393Save(Tc6393* chip, T& savestate) {
    auto* chunk = savestate.GetChunk(ChunkType::tc6393, 0);
    if (!chunk) std::abort();
    SaveChunkHelper helper(*chunk);
    chip->State(helper);
    nandSave(chip->flash, savestate);
}

template <typename T>
void tc6393Load(Tc6393* chip, T& loader) {
    auto* chunk = loader.GetChunkOrFail(ChunkType::tc6393, 0, "TC6393");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    chip->State(helper);
    nandLoad(chip->flash, loader);
    chip->UpdateIrq();
}

template void tc6393Save(Tc6393*, Savestate<ChunkType>&);
template void tc6393Save(Tc6393*, SavestateProbe<ChunkType>&);
template void tc6393Load(Tc6393*, SavestateLoader<ChunkType>&);
