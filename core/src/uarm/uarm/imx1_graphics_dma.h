#ifndef FROND_IMX1_GRAPHICS_DMA_H
#define FROND_IMX1_GRAPHICS_DMA_H

#include <memory>
#include "imx1_bootstrap.h"
#include "imx1_cs5_configuration.h"
#include "imx1_eim.h"
#include "imx1_graphics_memory.h"

// Graphics memory as a memory-to-memory DMA reaches it: through the EIM's CS5 set-up like a CPU access, with
// its wait clocks a beat, in the virtual graphics profile only. The references are the machine's own.
struct Imx1GraphicsDma final : Imx1DmaExternal {
    // The wait clocks of one CS5 access, false where they can't be counted.
    using Clocks = bool (*)(const void* context, uint32_t& perBeat);
    Imx1GraphicsDma(const std::unique_ptr<Imx1GraphicsMemory>& memory, const Imx1Cs5Configuration& configuration,
                    const Imx1Eim& eim, Clocks clocksFunction, const void* clocksContext)
        : memory(memory), configuration(configuration), eim(eim), clocksFunction(clocksFunction),
          clocksContext(clocksContext) {}
    const std::unique_ptr<Imx1GraphicsMemory>& memory;
    const Imx1Cs5Configuration& configuration;
    const Imx1Eim& eim;
    Clocks clocksFunction;
    const void* clocksContext;

    bool owns(uint32_t address) const override {
        return memory && configuration.virtualProfile() && Imx1GraphicsMemory::owns(address);
    }
    Imx1BootstrapAccess check(uint32_t address, uint32_t size, bool write) const override {
        const auto transfer = eim.cs5Transfer(address, size, write);
        if (transfer == Imx1EimAccess::width) return Imx1BootstrapAccess::width;
        if (transfer != Imx1EimAccess::ok) return Imx1BootstrapAccess::sideEffect;
        if (!configuration.memoryReady(eim)) return Imx1BootstrapAccess::sequence;
        return memory->validate(configuration, eim, address, size);
    }
    void move(uint32_t address, uint32_t size, bool write, uint32_t& value) override {
        const auto status = memory->access(configuration, eim, address, size, write, value);
        assert(status == Imx1BootstrapAccess::ok);
        (void)status;
    }
    bool clocks(uint32_t& perBeat) const override { return clocksFunction(clocksContext, perBeat); }
    // Whole ranges only inside the internal or the external bank's window, where every beat resolves the
    // same way and contains() over the range holds exactly when it holds for each beat.
    static bool linear(uint32_t address, uint32_t count) {
        const uint64_t end = uint64_t(address) + count;
        return (address >= 0x16100000 && end <= 0x16160000) || (address >= 0x16800000 && end <= 0x17000000);
    }
    bool checkRange(uint32_t address, uint32_t count, uint32_t size, bool write,
                    Imx1BootstrapAccess& status) const override {
        if (!count || !linear(address, count) || !owns(address)) return false;
        // Every beat is aligned as the first one is, and the EIM and memory checks don't depend on the address.
        status = check(address, size, write);
        if (status != Imx1BootstrapAccess::ok) return true;
        status = memory->contains(configuration, eim, address - 0x16000000, count) ? Imx1BootstrapAccess::ok :
                                                                                   Imx1BootstrapAccess::sequence;
        return true;
    }
    uint8_t* span(uint32_t address, uint32_t count, bool) override {
        // Writes through the host GPU's copy go a beat at a time for its page marks and mirror.
        if (!count || !linear(address, count) || !owns(address) || memory->gpuResidency()) return nullptr;
        unsigned bank = 0;
        uint32_t offset = 0;
        return memory->gpuSpan(configuration, eim, address - 0x16000000, count, bank, offset);
    }
    void written(uint32_t address, uint32_t count, uint32_t size) override {
        unsigned bank = 0;
        uint32_t offset = 0;
        memory->contains(configuration, eim, address - 0x16000000, count, &bank, &offset);
        memory->noteWrites(bank, offset, offset + count, count / size);
    }
};

#endif
