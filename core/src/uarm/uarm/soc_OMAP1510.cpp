#include "soc_OMAP1510.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>

#include "BatteryPower.h"
#include "radio/GsmModem.h"
#include "TreoCellularNetwork.h"
#include "BluetoothBackend.h"
#include "CPCrc.h"
#include "BluetoothBootstrap.h"
#include "BluetoothUartMessaging.h"
#include "CPU.h"
#include "audio_queue.h"
#include "ds2761.h"
#include "MMU.h"
#include "RAM.h"
#include "ROM.h"
#include "omap1510_camera.h"
#include "omap1710_mmc.h"
#include "omap1_peripherals.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "sdcard.h"
#include "vSD.h"
#include "../../common/ir/Sir.h"

namespace {
using namespace omap1;
constexpr uint32_t loaderFlashBase = 0x40000000;
constexpr uint32_t sdramBase = 0x10000000;
constexpr uint32_t sramBase = 0x20000000;
constexpr uint32_t sramSize = 192 * 1024;
constexpr uint32_t dspRamBase = 0xe0000000;
constexpr uint32_t dspRamSize = 160 * 1024;
constexpr uint32_t uWireBase = 0xfffb3000;
constexpr uint32_t uart1Base = 0xfffb0000;
constexpr uint32_t uart3Base = 0xfffb9800;
constexpr uint32_t usbBase = 0xfffb4000;
constexpr uint32_t modConf = 0xfffe1080, funcMux = 0xfffe1000, uart3Mux = 0xfffe1018;
constexpr uint32_t ulpdSoftRequest = 0xfffe0834, ulpdDpll = 0xfffe083c;
constexpr uint32_t i2cBase = 0xfffb3800;
constexpr uint32_t rtcBase = 0xfffb4800;
constexpr uint32_t mpuioBase = 0xfffb5000;
constexpr unsigned sliderPin = 3;
constexpr uint32_t gpioBase = 0xfffce000;
constexpr uint32_t lcdBase = 0xfffec000;
constexpr uint32_t dmaBase = 0xfffed800, mcbsp2Base = 0xfffb1000;
constexpr uint32_t clockIdle = 0xfffece04, setArmIdle = 0x800;
constexpr uint32_t uart2Base = 0xfffb0800, mcbsp1Base = 0xe1011800, mmcBase = 0xfffb7800;
constexpr uint32_t resetStatus = 0xfffe0824;
constexpr uint32_t emifsConfig = 0xfffecc0c, emifsPowerDown = 8;
constexpr uint32_t emptySelectBase = 0x08000000, latchBase = 0x04000000, bootSelectBase = 0x0c000000;
constexpr uint32_t oneWireBase = 0xfffbc000, led1Base = 0xfffbd000, led2Base = 0xfffbd800;
constexpr uint32_t mpuiControl = 0xfffec900;
constexpr uint32_t pwtBase = 0xfffb6000, cameraBase = 0xfffb6800;
constexpr uint32_t nibbleMode = 1u << 22;
constexpr uint32_t lcdDmaBase = 0xfffedb00;
constexpr uint32_t osTimerBase = 0xfffb9000;
constexpr unsigned osTimerIrq = 22;
constexpr uint16_t bluetoothPower = 1 << 5, cameraPower = 1 << 6;
constexpr unsigned sdSelect = 6, sdLock = 7, sdPower = 9, sdDetect = 12;
constexpr unsigned mmcDetect = 4, mmcLock = 8;   // An MPUIO pin and a GPIO pin
constexpr unsigned mmcIrq = 23, mmcTransmit = 21, mmcReceive = 22;
constexpr uint32_t mmcClock = 48000000;
constexpr unsigned cameraIrq = 1, connectorPin = 5, jackPin = 14, chargerPin = 2;
// The Treo 600's charging signal on GPIO, and external power on MPUIO.
constexpr unsigned chargingPin = 2, powerPin = 0;
// Its other inputs, high with a headset in, the ringer switch at silent and the card locked, its output latch's
// card supply and infrared shutdown, and the interrupt a card holds up.
constexpr unsigned headsetPin = 1, silentPin = 7, treoLockPin = 12, treoCardIrq = 3;
constexpr uint16_t latchRadioResetN = 1 << 12, latchRadioPower = 1 << 13, latchRadioWake = 1 << 15;
constexpr uint16_t latchCardPower = 1 << 8, latchInfraredOff = 1 << 9, latchKeysDark = 1 << 10;
constexpr std::array<unsigned, 3> mpuTimerIrq{26, 30, 16};

struct InputPins {
    uint16_t inputs, output = 0, direction = 0xffff, mask = 0xffff;
    uint16_t edge = 0, status = 0, extra = 0, event = 0, debounce = 0, latch = 0;

    void setInput(unsigned pin, bool high) {
        const uint16_t bit = 1u << pin;
        if (bool(inputs & bit) == high) return;
        inputs = high ? inputs | bit : inputs & ~bit;
        if (high != bool(edge & bit)) return;
        status |= bit & direction;
        if (event == (1u | pin << 1)) latch = inputs;
    }
};

struct Keypad {
    unsigned rowCount = 5, columnCount = 3;
    uint64_t pressed = 0;
    uint16_t columns = 0x1f, mask = 1, status = 0;
    bool irq = false;

    uint16_t rows() const {
        uint16_t low = 0;
        for (unsigned col = 0; col < columnCount; ++col)
            if (!(columns & (1u << col))) low |= (pressed >> (rowCount * col)) & ((1u << rowCount) - 1);
        return 0xffff & ~low;
    }

    bool update() {
        const bool active = !(mask & 1) && rows() != 0xffff;
        const bool newPress = active && !irq;
        irq = active;
        if (newPress) status = 1;
        return newPress;
    }
};

struct Rtc {
    // Seconds, minutes, hours, day, month, year (2000-2099), weekday in BCD.
    using Clock = std::array<uint8_t, 7>;
    Clock now{0, 0, 0, 1, 1, 0, 6};
    Clock external = now;
    std::array<uint8_t, 6> alarm{};
    uint8_t control = 0, status = 0, interrupts = 0;
    uint16_t compensation = 0;
    uint32_t cpuHz;
    uint64_t nextSecond = cpuHz;

    explicit Rtc(uint32_t frequency) : cpuHz(frequency) {}

    static unsigned fromBcd(uint8_t x) { return (x >> 4) * 10 + (x & 15); }
    static uint8_t toBcd(unsigned x) { return (x / 10 << 4) | (x % 10); }

    static void advance(Clock& c, bool twelveHours) {
        auto increment = [](uint8_t& field, unsigned end, unsigned start) {
            const unsigned n = fromBcd(field) + 1;
            field = toBcd(n < end ? n : start);
            return n == end;
        };
        if (!increment(c[0], 60, 0) || !increment(c[1], 60, 0)) return;
        unsigned hour = fromBcd(c[2] & 0x3f);
        if (twelveHours) hour = hour % 12 + ((c[2] & 0x80) ? 12 : 0);
        const unsigned nextHour = (hour + 1) % 24;
        c[2] = twelveHours ? toBcd((nextHour + 11) % 12 + 1) | (nextHour >= 12 ? 0x80 : 0)
                           : toBcd(nextHour);
        if (nextHour) return;
        increment(c[6], 7, 0);
        constexpr std::array<unsigned, 12> monthDays{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        const unsigned month = std::clamp(fromBcd(c[4]), 1u, 12u);
        const unsigned days = monthDays[month - 1] + (month == 2 && !(fromBcd(c[5]) % 4));
        if (increment(c[3], days + 1, 1) && increment(c[4], 13, 1)) increment(c[5], 100, 0);
    }

    unsigned tick(bool externalStopped) {
        nextSecond += cpuHz;
        if (!externalStopped) advance(external, false);
        if (!(control & 1)) return 0;
        advance(now, control & 8);
        status |= 0x04;
        const unsigned interval = interrupts & 3;
        const bool periodic = (interrupts & 4) &&
            (interval == 0 || (!now[0] && (interval == 1 ||
            (!now[1] && (interval == 2 || !now[2])))));
        const bool alarmDue = (interrupts & 8) && std::equal(alarm.begin(), alarm.end(), now.begin());
        if (alarmDue) status |= 0x40;
        return (periodic ? 1u : 0u) | (alarmDue ? 2u : 0u);
    }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t cycle) {
        if ((offset & 3) || (size != 1 && size != 4)) return false;
        if (offset <= 0x18) return readWrite(now[offset / 4], write, value);
        if (offset >= 0x20 && offset <= 0x34) return readWrite(alarm[(offset - 0x20) / 4], write, value);
        switch (offset) {
            case 0x40:
                if (write && ((control ^ value) & 1)) nextSecond = cycle + cpuHz;
                return readWrite(control, write, value);
            case 0x44:
                if (write) status &= ~(value & 0xc0);
                else value = (status & 0xc0) | (control & 1 ? 2u : 0u);
                return true;
            case 0x48: return readWrite(interrupts, write, value);
            case 0x4c:
            case 0x50: {
                unsigned shift = 2 * (offset - 0x4c);
                if (write) compensation = (compensation & ~(0xffu << shift)) | ((value & 0xff) << shift);
                else value = (compensation >> shift) & 0xff;
                return true;
            }
            default: return false;
        }
    }
};

struct I2c {
    uint16_t control = 0, status = 0, remaining = 0;
    bool addressByte = false;
    std::array<uint16_t, 16> registers{};
    std::array<uint8_t, 16> rtcRegisters{};
    std::array<uint8_t, 256> codecRegisters{};
    uint8_t rtcPointer = 0, codecPointer = 0;
    Omap1510Camera* camera = nullptr;   // On the Zire 71.

    bool onCamera() const { return camera && camera->powered && registers[0x2c / 4] == camera->slave(); }

    uint8_t transfer(uint8_t data, bool write, Rtc& rtc) {
        const bool isRtc = registers[0x2c / 4] == 0x51;
        auto& pointer = isRtc ? rtcPointer : onCamera() ? camera->pointer : codecPointer;
        if (write && addressByte) {
            pointer = data;
            if (camera) camera->highByte = true;
            addressByte = false;
            return 0;
        }
        if (onCamera() && camera->micron) return camera->transferHalf(data, write);
        if (onCamera()) {
            if (write) camera->sensor[pointer] = data;
            return camera->readSensor();
        }
        if (!isRtc) {
            // AIC23B sends the register address and the top data bit first.
            const unsigned index = pointer >> 1;
            if (write && index == 15) codecRegisters.fill(0);
            else if (write) codecRegisters[index] = data;
            return codecRegisters[index];
        }
        const unsigned index = pointer++ & 15;
        constexpr std::array<unsigned, 7> timeFields{0, 1, 2, 3, 6, 4, 5};
        auto& reg = index >= 2 && index <= 8 ? rtc.external[timeFields[index - 2]] : rtcRegisters[index];
        if (write) reg = data;
        return reg;
    }

    bool dacOn() const { return !(codecRegisters[6] & 0x98) && !(codecRegisters[5] & 8); }
    bool adcOn() const { return !(codecRegisters[6] & 0x86); }
    // Activated and powered, so it clocks the port as the bus master.
    bool codecClocked() const { return (codecRegisters[9] & 1) && !(codecRegisters[6] & 0x80); }
    // The headphone volume in 1 dB steps: 0x79 is 0 dB and anything under 0x30 is muted.
    float codecGain(bool right) const {
        const int volume = codecRegisters[right ? 3 : 2] & 0x7f;
        return dacOn() && volume >= 0x30 ? std::pow(10.0f, float(volume - 0x79) / 20) : 0;
    }
    void setDspCodecPower(bool on) { codecRegisters[6] = on ? 0 : 0xff; }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, Rtc& rtc) {
        if (size > 2 || (offset & 3) || offset > 0x3c) return false;
        switch (offset) {
            case 0x08:
                if (write) status &= ~value;
                else value = status;
                return true;
            case 0x0c:
                if (write) return false;
                value = 0;
                for (unsigned bit = 0; bit < 5; ++bit)
                    if (status & (1u << bit)) {
                        status &= ~(1u << bit);
                        value = bit + 1;
                        break;
                    }
                return true;
            case 0x18:
                if (write) remaining = value;
                else value = remaining;
                return true;
            case 0x1c: {
                if (write != bool(control & 0x200) || !remaining) return false;
                const unsigned count = std::min<unsigned>(size, remaining);
                if (!write) value = 0;
                for (unsigned n = 0; n < count; ++n) {
                    // Bit 14 sends the top byte of the port first.
                    const unsigned shift = camera && camera->micron && (control & 0x4000) ? 8 * (1 - n) : 8 * n;
                    value |= uint32_t(transfer(value >> shift, write, rtc)) << shift;
                }
                remaining -= count;
                if (!remaining) status = 4;
                return true;
            }
            case 0x24:
                if (!write) {
                    value = control;
                    return true;
                }
                control = value & ~3u;
                if (!(control & 0x8000)) status = 0;
                if ((value & 0x8401) == 0x8401) {
                    const unsigned slave = registers[0x2c / 4];
                    addressByte = (value & 0x200) != 0;
                    if (camera) camera->highByte = true;
                    if (slave != 0x1a && slave != 0x51 && !onCamera()) status = 2;
                    else if (!remaining) status = 4;
                    else status = addressByte ? 0x10 : 8;
                }
                return true;
            case 0x04:
            case 0x14:
            case 0x28:
            case 0x2c:
            case 0x30:
            case 0x34:
            case 0x38:
            case 0x3c: return readWrite(registers[offset / 4], write, value);
            default: return false;
        }
    }
};

struct Lcd {
    uint32_t control = 0, status = 1, subpanel = 0;
    std::array<uint32_t, 3> timing{};
    uint16_t dmaControl = 0;
    std::array<uint16_t, 8> dmaAddress{};
    uint64_t nextFrame = UINT64_MAX;
    unsigned frame = 0;

    uint64_t frameCycles;

    explicit Lcd(uint32_t cpuHz) : frameCycles(cpuHz / 60) {}

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t cycle) {
        if (size != 4 || (offset & 3)) return false;
        switch (offset) {
            case 0:
                if (write && ((control ^ value) & 1)) {
                    nextFrame = value & 1 ? cycle + frameCycles : UINT64_MAX;
                    status = value & 1 ? 0 : 1;
                }
                return readWrite(control, write, value);
            case 4:
            case 8:
            case 12: return readWrite(timing[offset / 4 - 1], write, value);
            case 0x10:
                if (write) status &= ~(value & 8);
                else value = status;
                return true;
            case 0x14: return readWrite(subpanel, write, value);
            default: return false;
        }
    }

    bool accessDma(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if (size != 2 || (offset & 1)) return false;
        if (offset) return readWrite(dmaAddress[offset / 2 - 1], write, value);
        if (write) dmaControl = (dmaControl & 0x38) | (value & 0x47);
        else {
            value = dmaControl;
            dmaControl &= ~0x38;
        }
        return true;
    }

    void refresh(uint64_t cycle) {
        status |= 0x41;
        frame = dmaControl & 1 ? 1 - frame : 0;
        dmaControl |= 8u << frame;
        nextFrame = cycle + frameCycles;
    }

    struct Source { const uint8_t* bytes = nullptr; uint32_t size = 0; };
    // The palette and pixels on the panel, or nothing with it off or set up wrong.
    Source frameSource(const BoardMemory& dram, const BoardMemory& sram, unsigned side) const {
        if (!(control & 1) || (timing[0] & 0x3ff) != side - 1 || (timing[1] & 0x3ff) != side - 1) return {};
        const unsigned n = frame * 4;
        uint32_t top = uint32_t(dmaAddress[n + 1]) << 16 | dmaAddress[n];
        uint32_t bottom = uint32_t(dmaAddress[n + 3]) << 16 | dmaAddress[n + 2];
        const bool internal = dmaControl & 0x40;
        const uint32_t base = internal ? sramBase : sdramBase;
        const auto& memory = internal ? sram.data : dram.data;
        const auto size = memory.size;
        if (top >= base && bottom >= base) {
            top -= base;
            bottom -= base;
        }
        if (bottom >= size - 1 || top >= bottom || bottom - top < 31) return {};
        return {memory.buffer + top, bottom - top + 2};
    }

    // Writes the screen to the top left of out, screenWidth pixels a row.
    bool readFrame(const BoardMemory& dram, const BoardMemory& sram, unsigned side, uint16_t* out) const {
        const unsigned pixels = side * side;
        const auto [source, bytes] = frameSource(dram, sram, side);
        if (!source) return false;
        const auto word = [](const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); };
        const unsigned mode = (word(source) >> 12) & 7;
        const unsigned palette = mode == 3 ? 512 : 32;
        const unsigned bits = mode < 4 ? 1u << mode : 16;
        const bool monochrome = control & 2;
        // Only the monochrome panel runs under 8 bits a pixel. It is darkest at the highest level.
        if ((mode < 3 && !monochrome) || bytes < palette + pixels * bits / 8) return false;
        const auto at = [&](unsigned i) -> uint16_t& { return out[i / side * Omap1510::screenWidth + i % side]; };
        if (mode < 4) {
            std::array<uint16_t, 256> colours{};
            for (unsigned i = 0; i < 1u << bits; ++i) {
                const unsigned rgb = word(source + 2 * i), b = monochrome ? 15 - (rgb & 15) : rgb & 15;
                const unsigned r = monochrome ? b : (rgb >> 8) & 15, g = monochrome ? b : (rgb >> 4) & 15;
                colours[i] = (r * 31 / 15 << 11) | (g * 63 / 15 << 5) | (b * 31 / 15);
            }
            // Nibble mode puts the first pixel in a byte's high bits.
            const unsigned perByte = 8 / bits, flip = control & nibbleMode ? perByte - 1 : 0;
            for (unsigned i = 0; i < pixels; ++i) {
                const unsigned shift = (i % perByte ^ flip) * bits;
                at(i) = colours[(source[palette + i / perByte] >> shift) & ((1u << bits) - 1)];
            }
        } else {
            for (unsigned i = 0; i < pixels; ++i) at(i) = word(source + palette + 2 * i);
        }
        return true;
    }
};

#include "soc_OMAP1510_sd.ipp"

struct McBsp {
    std::array<uint16_t, 19> registers{};
    bool receiveReady = false;
    uint16_t received = 0xffff;

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, OmapSdSpi* card) {
        if (size != 2 || (offset & 1) || offset > 0x24) return false;
        if (offset <= 2) {
            if (write) return false;
            value = offset == 2 ? received : 0xffff;
            if (offset == 2) receiveReady = false;
            return true;
        }
        if (offset == 6 && write && (registers[4] & registers[5] & 1)) {
            received = 0xffff;
            if (card) {
                const auto wordLength = (registers[9] >> 5) & 7;
                if (wordLength == 0) received = card->exchange(value);
                if (wordLength == 2) {
                    received = uint16_t(card->exchange(value >> 8)) << 8;
                    received |= card->exchange(value);
                }
            }
            receiveReady = true;
        }
        if (offset == 0x0a && write && !(value & 1)) receiveReady = false;
        readWrite(registers[offset / 2], write, value);
        if (!write && offset == 8 && (value & 1)) value |= 6;
        if (!write && offset == 0x0a && receiveReady) value |= 2;
        return true;
    }
};

struct Register {
    uint32_t address;
    uint32_t value = 0;
};

template <size_t N>
bool accessRegisters(std::array<Register, N>& registers, uint32_t address, bool write,
                     uint32_t& value) {
    for (auto& reg : registers) {
        if (address != reg.address) continue;
        if (write) reg.value = value;
        else value = reg.value;
        return true;
    }
    return false;
}
#include "soc_OMAP1510_audio.ipp"
#include "soc_OMAP1510_uart.ipp"
#include "soc_OMAP1510_bluetooth.ipp"
#include "soc_OMAP1510_usb.ipp"
#include "soc_OMAP1510_tsc2102.ipp"
#include "soc_OMAP1510_treo600.ipp"
}  // namespace

struct Omap1510::Impl {
    const Omap1510Board board;
    BoardMemory sdram, sram{sramSize}, dspRam{dspRamSize};
    ArmMem* mem = memInit();
    ArmRam *mainRam, *internalRam, *dspMemory;
    ArmRom* rom;
    SystemState* state = createSystemState();
    PatchDispatch* patches = initPatchDispatch();
    ArmCpu* core;
    uint64_t cycle = 0, osExpirations = 0;
    bool fast = false, inputChanged = false;
    struct IdleState {
        uint64_t cycle = 0;
        std::array<uint32_t, 16> regs{};
        uint32_t cpsr = 0, spsr = 0;
    } idle;
    uint64_t idleSkipped = 0, pollSkipped = 0;
    bool fault = false, irq = false, fiq = false, bootWindow = true;
    struct DspMailbox {
        uint16_t data = 0, command = 0;
        bool pending = false;
    };
    std::array<DspMailbox, 2> armToDsp{};
    OmapDsp dsp;

    // Only the Tungsten T and T2 run the DSP. The Zire 21's RAM ends below this.
    uint8_t* dspShared() { return sdram.data.buffer + 0xf00000; }
    Trace trace = nullptr;
    void* traceContext = nullptr;
    uint32_t dpll = (12u << 7) | 0x2013;
    Interrupts level1, level2;
    std::array<Timer, 3> mpuTimers{};
    Timer osTimer;
    Rtc rtc{board.cpuHz};
    I2c i2c;
    McBsp mcbsp2, mcbsp3;
    OmapSdSpi sd;
    OmapUart uart1{board.cpuHz}, uart3{board.cpuHz};
    std::unique_ptr<frondRadio::GsmModem> radio;
    TreoCellularNetwork* cellular = nullptr;
    std::shared_ptr<frondRadio::MessagingRouter> messaging;
    std::shared_ptr<frondRadio::MmsService> mmsService;
    std::string phoneNumber;
    frondRadio::MessagingCapabilities capabilities{};
    uint64_t radioTime() const { return cycle / board.cpuHz * 1000000000 + cycle % board.cpuHz * 1000000000 / board.cpuHz; }
    SerialHostHooks radioPeer{this,
        [](void* p) -> uint_fast16_t {
            auto& self = *static_cast<Impl*>(p);
            int value = self.radio->Read();
            return value < 0 ? hostUartNone : value;
        },
        [](uint_fast16_t byte, void* p) {
            auto& self = *static_cast<Impl*>(p);
            self.radio->Receive(byte, self.radioTime());
        },
        [](void* p) { return static_cast<Impl*>(p)->radio->Pending(); }};
    OmapBluetooth bluetooth;
    SerialHostHooks bluetoothPeer{this,
        [](void* p) { return static_cast<Impl*>(p)->bluetooth.read(); },
        [](uint_fast16_t byte, void* p) {
            auto& self = *static_cast<Impl*>(p);
            self.bluetooth.write(byte, self.cycle);
        },
        [](void* p) { return static_cast<Impl*>(p)->bluetooth.pending(); }};
    // UART1 is Bluetooth on the Tungsten T, the cradle on the Zire 71 and GSM on the Treo 600.
    const SerialHostHooks* uart1Peer() const {
        return hostIoPaused ? nullptr : radio ? &radioPeer : board.camera ? &serial : &bluetoothPeer;
    }
    OmapUart& cradleUart() { return board.camera ? uart1 : uart3; }

    void scheduleUart1(uint64_t now) {
        const auto* peer = uart1Peer();
        uart1.arm(now, highUartClock(false), peer && peer->pending && peer->pending(peer->context));
    }
    SerialHostHooks serial{}, infrared{};
    OmapUsbDevice usb;
    bool usbCable = false, hostIoPaused = false;
    Lcd lcd{board.cpuHz};
    Keypad keypad{board.treo600 ? 8u : 5u, board.treo600 ? 6u : 3u};
    InputPins gpio{board.gpioInputs}, mpuio{board.mpuioInputs};
    std::array<uint8_t, 2> pwl{};
    bool penDown = false;
    uint16_t penX = 0, penY = 0;
    std::array<uint16_t, 7> uWire{};
    uint8_t adcCommand = 0;
    // What the touch chip reads for the battery: 4.1 V. The host sets it, so it isn't saved.
    uint16_t batteryCount = (4100 / 4) * 4095 / 2500;
    // Registers CSDP through CEI, with DMA progress held separately from the programmed addresses.
    struct DmaChannel {
        std::array<uint16_t, 12> regs{};
        uint32_t source = 0, destination = 0;
        uint16_t elements = 0, frames = 0;
        bool enabled() const { return regs[1] & 0x80; }
        unsigned request() const { return regs[1] & 31; }
    };
    std::array<DmaChannel, 9> dma{};
    uint64_t nextDma = UINT64_MAX;
    bool watchdogUnlock = false;
    uint32_t watchdogMode = 0x8000;
    uint32_t watchdogControl = 0, watchdogLoad = 0;
    std::array<Register, 92> registers{{
        // CLKM, ULPD and memory interfaces.
        {0xfffece00, 0x3000}, {0xfffece04, 0x0400}, {0xfffece08, 0x0100}, {0xfffece10}, {0xfffece14},
        {0xfffece18, 0x0038}, {0xfffece0c, 0x003f}, {0xfffece20}, {0xfffece24},
        {0xe1008000}, {0xe1008004}, {0xe1008008}, {0xe1008014}, {0xe1008018},
        {0xfffe0800}, {0xfffe0804}, {0xfffe0808}, {0xfffe080c}, {0xfffe0810},
        {0xfffe0814}, {0xfffe0818}, {0xfffe081c}, {0xfffe0820}, {0xfffe0830},
        {0xfffe0834}, {0xfffe083c}, {0xfffe0840}, {0xfffe0850},
        {0xfffecc0c}, {0xfffecc10}, {0xfffecc14}, {0xfffecc18}, {0xfffecc1c},
        {0xfffecc20, 0x00618800}, {0xfffecc24, 0x0037}, {0xfffecc28},
        // MPUI and pin multiplexing.
        {mpuiControl, 0x0003ff1f}, {0xfffec904}, {0xfffec908}, {0xfffec918, 0xffff}, {0xfffec91c},
        {0xfffe1000}, {0xfffe1004}, {0xfffe1008}, {0xfffe100c}, {0xfffe1010}, {0xfffe1014},
        {0xfffe1018}, {0xfffe101c}, {0xfffe1020}, {0xfffe1024}, {0xfffe1028},
        {0xfffe102c}, {0xfffe1030}, {0xfffe1034}, {0xfffe1038}, {0xfffe103c}, {0xfffe1040},
        {0xfffe1044}, {0xfffe1048}, {0xfffe104c}, {0xfffe1050}, {0xfffe1060},
        {0xfffe1070}, {0xfffe1080},
        // DSP MMU configuration. No DSP-side accesses are issued.
        {0xfffed200}, {0xfffed204}, {0xfffed208}, {0xfffed20c}, {0xfffed210},
        {0xfffed214}, {0xfffed218}, {0xfffed21c}, {0xfffed220}, {0xfffed224},
        {0xfffed228}, {0xfffed22c}, {0xfffed230}, {0xfffed234}, {0xfffed238},
        {0xfffed23c}, {0xfffed240}, {0xfffed244}, {0xfffed248}, {0xfffed24c},
        {0xfffed250},
        // Configuration reached before the scheduler starts. Transfers and scanout
        // belong to the peripheral models.
        {0xfffb4018}, {0xfffb401c}, {0xfffb400c}, {0xfffb4028}, {0xfffb4030},
        {0xfffedc00},
    }};
    // Peripherals the Tungsten T's ROM never touches, saved in a chunk of their own.
    struct Extras {
        explicit Extras(uint32_t cpuHz) : uart2(cpuHz) {}
        Tsc2102 tsc2102;
        OmapUart uart2;
        McBsp mcbsp1;
        Omap1710Mmc mmc;
        Treo600 treo;
        Omap1510Camera camera;
        // The first is the reset status, where bit 0 is a power-on reset.
        std::array<Register, 8> registers{{{resetStatus, 1}, {pwtBase}, {pwtBase + 4}, {pwtBase + 8},
            {led1Base}, {led1Base + 4}, {led2Base}, {led2Base + 4}}};
        uint64_t nextSound = UINT64_MAX, copyDone = UINT64_MAX, nextMmc = UINT64_MAX;
        // The buzzer's next burst, when its tone began, the frames since and the place in the wave (32 bits a cycle).
        uint64_t nextBuzz = UINT64_MAX, buzzFrom = 0, buzzFrames = 0;
        uint32_t buzzPhase = 0;
        // When a USB bus reset ends.
        uint64_t usbResetEnd = UINT64_MAX;
        // The CPU's clock is stopped until an interrupt.
        bool halted = false;
    } extras{board.cpuHz};

    Impl(uint8_t* flash, uint32_t bootOffset, const Omap1510Board& board) : board(board), sdram(board.dramSize) {
        if (board.camera || board.treo600) i2c.camera = &extras.camera;
        extras.camera.micron = board.treo600;
        if (board.treo600) {
            extras.mmc.setPlainCard();
            auto network = std::make_unique<TreoCellularNetwork>();
            cellular = network.get();
            radio = std::make_unique<frondRadio::GsmModem>(std::move(network));
            radio->SetTrace(std::getenv("FROND_TREO_GSM_TRACE") != nullptr);
        }
        if (!board.tungstenT) {
            // These USB drivers set up their endpoints when the bus reset ends.
            usb.resetContext = this;
            usb.resetStarted = [](void* context) {
                auto& self = *static_cast<Impl*>(context);
                self.extras.usbResetEnd = self.cycle + self.board.cpuHz / 100;
            };
        }
        rom = romInit(mem, 0, flash, flashSize);
        mainRam = ramInit(mem, nullptr, sdramBase, board.dramSize, &sdram.data, true);
        internalRam = ramInit(mem, nullptr, sramBase, sramSize, &sram.data, false);
        // Bridge can upload to DSP RAM while the DSP is held in reset.
        dspMemory = ramInit(mem, nullptr, dspRamBase, dspRamSize, &dspRam.data, false);
        ramSetNoFramebuffer(dspMemory);
        ramSetNoFramebuffer(mainRam);
        ramSetNoFramebuffer(internalRam);
        if (!memRegionAdd(mem, dspRamBase + dspRamSize, 0x1fffffff - dspRamSize, accessIo, this)) std::abort();

        if (!board.tungstenT && !memRegionAdd(mem, emptySelectBase, 0x1000, accessEmptySelect, nullptr)) std::abort();
        if (board.treo600 && (!memRegionAdd(mem, latchBase, 0x1000, accessLatch, this) ||
                              !memRegionAdd(mem, bootSelectBase, 0x1000, accessEmptySelect, nullptr)))
            std::abort();
        bootWindow = board.loader;
        if (board.loader) {
            // Present the eventual flash virtual address during the loader handoff.
            // The DAL keeps its position when it enables the MMU with its own tables.
            if (!memRegionAdd(mem, loaderFlashBase, flashSize, accessBootFlash, rom)) std::abort();
            uint32_t config = 0;
            if (!memAccess(mem, 0x2002fefc, 4, true, &config)) std::abort();
        }
        core = cpuInit((board.loader ? loaderFlashBase : 0) + bootOffset, mem, ARM_MEMORY_SYSTEM_MMU, false, true, -1,
                       arm925tCpuId, 0x0514a1da, patches, nullptr, state, ArmCpuModel::arm925t);
        patchDispatchSetCpu(patches, core);
        if (board.tungstenT) cpuSetEarlyAudioHook(core, observeLegacyTone, this, 0x400561bc, 0x400561f8);
    }

    ~Impl() {
        cpuArm920Destroy(core);
        destroyPatchDispatch(patches);
        std::free(state);
        romRelease(rom);
        std::free(dspMemory);
        std::free(internalRam);
        std::free(mainRam);
        std::free(mem);
    }

    static bool accessBootFlash(void* context, uint32_t address, uint_fast8_t size, bool write,
                                void* data) {
        return romAccessF(context, address - loaderFlashBase, size, write, data);
    }

    void updateInterrupts() {
        // The Treo 600's card switch is a level.
        if (board.treo600 && sd.sectors) level1.pending |= 1u << treoCardIrq;
        level2.select();
        // Level 2 IRQ feeds source 0, which level 1 can route to IRQ or FIQ.
        if (level2.active[0] >= 0) level1.pending |= 1;
        else level1.pending &= ~1u;
        level1.select();
        const bool nextIrq = level1.active[0] >= 0;
        const bool nextFiq = level1.active[1] >= 0;
        if (nextIrq != irq) cpuIrq(core, false, irq = nextIrq);
        if (nextFiq != fiq) cpuIrq(core, true, fiq = nextFiq);
    }

    static unsigned mpuRate(unsigned control) { return 2u << ((control >> 2) & 7); }

    void setPending(Interrupts& controller, unsigned source, bool asserted) {
        const uint32_t bit = 1u << source;
        if (asserted) controller.pending |= bit;
        else controller.pending &= ~bit;
    }

    // The stock SoundMgr calls the empty DAL tone entry through this ROM veneer.
    // Handle that board tone at the call site, with the original guest wait intact.
    static void observeLegacyTone(ArmCpu* cpu, void* context, uint32_t target, uint32_t source) {
        auto& self = *static_cast<Impl*>(context);
        if (target != 0x4006def5 || !self.dsp.ready ||
            !self.dalCode(source - 2, 4, source == 0x400561bc ? 0xe541144f : 0xe77ad5f9) ||
            !self.dalCode(0x4000cca8, 4, 0x1e2e260))
            return;
        auto regs = cpuStepView(cpu).regs;
        self.dsp.startTone(regs[0], regs[1], regs[2], self.cycle + cpuCyclesInProgress(cpu));
        cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
    }

    static uint32_t codeSum(const uint8_t* code, unsigned size) {
        uint32_t hash = 2166136261;
        for (unsigned n = 0; n < size; ++n) hash = (hash ^ code[n]) * 16777619;
        return hash;
    }

    bool dalCode(uint32_t address, unsigned size, uint32_t expected) {
        if (board.treo600) {
            // Its boot code unpacks the DAL into RAM.
            uint32_t pa = 0;
            return (address & 0x3ff) + size <= 0x400 && cpuArm920PeekWord(core, address & ~3u, nullptr, &pa) &&
                   (pa += address & 3) >= sdramBase && pa - sdramBase <= sdram.data.size - size &&
                   codeSum(sdram.data.buffer + (pa - sdramBase), size) == expected;
        }
        if (address < board.flashBase || address - board.flashBase > flashSize - size ||
            (address & 0x3ff) + size > 0x400)
            return false;
        // These routines run from the immutable NOR. Check the current executable mapping too.
        uint32_t pa = 0;
        if (!cpuArm920PeekWord(core, address, nullptr, &pa) || pa != ((address & ~3u) - board.flashBase))
            return false;
        const auto* code = static_cast<const uint8_t*>(romGetPeepholeBuffer(rom)) + address - board.flashBase;
        return codeSum(code, size) == expected;
    }

    bool idleRam(uint32_t va, unsigned size, bool write, uint32_t& pa) {
        if ((va & 0x3ff) + size > 0x400) return false;
        const auto mapping = mmuTranslate(cpuGetMMU(core), va, true, write);
        if (!MMU_TRANSLATE_RESULT_OK(mapping)) return false;
        pa = MMU_TRANSLATE_RESULT_PA(mapping);
        return (pa >= sdramBase && pa - sdramBase <= sdram.data.size - size) ||
               (pa >= sramBase && pa - sramBase <= sramSize - size);
    }

    uint32_t skipIdle(uint32_t budget) {
        const bool t2 = sdram.data.size > sdramSize;
        // The stock T2 loop takes 31 clocks between IDLECT1 writes, one fewer than the T.
        const uint32_t pass = t2 ? 31 : 32;
        static const bool enabled = [] {
            const char* value = std::getenv("FROND_IDLE_SKIP");
            return !value || std::strcmp(value, "0") != 0;
        }();
        const auto view = cpuStepView(core);
        const auto* r = view.regs;
        // The instruction after the DAL's IDLECT1 write, with the idle caller on LR.
        const uint32_t idleEntry = t2 ? 0x1a3f0 : 0x1a570;
        const uint32_t caller = t2 ? 0x9034 : 0x9008;
        const uint32_t base = r[15] - (idleEntry + 0x14);
        if (!enabled || !board.tungstenT || *view.t || *view.m != ARM_SR_MODE_SVC || !*view.i || irq || fiq || r[14] != base + caller + 13 ||
            r[0] != 0xfffece04 || r[1] != 0x800 || budget <= pass)
            return 0;

        const uint32_t cpsr = cpuStepCpsr(view), spsr = *view.spsr;
        const bool repeated = idle.cycle && cycle - idle.cycle == pass && idle.cpsr == cpsr &&
                              idle.spsr == spsr && std::equal(idle.regs.begin(), idle.regs.end(), r);
        idle.cycle = cycle;
        idle.cpsr = cpsr;
        idle.spsr = spsr;
        std::copy_n(r, idle.regs.size(), idle.regs.begin());
        if (!repeated || !dalCode(base + caller, 34, t2 ? 0x96289ff1 : 0xfe50894f) ||
            !dalCode(base + (t2 ? 0x199c4 : 0x199a4), 16, t2 ? 0xe5c2fe0d : 0x3672eb38) ||
            !dalCode(base + idleEntry, 48, 0x0c2a24c1) || !dalCode(base + idleEntry + 0x54, 4, 0x872171ec))
            return 0;

        uint32_t globals = 0, wake = 0, pa = 0;
        if ((r[4] & 3) || !idleRam(r[4] + 20, sizeof(globals), false, pa) ||
            !memAccess(mem, pa, sizeof(globals), false, &globals) ||
            ((globals + r[6]) & 3) || !idleRam(globals + r[6], sizeof(wake), false, pa) ||
            !memAccess(mem, pa, sizeof(wake), false, &wake) || wake ||
            !idleRam(globals + r[5], 1, true, pa) || !idleRam(r[13], 8, true, pa))
            return 0;

        // Each pass restores the same registers and writes the same byte and stack words.
        // Leave the pass containing the next peripheral deadline or input edge to the CPU.
        const uint32_t clocks = (budget - 1) / pass * pass;
        idleSkipped += clocks;
        idle.cycle = cycle + clocks - pass;
        return clocks;
    }

    // IDLECT1's SETARM_IDLE stops the CPU until an interrupt, masked in the CPSR or not. The hardware clears the bit
    // on waking. The Tungsten T's model runs through it, with skipIdle for its idle loop.
    bool stopsCpu(uint32_t address, bool write, uint32_t value) const {
        // The Treo 600 powers its flash interface down and then waits with CP15.
        if (board.treo600 && write && address == emifsConfig && (value & emifsPowerDown)) return true;
        return !board.tungstenT && write && address == clockIdle && (value & setArmIdle);
    }

    // Moves a stopped CPU to the next event. False once it runs.
    bool waitForInterrupt(uint64_t end) {
        if (!extras.halted) return false;
        // The DAL's sleep loop leaves the level 1 IRQ line up, as it only acknowledges level 2. With interrupts
        // masked, only a source that is pending now wakes the CPU.
        const auto view = cpuStepView(core);
        if ((irq && !*view.i) || (fiq && !*view.f) || (level1.pending & ~level1.mask)) {
            extras.halted = false;
            uint32_t value = registerValue(clockIdle) & ~setArmIdle;
            accessRegisters(registers, clockIdle, true, value);
            return false;
        }
        if (!inputChanged) cycle = std::max(cycle + 1, std::min(end, nextDeadline()));
        inputChanged = false;
        tick();
        return true;
    }

    uint64_t polledByte = 0;  // the txAt startsTransmitPoll last saw
    static bool pollSkipsEnabled() {
        static const bool enabled = [] {
            const char* value = std::getenv("FROND_POLL_SKIP");
            return !value || std::strcmp(value, "0") != 0;
        }();
        return enabled;
    }

    uint32_t skipDelayPoll(uint32_t& budget) {
        constexpr uint32_t pass = 3;
        const auto& loop = board.delay;
        const uint32_t timerBase = 0xfffec500 + loop.timer * 0x100;
        const auto& timer = mpuTimers[loop.timer];
        if (!pollSkipsEnabled() || !timer.deadline || budget <= pass) return 0;
        const auto view = cpuStepView(core);
        // A masked interrupt can't end the loop. The Tungsten T and T2 skip less, to keep their recorded counts.
        if ((irq && (board.tungstenT || !*view.i)) || (fiq && (board.tungstenT || !*view.f))) return 0;
        const uint32_t pc = view.regs[15];
        // Once the loop has run, whole passes leave r1 and NZCV as they were.
        constexpr uint32_t nzcv = ARM_SR_N | ARM_SR_Z | ARM_SR_C;
        const uint32_t flags = ARM_SR_N | ((timer.control & 2) ? ARM_SR_C : 0);
        uint32_t physical = 0;
        if (!*view.t || view.regs[loop.addressRegister] != timerBase || !dalCode(pc, 6, loop.sum) ||
            !cpuArm920PeekWord(core, timerBase, nullptr, &physical) || physical != timerBase)
            return 0;
        if (view.regs[1] != 0x80000000 || (*view.flags & nzcv) != flags) {
            budget = pass;
            return 0;
        }
        const uint32_t clocks = (budget - 1) / pass * pass;
        pollSkipped += clocks;
        return clocks;
    }

    // The first status read after a cradle byte ends the batch, so skipTransmitPoll sees the wait from its start.
    bool startsTransmitPoll(uint32_t address) {
        const auto& uart = cradleUart();
        if (!fast || address != (&uart == &uart1 ? uart1Base : uart3Base) + 0x14 || uart.tx.empty() || uart.sir() ||
            uart.txAt == polledByte)
            return false;
        polledByte = uart.txAt;
        return true;
    }

    // Skips whole passes of the serial driver's wait for a sent infrared frame or a sent cradle byte.
    uint32_t skipTransmitPoll(uint32_t& budget) {
        constexpr uint32_t pass = 3;
        const bool sir = uart3.txAt && uart3.sir();
        const auto& uart = sir ? uart3 : cradleUart();
        if (!uart.txAt || irq || fiq || budget <= pass || !pollSkipsEnabled()) return 0;
        if (sir ? uart.irLastRead : uart.sir() || uart.loopback() || uart.tx.empty() || uart.registers[3] == 0xbf) return 0;
        const uint32_t base = &uart == &uart1 ? uart1Base : uart3Base, statusAddress = base + 0x14;
        const auto view = cpuStepView(core);
        uint32_t physical = 0;
        if (!*view.t || view.regs[board.tungstenT ? 6 : 5] != base ||
            !cpuArm920PeekWord(core, statusAddress, nullptr, &physical) || physical != statusAddress)
            return 0;

        // Stock Serial waits for EOT with LDR r0,[r6,#20]; LSLS r0,#24; BPL back, and for an empty transmitter with
        // #26. The later ROMs load a byte from r5.
        const uint32_t loop = sir ? (board.tungstenT ? 0x397d7343 : 0x815d7677) : (board.tungstenT ? 0x25d6c0c3 : 0x68c517f7);
        const uint32_t pc = view.regs[15];
        unsigned phase = 0;
        while (phase < pass && !dalCode(pc - phase * 2, 6, loop)) ++phase;
        if (phase == pass) return 0;

        const uint32_t status = uart.lineStatus(), shifted = status << (sir ? 24 : 26);
        const uint32_t shiftFlags = shifted ? 0 : ARM_SR_Z;
        constexpr uint32_t mask = ARM_SR_N | ARM_SR_Z | ARM_SR_C;
        if (view.regs[0] != (phase == 1 ? status : shifted) || (*view.flags & mask) != shiftFlags) {
            budget = pass;
            return 0;
        }
        return (budget - 1) / pass * pass;
    }

    uint32_t registerValue(uint32_t address) const {
        const auto found = std::find_if(registers.begin(), registers.end(), [address](const auto& reg) {
            return reg.address == address;
        });
        return found == registers.end() ? 0 : found->value;
    }

    bool sdPowered() const { return !((gpio.direction | gpio.output) & (1u << sdPower)); }
    bool sdSelected() const { return !((mpuio.direction | mpuio.output) & (1u << sdSelect)); }
    OmapSdSpi* sdPeer() { return board.tungstenT && sd.sectors && sdPowered() && sdSelected() ? &sd : nullptr; }

    void setSdDetect() {
        if (board.treo600) {
            setPending(level1, treoCardIrq, sd.sectors);
            gpio.setInput(treoLockPin, sd.sectors && sd.writeProtected);
            setPending(level1, 14, gpio.status & ~gpio.mask);
            return updateInterrupts();
        }
        if (board.mmc != Omap1510Mmc::none) {
            mpuio.setInput(mmcDetect, !sd.sectors);
            gpio.setInput(mmcLock, sd.sectors && sd.writeProtected);
            setPending(level1, 14, gpio.status & ~gpio.mask);
        } else if (board.tungstenT) {
            mpuio.setInput(sdDetect, !sd.sectors);
            mpuio.setInput(sdLock, sd.sectors && sd.writeProtected);
        } else return;
        setPending(level2, 5, mpuio.status & ~mpuio.mask);
        updateInterrupts();
    }

    // The other boards route UART3's pins to the transceiver and drive GPIO 2 and 7 low to run it. The Zire 21's
    // GPIO 7 is its panel's power. The Treo 600's UART3 only does infrared.
    bool infraredSelected() const {
        if (board.treo600) return true;
        return board.tungstenT ? registerValue(modConf) & (1u << 15) : ((registerValue(uart3Mux) >> 9) & 7) == 2;
    }
    bool infraredPowered() const {
        if (board.treo600) return !(extras.treo.latch & latchInfraredOff);
        const unsigned off = board.tungstenT ? 6 : board.buzzer ? 4 : 0x84;
        return infraredSelected() && !(gpio.direction & off) && !(gpio.output & off);
    }

    bool highUartClock(bool cradle) const { return registerValue(modConf) & (1u << (cradle ? 31 : 29)); }

    const SerialHostHooks* cradlePeer() const {
        if (hostIoPaused) return nullptr;
        if (infraredSelected()) return infraredPowered() ? &infrared : nullptr;
        return board.camera ? nullptr : &serial;
    }

    void scheduleCradle(uint64_t now) {
        const auto* peer = cradlePeer();
        uart3.arm(now, highUartClock(true), peer && peer->pending && peer->pending(peer->context));
    }

    void updateUsb() {
        const unsigned mux = registerValue(funcMux);
        const bool vbus = usbCable && (!(mux & (1u << 18)) || (mux & (1u << 19)));
        // The other ROMs never ask for the clock by hand: the controller asks for its own.
        usb.setConnection(!board.tungstenT || (registerValue(ulpdSoftRequest) & (1u << 4)), vbus);
    }

    void updateUsbInterrupts() {
        setPending(level2, 20, usb.generalIrq());
        setPending(level2, 29, usb.isoIrq());
        setPending(level2, 30, usb.nonIsoIrq());
    }

    void updateDmaIrq(unsigned channel) {
        const unsigned line = channel % 6;
        const auto pending = [&](unsigned n) { return dma[n].regs[3] & dma[n].regs[2] & 0x3f; };
        setPending(level1, 19 + line, pending(line) || (line < 3 && pending(line + 6)));
    }

    void scheduleDma(uint64_t now) {
        if (board.treo600) return;
        const bool running = std::any_of(dma.begin(), dma.end(), [](const auto& channel) {
            return channel.enabled() && (channel.request() == 16 || channel.request() == 17);
        });
        if (!running) nextDma = UINT64_MAX;
        else if (nextDma == UINT64_MAX) {
            // McBSP2 clocks bytes from the 48 MHz peripheral clock.
            const unsigned divider = (mcbsp2.registers[0x16 / 2] & 0xff) + 1;
            const unsigned bits = ((mcbsp2.registers[9] >> 5) & 7) == 2 ? 16 : 8;
            nextDma = now + uint64_t(divider) * bits * board.cpuHz / 48000000;
        }
    }

    static constexpr unsigned soundRequest = 8, soundRate = 44100, soundBurst = 64, soundBurstBytes = soundBurst * 4;

    // The codec takes a left and a right 16 bit sample at a time, in one DMA element or two. They move
    // in bursts to keep the event count low.
    void scheduleSound(uint64_t now) {
        if (board.treo600) return scheduleLink(now);
        const bool running = !board.tungstenT && (extras.mcbsp1.registers[5] & 1) &&
            (board.tsc2102 ? extras.tsc2102.codecOn() : i2c.codecClocked()) &&
            std::any_of(dma.begin(), dma.end(), [](const auto& channel) {
                return channel.enabled() && channel.request() == soundRequest;
            });
        if (!running) extras.nextSound = UINT64_MAX;
        else if (extras.nextSound == UINT64_MAX)
            extras.nextSound = now + uint64_t(soundBurst) * board.cpuHz / soundRate;
    }

    // The card's supply and the controller's interrupt and next block, after anything that can change them.
    void updateMmc(uint64_t now) {
        if (board.mmc == Omap1510Mmc::none) return;
        auto& mmc = extras.mmc;
        const uint16_t pin = 1u << sdPower;
        mmc.power(board.mmc == Omap1510Mmc::onLatch ? bool(extras.treo.latch & latchCardPower) :
                  !(gpio.direction & pin) && bool(gpio.output & pin) == (board.mmc == Omap1510Mmc::onHigh));
        setPending(level2, mmcIrq, mmc.irqPending());
        const bool running = std::any_of(dma.begin(), dma.end(), [&](const auto& ch) { return mmcDma(ch); });
        if (!running) extras.nextMmc = UINT64_MAX;
        else if (extras.nextMmc == UINT64_MAX)
            extras.nextMmc = now + std::max<uint64_t>(1, mmc.transferClocks(mmc.blockWords(), board.cpuHz, mmcClock));
    }

    bool mmcDma(const DmaChannel& ch) const {
        return ch.enabled() && (ch.request() == mmcTransmit || ch.request() == mmcReceive) &&
               extras.mmc.dmaReady(ch.request() == mmcTransmit);
    }

    // One card block.
    void tickMmc() {
        extras.nextMmc = UINT64_MAX;
        for (unsigned n = 0; n < dma.size(); ++n) {
            auto& ch = dma[n];
            if (!mmcDma(ch)) continue;
            const bool transmit = ch.request() == mmcTransmit;
            for (unsigned words = extras.mmc.blockWords(); words && ch.enabled(); --words) {
                auto* at = linkElement(ch, transmit ? ch.source : ch.destination);
                uint32_t word = at && transmit ? at[0] | at[1] << 8 : 0;
                if (!at || !extras.mmc.data(transmit, word)) break;
                if (!transmit) storeElement(ch, word);
                nextLinkElement(ch, transmit);
            }
            updateDmaIrq(n);
            break;
        }
        updateMmc(cycle);
    }

    void updateCamera(uint64_t now) {
        extras.camera.schedule(now, board.cpuHz);
        setPending(level1, cameraIrq, extras.camera.irq());
    }

    // One line of the picture, or of the gap between pictures. A channel that starts part way down waits for
    // the next picture.
    void tickCamera() {
        auto& camera = extras.camera;
        const auto channel = std::find_if(dma.begin(), dma.end(), [](const auto& ch) {
            return ch.enabled() && ch.request() == Omap1510Camera::request;
        });
        const bool wanted = channel != dma.end() && (camera.mode & 0x100);
        if (!camera.line) {
            camera.taken = wanted;
            if (wanted) camera.takePicture();
        }
        if (camera.line < camera.height()) {
            if (camera.taken && wanted) {
                for (unsigned pair = 0; pair < camera.width() / 2 && channel->enabled(); ++pair) {
                    uint32_t word = camera.word(camera.line, pair);
                    // The Treo 600 takes the words whole, or a byte at a time from the bottom up.
                    const unsigned size = board.treo600 && !(channel->regs[0] & 3) ? 1 : 4;
                    for (unsigned at = 0; at < 4 && channel->enabled(); at += size, word >>= 8) {
                        if ((size == 4 && (channel->regs[0] & 3) != 2) || !inMemory(channel->destination, size) ||
                            !memAccess(mem, channel->destination, size, true, &word)) {
                            channel->regs[3] |= 1;
                            channel->regs[1] &= ~0x80;
                            break;
                        }
                        nextLinkElement(*channel, false);
                    }
                }
                updateDmaIrq(unsigned(channel - dma.begin()));
            } else camera.taken = false;
        }
        if (++camera.line == camera.height()) {
            camera.status |= Omap1510Camera::frameUp;
            ++camera.frameNumber;
        } else if (camera.line == camera.height() + camera.porch() / 2) camera.status |= Omap1510Camera::frameDown;
        if (camera.line >= camera.height() + camera.porch()) camera.line = 0;
        camera.nextLine = cycle + camera.lineClocks(board.cpuHz);
        updateCamera(cycle);
    }

    void startDma(DmaChannel& ch) {
        ch.source = ch.regs[4] | (uint32_t(ch.regs[5]) << 16);
        ch.destination = ch.regs[6] | (uint32_t(ch.regs[7]) << 16);
        ch.elements = ch.regs[8];
        ch.frames = ch.regs[9];
    }

    static int dmaStride(const DmaChannel& ch, unsigned mode, bool lastInFrame) {
        const int size = 1 << (ch.regs[0] & 3);
        if (mode == 0) return 0;
        if (mode == 1) return size;
        return size + int16_t(ch.regs[mode == 3 && lastInFrame ? 10 : 11]) - 1;
    }

    // The most elements a copy moves at once. The ROMs' copies are all far shorter.
    static constexpr unsigned copySlice = 1u << 20;

    // A channel with no request source copies between memories, which the DAL uses to fill and move
    // screen rectangles and the Treo 600's USB driver uses to fill the transmit FIFO. The data moves at once and
    // the channel stays busy for the time it takes. A huge copy moves in slices, each when the last one's time is up.
    void copyMemory(DmaChannel& ch, uint64_t now) { extras.copyDone = now + copyElements(ch); }

    // Moves up to a slice and returns the cycles it takes. The channel has frames left if there is more to move.
    uint64_t copyElements(DmaChannel& ch) {
        const unsigned size = 1u << (ch.regs[0] & 3);
        const unsigned from = (ch.regs[1] >> 12) & 3, to = (ch.regs[1] >> 14) & 3;
        uint64_t bytes = 0;
        for (unsigned left = copySlice; ch.frames && left; --left) {
            uint32_t data = 0;
            const bool toUsb = board.treo600 && ch.destination == usbBase + 8;
            // The Treo 600's camera driver empties the FIFO this way.
            const bool fromCamera = board.treo600 && ch.source == cameraBase + 0x10;
            if (size > 4 || !(fromCamera || inMemory(ch.source, size)) || !(toUsb || inMemory(ch.destination, size)) ||
                (!fromCamera && !memAccess(mem, ch.source, size, false, &data)) ||
                !(toUsb ? usb.access(8, size, true, data)
                        : memAccess(mem, ch.destination, size, true, &data))) {
                ch.regs[3] |= 1;
                ch.frames = 0;
                return 1;
            }
            ch.source += dmaStride(ch, from, ch.elements == 1);
            ch.destination += dmaStride(ch, to, ch.elements == 1);
            bytes += from ? 2 * size : size;
            if (!--ch.elements && --ch.frames) ch.elements = ch.regs[8];
        }
        if (!ch.frames) ch.regs[3] |= 0x28;
        // The 16-bit SDRAM bus moves about a byte a CPU cycle.
        return std::max<uint64_t>(bytes, 1);
    }

    bool inMemory(uint32_t address, unsigned size) const {
        return (address >= sdramBase && address - sdramBase <= sdram.data.size - size) ||
               (address >= sramBase && address - sramBase <= sramSize - size);
    }

    void finishCopies() {
        uint64_t more = 0;
        for (unsigned n = 0; n < dma.size(); ++n) {
            if (!dma[n].enabled() || dma[n].request()) continue;
            if (dma[n].frames) {
                more += copyElements(dma[n]);
                continue;
            }
            dma[n].regs[1] &= ~0x80;
            updateDmaIrq(n);
        }
        extras.copyDone = more ? std::max(extras.copyDone + more, cycle + 1) : UINT64_MAX;
    }

    void playSound(uint32_t address, unsigned bytes) {
        if (!dsp.queue || !inMemory(address, bytes)) return;
        const auto* data = address >= sdramBase ? sdram.data.buffer + (address - sdramBase)
                                                : sram.data.buffer + (address - sramBase);
        const std::array<float, 2> gain{board.tsc2102 ? extras.tsc2102.codecGain(false) : i2c.codecGain(false),
                                        board.tsc2102 ? extras.tsc2102.codecGain(true) : i2c.codecGain(true)};
        // The port to the DSP's bus swaps bytes with only the first of its two bits on, so the buffer is big-endian.
        const unsigned high = (registerValue(mpuiControl) & 0x60000) == 0x20000 ? 0 : 1;
        audioQueueMark(dsp.queue, uint64_t(__uint128_t(cycle) * 1000000000 / board.cpuHz));
        for (unsigned i = 0; i + 4 <= bytes; i += 4) {
            const auto sample = [&](unsigned side) {
                const auto* at = data + i + 2 * side;
                return int(int16_t(at[high] << 8 | at[1 - high]) * std::min(gain[side], 1.0f));
            };
            int left = sample(0), right = sample(1);
            // The Tungsten E's one speaker plays both sides. Its DAL puts mono on the right one.
            if (board.tsc2102 && !(gpio.inputs & (1u << jackPin))) left = right = std::clamp(left + right, -32768, 32767);
            audioQueuePush(dsp.queue, uint32_t(uint16_t(left)) | uint32_t(uint16_t(right)) << 16);
        }
    }

    // The Zire 21's buzzer hangs off the SoC's tone generator (PWT). The DAL's table gives the notes: the two low
    // bits are octaves down and the next four are semitones down from 4868 Hz.
    uint32_t buzzer(unsigned index) const { return extras.registers[1 + index].value; }

    void updateBuzzer(uint64_t now) {
        const bool on = board.buzzer && (buzzer(2) & 1) && (buzzer(1) & 1);
        if (!on) {
            extras.nextBuzz = UINT64_MAX;
            return;
        }
        if (extras.nextBuzz == UINT64_MAX) {
            extras.buzzFrom = now;
            extras.buzzFrames = extras.buzzPhase = 0;
        }
        extras.nextBuzz = now + uint64_t(soundBurst) * board.cpuHz / soundRate;
    }

    uint64_t buzzerFramesDue(uint64_t now) const {
        return uint64_t(__uint128_t(now - extras.buzzFrom) * soundRate / board.cpuHz);
    }

    // The buzzer sounds in short bursts, even with the CPU asleep, so it's never more than a moment behind.
    bool buzzerValid() const {
        if (extras.nextBuzz == UINT64_MAX) return true;
        if (extras.buzzFrom > cycle || extras.nextBuzz <= cycle || extras.nextBuzz - cycle > board.cpuHz) return false;
        const uint64_t due = buzzerFramesDue(cycle);
        return due <= extras.buzzFrames || due - extras.buzzFrames <= soundRate;
    }

    // The tone up to now, before a register changes it.
    void playBuzzer(uint64_t now) {
        if (extras.nextBuzz == UINT64_MAX) return;
        const uint32_t note = buzzer(0), level = (buzzer(1) >> 1) & 63;
        const double hz = 4868.0 / (1u << (note & 3)) * std::pow(2.0, -double((note >> 2) & 15) / 12);
        const auto step = uint32_t(hz * 4294967296.0 / soundRate);
        const uint64_t due = buzzerFramesDue(now);
        if (dsp.queue) audioQueueMark(dsp.queue, uint64_t(__uint128_t(now) * 1000000000 / board.cpuHz));
        for (; extras.buzzFrames < due; ++extras.buzzFrames) {
            const int sample = int(level * 12288 / 63) * (extras.buzzPhase >> 31 ? -1 : 1);
            extras.buzzPhase += step;
            if (dsp.queue) audioQueuePush(dsp.queue, uint32_t(uint16_t(sample)) * 0x10001u);
        }
    }

    void tickSound() {
        extras.nextSound = UINT64_MAX;
        if (board.treo600) return tickLink();
        for (unsigned n = 0; n < dma.size(); ++n) {
            auto& ch = dma[n];
            if (!ch.enabled() || ch.request() != soundRequest) continue;
            const unsigned count = std::min<unsigned>(soundBurstBytes >> (ch.regs[0] & 3), ch.elements);
            playSound(ch.source, count << (ch.regs[0] & 3));
            ch.source += count << (ch.regs[0] & 3);
            ch.elements -= count;
            if (ch.elements) continue;
            ch.regs[3] |= 0x08;
            if (--ch.frames) {
                ch.elements = ch.regs[8];
            } else {
                ch.regs[3] |= 0x20;
                // Auto-initialise reads the address registers again for the next block.
                if (ch.regs[1] & 0x100) startDma(ch);
                else ch.regs[1] &= ~0x80;
            }
            updateDmaIrq(n);
        }
        scheduleSound(cycle);
    }

    AudioInputRoute microphoneRoute() const {
        return gpio.inputs & (1u << headsetPin) ? AudioInputRoute::externalMic : AudioInputRoute::internalMic;
    }

    static bool linkDma(const DmaChannel& ch) { return ch.enabled() && (ch.request() == 16 || ch.request() == 17); }

    // The Treo 600's McBSP2 is an AC'97 link: both ways run off the codec's 48 kHz frame, in bursts.
    void scheduleLink(uint64_t now) {
        const bool running = (mcbsp2.registers[4] & 0x81) == 0x81 && std::any_of(dma.begin(), dma.end(), linkDma);
        if (!running) extras.nextSound = UINT64_MAX;
        else if (extras.nextSound == UINT64_MAX)
            extras.nextSound = now + uint64_t(Treo600::burst) * board.cpuHz / Treo600::linkRate;
    }

    // The memory behind one element of a link channel, to read, or null with the channel stopped.
    const uint8_t* linkElement(DmaChannel& ch, uint32_t address) {
        if ((ch.regs[0] & 3) == 1 && inMemory(address, 2))
            return address >= sdramBase ? sdram.data.buffer + (address - sdramBase) : sram.data.buffer + (address - sramBase);
        ch.regs[3] |= 1;
        ch.regs[1] &= ~0x80;
        return nullptr;
    }

    // Goes through the bus, so the JIT drops code it made from these bytes. linkElement has checked the address.
    void storeElement(const DmaChannel& ch, uint16_t word) { memAccess(mem, ch.destination, 2, true, &word); }

    void nextLinkElement(DmaChannel& ch, bool transmit) {
        (transmit ? ch.source : ch.destination) += dmaStride(ch, (ch.regs[1] >> (transmit ? 12 : 14)) & 3, ch.elements == 1);
        if (--ch.elements) return;
        ch.regs[3] |= 0x08;
        if (--ch.frames) {
            ch.elements = ch.regs[8];
            return;
        }
        ch.regs[3] |= 0x20;
        if (ch.regs[1] & 0x100) startDma(ch);
        else ch.regs[1] &= ~0x80;
    }

    void tickLink() {
        auto& link = extras.treo;
        if (dsp.queue) audioQueueMark(dsp.queue, uint64_t(__uint128_t(cycle) * 1000000000 / board.cpuHz));
        for (const unsigned request : {16u, 17u}) {
            const bool transmit = request == 16;
            for (unsigned n = 0; n < dma.size(); ++n) {
                auto& ch = dma[n];
                if (!ch.enabled() || ch.request() != request) continue;
                const unsigned words = Treo600::burst * (transmit ? Treo600::sendWords : Treo600::receiveWords);
                const auto microphone = [&] {
                    return dsp.input.pull && !dsp.microphoneFenced ?
                        dsp.input.pull(dsp.input.context, microphoneRoute(), Treo600::linkRate, 1) : int16_t(0);
                };
                for (unsigned i = 0; i < words && ch.enabled(); ++i) {
                    auto* at = linkElement(ch, transmit ? ch.source : ch.destination);
                    if (!at) break;
                    if (transmit) {
                        link.sent[link.sentAt] = at[0] | at[1] << 8;
                        if (++link.sentAt == link.sent.size()) {
                            link.sentAt = 0;
                            link.finishSent(dsp.queue);
                        }
                    } else {
                        if (!link.receivedAt) link.buildReceived(penDown, penX, penY, microphone);
                        storeElement(ch, link.received[link.receivedAt]);
                        if (++link.receivedAt == link.received.size()) link.receivedAt = 0;
                    }
                    nextLinkElement(ch, transmit);
                }
                updateDmaIrq(n);
                break;
            }
        }
        scheduleLink(cycle);
    }

    bool accessDma(uint32_t address, unsigned size, bool write, uint32_t& value, uint64_t now) {
        const unsigned n = (address - dmaBase) / 0x40;
        const unsigned index = (address & 0x3f) / 2;
        auto& ch = dma[n];
        if (size != 2 || (address & 1) || index > ch.regs.size()) return false;
        if (index == ch.regs.size()) {
            if (!write) value = uint16_t(ch.request() == 16 || ch.request() == soundRequest || ch.request() == mmcTransmit ? ch.source : ch.destination);
            return true;
        }
        if (index == 3) {
            if (write) return true;
            value = ch.regs[3];
            ch.regs[3] = 0;
            // Channels 6 to 8 share the first three's interrupts. The Palm handlers read only the lower one's
            // status and take zero to mean the upper one, so that read has to clear it.
            if (!board.tungstenT && !board.treo600 && n < 3 && !value) dma[n + 6].regs[3] = 0;
            updateDmaIrq(n);
            return true;
        }
        if (index == 1 && write && (value & 0x80)) {
            // The TRM leaves channel parameters undefined while a channel runs, so a write that
            // keeps EN set on an enabled channel changes nothing. Writes that clear EN go through.
            // The Treo 600's DAL does turn auto-initialise off, then waits for the last block.
            if (ch.enabled()) {
                if (!board.tungstenT) ch.regs[1] = (ch.regs[1] & ~0x300) | (value & 0x300);
                return true;
            }
            const unsigned request = value & 31;
            const bool transmit = request == 16;
            const uint32_t source = ch.regs[4] | (uint32_t(ch.regs[5]) << 16);
            const uint32_t destination = ch.regs[6] | (uint32_t(ch.regs[7]) << 16);
            const bool cardTransfer = (request == 16 || request == 17) &&
                (ch.regs[0] & 3) <= 1 && ((value >> 12) & 3) != 3 && ((value >> 14) & 3) != 3 &&
                (transmit ? destination == mcbsp2Base + 6 && !(value & 0xc000)
                          : source == mcbsp2Base + 2 && !(value & 0x3000));
            if (!ch.regs[8] || !ch.regs[9] || (board.tungstenT && !cardTransfer)) return false;
            startDma(ch);
        }
        readWrite(ch.regs[index], write, value);
        if (write && index == 1) {
            if (!board.tungstenT && ch.enabled() && !ch.request()) copyMemory(ch, now);
            scheduleDma(now);
            scheduleSound(now);
            updateMmc(now);
        }
        if (write && index == 2) updateDmaIrq(n);
        return true;
    }

    void tickDma() {
        nextDma = UINT64_MAX;
        // The transmit request clocks the card, which then asserts the receive request.
        for (const unsigned request : {16u, 17u}) {
            for (unsigned n = 0; n < dma.size(); ++n) {
                auto& ch = dma[n];
                if (!ch.enabled() || ch.request() != request) continue;
                const bool transmit = request == 16;
                if (transmit ? !(mcbsp2.registers[4] & mcbsp2.registers[5] & 1) : !mcbsp2.receiveReady) continue;
                const unsigned size = 1u << (ch.regs[0] & 1);
                const uint32_t addr = transmit ? ch.source : ch.destination;
                uint16_t data = 0;
                uint32_t word = 0;
                bool ok = (addr >= sdramBase && addr - sdramBase <= sdram.data.size - size) ||
                          (addr >= sramBase && addr - sramBase <= sramSize - size);
                if (ok && transmit) {
                    ok = memAccess(mem, addr, size, false, &data);
                    word = data;
                    if (ok) mcbsp2.access(6, 2, true, word, sdPeer());
                } else if (ok) {
                    mcbsp2.access(2, 2, false, word, sdPeer());
                    data = word;
                    ok = memAccess(mem, addr, size, true, &data);
                }
                if (ok) {
                    const auto mode = (ch.regs[1] >> (transmit ? 12 : 14)) & 3;
                    const int stride = mode == 1 ? int(size) : mode == 2 ? int(size) + int16_t(ch.regs[11]) - 1 : 0;
                    (transmit ? ch.source : ch.destination) += stride;
                    if (!--ch.elements) {
                        ch.regs[3] |= 0x08;
                        if (--ch.frames) ch.elements = ch.regs[8];
                        else ch.regs[3] |= 0x20;
                    }
                } else ch.regs[3] |= 1;
                if (!ok || !ch.frames) ch.regs[1] &= ~0x80;
                updateDmaIrq(n);
                break;
            }
        }
        scheduleDma(cycle);
    }

    uint64_t nextDeadline() const {
        uint64_t next = std::min({lcd.nextFrame, rtc.nextSecond, dsp.deadline(), uart1.deadline(), uart3.deadline(), nextDma});
        if (!hostIoPaused) next = std::min(next, bluetooth.nextPoll);
        next = std::min({next, extras.nextSound, extras.copyDone, extras.camera.nextLine, extras.nextMmc, extras.nextBuzz, extras.usbResetEnd});
        for (const auto& timer : mpuTimers)
            if (timer.deadline) next = std::min(next, timer.deadline);
        if (osTimer.deadline) next = std::min(next, (osTimer.deadline - 1) / 32768 + 1);
        return next;
    }

    void tick() {
        if (radio && radio->Powered() && cycle >= lcd.nextFrame && !hostIoPaused) {
            radio->Service(radioTime());
            radio->PollPeer(radioTime());
            scheduleUart1(cycle);
        }
        if (cycle >= nextDma) tickDma();
        if (cycle >= extras.nextSound) tickSound();
        if (cycle >= extras.copyDone) finishCopies();
        if (cycle >= extras.nextMmc) tickMmc();
        if (cycle >= extras.camera.nextLine) tickCamera();
        if (cycle >= extras.nextBuzz) {
            playBuzzer(cycle);
            updateBuzzer(cycle);
        }
        if (cycle >= extras.usbResetEnd) {
            extras.usbResetEnd = UINT64_MAX;
            usb.finishReset();
            usb.poke();
            updateUsbInterrupts();
        }
        if (!hostIoPaused && cycle >= bluetooth.nextPoll) {
            bluetooth.poll(cycle);
            scheduleUart1(cycle);
        }
        if (cycle >= uart1.deadline()) {
            uart1.tick(cycle, highUartClock(false), uart1Peer());
            scheduleUart1(cycle);
            setPending(level2, 14, uart1.irq());
        }
        if (cycle >= uart3.deadline()) {
            uart3.tick(cycle, highUartClock(true), cradlePeer());
            setPending(level1, 15, uart3.irq());
        }
        dsp.tick(dspShared(), cycle, i2c.dacOn(), i2c.adcOn());
        if (dsp.irq) level1.pending |= 1u << 10;
        if (cycle >= lcd.nextFrame) {
            lcd.refresh(cycle);
            if ((lcd.dmaControl & 2) && (lcd.dmaControl & 0x18))
                level1.pending |= 1u << 25;
        }
        if (cycle >= rtc.nextSecond) {
            const unsigned events = rtc.tick(i2c.rtcRegisters[0] & 0x20);
            if (events & 1) level2.pending |= 1u << 25;
            if (events & 2) level2.pending |= 1u << 26;
        }
        // Convert ARM cycles to the 32,768 Hz clock without truncating the ratio.
        if (osTimer.expire(cycle * 32768, 8, board.cpuHz)) {
            ++osExpirations;
            if (osTimer.control & 4) level2.pending |= 1u << osTimerIrq;
        }
        for (unsigned n = 0; n < mpuTimers.size(); ++n) {
            auto& timer = mpuTimers[n];
            if (timer.expire(cycle, 2, mpuRate(timer.control)))
                level1.pending |= 1u << mpuTimerIrq[n];
        }
        updateInterrupts();
    }

    bool access(uint32_t address, unsigned size, bool write, uint32_t& value, uint64_t now) {
        if (size != 2 && size != 4 && size != 1) return false;
        if (address >= uWireBase && address <= uWireBase + 0x18 && !(address & 3) && size == 2) {
            const unsigned index = (address - uWireBase) / 4;
            if (!write) {
                value = uWire[index];
                if (index == 0) uWire[1] &= ~0x8000u;
            } else if (index == 1) {
                if (board.tsc2102 && !(value & 0x1000)) extras.tsc2102.deselect();
                uWire[1] = (uWire[1] & 0x8000) | (value & 0x1fff);
                if (value & 0x2000) {
                    const unsigned txBits = (value >> 5) & 31;
                    if (board.tsc2102) {
                        const uint16_t sent = uWire[0];
                        uWire[0] = 0;
                        if (txBits == 16) {
                            extras.tsc2102.send(sent);
                            scheduleSound(now);
                        }
                        if ((value & 31) == 16) uWire[0] = extras.tsc2102.receive(penDown, penX, penY);
                        uWire[1] |= 0x8000;
                        return true;
                    }
                    const unsigned rxBits = value & 31;
                    const uint16_t tx = uWire[0];
                    uWire[0] = 0;
                    if (txBits == 6) adcCommand = (tx >> 8) & 0xfc;
                    if (txBits == 2 && rxBits == 12) {
                        const unsigned command = adcCommand | (tx >> 14);
                        uWire[0] = convertAdc(command);
                    }
                    // The Zires send the whole command at once. A 16 bit read has four clocks more, so
                    // the sample is up against the top.
                    if (txBits == 8 && rxBits >= 12 && rxBits <= 16)
                        uWire[0] = convertAdc(tx >> 8) << (rxBits - 12);
                    uWire[1] |= 0x8000;
                }
            } else uWire[index] = value;
            return true;
        }
        if (address >= uart1Base && address < uart1Base + 0x60) {
            const bool clock = highUartClock(false);
            const bool mapped = uart1.access(address - uart1Base, size, write, value, now, clock);
            scheduleUart1(now);
            setPending(level2, 14, uart1.irq());
            return mapped;
        }
        if (address >= uart3Base && address < uart3Base + 0x60) {
            if (address == uart3Base + 0x14 && !write && uart3.registers[3] != 0xbf) {
                value = uart3.readLineStatus();
                return true;
            }
            const bool mapped = uart3.access(address - uart3Base, size, write, value, now, highUartClock(true));
            if (write && address != uart3Base && infrared.modeChanged && !hostIoPaused)
                infrared.modeChanged(infrared.context);
            scheduleCradle(now);
            setPending(level1, 15, uart3.irq());
            return mapped;
        }
        if (board.treo600 && extras.treo.accessSetup(address, write, value)) return true;
        if (address >= usbBase && address < usbBase + 0x100) {
            const bool mapped = usb.access(address - usbBase, size, write, value);
            updateUsbInterrupts();
            return mapped;
        }
        if (address >= mcbsp2Base && address <= mcbsp2Base + 0x24) {
            const bool ok = mcbsp2.access(address - mcbsp2Base, size, write, value, sdPeer());
            if (write && board.treo600) scheduleLink(now);
            return ok;
        }
        if (address >= 0xe1017000 && address <= 0xe1017024)
            return mcbsp3.access(address - 0xe1017000, size, write, value, nullptr);
        if (address >= i2cBase && address < i2cBase + 0x40) {
            const bool ok = i2c.access(address - i2cBase, size, write, value, rtc);
            if (i2c.camera) updateCamera(now);
            if (write) scheduleSound(now);
            return ok;
        }
        if (address >= rtcBase && address < rtcBase + 0x54) {
            const bool ok = rtc.access(address - rtcBase, size, write, value, now);
            // Clearing the alarm status drops its interrupt. The DAL won't sleep while it's up.
            if (write && !board.tungstenT && !(rtc.status & 0x40)) setPending(level2, 26, false);
            return ok;
        }
        if (address >= lcdBase && address <= lcdBase + 0x14)
            return lcd.access(address - lcdBase, size, write, value, now);
        if (address >= lcdDmaBase && address <= lcdDmaBase + 0x10)
            return lcd.accessDma(address - lcdDmaBase, size, write, value);
        if (address == 0xfffb5800 || address == 0xfffb5804) {
            auto& reg = pwl[(address - 0xfffb5800) / 4];
            if (write) reg = value;
            else value = reg;
            return true;
        }
        if (address >= mpuioBase && address < mpuioBase + 0x38)
            return accessMpuio(address - mpuioBase, size, write, value, now);
        if (address >= gpioBase && address < gpioBase + 0x1c) {
            const bool ok = accessGpio(address - gpioBase, size, write, value);
            if (write) updateMmc(now);
            return ok;
        }
        if (address >= dmaBase && address < dmaBase + dma.size() * 0x40)
            return accessDma(address, size, write, value, now);
        if (address >= 0xfffcf000 && address <= 0xfffcf02c && size == 2) {
            const unsigned offset = address - 0xfffcf000;
            auto& mailbox = armToDsp[offset >= 0x24];
            switch (offset) {
                case 0x00:
                case 0x24: return readWrite(mailbox.data, write, value);
                case 0x04:
                case 0x28:
                    if (write) {
                        mailbox.pending = true;
                        if (offset == 4 && dsp.ready) {
                            const bool asleep = dsp.asleep;
                            dsp.doorbell(dspShared(), mailbox.data, value, now);
                            if (asleep != dsp.asleep) i2c.setDspCodecPower(!dsp.asleep);
                            mailbox.pending = false;
                        }
                    }
                    return readWrite(mailbox.command, write, value);
                case 0x18:
                case 0x2c:
                    if (write) return false;
                    value = mailbox.pending;
                    return true;
                case 0x08:
                    if (write) return false;
                    value = dsp.irq ? 0x0f00 : 0;
                    return true;
                case 0x0c:
                    if (write) return false;
                    value = dsp.irq ? 1 : 0;
                    dsp.irq = false;
                    level1.pending &= ~(1u << 10);
                    return true;
                case 0x10:
                case 0x14:
                    if (write) return false;
                    value = 0;  // The DSP has no reply queued.
                    return true;
                default: return false;
            }
        }
        if (address == 0xfffece10 && write) {
            uint32_t previous = 0;
            accessRegisters(registers, address, false, previous);
            if (board.tungstenT && ((previous ^ value) & 2)) dsp.reset(dspShared(), value & 2);
        }
        if (address == 0xfffece18 && !write) {
            accessRegisters(registers, address, false, value);
            value = (value & ~0x40u) | (dsp.asleep ? 0x40 : 0);
            return true;
        }
        if (address == 0xfffec914 && !write) {
            // The Bridge bootstrap switches both MPUI ports to shared access.
            uint32_t resetControl = 0;
            accessRegisters(registers, 0xfffece10, false, resetControl);
            value = resetControl & 2 ? 0x03ff : 0x0fff;
            return true;
        }
        if (address == 0xfffed404 && size == 4 && !write) {
            value = board.dieId;
            return true;
        }
        if (address == 0xfffecf00) {
            if (write) dpll = (value & 0x2ffc) | 2 | ((value >> 4) & 1);
            else value = dpll;
            return true;
        }
        if (address >= 0xfffecb00 && address < 0xfffecba0 && !(address & 3))
            return level1.access(address - 0xfffecb00, write, value);
        if (address >= 0xfffe0000 && address < 0xfffe00a0 && !(address & 3))
            return level2.access(address - 0xfffe0000, write, value);
        if (address == osTimerBase || address == osTimerBase + 4 || address == osTimerBase + 8) {
            if (address == osTimerBase) {
                if (write) osTimer.load = value & 0xffffff;
                else value = osTimer.load;
            } else if (address == osTimerBase + 4) {
                if (write) return false;
                value = osTimer.read(now * 32768, board.cpuHz);
            } else {
                if (write) osTimer.setControl(value & 13, 1, board.cpuHz, now * 32768);
                else value = osTimer.control;
            }
            return true;
        }
        if (address >= 0xfffec500 && address < 0xfffec800) {
            auto& timer = mpuTimers[(address - 0xfffec500) >> 8];
            switch (address & 0xff) {
                case 0:
                    if (write) timer.setControl(value & 0x3f, 0x21, mpuRate(value), now);
                    else value = timer.control;
                    return true;
                case 4:
                    if (write) timer.load = value;
                    else value = timer.load;
                    return true;
                case 8:
                    if (write) return false;
                    value = timer.read(now, mpuRate(timer.control));
                    return true;
                default:
                    return false;
            }
        }
        if (address == 0xfffec800 || address == 0xfffec804 || address == 0xfffec808) {
            if (address == 0xfffec808) {
                if (write) {
                    if (watchdogUnlock && value == 0xa0) watchdogMode = 0;
                    watchdogUnlock = value == 0xf5;
                    if (value & 0x8000) watchdogMode = 0x8000;
                } else value = watchdogMode;
            } else {
                auto& reg = address == 0xfffec800 ? watchdogControl : watchdogLoad;
                if (write) reg = value;
                else value = reg;
            }
            return true;
        }
        if (!board.tungstenT) {
            if (address >= uart2Base && address < uart2Base + 0x60)
                return extras.uart2.access(address - uart2Base, size, write, value, now, false);
            if (address >= mcbsp1Base && address <= mcbsp1Base + 0x24) {
                const bool ok = extras.mcbsp1.access(address - mcbsp1Base, size, write, value, nullptr);
                if (write) scheduleSound(now);
                // The Treo 600 reads the cradle's type off the port's spare DR pin: high is a USB one.
                else if (board.treo600 && address == mcbsp1Base + 0x24) value = (value & ~0x10) | (usbCable ? 0x10 : 0);
                return ok;
            }
            if (address >= mmcBase && address < mmcBase + 0x60) {
                const bool ok = size != 1 && extras.mmc.access(address - mmcBase, 2, write, value);
                updateMmc(now);
                return ok;
            }
            if (address >= cameraBase && address < cameraBase + 0x1c) {
                const bool ok = size == 4 && extras.camera.access(address - cameraBase, write, value);
                updateCamera(now);
                return ok;
            }
            const bool buzzer = write && address >= pwtBase && address <= pwtBase + 8;
            if (buzzer) playBuzzer(now);
            if (accessRegisters(extras.registers, address, write, value)) {
                if (buzzer) updateBuzzer(now);
                return true;
            }
            if (board.treo600 && address >= oneWireBase && address < oneWireBase + 0x10)
                return extras.treo.accessOneWire(address - oneWireBase, write, value);
        }
        // The Tungsten T and T2 clear the reset status over and over while they sleep, and never read it.
        if (board.tungstenT && write && address == resetStatus) return true;
        const bool mapped = accessRegisters(registers, address, write, value);
        if (write && (address == funcMux || address == ulpdSoftRequest)) {
            updateUsb();
            updateUsbInterrupts();
        }
        if (write && (address == modConf || address == uart3Mux)) scheduleCradle(now);
        if (!write && address == ulpdDpll && (value & 0x10) && (registerValue(ulpdSoftRequest) & 1))
            value |= 1;
        return mapped;
    }

    uint16_t convertAdc(unsigned command) const {
        // ADS7846, with a 2.5 V reference and a 4:1 battery divider.
        switch ((command >> 4) & 7) {
            case 0: return 600 * 4095 / 2500;
            case 1: return penY;
            case 2: return batteryCount;
            case 3: return penDown ? 2048 : 0;
            case 4: return penDown ? 2047 : 4095;
            case 5: return penX;
            // AUX: open on the Tungsten T. The later boards pull it up, and an accessory pulls it down.
            // The Zire 71 tells its USB cable by the lowest of the levels in its ROM's table.
            case 6: return board.tungstenT ? 0 : board.camera && usbCable ? 0x0f0 : 4095;
            case 7: return 675 * 4095 / 2500;
        }
        return 0;
    }

    // The Tungsten T never writes these, so a write there is a model error.
    bool readOnlyWrite() const { return !board.tungstenT; }

    bool accessMpuio(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now) {
        if ((offset & 3) || (size != 2 && size != 4)) return false;
        switch (offset) {
            case 0x00:
                if (write) return readOnlyWrite();
                value = mpuio.inputs;
                return true;
            case 0x04:
            case 0x08: {
                const bool wasActive = sdSelected();
                auto& reg = offset == 4 ? mpuio.output : mpuio.direction;
                readWrite(reg, write, value);
                if (write && wasActive && !sdSelected()) sd.deselect();
                return true;
            }
            case 0x0c: return readWrite(mpuio.extra, write, value);
            case 0x10:
                if (write) return readOnlyWrite();
                value = keypad.rows();
                return true;
            case 0x14:
                readWrite(keypad.columns, write, value);
                if (write) {
                    if (keypad.update()) level2.pending |= 1u << 1;
                    if (board.camera) {
                        extras.camera.setPower(keypad.columns & cameraPower);
                        updateCamera(now);
                    }
                    const bool powered = board.tungstenT && (keypad.columns & bluetoothPower);
                    if (powered != bluetooth.powered) {
                        bluetooth.setPower(powered, hostIoPaused);
                        uart1.setModem(powered ? hostUartCts : 0);
                        scheduleUart1(now);
                        setPending(level2, 14, uart1.irq());
                    }
                }
                return true;
            case 0x18: return readWrite(mpuio.event, write, value);
            case 0x1c: return readWrite(mpuio.edge, write, value);
            case 0x20:
                if (write) return readOnlyWrite();
                value = keypad.status;
                keypad.status = 0;
                return true;
            case 0x24:
                if (write) return readOnlyWrite();
                value = mpuio.status;
                mpuio.status = 0;
                setPending(level2, 5, false);
                return true;
            case 0x28:
                readWrite(keypad.mask, write, value);
                if (write && keypad.update()) level2.pending |= 1u << 1;
                return true;
            case 0x2c:
                readWrite(mpuio.mask, write, value);
                setPending(level2, 5, mpuio.status & ~mpuio.mask);
                return true;
            case 0x30: return readWrite(mpuio.debounce, write, value);
            case 0x34:
                if (write) return readOnlyWrite();
                value = mpuio.latch;
                return true;
            default: return false;
        }
    }

    bool accessGpio(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if ((offset & 3) || (size != 2 && size != 4)) return false;
        switch (offset) {
            case 0x00:
                if (write) return readOnlyWrite();
                value = gpio.inputs;
                return true;
            case 0x04:
            case 0x08: {
                const bool wasActive = sdPowered();
                auto& reg = offset == 4 ? gpio.output : gpio.direction;
                readWrite(reg, write, value);
                if (write && wasActive && !sdPowered()) sd.reset();
                return true;
            }
            case 0x0c: return readWrite(gpio.edge, write, value);
            case 0x10:
                readWrite(gpio.mask, write, value);
                setPending(level1, 14, gpio.status & ~gpio.mask);
                return true;
            case 0x14:
                if (write) gpio.status &= ~value;
                else value = gpio.status;
                setPending(level1, 14, gpio.status & ~gpio.mask);
                return true;
            case 0x18:
                readWrite(gpio.extra, write, value);
                if (!write && board.ownsPins) value = 0xffff;
                return true;
            default: return false;
        }
    }

    // The Tungsten E's card driver pokes chip select 2, where nothing is fitted. The Treo 600 compares chip
    // select 3 with its flash to tell two board versions apart.
    static bool accessEmptySelect(void*, uint32_t, uint_fast8_t size, bool write, void* data) {
        if (!write) std::memset(data, 0xff, size);
        return true;
    }

    // The Treo 600's write-only output latch, on chip select 1.
    static bool accessLatch(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& self = *static_cast<Impl*>(context);
        if (!write) std::memset(data, 0xff, size);
        else if (size >= 2) {
            const uint16_t before = self.extras.treo.latch;
            std::memcpy(&self.extras.treo.latch, data, 2);
            const uint16_t changed = before ^ self.extras.treo.latch;
            // MPUIO3 acknowledges the host wake request once the modem is out of reset.
            if (changed & (latchRadioResetN | latchRadioPower | latchRadioWake)) {
                const auto latch = self.extras.treo.latch;
                const bool on = (latch & latchRadioResetN) && (latch & latchRadioPower);
                if (!self.hostIoPaused) self.radio->SetPower(on, self.radioTime());
                self.uart1.setModem(on ? hostUartCts | hostUartDsr : 0);
                self.mpuio.setInput(3, on && (latch & latchRadioWake));
                self.setPending(self.level2, 5, self.mpuio.status & ~self.mpuio.mask);
                self.setPending(self.level2, 14, self.uart1.irq());
            }
            if (changed & (latchCardPower | latchInfraredOff)) {
                const uint32_t progress = cpuCyclesInProgress(self.core);
                const uint64_t now = self.cycle + (progress ? progress - 1 : 0);
                if (changed & latchCardPower) self.updateMmc(now);
                if ((changed & latchInfraredOff) && self.infrared.modeChanged && !self.hostIoPaused)
                    self.infrared.modeChanged(self.infrared.context);
                self.scheduleCradle(now);
                cpuSetSlowPath(self.core, SLOW_PATH_REASON_RESCHEDULE);
            }
        }
        return true;
    }

    static bool accessIo(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& self = *static_cast<Impl*>(context);
        uint32_t value = 0;
        if (write) {
            if (size == 4) value = *static_cast<uint32_t*>(data);
            if (size == 2) value = *static_cast<uint16_t*>(data);
            if (size == 1) value = *static_cast<uint8_t*>(data);
        }
        // Both CPU paths count the current instruction before its bus access.
        const uint32_t progress = cpuCyclesInProgress(self.core);
        const uint64_t now = self.cycle + (progress ? progress - 1 : 0);
        const bool mapped = self.access(address, size, write, value, now);
        if (mapped && self.stopsCpu(address, write, value)) self.extras.halted = true;
        // Writes can move a deadline. Reading MPUIO's interrupt status clears a pending source.
        if (!mapped || write || address == mpuioBase + 0x24 || address == 0xfffcf00c ||
            address == uart1Base || address == uart3Base ||
            (address >= dmaBase && address < dmaBase + self.dma.size() * 0x40 && (address & 0x3f) == 6) ||
            (address >= usbBase && address < usbBase + 0x100) || self.startsTransmitPoll(address))
            cpuSetSlowPath(self.core, SLOW_PATH_REASON_RESCHEDULE);
        if (self.trace)
            self.trace(self.traceContext, {now, cpuGetCurInstrPC(self.core), address, value, size, write, mapped});
        if (!mapped) {
            self.fault = true;
            return false;
        }
        if (!write) {
            if (size == 4) *static_cast<uint32_t*>(data) = value;
            if (size == 2) *static_cast<uint16_t*>(data) = value;
            if (size == 1) *static_cast<uint8_t*>(data) = value;
        }
        return true;
    }
};

Omap1510::Omap1510(uint8_t* flash, uint32_t bootOffset, uint32_t dramSize)
    : impl(std::make_unique<Impl>(flash, bootOffset, dramSize > sdramSize ? tungstenT2Board : tungstenTBoard)) {}
Omap1510::Omap1510(uint8_t* flash, const Omap1510Board& board)
    : impl(std::make_unique<Impl>(flash, board.loader ? tungstenBootOffset : 0, board)) {}
Omap1510::~Omap1510() = default;
ArmCpu* Omap1510::cpu() const { return impl->core; }
ArmMem* Omap1510::bus() const { return impl->mem; }
uint8_t* Omap1510::sdram() { return impl->sdram.data.buffer; }
const uint8_t* Omap1510::sdram() const { return impl->sdram.data.buffer; }
void Omap1510::preserveSramFrom(const Omap1510& previous) {
    std::memcpy(impl->sram.data.buffer, previous.impl->sram.data.buffer, sramSize);
}
void Omap1510::setWarmReset() {
    uint32_t warm = 2;
    accessRegisters(impl->extras.registers, resetStatus, true, warm);
    // The Treo 600's boot code clears the heap when ARM_SYSST shows a power-on reset. Its reset pin shows as external.
    uint32_t external = 0x18;
    if (impl->board.treo600) accessRegisters(impl->registers, 0xfffece18, true, external);
}
uint64_t Omap1510::cycles() const { return impl->cycle; }
bool Omap1510::stopped() const { return impl->fault; }
uint64_t Omap1510::osTimerExpirations() const { return impl->osExpirations; }

void Omap1510::skippedCycles(uint64_t& idle, uint64_t& poll) const {
    idle = impl->idleSkipped;
    poll = impl->pollSkipped;
}

bool Omap1510::readFrame(uint16_t* rgb565) const {
    return impl->lcd.readFrame(impl->sdram, impl->sram, impl->board.screen, rgb565);
}

bool Omap1510::sameFrame(LcdFrame& last) const {
    const auto source = impl->lcd.frameSource(impl->sdram, impl->sram, impl->board.screen);
    if (!source.bytes) return last = {}, false;
    if (last.control == impl->lcd.control && last.bytes.size() == source.size &&
        !std::memcmp(last.bytes.data(), source.bytes, source.size))
        return true;
    last.control = impl->lcd.control;
    last.bytes.assign(source.bytes, source.bytes + source.size);
    return false;
}

uint8_t Omap1510::backlight() const { return impl->pwl[1] & 1 ? impl->pwl[0] : 0; }

void Omap1510::setPen(int x, int y, bool down) {
    impl->inputChanged = true;
    impl->penDown = down;
    if (down) {
        // The panel extends 120 pixels below the LCD into the silkscreen, 60 on a 160x160 screen.
        const int scale = screenWidth / impl->board.screen;
        const int column = std::clamp(x * scale, 0, 319), row = std::clamp(y * scale, 0, 439);
        if (impl->board.tsc2102) {
            // Ten bits, with the X plate reversed.
            impl->penX = 960 - column * 28 / 10;
            impl->penY = 64 + row * 2;
        } else if (impl->board.treo600) {
            // The ROM starts out at 16 a pixel and drops the low five bits.
            impl->penX = 48 + column * 15 / 2;
            impl->penY = 4095 - (48 + row * 15 / 2);
        } else {
            impl->penX = 3570 - column * 175 / 20;
            const int y = 346 + row * 158 / 20;
            impl->penY = impl->board.yPlateDown ? y : 4096 - y;
        }
    }
    if (impl->board.treo600) return;
    impl->gpio.setInput(6, !down);
    impl->setPending(impl->level1, 14, impl->gpio.status & ~impl->gpio.mask);
}

void Omap1510::setKey(unsigned row, unsigned column, bool down) {
    auto& keys = impl->keypad;
    if (row >= keys.rowCount || column >= keys.columnCount) return;
    impl->inputChanged = true;
    const uint64_t bit = uint64_t(1) << (column * keys.rowCount + row);
    keys.pressed = down ? keys.pressed | bit : keys.pressed & ~bit;
    if (keys.update()) impl->level2.pending |= 1u << 1;
}

bool Omap1510::sliderOpen() const {
    const bool high = impl->mpuio.inputs & (1u << sliderPin);
    return impl->board.slider != Omap1510Slider::none && high == (impl->board.slider == Omap1510Slider::openHigh);
}

void Omap1510::setSliderOpen(bool open) {
    if (impl->board.slider == Omap1510Slider::none) return;
    impl->inputChanged = true;
    impl->mpuio.setInput(sliderPin, open == (impl->board.slider == Omap1510Slider::openHigh));
    impl->setPending(impl->level2, 5, impl->mpuio.status & ~impl->mpuio.mask);
}

void Omap1510::setTrace(Trace trace, void* context) {
    impl->trace = trace;
    impl->traceContext = context;
}

bool Omap1510::enableFast() {
    return impl->fast = cpuArm925EnableJit(cpu());
}

void Omap1510::setAudioQueue(AudioQueue* queue) {
    impl->dsp.queue = queue;
}

void Omap1510::setCameraSource(const CameraSource* source, bool fenced) {
    auto& camera = impl->extras.camera;
    camera.source = source ? *source : CameraSource{};
    camera.fenced = fenced;
}

void Omap1510::setMicrophoneSource(const AudioInputSource* source) {
    if (impl->dsp.input.disarm) impl->dsp.input.disarm(impl->dsp.input.context);
    impl->dsp.input = source ? *source : AudioInputSource{};
}

void Omap1510::setMicrophoneFenced(bool fenced) {
    impl->dsp.microphoneFenced = fenced;
}

void Omap1510::setSerialHooks(bool infrared, const SerialHostHooks* hooks) {
    (infrared ? impl->infrared : impl->serial) = hooks ? *hooks : SerialHostHooks{};
    if (infrared && !hooks) impl->uart3.wire.Reset();
    kickSerial();
}

void Omap1510::setSerialInputs(uint8_t inputs) {
    impl->cradleUart().setModem(inputs);
    impl->setPending(impl->level1, 15, impl->uart3.irq());
    if (impl->board.camera) impl->setPending(impl->level2, 14, impl->uart1.irq());
    kickSerial();
}

HostUartMode Omap1510::serialMode(bool infrared) const {
    const auto& uart = infrared ? impl->uart3 : impl->cradleUart();
    const bool cradle = &uart == &impl->uart3;
    const unsigned speed = uart.baud(impl->highUartClock(cradle));
    const bool selected = infrared ? impl->infraredPowered() && uart.sir()
                                   : !(cradle && impl->infraredSelected()) && !uart.sir();
    const bool enabled = selected && speed && !uart.loopback();
    // Keep complete optical frames queued across SCR's transmit turnaround.
    // The UART only consumes them when its receiver is enabled again.
    return {speed, uint32_t(uart.registers[3] & 0x3f), enabled, enabled};
}

bool Omap1510::serialWantsInput() const { return impl->cradleUart().takesInput(); }
bool Omap1510::serialDtr() const {
    return impl->board.camera ? impl->uart1.dtr() : !impl->infraredSelected() && impl->uart3.dtr();
}

bool Omap1510::infraredKeyboardReady() const {
    const auto& uart = impl->uart3;
    return !impl->hostIoPaused && serialMode(true).receive && uart.irRxPos == uart.irRxCount && !(uart.registers[15] & 0x20);
}

void Omap1510::receiveInfraredKeyboard(const uint8_t* packet) {
    impl->uart3.receiveKeyboard(packet);
    impl->setPending(impl->level1, 15, impl->uart3.irq());
    impl->updateInterrupts();
}

void Omap1510::kickSerial() {
    impl->scheduleCradle(impl->cycle);
    if (impl->board.camera) impl->scheduleUart1(impl->cycle);
    impl->updateInterrupts();
}

frondRadio::GsmModem* Omap1510::phone() const { return impl->radio.get(); }

bool Omap1510::SetTreoMessaging(std::shared_ptr<frondRadio::MessagingRouter> router,
                                std::shared_ptr<frondRadio::MmsService> mms, std::string_view number,
                                frondRadio::MessagingCapabilities capabilities) {
    if (!impl->radio || (capabilities.mms && (!router || !mms))) return false;
    if (!impl->radio->SetMessagingRouter(router, number, capabilities)) return false;
    impl->messaging = std::move(router);
    impl->mmsService = std::move(mms);
    impl->phoneNumber = frondRadio::MessagingRouter::CanonicalNumber(number);
    impl->capabilities = capabilities;
    impl->cellular->SetMmsService(capabilities.mms ? impl->mmsService : nullptr, impl->phoneNumber);
    return true;
}

void Omap1510::preservePhoneFrom(Omap1510& previous, bool checkpoint, bool reset) {
    if (!impl->radio) return;
    auto& old = *previous.impl;
    if (checkpoint) {
        // Temporary guest work paused the live modem. Keep its open links.
        impl->radio = std::move(old.radio);
        impl->cellular = old.cellular;
        impl->messaging = std::move(old.messaging);
        impl->mmsService = std::move(old.mmsService);
        impl->phoneNumber = std::move(old.phoneNumber);
        impl->capabilities = old.capabilities;
        return;
    }
    if (reset) {
        impl->radio->SetSim(old.radio->SimInserted());
        impl->radio->SetSignal(old.radio->Signal());
    } else impl->radio->RestoreLinks();
    if (old.messaging) SetTreoMessaging(old.messaging, old.mmsService, old.phoneNumber, old.capabilities);
}

void Omap1510::setHostIoPaused(bool paused) {
    impl->hostIoPaused = paused;
    if (!paused) {
        if (impl->bluetooth.powerChangedWhilePaused) impl->bluetooth.resetLink();
        impl->scheduleUart1(impl->cycle);
        kickSerial();
    }
}

void Omap1510::preserveSerialPeerFrom(Omap1510& previous) {
    impl->uart3.wire = std::move(previous.impl->uart3.wire);
    impl->cradleUart().modem = previous.impl->cradleUart().modem;
    impl->cradleUart().modemDelta = previous.impl->cradleUart().modemDelta;
}

UsbDevicePort Omap1510::usbPort() { return impl->usb.port(); }

void Omap1510::setUsbCable(bool attached) {
    impl->usbCable = attached;
    if (!impl->board.treo600) impl->gpio.setInput(0, attached);
    if (impl->board.camera) {
        // The connector's own pin. The ROM takes either edge.
        impl->mpuio.setInput(connectorPin, attached);
        impl->setPending(impl->level2, 5, impl->mpuio.status & ~impl->mpuio.mask);
    }
    impl->setPending(impl->level1, 14, impl->gpio.status & ~impl->gpio.mask);
    impl->updateUsb();
    updateUsbIrqs();
}

void Omap1510::updateUsbIrqs() {
    impl->updateUsbInterrupts();
    impl->updateInterrupts();
}

void Omap1510::setHeadphones(bool in) {
    if (!impl->board.jack) return;
    impl->inputChanged = true;
    impl->gpio.setInput(impl->board.treo600 ? headsetPin : jackPin, in);
    impl->setPending(impl->level1, 14, impl->gpio.status & ~impl->gpio.mask);
}

bool Omap1510::keyboardLight() const { return impl->board.treo600 && !(impl->extras.treo.latch & latchKeysDark); }
bool Omap1510::silent() const { return impl->board.treo600 && impl->gpio.inputs & (1u << silentPin); }

void Omap1510::setSilent(bool on) {
    if (!impl->board.treo600) return;
    impl->inputChanged = true;
    impl->gpio.setInput(silentPin, on);
    impl->setPending(impl->level1, 14, impl->gpio.status & ~impl->gpio.mask);
}

void Omap1510::setBattery(unsigned percent, bool charger) {
    if (!impl->board.battery) return;
    if (impl->board.treo600) {
        const BatteryPower power{BatteryPower::Mode::level, percent, charger};
        impl->extras.treo.setBattery(power);
        impl->inputChanged = true;
        impl->gpio.setInput(chargingPin, power.ChargeInProgress());
        impl->mpuio.setInput(powerPin, charger);
        impl->setPending(impl->level1, 14, impl->gpio.status & ~impl->gpio.mask);
        impl->setPending(impl->level2, 5, impl->mpuio.status & ~impl->mpuio.mask);
        return;
    }
    // The DALs' curves, in hundredths of a volt.
    static constexpr uint16_t curve[11]{371, 374, 377, 380, 383, 386, 389, 392, 397, 403, 409};
    static constexpr uint16_t zire21Curve[11]{372, 374, 376, 378, 380, 384, 389, 394, 398, 404, 409};
    static constexpr uint16_t zire71Curve[11]{365, 367, 370, 372, 375, 378, 383, 389, 396, 404, 414};
    if (impl->board.tsc2102) {
        // Against 7.5 V full scale.
        impl->extras.tsc2102.battery = (BatteryPower::CurveCentivolts(curve, percent) * 4096 + 749) / 750;
    } else if (impl->board.camera) {
        // The Zire 71's DAL drops the low three bits, takes 1 away and counts 51 steps a volt.
        impl->batteryCount = uint16_t(((BatteryPower::CurveCentivolts(zire71Curve, percent) * 51 + 50) / 100 + 1) << 3 | 4);
    } else {
        // The Zire 21's DAL drops the low three bits, takes 3 away and counts 0.02 V a step.
        impl->batteryCount = uint16_t(((BatteryPower::CurveCentivolts(zire21Curve, percent) + 1) / 2 + 3) << 3 | 4);
    }
    impl->inputChanged = true;
    impl->mpuio.setInput(chargerPin, !charger);
    impl->setPending(impl->level2, 5, impl->mpuio.status & ~impl->mpuio.mask);
}

bool Omap1510::lcdEnabled() const { return impl->lcd.control & 1; }

bool Omap1510::powerSleeping() const {
    // The Tungsten T's DSP sleeps too. The others have it off all the time.
    return (impl->dsp.asleep || !impl->board.tungstenT) && !lcdEnabled();
}

AudioInputDemand Omap1510::microphoneDemand() const {
    const auto& dsp = impl->dsp;
    if (impl->board.treo600) {
        const bool listening = impl->extras.nextSound != UINT64_MAX && impl->extras.treo.adcOn() &&
            std::any_of(impl->dma.begin(), impl->dma.end(), [](const auto& ch) { return ch.enabled() && ch.request() == 17; });
        return {listening, dsp.microphoneFenced, impl->microphoneRoute(), Treo600::linkRate, 1};
    }
    return {dsp.capture.running && !dsp.asleep && impl->i2c.adcOn(), dsp.microphoneFenced, AudioInputRoute::internalMic,
            dsp.capture.rate, 1};
}

void Omap1510::runUntil(uint64_t end) {
    while (impl->cycle < end && !stopped()) {
        if (impl->waitForInterrupt(end)) continue;
        if (!impl->fast || impl->bootWindow || impl->inputChanged) {
            step();
            continue;
        }
        const uint64_t until = std::min(end, impl->nextDeadline());
        uint32_t budget = std::clamp<uint64_t>(until > impl->cycle ? until - impl->cycle : 0, 1, 65536);
        const uint32_t idle = impl->skipIdle(budget);
        const uint32_t skipped = idle ? idle : impl->skipDelayPoll(budget);
        const uint32_t batched = skipped ? skipped : impl->skipTransmitPoll(budget);
        const uint32_t clocks = batched ? batched : cpuCycle<ARM_MEMORY_SYSTEM_ARM925T, false>(cpu(), budget);
        impl->cycle += clocks ? clocks : 1;
        impl->tick();
    }
}

void Omap1510::step() {
    if (stopped() || impl->waitForInterrupt(UINT64_MAX)) return;
    impl->inputChanged = false;
    const auto clocks = cpuCycle<ARM_MEMORY_SYSTEM_ARM925T, false>(cpu(), 1);
    impl->cycle += clocks ? clocks : 1;
    if (impl->bootWindow && (*cpuStepView(cpu()).controlWord & 1)) {
        impl->bootWindow = false;
        memRegionRemove(bus(), loaderFlashBase, flashSize, impl->rom);
    }
    impl->tick();
}

#include "soc_OMAP1510_state.ipp"

bool Omap1510::setBluetooth(const std::string& path, std::string& error) {
    return impl->bluetooth.configure(path, error);
}

std::string Omap1510::bluetoothState() const { return impl->bluetooth.state(); }

void Omap1510::preserveBluetoothFrom(Omap1510& previous, bool checkpoint) {
    impl->bluetooth.preserveHost(previous.impl->bluetooth, checkpoint);
}

void Omap1510::setSdCard(bool inserted) {
    auto& sd = impl->sd;
    sd.reset();
    sd.sectors = inserted ? sdCardSectorCount() : 0;
    sd.id = {};
    if (inserted) std::strncpy(sd.id.data(), sdCardGetId(), sd.id.size() - 1);
    if (impl->board.mmc != Omap1510Mmc::none) {
        if (inserted) impl->extras.mmc.mountSd(sd.sectors);
        else impl->extras.mmc.unmount();
        impl->updateMmc(impl->cycle);
    }
    impl->setSdDetect();
}

void Omap1510::remountSd() { impl->extras.mmc.remount(); }

void Omap1510::setSdWriteProtect(bool on) {
    impl->sd.writeProtected = on;
    impl->extras.mmc.setWriteProtect(on);
    impl->setSdDetect();
}

bool Omap1510::sdInserted() const { return impl->sd.sectors != 0; }
const char* Omap1510::sdIdentity() const { return impl->sd.id.data(); }
