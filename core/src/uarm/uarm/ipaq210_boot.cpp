#include "ipaq210_boot.h"

#include "ipaq210_nand_image.h"
#include "mem_open_bus.h"
#include "pxa_AC97.h"
#include "soc_PXA3xx.h"
#include "audio_queue.h"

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

namespace {
constexpr unsigned quickLogicIrqPin = 113;
constexpr uint32_t cfIrq = 1u << 28, usbIrq = 1u << 8, interruptSources = 0xf0000180;
}

bool ipaq210Boot::QuickLogic::Attach(ArmMem* memory, Pxa3xxRegisters& board) {
    registers = &board;
    const auto changed = [](void* context) { static_cast<QuickLogic*>(context)->UpdateIrq(); };
    cf.SetIrqChanged(changed, this);
    usb.Attach(changed, this);
    UpdateIrq();
    // QLPowerManager and QLUSB20FN map the first two windows; pcc_quicklogic.dll maps the CF socket's.
    return memRegionAdd(memory, 0, 0x20, Access, this) &&
           memRegionAddOpenBus(memory, 0x20, 0x40000 - 0x20) &&
           memRegionAdd(memory, 0x40000, 0x11000, Access, this) &&
           memRegionAddOpenBus(memory, 0x51000, CfSocket::base - 0x51000);
}

bool ipaq210Boot::QuickLogic::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer) {
    auto& chip = *static_cast<QuickLogic*>(context);
    if (address >= 0x40000) return chip.usb.Access(address - 0x40000, size, write, buffer);
    if ((size != 1 && size != 2 && size != 4) || address % size) return false;
    uint32_t* reg = nullptr;
    uint32_t mask = 0, fixed = 0;
    switch (address & ~3u) {
        case 0: fixed = 0x10042; break;  // pcc_quicklogic.dll refuses the socket without this ID.
        case 8: reg = &chip.interruptEnable; mask = interruptSources; break;
        case 0xc: fixed = chip.InterruptStatus(); break;
        case 0x10: reg = &chip.control; mask = 0x20000; break;
        case 0x18: reg = &chip.usbPower; mask = 0x10; break;
        default: break;
    }
    const unsigned shift = (address & 3) * 8;
    if (write && reg) {
        uint32_t data = 0;
        std::memcpy(&data, buffer, size);
        const uint32_t lanes = (UINT32_MAX >> ((4 - size) * 8)) << shift;
        *reg = (*reg & ~(lanes & mask)) | ((data << shift) & mask);
        if (reg == &chip.interruptEnable) chip.UpdateIrq();
    } else if (!write) {
        const uint32_t data = (reg ? *reg : fixed) >> shift;
        std::memcpy(buffer, &data, size);
    }
    return true;
}

uint32_t ipaq210Boot::QuickLogic::InterruptStatus() const {
    return (cf.CardIrq() ? cfIrq : 0) | (usb.Irq() ? usbIrq : 0);
}

void ipaq210Boot::QuickLogic::UpdateIrq() {
    if (registers) registers->SetGpioInput(quickLogicIrqPin, !(InterruptStatus() & interruptEnable));
}

bool ipaq210Boot::MapBoard(ArmMem* memory, SocPxa3xx& soc, QuickLogic& quickLogic) {
    // GPIO21 low and GPIO22 high select the PVT1 board.
    soc.Registers().SetGpioInput(21, false);
    soc.Registers().SetGpioInput(22, true);
    // The TIM load includes the blank page ahead of the OBM reset vector.
    // The boot ROM has unmapped itself from CS0.
    // A word load from the halfword pad list makes the OBM's final posted-write
    // readback land in an unused aperture. The loader discards that value.
    return quickLogic.cf.Attach(memory, soc.Registers()) && quickLogic.Attach(memory, soc.Registers()) &&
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

ipaq210Boot::Wm9713::Wm9713() { ResetRegisters(); }

void ipaq210Boot::Wm9713::ResetRegisters() {
    registers.fill(0);
    registers[0x02 / 2] = registers[0x04 / 2] = registers[0x06 / 2] = 0x8080;
    registers[0x0c / 2] = 0xe808;
    registers[0x12 / 2] = 0x8000;
    registers[0x14 / 2] = 0xd600;
    registers[0x26 / 2] = 0x7f00;
    registers[0x28 / 2] = 0x0405;
    registers[0x2a / 2] = 0x0410;
    registers[0x2c / 2] = registers[0x32 / 2] = 48000;
    playPhase = recordPhase = outputPhase = playSample = 0;
}

void ipaq210Boot::Wm9713::Attach(SocPxa3xx& board) {
    soc = &board;
    pxaAC97clientAdd(soc->Audio(), Ac97PrimaryAudio, Read, Write, this);
    pxaAC97clientAdd(soc->Audio(), Ac97PrimaryModem, Read, Write, this);
    soc->Registers().SetGpioInput(89, false);
    SetHeadphones(headphones);
}

void ipaq210Boot::Wm9713::SetPen(unsigned screenX, unsigned screenY, bool pressed) {
    x = 512 + std::min(screenX, 479u) * 3072 / 479;
    y = 512 + std::min(screenY, 639u) * 3072 / 639;
    down = pressed;
    soc->Registers().SetGpioInput(89, down);
}

bool ipaq210Boot::Wm9713::Read(void* context, uint32_t address, uint16_t* value) {
    const auto& codec = *static_cast<Wm9713*>(context);
    switch (address) {
        case 0x00: *value = 0x6174; break;
        case 0x26: *value = (codec.registers[address / 2] & 0x7f00) | 0xf; break;
        case 0x54: {
            constexpr unsigned pins[] = {1, 6, 7, 8};
            const uint16_t pin = 1u << pins[(codec.registers[0x5a / 2] >> 6) & 3];
            *value = (codec.registers[address / 2] & ~(pin | 0x2000)) |
                     (codec.down ? 0x2000 : 0) | (codec.headphones ? 0 : pin);
            break;
        }
        case 0x7a: *value = codec.sample | (codec.down ? 0x8000 : 0); break;
        case 0x7c: *value = 0x574d; break;
        case 0x7e: *value = 0x4c13; break;
        default: *value = codec.registers[address / 2]; break;
    }
    return true;
}

bool ipaq210Boot::Wm9713::Write(void* context, uint32_t address, uint16_t value) {
    auto& codec = *static_cast<Wm9713*>(context);
    if (!address) {
        codec.ResetRegisters();
        return true;
    }
    if (address == 0x28 || address >= 0x7c) return true;
    // The touch driver polls bit 9 for the end of a single X or Y conversion.
    if (address == 0x74 && (value & 0x200)) {
        codec.sample = (value & 7) == 2 ? codec.x : codec.y;
        value &= ~0x200;
    }
    codec.registers[address / 2] = value;
    return true;
}

void ipaq210Boot::Wm9713::SetHeadphones(bool in) {
    headphones = in;
    // The stock AudioPath driver reads headset detect on GPIO95.
    soc->Registers().SetGpioInput(95, in);
}

void ipaq210Boot::Wm9713::SetInput(const AudioInputSource* source) {
    if (input.disarm) input.disarm(input.context);
    input = source ? *source : AudioInputSource{};
    if (inputFenced && input.fence) input.fence(input.context, true);
}

void ipaq210Boot::Wm9713::FenceInput(bool fence) {
    if (inputFenced == fence) return;
    inputFenced = fence;
    if (input.fence) input.fence(input.context, fence);
}

unsigned ipaq210Boot::Wm9713::PlaybackRate() const {
    if (registers[0x26 / 2] & 0x5200) return 0;
    return (registers[0x2a / 2] & 1) ? std::clamp<unsigned>(registers[0x2c / 2], 8000, 48000) : 48000;
}

unsigned ipaq210Boot::Wm9713::RecordRate() const {
    if (registers[0x26 / 2] & 0x5100) return 0;
    return (registers[0x2a / 2] & 1) ? std::clamp<unsigned>(registers[0x32 / 2], 8000, 48000) : 48000;
}

AudioInputDemand ipaq210Boot::Wm9713::InputDemand() const {
    const auto mux = registers[0x14 / 2];
    const unsigned left = (mux >> 3) & 7, right = mux & 7;
    const auto rate = RecordRate();
    const bool microphone = left < 2 || right < 2;
    const auto route = !microphone ? AudioInputRoute::analogIn :
                       headphones ? AudioInputRoute::externalMic : AudioInputRoute::internalMic;
    return {rate && !(registers[0x12 / 2] & 0x8000), inputFenced, route, rate, 1};
}

uint32_t ipaq210Boot::Wm9713::MixOutput(uint32_t sample) const {
    const uint16_t dac = registers[0x0c / 2];
    const bool mono = !headphones && (dac & 0x4000) && !(dac & 0x2000);
    const uint16_t out = registers[(headphones ? 0x04 : mono ? 0x08 : 0x02) / 2];
    if ((dac & (headphones ? 0x8000 : mono ? 0x2000 : 0x4000))) return 0;
    const auto mix = [dac](int16_t pcm, unsigned shift, uint8_t volume) -> int16_t {
        if (volume & 0x80) return 0;
        // DAC PGA steps are 1.5 dB, output steps 1 dB. Apply the host mix in fixed point.
        constexpr unsigned dacGain[] = {4076, 3430, 2886, 2428, 2043, 1719, 1446, 1217};
        constexpr unsigned outGain[] = {1024, 913, 813, 725, 646, 575};
        const unsigned d = (dac >> shift) & 31, v = volume & 63;
        int64_t value = int64_t(pcm) * dacGain[d % 8] * outGain[v % 6];
        value /= int64_t{1024} * 1024 * (1 << (2 * (d / 8) + v / 6));
        return std::clamp<int64_t>(value, -32768, 32767);
    };
    const auto left = mix(int16_t(sample), 8, mono ? uint8_t(out) : uint8_t(out >> 8));
    const auto right = mix(int16_t(sample >> 16), 0, uint8_t(out));
    if (headphones) return uint16_t(left) | (uint32_t(uint16_t(right)) << 16);
    const auto speaker = uint16_t((int(left) + int(right)) / 2);
    return speaker | (uint32_t(speaker) << 16);
}

uint32_t ipaq210Boot::Wm9713::TicksToSample(uint32_t timerHz, uint32_t maximum) const {
    if (!soc->Registers().ClockEnabled(24)) return maximum;
    const auto ticks = [timerHz, &maximum](uint32_t phase, uint32_t rate) {
        if (phase < timerHz) maximum = std::min(maximum, (timerHz - phase + rate - 1) / rate);
        else maximum = 1;
    };
    if (const uint32_t rate = PlaybackRate()) ticks(playPhase, rate);
    const auto demand = InputDemand();
    if (demand.active) ticks(recordPhase, demand.rateNumerator);
    return maximum;
}

void ipaq210Boot::Wm9713::Advance(uint32_t timerTicks, uint32_t timerHz, AudioQueue* queue) {
    if (!soc->Registers().ClockEnabled(24)) return;
    const auto rate = PlaybackRate();
    if (rate) {
        playPhase += timerTicks * rate;
        while (playPhase >= timerHz) {
            playPhase -= timerHz;
            pxaAC97clientClientWantData(soc->Audio(), Ac97PrimaryAudio, &playSample);
        }
    }
    const auto demand = InputDemand();
    if (demand.active) {
        recordPhase += timerTicks * demand.rateNumerator;
        while (recordPhase >= timerHz) {
            recordPhase -= timerHz;
            const uint16_t sample = input.pull && !demand.fenced ?
                input.pull(input.context, demand.route, demand.rateNumerator, 1) : 0;
            pxaAC97clientClientHaveData(soc->Audio(), Ac97PrimaryAudio, sample | (uint32_t(sample) << 16));
        }
    }
    if (!queue) return;
    outputPhase += timerTicks * 44100;
    while (outputPhase >= timerHz) {
        outputPhase -= timerHz;
        audioQueuePush(queue, rate ? MixOutput(playSample) : 0);
    }
}

ipaq210Boot::BatteryGauge::BatteryGauge() {
    // DS276x-compatible voltage (4.10 V), charge (2200 mAh) and temperature (25 C).
    memory.fill(0xff);
    std::fill_n(memory.begin(), 0x40, 0);
    SetPower({}, false);
    Store(0x18, 25 * 256);
}

void ipaq210Boot::BatteryGauge::Store(unsigned address, uint16_t value) {
    memory[address] = value >> 8;
    memory[address + 1] = value & 0xff;
}

void ipaq210Boot::BatteryGauge::SetPower(const BatteryPower& power, bool usb) {
    const auto percent = power.Percent();
    // DS276x reports voltage in 4.88 mV steps and charge in quarter-mAh.
    const unsigned microvolts = 3300000 + percent * 8000;
    Store(0x0c, ((microvolts + 2440) / 4880) << 5);
    if (!powerSet || configuredPercent != percent) Store(0x10, 88 * percent);
    configuredPercent = percent;
    powerSet = true;
    const bool external = power.ExternalPower() || usb;
    // 1.5625 mA per signed current count for the 25 mOhm sense resistor.
    const int counts = external ? (percent < 100 ? 320 : 0) : -96;
    Store(0x0e, uint16_t(counts * 8));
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

ipaq210Boot::Da9034::Da9034() {
    // A mask bit of one disables the corresponding event interrupt.
    std::fill_n(registers.begin() + 7, 4, 0xff);
}

void ipaq210Boot::Da9034::SetInputs(bool ac, bool usb, bool key, bool reportEdges) {
    constexpr uint8_t charger = 1u << 3, onKey = 1u;
    constexpr uint8_t usbDevice = 1u, validVbus = 7u << 4;
    const uint8_t supply = (ac ? charger : 0) | (key ? onKey : 0);
    const uint8_t vbus = usb ? usbDevice | validVbus : 0;
    if (reportEdges) {
        registers[1] |= (registers[5] ^ supply) & (charger | onKey);
        if ((registers[6] ^ vbus) & usbDevice) registers[2] |= (1u << 2) | validVbus;
    }
    registers[5] = (registers[5] & ~(charger | onKey)) | supply;
    registers[6] = (registers[6] & ~(usbDevice | validVbus)) | vbus;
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
                const auto address = pmic.address++;
                if (address >= 7) pmic.registers[address] = value;
            }
            return 1;
        case i2cRx: {
            if (!pmic.selected) return 0;
            const auto address = pmic.address++;
            const auto value = pmic.registers[address];
            if (address >= 1 && address <= 4) pmic.registers[address] = 0;
            return value;
        }
    }
    return 0;
}
