#ifndef FROND_IPAQ210_BOOT_H
#define FROND_IPAQ210_BOOT_H

#include <array>
#include <cstddef>
#include <cstdint>

#include "pxa_I2C.h"

class SocPxa3xx;
struct NAND;

namespace ipaq210Boot {
constexpr uint32_t entry = 0x5c014000;
constexpr uint32_t ddrBase = 0x80000000;
constexpr uint32_t ddrBootAlias = 0xa0000000;
constexpr uint32_t ddrAlias = 0xbc000000;
constexpr uint32_t ddrSize = 128 * 1024 * 1024;

class QuickLogic {
public:
    bool Attach(ArmMem* memory);
    template <typename T> void SaveLoad(T& state) {
        state.Do32(control).Do32(usbPower).Do32(usbControl).Do32(usbEndpointControl).Do32(peripheralClocks);
    }

private:
    static bool Access(void*, uint32_t, uint_fast8_t, bool, void*);

    uint32_t control = 0;
    uint32_t usbPower = 0;
    uint32_t usbControl = 0;
    uint32_t usbEndpointControl = 0;
    uint32_t peripheralClocks = 0;
};

bool MapBoard(ArmMem* memory, SocPxa3xx& soc, QuickLogic& quickLogic);
bool LoadBootImages(ArmMem* memory, NAND* nand);
bool Prepare(ArmMem* memory, SocPxa3xx& soc, QuickLogic& quickLogic, const uint8_t* nand, size_t bytes);

class TouchCodec {
public:
    void Attach(SocPxa3xx& soc);
    void SetPen(unsigned x, unsigned y, bool down);
    template <typename T> void SaveLoad(T& state) {
        for (auto& value : registers) state.Do16(value);
        state.Do16(x).Do16(y).Do16(sample).DoBool(down);
    }

private:
    static bool Read(void* context, uint32_t address, uint16_t* value);
    static bool Write(void* context, uint32_t address, uint16_t value);

    SocPxa3xx* soc = nullptr;
    std::array<uint16_t, 64> registers{};
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t sample = 0;
    bool down = false;
};

class BatteryGauge {
public:
    BatteryGauge();
    void Attach(SocPxa3xx& soc);
    template <typename T> void SaveLoad(T& state) {
        uint8_t savedPhase = uint8_t(phase);
        state.DoBuffer(memory.data(), memory.size()).Do8(address).Do8(savedPhase);
        phase = savedPhase <= uint8_t(Phase::write) ? static_cast<Phase>(savedPhase) : Phase::rom;
    }

private:
    enum class Phase : uint8_t { rom, function, readAddress, writeAddress, read, write };

    static uint8_t Transfer(void* context, bool reset, uint8_t value);

    std::array<uint8_t, 256> memory{};
    uint8_t address = 0;
    Phase phase = Phase::rom;
};

class Da9034 {
public:
    bool Attach(PxaI2c* bus);
    template <typename T> void SaveLoad(T& state) {
        state.DoBuffer(registers.data(), registers.size()).Do8(address)
            .DoBool(expectSlave).DoBool(expectRegister).DoBool(selected);
    }

private:
    static uint_fast8_t Transfer(void* context, ActionI2C action, uint_fast8_t value);

    std::array<uint8_t, 256> registers{};
    uint8_t address = 0;
    bool expectSlave = true;
    bool expectRegister = false;
    bool selected = false;
};
}

#endif
