#include "ipaq210_boot.h"

#include "ipaq210_nand_image.h"
#include "mem_open_bus.h"
#include "pxa_AC97.h"
#include "soc_PXA3xx.h"

#include <algorithm>
#include <cstring>

namespace {
// Eboot writes the board's early output nibble before enabling other peripherals.
bool bootBoardOutput(void*, uint32_t, uint_fast8_t size, bool write, void*) {
    return size == 4 && write;
}
template <typename ReadPage>
bool copyBootImage(ArmMem* memory, ReadPage readPage, unsigned page, uint32_t address,
                   size_t bytes) {
    using namespace ipaq210Nand;
    std::array<uint8_t, pageSize> raw{};
    while (bytes) {
        if (!readPage(page, raw.data())) return false;
        const auto count = std::min(bytes, pageData);
        for (size_t i = 0; i < count; i += 4) {
            uint32_t word;
            std::memcpy(&word, raw.data() + i, sizeof(word));
            if (!memAccess<4, true>(memory, address + i, &word)) return false;
        }
        address += count;
        bytes -= count;
        ++page;
    }
    return true;
}
}

bool ipaq210Boot::QuickLogic::Attach(ArmMem* memory) {
    // QLPowerManager and QLUSB20FN map these two chip-select windows.
    return memRegionAdd(memory, 0, 0x20, Access, this) &&
           memRegionAddOpenBus(memory, 0x20, 0x40000 - 0x20) &&
           memRegionAdd(memory, 0x40000, 0x11000, Access, this) &&
           memRegionAddOpenBus(memory, 0x51000, 0x04000000 - 0x51000);
}

bool ipaq210Boot::QuickLogic::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer) {
    auto& chip = *static_cast<QuickLogic*>(context);
    if ((size != 1 && size != 2 && size != 4) || address % size) return false;
    uint32_t* reg = nullptr;
    uint32_t mask = 0;
    switch (address & ~3u) {
        case 0x10: reg = &chip.control; mask = 0x20000; break;
        case 0x18: reg = &chip.usbPower; mask = 0x10; break;
        case 0x40014: reg = &chip.usbControl; mask = 0x80; break;
        case 0x40440: reg = &chip.usbEndpointControl; mask = 0x1080; break;
        case 0x40e00: reg = &chip.peripheralClocks; mask = 3; break;
        default: break;  // No card, USB attachment or pending interrupt.
    }
    const unsigned shift = (address & 3) * 8;
    if (write && reg) {
        uint32_t data = 0;
        std::memcpy(&data, buffer, size);
        const uint32_t lanes = (UINT32_MAX >> ((4 - size) * 8)) << shift;
        *reg = (*reg & ~(lanes & mask)) | ((data << shift) & mask);
    } else if (!write) {
        const uint32_t data = reg ? *reg >> shift : 0;
        std::memcpy(buffer, &data, size);
    }
    return true;
}

bool ipaq210Boot::MapBoard(ArmMem* memory, SocPxa3xx& soc, QuickLogic& quickLogic) {
    // GPIO21 low and GPIO22 high select the PVT1 board.
    soc.Registers().SetGpioInput(21, false);
    soc.Registers().SetGpioInput(22, true);
    // The TIM load includes the blank page ahead of the OBM reset vector.
    // The boot ROM has unmapped itself from CS0.
    // A word load from the halfword pad list makes the OBM's final posted-write
    // readback land in an unused aperture. The loader discards that value.
    return quickLogic.Attach(memory) &&
           memRegionAddOpenBus(memory, 0x46190000, 4) &&
           memRegionAddOpenBus(memory, 0x14000000, 4) &&
           memRegionAdd(memory, 0x14200000, 4, bootBoardOutput, nullptr);
}

bool ipaq210Boot::LoadBootImages(ArmMem* memory, NAND* nand) {
    using namespace ipaq210Nand;
    const auto read = [nand](unsigned page, uint8_t* data) { return nandReadRawPage(nand, page, data); };
    return copyBootImage(memory, read, 0, 0x5c008000, 0xec) &&
           copyBootImage(memory, read, pagesPerBlock, 0x5c013000, 0x10000);
}

bool ipaq210Boot::Prepare(ArmMem* memory, SocPxa3xx& soc, QuickLogic& quickLogic, const uint8_t* nand, size_t bytes) {
    return memory && nand && bytes == ipaq210Nand::flashBytes && MapBoard(memory, soc, quickLogic) &&
           LoadBootImages(memory, soc.FlashController().Flash());
}

void ipaq210Boot::TouchCodec::Attach(SocPxa3xx& board) {
    soc = &board;
    pxaAC97clientAdd(soc->Audio(), Ac97PrimaryAudio, Read, Write, this);
    pxaAC97clientAdd(soc->Audio(), Ac97PrimaryModem, Read, Write, this);
    soc->Registers().SetGpioInput(89, false);
}

void ipaq210Boot::TouchCodec::SetPen(unsigned screenX, unsigned screenY, bool pressed) {
    x = 512 + std::min(screenX, 479u) * 3072 / 479;
    y = 512 + std::min(screenY, 639u) * 3072 / 639;
    down = pressed;
    soc->Registers().SetGpioInput(89, down);
}

bool ipaq210Boot::TouchCodec::Read(void* context, uint32_t address, uint16_t* value) {
    const auto& codec = *static_cast<TouchCodec*>(context);
    switch (address) {
        case 0x00: *value = 0x6174; break;
        case 0x26: *value = codec.registers[address / 2] | 0xf; break;
        case 0x54: *value = codec.down ? 0x2000 : 0; break;
        case 0x7a: *value = codec.sample | (codec.down ? 0x8000 : 0); break;
        case 0x7c: *value = 0x574d; break;
        case 0x7e: *value = 0x4c13; break;
        default: *value = codec.registers[address / 2]; break;
    }
    return true;
}

bool ipaq210Boot::TouchCodec::Write(void* context, uint32_t address, uint16_t value) {
    auto& codec = *static_cast<TouchCodec*>(context);
    // The touch driver polls bit 9 for the end of a single X or Y conversion.
    if (address == 0x74 && (value & 0x200)) {
        codec.sample = (value & 7) == 2 ? codec.x : codec.y;
        value &= ~0x200;
    }
    codec.registers[address / 2] = value;
    return true;
}

ipaq210Boot::BatteryGauge::BatteryGauge() {
    // DS276x-compatible voltage (4.10 V), charge (2200 mAh) and temperature (25 C).
    memory.fill(0xff);
    std::fill_n(memory.begin(), 0x40, 0);
    const auto store = [this](unsigned address, uint16_t value) {
        memory[address] = value >> 8;
        memory[address + 1] = value & 0xff;
    };
    store(0x0c, ((4100000 + 2440) / 4880) << 5);
    store(0x10, 2200 * 4);
    store(0x18, 25 * 256);
}

void ipaq210Boot::BatteryGauge::Attach(SocPxa3xx& soc) {
    soc.Registers().AttachOneWire(Transfer, this);
    // The charger driver reads the active-low adapter signal on GPIO91.
    soc.Registers().SetGpioInput(91, false);
}

uint8_t ipaq210Boot::BatteryGauge::Transfer(void* context, bool reset, uint8_t value) {
    auto& gauge = *static_cast<BatteryGauge*>(context);
    if (reset) {
        gauge.phase = Phase::rom;
        return 0xff;
    }

    switch (gauge.phase) {
        case Phase::rom:
            if (value == 0xcc) gauge.phase = Phase::function;
            break;
        case Phase::function:
            if (value == 0x69) gauge.phase = Phase::readAddress;
            else if (value == 0x6c) gauge.phase = Phase::writeAddress;
            break;
        case Phase::readAddress:
        case Phase::writeAddress:
            gauge.address = value;
            gauge.phase = gauge.phase == Phase::readAddress ? Phase::read : Phase::write;
            break;
        case Phase::read:
            return gauge.memory[gauge.address++];
        case Phase::write:
            if (gauge.address < 0x0c || gauge.address == 0x10 || gauge.address == 0x11 ||
                (gauge.address >= 0x20 && gauge.address < 0x40))
                gauge.memory[gauge.address] = value;
            ++gauge.address;
            break;
    }

    return 0xff;
}

bool ipaq210Boot::Da9034::Attach(PxaI2c* bus) {
    return bus && pxaI2cDeviceAdd(bus, Transfer, this);
}

uint_fast8_t ipaq210Boot::Da9034::Transfer(void* context, ActionI2C action, uint_fast8_t value) {
    auto& pmic = *static_cast<Da9034*>(context);
    switch (action) {
        case i2cStart:
        case i2cRestart:
        case i2cStop:
            pmic.expectSlave = true;
            pmic.selected = false;
            return 0;
        case i2cTx:
            if (pmic.expectSlave) {
                pmic.expectSlave = false;
                pmic.selected = (value >> 1) == 0x34;
                pmic.expectRegister = !(value & 1);
                return pmic.selected;
            }
            if (!pmic.selected) return 0;
            if (pmic.expectRegister) {
                pmic.expectRegister = false;
                pmic.address = value;
            } else {
                pmic.registers[pmic.address++] = value;
            }
            return 1;
        case i2cRx:
            return pmic.selected ? pmic.registers[pmic.address++] : 0;
    }
    return 0;
}
