#include "helen_omap1510.h"
#include "helen_cover.h"
#include "helen_keyboard.h"
#include "helen_keys.h"
#include "helen_mmc.h"
#include "helen_wifi.h"
#include "omap1710_wifi.h"
#include "helen_camera.h"
#include "machine_state_archive.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>

#include "BluetoothBackend.h"
#include "CPCrc.h"
#include "BluetoothBootstrap.h"
#include "omap1710_bluetooth.h"
#include "BluetoothUartMessaging.h"
#include "CPU.h"
#include "audio_queue.h"
#include "nokia_dsp.h"
#include "nokia_tone.h"
#include "MMU.h"
#include "RAM.h"
#include "ROM.h"
#include "mmiodev_DiskOnChip.h"
#include "nokia_cmt.h"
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
constexpr uint32_t modConf = 0xfffe1080, funcMux = 0xfffe1000;
constexpr uint32_t ulpdSoftRequest = 0xfffe0834, ulpdDpll = 0xfffe083c;
constexpr uint32_t i2cBase = 0xfffb3800;
constexpr uint32_t rtcBase = 0xfffb4800;
constexpr uint32_t mpuioBase = 0xfffb5000;
constexpr unsigned sliderPin = 3;
constexpr uint32_t gpioBase = 0xfffce000;
constexpr uint32_t lcdBase = 0xfffec000;
constexpr uint32_t dmaBase = 0xfffed800, mcbsp2Base = 0xfffb1000;
constexpr uint32_t uart2Base = 0xfffb0800;
constexpr unsigned sirDmaTx = 18, sirDmaRx = 19;
constexpr uint32_t resetStatus = 0xfffe0824;
constexpr uint32_t mmcBase = 0xfffb7800, mmcData = mmcBase + 0x20;
constexpr uint32_t lcdDmaBase = 0xfffedb00;
constexpr uint32_t osTimerBase = 0xfffb9000;
constexpr unsigned osTimerIrq = 22;
constexpr uint16_t bluetoothPower = 1 << 5;
constexpr unsigned helenBluetoothHostWake = 11;
constexpr unsigned helenBluetoothWakeN = 1u << 0, helenBluetoothCtsRequest = 1u << 1, helenBluetoothReset = 1u << 2;

bool helenControllerReply(const uint8_t* command, size_t size, std::array<uint8_t, 260>& out, size_t& length) {
    if (command[1] || command[2] != 0xfc || size < 7) return false;
    out[0] = 4;
    out[1] = 0xff;
    if (command[4] == 0xf3 && command[5] == 0x21 && command[6] == 1) {
        // The stock driver selects its radio settings by the BC02 firmware revision.
        constexpr std::array<uint8_t, 10> version{0xf3, 0, 0x21, 0, 1, 4, '0', '3', '8', '1'};
        out[2] = version.size();
        std::copy(version.begin(), version.end(), out.begin() + 3);
    } else if (command[4] == 0xc2 && size >= 15) {
        out[2] = command[3];
        std::copy(command + 4, command + size, out.begin() + 3);
        out[4] = 1;
        out[5] = out[12] = out[13] = 0;
        // The H4+ driver polls the firmware's ready word after a warm reset.
        if (size == 23 && command[5] == 0 && command[6] == 0 &&
            command[11] == 1 && command[12] == 0x10 &&
            command[15] == 0x64 && command[16] == 0xd8 && command[17] == 1 && !command[18]) {
            out[20] = 8;
            out[21] = 0;
        }
    } else return false;
    length = (3u + out[2] + 1) & ~1u;
    return true;
}
constexpr unsigned sdSelect = 6, sdLock = 7, sdPower = 9, sdDetect = 12;
constexpr unsigned helenCxPower = 0;  // GPIO, active high.
constexpr unsigned helenCxIrq = 4, helenCxSelect = 6;  // MPUIO.
constexpr std::array<uint8_t, 6> helenCxAddress{0x02, 0x46, 0x72, 0x49, 0x30, 0x01};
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
    uint16_t pressed = 0, columns = 0x1f, mask = 1, status = 0;
    uint32_t cover = 0;  // Nokia's cover matrix, five rows a column on columns 1 to 5.
    bool irq = false;

    uint16_t rows() const {
        uint16_t low = 0;
        for (unsigned col = 0; col < 3; ++col)
            if (!(columns & (1u << col))) low |= (pressed >> (5 * col)) & 31;
        for (unsigned col = 0; cover && col < 5; ++col)
            if (!(columns & (2u << col))) low |= (cover >> (5 * col)) & 31;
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

#include "helen_omap1510_helen.ipp"

struct I2c {
    HelenKeyboard* keyboard = nullptr;
    HelenCamera* camera = nullptr;
    uint16_t control = 0, status = 0, remaining = 0;
    bool addressByte = false;
    std::array<uint16_t, 16> registers{};
    std::array<uint8_t, 16> rtcRegisters{};
    std::array<uint8_t, 256> codecRegisters{};
    uint8_t rtcPointer = 0, codecPointer = 0;

    uint8_t transfer(uint8_t data, bool write, Rtc& rtc) {
        if (keyboard && registers[0x2c / 4] == HelenKeyboard::address) return write ? 0 : keyboard->read();
        if (camera && registers[0x2c / 4] == HelenCamera::slave)
            return camera->sensorAccess(data, write, write && std::exchange(addressByte, false));
        const bool isRtc = registers[0x2c / 4] == 0x51;
        auto& pointer = isRtc ? rtcPointer : codecPointer;
        if (write && addressByte) {
            pointer = data;
            addressByte = false;
            return 0;
        }
        if (!isRtc) {
            // AIC23B sends the register address and the top data bit first.
            const unsigned index = pointer >> 1;
            if (write && index == 15) codecRegisters.fill(0);
            else if (write) {
                codecRegisters[index] = data;
                // The top bit of a volume sets the other side's too.
                if (keyboard && index < 4 && (pointer & 1)) codecRegisters[index ^ 1] = data;
            }
            return codecRegisters[index];
        }
        const unsigned index = pointer++ & 15;
        constexpr std::array<unsigned, 7> timeFields{0, 1, 2, 3, 6, 4, 5};
        auto& reg = index >= 2 && index <= 8 ? rtc.external[timeFields[index - 2]] : rtcRegisters[index];
        if (write) reg = data;
        return reg;
    }

    // The port keeps asking for data until the whole count has gone through.
    void requestData() {
        if (keyboard && remaining && (control & 0x8000) && answers(registers[0x2c / 4]) && !(status & 2))
            status |= control & 0x200 ? 0x10 : 8;
    }

    bool answers(unsigned slave) const {
        return slave == 0x1a || slave == (keyboard ? HelenKeyboard::address : 0x51) ||
               (camera && slave == HelenCamera::slave && camera->powered());
    }

    // The Helen board's sound from the DSP. The codec's left output feeds the LM4855's phone input, which
    // modes 1 and 5 send to the loudspeaker at a fixed gain. The right one feeds a headset, and none is plugged in.
    // amplifier is the LM4855's byte, sent lowest bit first with the mode in its low three bits.
    uint32_t helenSpeakerGain(uint8_t amplifier) const {
        constexpr unsigned mutedBelow = 0x30, zeroDecibels = 0x79;
        // Modes 1 and 5 send the codec's left output to the loudspeaker.
        const unsigned mode = (amplifier >> 7 & 1) | (amplifier >> 5 & 2) | (amplifier >> 3 & 4);
        const unsigned volume = codecRegisters[2] & 0x7f;
        if (!(codecRegisters[9] & 1) || (mode != 1 && mode != 5) || volume < mutedBelow) return 0;
        return uint32_t(std::lround(65536 * std::pow(10, (int(volume) - int(zeroDecibels)) / 20.0)));
    }

    NokiaDsp::Route helenRoute(uint8_t amplifier) const {
        return {(codecRegisters[4] & 0x10) && dacOn() ? helenSpeakerGain(amplifier) : 0};
    }

    uint32_t helenCallGain(uint8_t amplifier) const {
        // The modem drives the earpiece directly, or sends its line output through the codec.
        if (!(codecRegisters[4] & 8)) return 65536;
        return !(codecRegisters[6] & 0x91) ? helenSpeakerGain(amplifier) : 0;
    }

    bool dacOn() const { return !(codecRegisters[6] & 0x98) && !(codecRegisters[5] & 8); }
    bool adcOn() const { return !(codecRegisters[6] & 0x86); }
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
                requestData();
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
                    const unsigned shift = 8 * n;
                    value |= uint32_t(transfer(value >> shift, write, rtc)) << shift;
                }
                remaining -= count;
                if (!remaining) status = 4;
                // Only the low byte of the last read is good.
                if (keyboard && !write && size == 2 && count == 1) status |= 0x8000;
                requestData();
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
                    if (!answers(slave)) status = 2;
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
    unsigned width, height;

    // From the panel timing, with the controller's clock given in CPU clocks.
    uint64_t scanCycles(unsigned clockDivider) const {
        const auto field = [&](unsigned index, unsigned shift, unsigned mask) { return (timing[index] >> shift & mask) + 1; };
        const uint64_t line = field(0, 0, 0x3ff) + field(0, 10, 0x3f) + field(0, 16, 0xff) + field(0, 24, 0xff);
        const uint64_t lines = field(1, 0, 0x3ff) + field(1, 10, 0x3f) + (timing[1] >> 16 & 0xff) + (timing[1] >> 24);
        return line * lines * std::max(timing[2] & 0xffu, 2u) * clockDivider;
    }

    explicit Lcd(const HelenOmap1510Board& board)
        : frameCycles(board.cpuHz / 60), width(board.screenWidth), height(board.screenHeight) {}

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

    bool readFrame(const BoardMemory& dram, const BoardMemory& sram, uint16_t* out) const {
        const unsigned pixels = width * height;
        if (!(control & 1) || (timing[0] & 0x3ff) != width - 1 || (timing[1] & 0x3ff) != height - 1) return false;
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
        if (bottom >= size - 1 || top >= bottom || bottom - top < 31) return false;
        const auto* source = memory.buffer + top;
        const auto word = [](const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); };
        const unsigned mode = (word(source) >> 12) & 7;
        const unsigned palette = mode == 3 ? 512 : 32;
        const bool indexed = mode == 3;
        if (mode < 3 || bottom - top + 2 < palette + pixels * (indexed ? 1 : 2)) return false;
        if (indexed) {
            std::array<uint16_t, 256> colours{};
            for (unsigned i = 0; i < colours.size(); ++i) {
                unsigned rgb = word(source + 2 * i);
                const unsigned r = (rgb >> 8) & 15, g = (rgb >> 4) & 15, b = rgb & 15;
                colours[i] = (r * 31 / 15 << 11) | (g * 63 / 15 << 5) | (b * 31 / 15);
            }
            for (unsigned i = 0; i < pixels; ++i) out[i] = colours[source[palette + i]];
        } else {
            for (unsigned i = 0; i < pixels; ++i) out[i] = word(source + palette + 2 * i);
        }
        return true;
    }
};

#include "helen_omap1510_sd.ipp"

struct McBsp {
    std::array<uint16_t, 19> registers{};
    bool receiveReady = false;
    // Says the transmitter is empty again as soon as a word is written.
    bool emptiesAtOnce = false;
    uint16_t received = 0xffff;

    bool canTransmit(bool wifi) const {
        // WLAN register writes clock the transmitter without bringing the receiver out of reset.
        return (registers[4] & 1) && (wifi || (registers[5] & 1));
    }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, OmapSdSpi* card, Cx3110x* wifi = nullptr) {
        if (size != 2 || (offset & 1) || offset > 0x24) return false;
        if (offset <= 2) {
            if (write) return false;
            value = offset == 2 ? received : 0xffff;
            if (offset == 2) receiveReady = false;
            return true;
        }
        if (offset == 6 && write && canTransmit(wifi)) {
            received = 0xffff;
            if (wifi) received = wifi->transfer(value);
            else if (card) {
                const auto wordLength = (registers[9] >> 5) & 7;
                if (wordLength == 0) received = card->exchange(value);
                if (wordLength == 2) {
                    received = uint16_t(card->exchange(value >> 8)) << 8;
                    received |= card->exchange(value);
                }
            }
            receiveReady = registers[5] & 1;
        }
        if (offset == 0x0a && write && !(value & 1)) receiveReady = false;
        readWrite(registers[offset / 2], write, value);
        if (!write && offset == 8 && (value & 1)) value |= emptiesAtOnce ? 2 : 6;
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
#include "helen_omap1510_audio.ipp"
#include "helen_omap1510_uart.ipp"
#include "helen_omap1510_bluetooth.ipp"
#include "helen_omap1510_usb.ipp"
}  // namespace

struct HelenOmap1510::Impl {
    const HelenOmap1510Board board;
    BoardMemory sdram, sram{sramSize}, dspRam{dspRamSize};
    ArmMem* mem = memInit();
    ArmRam *mainRam, *internalRam, *dspMemory;
    ArmRom* rom;
    SystemState* state = createSystemState();
    PatchDispatch* patches = initPatchDispatch();
    ArmCpu* core;
    uint64_t cycle = 0, osExpirations = 0;
    bool fast = false, inputChanged = false;
    // Exact runs up to the next deadline or register access, where the board is brought up to date.
    bool batching = false;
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
    std::unique_ptr<NokiaDsp> sound = board.helen ? std::make_unique<NokiaDsp>(board.cpuHz) : nullptr;
    OmapDsp dsp{board.helen9300i ? OmapDsp::helen9300i : board.helen ? OmapDsp::helen : OmapDsp::palm,
                sound.get()};

    uint8_t* dspShared() { return sdram.data.buffer + dsp.layout.shared; }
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
    OmapUart uart1{board.cpuHz}, uart3{board.cpuHz, board.helen};
    OmapBluetooth bluetooth;
    std::unique_ptr<NokiaH4Radio> helenBluetooth;
    SerialHostHooks bluetoothPeer{this,
        [](void* p) {
            auto& self = *static_cast<Impl*>(p);
            return self.helenBluetooth ? self.helenBluetooth->read() : self.bluetooth.read();
        },
        [](uint_fast16_t byte, void* p) {
            auto& self = *static_cast<Impl*>(p);
            if (self.helenBluetooth) self.helenBluetooth->write(byte, self.cycle);
            else self.bluetooth.write(byte, self.cycle);
        },
        [](void* p) { return static_cast<Impl*>(p)->bluetoothPending(); }};
    bool bluetoothPending() const {
        return helenBluetooth ? helenBluetooth->pending() : bluetooth.pending();
    }
    uint64_t bluetoothDeadline() const {
        return helenBluetooth ? helenBluetooth->deadline() : bluetooth.nextPoll;
    }
    uint64_t helenBluetoothWakeUntil = 0;
    void scheduleBluetooth(uint64_t now) {
        if (helenBluetooth) {
            const unsigned pins = gpio.output & ~gpio.direction;
            helenBluetooth->setReset(pins & helenBluetoothReset);
            // The stock driver also uses GPIO1 to wake an idle HCI link for transmit.
            const bool awake = (pins & helenBluetoothCtsRequest) ||
                               (!board.helen9300i && helenBluetooth->hciRunning() && !(pins & helenBluetoothWakeN));
            uart1.setModem(helenBluetooth->clearToSend(uart1.rts(), awake) ? hostUartCts : 0);
            const bool receiving = bluetoothPending() || !uart1.rx.empty();
            // Keep the host UART awake for a quarter second between packets.
            if (!helenBluetooth->hciRunning()) helenBluetoothWakeUntil = 0;
            else if (receiving || (helenBluetoothWakeUntil && !uart1.tx.empty()))
                helenBluetoothWakeUntil = now + board.cpuHz / 4;
            else if (now >= helenBluetoothWakeUntil)
                helenBluetoothWakeUntil = 0;
            mpuio.setInput(helenBluetoothHostWake, receiving || helenBluetoothWakeUntil);
            setPending(level2, 5, mpuio.status & ~mpuio.mask);
            setPending(level2, 14, uart1.irq());
        }
        // During HCI traffic the controller keeps wake asserted until the host is ready to read.
        // The 9300i driver's automatic RTS leaves the manual RTS bit clear.
        const bool rts = uart1.rts() || (board.helen9300i && (uart1.enhanced & 0x40));
        const bool receiveEnabled = rts && (uart1.registers[1] & 1);
        const bool listening = !helenBluetooth || !helenBluetooth->hciRunning() || receiveEnabled;
        if (!listening) uart1.rxAt = 0;
        uart1.arm(now, highUartClock(false), listening && !hostIoPaused && bluetoothPending());
    }
    SerialHostHooks serial{}, infrared{};
    OmapUsbDevice usb;
    uint64_t usbResetEnd = UINT64_MAX;
    bool usbCable = false, hostIoPaused = false;
    Lcd lcd{board};
    Keypad keypad;
    InputPins gpio{board.gpioInputs}, mpuio{board.mpuioInputs};
    // The Helen board starts again from its boot loader, at this clock.
    bool restarting = false, savedWait = false;
    uint64_t restartAt = 0;
    std::array<uint8_t, 2> pwl{};
    bool penDown = false;
    uint16_t penX = 0, penY = 0;
    std::array<uint16_t, 7> uWire{};
    uint8_t adcCommand = 0;
    // Registers CSDP through CEI, with DMA progress held separately from the programmed addresses.
    struct DmaChannel {
        std::array<uint16_t, 12> regs{};
        uint32_t source = 0, destination = 0;
        uint16_t elements = 0, frames = 0;
        bool enabled() const { return regs[1] & 0x80; }
        unsigned request() const { return regs[1] & 31; }
    };
    std::array<DmaChannel, 9> dma{};
    uint64_t nextDma = UINT64_MAX, nextPanelWord = UINT64_MAX;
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
        {0xfffec900, 0x0003ff1f}, {0xfffec904}, {0xfffec908}, {0xfffec918, 0xffff}, {0xfffec91c},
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

    // Parts the Tungsten T's ROM never touches.
    struct Extras {
        explicit Extras(uint32_t cpuHz) : uart2(cpuHz) {}
        OmapUart uart2;
        HelenKeyboard keyboard;
        HelenPanels panels;
        HelenMmc mmc;
        DiskOnChip* disk = nullptr;
        NokiaCmt* phone = nullptr;
        // Bit 0 of the reset status is a power-on reset.
        // The ID word at 0xfffed400 is the OMAP1510's. The kernel sorts out its interrupt lines by it.
        // What each MPU timer had left when it was stopped. The kernel reads it back then.
        std::array<uint32_t, 3> stoppedCount{};
        std::array<Register, 4> registers{{{resetStatus, 1}, {0xfffed400, 0x03310115}, {0xfffecc08}, {0xfffecc34}}};
    } extras{board.cpuHz};
    std::unique_ptr<HelenWifi> helenWifi;
    std::unique_ptr<Cx3110x> helenCxWifi;
    std::unique_ptr<HelenCamera> helenCamera;

    Impl(uint8_t* flash, uint32_t bootOffset, const HelenOmap1510Board& board) : board(board), sdram(board.dramSize) {
        if (board.helen9300i) helenCxWifi = std::make_unique<Cx3110x>();
        if (board.helen9500) {
            helenWifi = std::make_unique<HelenWifi>();
            helenCamera = std::make_unique<HelenCamera>();
            i2c.camera = helenCamera.get();
        }
        if (board.helen) {
            usb.attachOnVbus = true;
            usb.resetContext = this;
            usb.resetStarted = [](void* context) {
                auto& self = *static_cast<Impl*>(context);
                self.usbResetEnd = self.cycle + self.board.cpuHz / 100;
            };
        }
        rom = flash ? romInit(mem, 0, flash, flashSize) : nullptr;
        mainRam = ramInit(mem, nullptr, sdramBase, board.dramSize, &sdram.data, true);
        internalRam = ramInit(mem, nullptr, sramBase, sramSize, &sram.data, false);
        // Bridge can upload to DSP RAM while the DSP is held in reset.
        dspMemory = ramInit(mem, nullptr, dspRamBase, dspRamSize, &dspRam.data, false);
        ramSetNoFramebuffer(dspMemory);
        ramSetNoFramebuffer(mainRam);
        ramSetNoFramebuffer(internalRam);
        if (!memRegionAdd(mem, dspRamBase + dspRamSize, 0x1fffffff - dspRamSize, accessIo, this)) std::abort();

        bootWindow = board.loader;
        if (board.loader) {
            // Present the eventual flash virtual address during the loader handoff.
            // The DAL keeps its position when it enables the MMU with its own tables.
            if (!memRegionAdd(mem, loaderFlashBase, flashSize, accessBootFlash, rom)) std::abort();
            uint32_t config = 0;
            if (!memAccess(mem, 0x2002fefc, 4, true, &config)) std::abort();
        }
        if (board.helen) {
            // The external chip selects and everything unused stop with the address.
            const uint32_t sdramEnd = sdramBase + board.dramSize, sramEnd = sramBase + sramSize;
            if (!memRegionAdd(mem, 0, sdramBase, accessIo, this) ||
                !memRegionAdd(mem, sdramEnd, sramBase - sdramEnd, accessIo, this) ||
                !memRegionAdd(mem, sramEnd, dspRamBase - sramEnd, accessIo, this)) std::abort();
            helenBluetooth = std::make_unique<NokiaH4Radio>(board.cpuHz,
                board.helen9300i ? "Nokia 9300i" : "Nokia 9300",
                NokiaIsi::defaultBluetoothAddress, NokiaH4Radio::Firmware::csr, true, helenControllerReply);
            i2c.keyboard = &extras.keyboard;
            // The sound amplifier's port. Its driver waits for each byte to go out.
            mcbsp2.emptiesAtOnce = true;
        }
        core = cpuInit(board.helen ? board.entry : loaderFlashBase + bootOffset, mem, ARM_MEMORY_SYSTEM_MMU, false, true, -1,
                       0x54029252, 0x0514a1da, patches, nullptr, state, ArmCpuModel::arm925t);
        patchDispatchSetCpu(patches, core);
        if (board.tungstenT) cpuSetEarlyAudioHook(core, observeLegacyTone, this, 0x400561bc, 0x400561f8);
        if (board.helen) {
            cpuArm920EnableWait(core);
            cpuDropCodeWithTlb(core);
            cpuSetEpocKernel(core);
        }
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

    void requestRestart(uint64_t now) {
        if (restarting) return;
        restarting = true;
        restartAt = now;
        cpuSetSlowPath(core, SLOW_PATH_REASON_RESCHEDULE);
    }

    // The Tungsten boards keep a plain 60 Hz.
    void updateFrameRate() {
        if (board.helen) lcd.frameCycles = lcd.scanCycles(1u << (registerValue(0xfffece00) >> 2 & 3));
    }

    void updateInterrupts() {
        level2.select();
        // Level 2 IRQ feeds source 0, which level 1 can route to IRQ or FIQ.
        if (level2.active[0] >= 0) level1.pending |= 1;
        else level1.pending &= ~1u;
        level1.select();
        const bool nextIrq = level1.active[0] >= 0;
        const bool nextFiq = level1.active[1] >= 0;
        if (nextIrq != irq) cpuIrq(core, false, irq = nextIrq);
        if (nextFiq != fiq) cpuIrq(core, true, fiq = nextFiq);
        // Wait for interrupt ends on a line the CPU has masked too.
        if (board.helen && (irq || fiq)) cpuArm920EndWait(core);
    }

    // CPU cycles per count.
    unsigned mpuRate(unsigned control) const {
        const unsigned prescale = (control >> 2) & 7;
        // Without ARM_CKCTL bit 12 the timers run from the 12 MHz reference, 12.5 cycles at 150 MHz.
        if (board.helen && !(registerValue(0xfffece00) & 0x1000)) return 25u << prescale;
        return 2u << prescale;
    }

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

    bool dalCode(uint32_t address, unsigned size, uint32_t expected) {
        if (address < loaderFlashBase || address - loaderFlashBase > flashSize - size ||
            (address & 0x3ff) + size > 0x400)
            return false;
        // These routines run from the immutable NOR. Check the current executable mapping too.
        uint32_t pa = 0;
        if (!cpuArm920PeekWord(core, address, nullptr, &pa) || pa != ((address & ~3u) - loaderFlashBase))
            return false;
        const auto* code = static_cast<const uint8_t*>(romGetPeepholeBuffer(rom)) + address - loaderFlashBase;
        uint32_t hash = 2166136261;
        for (unsigned n = 0; n < size; ++n) hash = (hash ^ code[n]) * 16777619;
        return hash == expected;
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

    static bool pollSkipsEnabled() {
        static const bool enabled = [] {
            const char* value = std::getenv("FROND_POLL_SKIP");
            return !value || std::strcmp(value, "0") != 0;
        }();
        return enabled;
    }

    uint32_t skipMpu2Poll(uint32_t& budget) {
        constexpr uint32_t pass = 3, timerBase = 0xfffec600;
        const auto& timer = mpuTimers[1];
        if (!pollSkipsEnabled() || !timer.deadline || budget <= pass || irq || fiq) return 0;
        const auto view = cpuStepView(core);
        const uint32_t pc = view.regs[15];
        // LDR r1, [r5]; LSLS r1, #31; BMI back. Once it has run, whole passes leave r1 and NZCV as they were.
        constexpr uint32_t nzcv = ARM_SR_N | ARM_SR_Z | ARM_SR_C;
        const uint32_t flags = ARM_SR_N | ((timer.control & 2) ? ARM_SR_C : 0);
        uint32_t physical = 0;
        if (!*view.t || view.regs[5] != timerBase || !dalCode(pc, 6, 0x265d0c70) ||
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

    uint32_t skipSirTransmitPoll(uint32_t& budget) {
        constexpr uint32_t pass = 3, statusAddress = uart3Base + 0x14;
        if (!uart3.txAt || !uart3.sir() || uart3.irLastRead || irq || fiq || budget <= pass || !pollSkipsEnabled()) return 0;
        const auto view = cpuStepView(core);
        uint32_t physical = 0;
        if (!*view.t || view.regs[6] != uart3Base ||
            !cpuArm920PeekWord(core, statusAddress, nullptr, &physical) || physical != statusAddress)
            return 0;

        // Stock Serial waits for EOT with LDR r0,[r6,#20]; LSLS r0,#24; BPL back.
        const uint32_t pc = view.regs[15];
        unsigned phase = 0;
        while (phase < pass && !dalCode(pc - phase * 2, 6, 0x397d7343)) ++phase;
        if (phase == pass) return 0;

        const uint32_t status = uart3.lineStatus();
        const uint32_t shiftFlags = status ? 0 : ARM_SR_Z;
        constexpr uint32_t mask = ARM_SR_N | ARM_SR_Z | ARM_SR_C;
        if (view.regs[0] != (phase == 1 ? status : status << 24) || (*view.flags & mask) != shiftFlags) {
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
    OmapSdSpi* sdPeer() { return sd.sectors && sdPowered() && sdSelected() ? &sd : nullptr; }

    void setSdDetect() {
        if (!board.tungstenT) return;
        mpuio.setInput(sdDetect, !sd.sectors);
        mpuio.setInput(sdLock, sd.sectors && sd.writeProtected);
        setPending(level2, 5, mpuio.status & ~mpuio.mask);
        updateInterrupts();
    }

    bool infraredSelected() const {
        if (board.helen) return uart3.sir();
        return registerValue(modConf) & (1u << 15);
    }
    bool infraredPowered() const {
        return infraredSelected() && (board.helen || (!(gpio.direction & 6) && !(gpio.output & 6)));
    }

    bool highUartClock(bool cradle) const { return registerValue(modConf) & (1u << (cradle ? 31 : 29)); }

    bool phoneUartClock() const { return registerValue(modConf) & (1u << 30); }

    SerialHostHooks phonePeer{this,
        [](void* context) -> uint_fast16_t {
            auto& self = *static_cast<Impl*>(context);
            return self.extras.phone->link().read(self.cycle);
        },
        [](uint_fast16_t byte, void* context) {
            auto& self = *static_cast<Impl*>(context);
            self.extras.phone->link().write(uint8_t(byte), self.cycle);
        },
        [](void* context) { return static_cast<Impl*>(context)->phoneSending(); }, {}, {}};

    bool phoneSending() const {
        if (!extras.phone || !extras.phone->link().pending()) return false;
        // The driver can leave RTS high between DMA blocks. Wait for it to arm the next
        // block so the new header or body doesn't arrive while it handles the last interrupt.
        bool dmaReceive = false;
        for (const auto& channel : dma) {
            if (channel.request() != 15) continue;
            if (channel.enabled()) return extras.uart2.rts() || extras.phone->link().midFrame();
            dmaReceive = true;
        }
        return !dmaReceive && extras.uart2.rts();
    }

    void updatePhoneLines() {
        if (!extras.phone) return;
        const auto& link = extras.phone->link();
        extras.uart2.setModem(link.ready() ? hostUartCts : 0);
        setPending(level2, 15, extras.uart2.irq());
        mpuio.setInput(helenPhoneWake, link.pending() && !link.midFrame() && !extras.uart2.rts());
        setPending(level2, 5, mpuio.status & ~mpuio.mask);
        if (extras.phone->services().tone().playing()) sound->startTone(cycle);
    }

    const SerialHostHooks* cradlePeer() const {
        if (hostIoPaused) return nullptr;
        if (infraredSelected()) return infraredPowered() ? &infrared : nullptr;
        return &serial;
    }

    void scheduleCradle(uint64_t now) {
        const auto* peer = cradlePeer();
        uart3.arm(now, highUartClock(true), peer && peer->pending && peer->pending(peer->context));
    }

    void updateUsb() {
        const unsigned mux = registerValue(funcMux);
        const bool vbus = usbCable && (!(mux & (1u << 18)) || (mux & (1u << 19)));
        // Helen's USB function requests its clock when it detects VBUS.
        const bool clock = (board.helen && vbus) || (registerValue(ulpdSoftRequest) & (1u << 4));
        usb.setConnection(clock, vbus);
        if (!usb.listening()) usbResetEnd = UINT64_MAX;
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

    // uWire takes a word from request 7 each time it has sent the last one.
    static constexpr unsigned panelRequest = 7;
    void schedulePanelWord(uint64_t now) {
        const bool ready = (uWire[6] & 5) == 5 && (uWire[5] & 1) &&
            std::any_of(dma.begin(), dma.end(), [](const auto& channel) {
                return channel.enabled() && channel.request() == panelRequest;
            });
        if (!ready) nextPanelWord = UINT64_MAX;
        else if (nextPanelWord == UINT64_MAX) {
            constexpr std::array<uint8_t, 4> inputDivider{2, 4, 7, 10}, selectDivider{2, 4, 8, 8};
            const unsigned select = (uWire[1] >> 10) & 3, bits = (uWire[1] >> 5) & 31;
            const unsigned rate = uWire[select < 2 ? 2 : 3] >> (select & 1 ? 9 : 3) & 3;
            nextPanelWord = now + std::max<uint64_t>(1, uint64_t(bits) * inputDivider[(uWire[4] >> 1) & 3] *
                                                            selectDivider[rate] * board.cpuHz / 12000000);
        }
    }

    void movePanelWord() {
        nextPanelWord = UINT64_MAX;
        for (unsigned n = 0; n < dma.size(); ++n) {
            auto& ch = dma[n];
            if (!ch.enabled() || ch.request() != panelRequest) continue;
            uint16_t word = 0;
            const bool ok = (ch.source - sdramBase <= sdram.data.size - 2 || ch.source - sramBase <= sramSize - 2) &&
                            memAccess(mem, ch.source, 2, false, &word);
            if (ok) extras.panels.transfer((uWire[1] >> 10) & 3, word, (uWire[1] >> 5) & 31, 0);
            advanceDma(n, true, 2, ok);
            break;
        }
        schedulePanelWord(cycle);
    }

    void scheduleCardWords(uint64_t now) {
        const unsigned request = extras.mmc.slot.sending() ? HelenMmc::dmaTx : HelenMmc::dmaRx;
        extras.mmc.schedule(now, board.cpuHz, std::any_of(dma.begin(), dma.end(), [request](const auto& channel) {
            return channel.enabled() && channel.request() == request;
        }));
    }

    void moveCardWords() {
        auto& mmc = extras.mmc;
        mmc.nextWords = UINT64_MAX;
        const bool transmit = mmc.slot.sending();
        for (unsigned n = 0; n < dma.size(); ++n) {
            auto& ch = dma[n];
            if (ch.request() != (transmit ? HelenMmc::dmaTx : HelenMmc::dmaRx)) continue;
            for (unsigned left = mmc.words(); left && ch.enabled() && mmc.slot.dmaReady(transmit); --left) {
                const uint32_t addr = transmit ? ch.source : ch.destination;
                bool ok = addr - sdramBase <= sdram.data.size - 2 || addr - sramBase <= sramSize - 2;
                uint16_t data = 0;
                uint32_t word = 0;
                if (ok && transmit) {
                    ok = memAccess(mem, addr, 2, false, &data);
                    word = data;
                    if (ok) mmc.slot.data(true, word);
                } else if (ok) {
                    mmc.slot.data(false, word);
                    data = word;
                    ok = memAccess(mem, addr, 2, true, &data);
                }
                advanceDma(n, transmit, 2, ok);
            }
        }
        scheduleCardWords(cycle);
        setPending(level2, 23, mmc.irq());
    }

    void updateCardPower(uint64_t now) {
        extras.mmc.slot.power(gpio.output & ~gpio.direction & (1u << helenCardPower));
        scheduleCardWords(now);
        setPending(level2, 23, extras.mmc.irq());
    }

    void scheduleDma(uint64_t now) {
        // UART2's channels move when its FIFOs do. uWire's and the card's have their own deadlines.
        const bool running = std::any_of(dma.begin(), dma.end(), [this](const auto& channel) {
            return channel.enabled() && !(board.helen && channel.request() != 16 && channel.request() != 17);
        });
        if (!running) nextDma = UINT64_MAX;
        else if (nextDma == UINT64_MAX) {
            // McBSP2 clocks bytes from the 48 MHz peripheral clock.
            const unsigned divider = (mcbsp2.registers[0x16 / 2] & 0xff) + 1;
            const unsigned bits = ((mcbsp2.registers[9] >> 5) & 7) == 2 ? 16 : 8;
            nextDma = now + uint64_t(divider) * bits * board.cpuHz / 48000000;
        }
    }

    bool mcbspDmaTransmit(unsigned request, uint32_t destination) const {
        // The 9300i drives both DMA channels from the receive request when it reads the WLAN chip.
        return board.helen9300i ? destination == mcbsp2Base + 6 : request == 16;
    }

    bool accessDma(uint32_t address, unsigned size, bool write, uint32_t& value, uint64_t now) {
        const unsigned n = (address - dmaBase) / 0x40;
        const unsigned index = (address & 0x3f) / 2;
        auto& ch = dma[n];
        if (size != 2 || (address & 1) || index > ch.regs.size()) return false;
        if (index == ch.regs.size()) {
            const unsigned request = ch.request();
            const bool transmit = ((request == 16 || request == 17) && mcbspDmaTransmit(request, ch.destination)) ||
                                  (board.helen && (ch.request() == 14 || ch.request() == sirDmaTx || ch.request() == panelRequest ||
                                                   ch.request() == HelenMmc::dmaTx));
            if (!write) {
                value = uint16_t(transmit ? ch.source : ch.destination);
                if (helenCamera && ch.request() == HelenCamera::request) value = uint16_t(value - 4);
                if (board.helen && ch.request() == sirDmaRx) value = uint16_t(value - 1);
            }
            return true;
        }
        if (index == 3) {
            if (write) return true;
            const unsigned low = n % 6;
            if (board.helen && low < 3) {
                // Two channels on one interrupt share their status. The kernel reads channel 7's for channel 1.
                value = dma[low].regs[3] | dma[low + 6].regs[3] << 7;
                dma[low].regs[3] = dma[low + 6].regs[3] = 0;
            } else {
                value = ch.regs[3];
                ch.regs[3] = 0;
            }
            updateDmaIrq(n);
            return true;
        }
        if (index == 1 && write && (value & 0x80)) {
            // The TRM leaves channel parameters undefined while a channel runs, so a write that
            // keeps EN set on an enabled channel changes nothing. Writes that clear EN go through.
            if (ch.enabled()) return true;
            const unsigned request = value & 31;
            const bool phone = board.helen && (request == 14 || request == 15);
            const bool infrared = board.helen && (request == sirDmaTx || request == sirDmaRx);
            const bool panel = board.helen && request == panelRequest;
            const bool card = board.helen && (request == HelenMmc::dmaTx || request == HelenMmc::dmaRx);
            const bool camera = helenCamera && request == HelenCamera::request;
            const uint32_t transmitPort = phone ? uart2Base : infrared ? uart3Base : panel ? uWireBase : card ? mmcData : mcbsp2Base + 6;
            const uint32_t receivePort = phone ? uart2Base : infrared ? uart3Base : card ? mmcData :
                                         camera ? HelenCamera::data : mcbsp2Base + 2;
            const uint32_t source = ch.regs[4] | (uint32_t(ch.regs[5]) << 16);
            const uint32_t destination = ch.regs[6] | (uint32_t(ch.regs[7]) << 16);
            const bool transmit = ((request == 16 || request == 17) && mcbspDmaTransmit(request, destination)) ||
                                  request == 14 || request == sirDmaTx || panel || request == HelenMmc::dmaTx;
            if ((request != 16 && request != 17 && !phone && !infrared && !panel && !card && !camera) || ((phone || infrared) && (ch.regs[0] & 3)) ||
                ((panel || card) && (ch.regs[0] & 3) != 1) || !ch.regs[8] || !ch.regs[9] ||
                (ch.regs[0] & 3) > (camera ? 2u : 1u) || ((value >> 12) & 3) == 3 || ((value >> 14) & 3) == 3 ||
                (transmit ? destination != transmitPort || (value & 0xc000)
                          : source != receivePort || (value & 0x3000)))
                return false;
            ch.source = source;
            ch.destination = destination;
            ch.elements = ch.regs[8];
            ch.frames = ch.regs[9];
        }
        readWrite(ch.regs[index], write, value);
        if (write && index == 1) scheduleDma(now);
        if (write && index == 1 && board.helen) {
            schedulePanelWord(now);
            scheduleCardWords(now);
            if (helenCamera && ch.enabled() && ch.request() == HelenCamera::request) moveCameraDma();
            if (ch.enabled() && (ch.request() == 14 || ch.request() == 15 ||
                                 ch.request() == sirDmaTx || ch.request() == sirDmaRx)) nextDma = now;
        }
        if (write && index == 2) updateDmaIrq(n);
        return true;
    }

    void advanceDma(unsigned n, bool transmit, unsigned size, bool ok) {
        auto& ch = dma[n];
        uint16_t events = 0;
        if (ok) {
            const auto mode = (ch.regs[1] >> (transmit ? 12 : 14)) & 3;
            const int stride = mode == 1 ? int(size) : mode == 2 ? int(size) + int16_t(ch.regs[11]) - 1 : 0;
            (transmit ? ch.source : ch.destination) += stride;
            if (!--ch.elements) {
                events |= 0x08;
                if (--ch.frames) ch.elements = ch.regs[8];
                else events |= 0x20;
            }
        } else events |= 1;
        // McBSP2 SPI reads leave the dummy transmit channel's interrupts masked. CSR only
        // latches enabled events, so enabling that channel for the next write cannot retrigger.
        if (board.helen9300i && (ch.request() == 16 || ch.request() == 17)) events &= ch.regs[2];
        ch.regs[3] |= events;
        if (!ok || !ch.frames) ch.regs[1] &= ~0x80;
        updateDmaIrq(n);
    }

    // The phone link's bytes between SDRAM and UART2, as far as its FIFOs go.
    void movePhoneDma() {
        auto& uart = extras.uart2;
        for (unsigned n = 0; n < dma.size(); ++n) {
            auto& ch = dma[n];
            while (ch.enabled() && ((ch.request() == 14 && uart.tx.count < uart.capacity()) ||
                                    (ch.request() == 15 && !uart.rx.empty()))) {
                const bool transmit = ch.request() == 14;
                const uint32_t addr = transmit ? ch.source : ch.destination;
                const bool ok = addr - sdramBase < sdram.data.size || addr - sramBase < sramSize;
                uint8_t byte = 0;
                if (ok && transmit) {
                    memAccess(mem, addr, 1, false, &byte);
                    uart.tx.push(byte);
                } else if (ok) {
                    byte = uart.rx.pop();
                    memAccess(mem, addr, 1, true, &byte);
                }
                advanceDma(n, transmit, 1, ok);
            }
        }
        uart.arm(cycle, phoneUartClock(), phoneSending());
        setPending(level2, 15, uart.irq());
    }

    void moveInfraredDma() {
        if (!uart3.sir() || !uart3.sirDmaEnabled()) return;
        for (unsigned n = 0; n < dma.size(); ++n) {
            auto& ch = dma[n];
            const bool transmit = ch.request() == sirDmaTx;
            if (!transmit && ch.request() != sirDmaRx) continue;
            while (ch.enabled() && (transmit ? !uart3.txAt && uart3.irTxCount < OmapUart::maxFrame
                                            : uart3.irRxPos < uart3.irRxCount)) {
                const uint32_t addr = transmit ? ch.source : ch.destination;
                bool ok = addr - sdramBase < sdram.data.size || addr - sramBase < sramSize;
                uint8_t byte = 0;
                if (ok && transmit) {
                    ok = memAccess(mem, addr, 1, false, &byte);
                    uint32_t value = byte;
                    if (ok) uart3.access(0, 1, true, value, cycle, highUartClock(true));
                } else if (ok) {
                    byte = uart3.readRx();
                    ok = memAccess(mem, addr, 1, true, &byte);
                }
                advanceDma(n, transmit, 1, ok);
            }
        }
        setPending(level1, 15, uart3.irq());
    }

    bool cxWifiSelected() const { return helenCxWifi && helenCxWifi->isSelected(); }

    bool accessMcbsp2(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now) {
        auto* wifi = cxWifiSelected() ? helenCxWifi.get() : nullptr;
        if (wifi) wifi->setClock(wifiNs(now));
        const bool mapped = mcbsp2.access(offset, size, write, value, sdPeer(), wifi);
        if (wifi) updateWifiIrq();
        return mapped;
    }

    void tickDma() {
        nextDma = UINT64_MAX;
        if (board.helen) {
            movePhoneDma();
            moveInfraredDma();
        }
        // Transmitting clocks the SPI bus, then the receiver can take the word.
        for (const bool transmit : {true, false}) {
            for (unsigned n = 0; n < dma.size(); ++n) {
                auto& ch = dma[n];
                const unsigned request = ch.request();
                if (!ch.enabled() || (request != 16 && request != 17) ||
                    mcbspDmaTransmit(request, ch.destination) != transmit) continue;
                if (transmit ? !mcbsp2.canTransmit(cxWifiSelected()) : !mcbsp2.receiveReady) continue;
                const unsigned size = 1u << (ch.regs[0] & 1);
                const uint32_t addr = transmit ? ch.source : ch.destination;
                uint16_t data = 0;
                uint32_t word = 0;
                bool ok = (addr >= sdramBase && addr - sdramBase <= sdram.data.size - size) ||
                          (addr >= sramBase && addr - sramBase <= sramSize - size);
                if (ok && transmit) {
                    ok = memAccess(mem, addr, size, false, &data);
                    word = data;
                    if (ok) accessMcbsp2(6, 2, true, word, cycle);
                } else if (ok) {
                    accessMcbsp2(2, 2, false, word, cycle);
                    data = word;
                    ok = memAccess(mem, addr, size, true, &data);
                }
                advanceDma(n, transmit, size, ok);
                break;
            }
        }
        scheduleDma(cycle);
    }

    void moveCameraDma() {
        for (unsigned n = 0; n < dma.size(); ++n) {
            auto& ch = dma[n];
            if (ch.request() != HelenCamera::request) continue;
            const unsigned size = 1u << (ch.regs[0] & 3);
            while (ch.enabled() && helenCamera->dmaReady()) {
                const auto address = ch.destination;
                bool ok = address - sdramBase <= sdram.data.size - size || address - sramBase <= sramSize - size;
                if (ok) {
                    uint32_t word = helenCamera->readData(size);
                    ok = memAccess(mem, address, size, true, &word);
                }
                advanceDma(n, false, size, ok);
            }
        }
    }

    void updateCameraIrq() {
        setPending(level1, HelenCamera::irqLine, helenCamera->irq());
    }

    // Three guest clocks in 20 ns on Helen.
    static uint64_t wifiNs(uint64_t clocks) { return clocks / 3 * 20 + clocks % 3 * 20 / 3; }

    uint64_t cxWifiDeadline() const {
        const auto ns = helenCxWifi->deadlineNs();
        return ns == UINT64_MAX ? ns : ns / 20 * 3 + (ns % 20 * 3 + 19) / 20;
    }

    void updateCxWifiPins(uint64_t now) {
        const bool power = gpio.output & ~gpio.direction & (1u << helenCxPower);
        const bool select = !((mpuio.direction | mpuio.output) & (1u << helenCxSelect));
        if (power != helenCxWifi->isPowered() && !hostIoPaused) helenCxWifi->setNetwork(power);
        helenCxWifi->setPins(power, select, wifiNs(now));
        updateWifiIrq();
    }

    void updateWifiIrq() {
        if (helenWifi) mpuio.setInput(HelenWifi::irqPin, !helenWifi->irq());
        if (helenCxWifi) mpuio.setInput(helenCxIrq, helenCxWifi->irq());
        setPending(level2, 5, mpuio.status & ~mpuio.mask);
    }

    uint64_t nextDeadline() const {
        uint64_t next = std::min({lcd.nextFrame, rtc.nextSecond, dsp.deadline(), uart1.deadline(), uart3.deadline(), nextDma, usbResetEnd});
        if (board.helen) next = std::min({next, extras.uart2.deadline(), extras.mmc.finish, extras.mmc.nextWords, nextPanelWord});
        if (helenWifi) next = std::min(next, helenWifi->deadline());
        if (helenCxWifi) next = std::min(next, cxWifiDeadline());
        if (extras.phone) {
            next = std::min(next, extras.phone->link().deadline());
            if (!hostIoPaused) next = std::min(next, extras.phone->services().radioDeadline());
        }
        if (!hostIoPaused) next = std::min(next, bluetoothDeadline());
        if (helenCamera) next = std::min(next, helenCamera->deadline());
        if (helenBluetoothWakeUntil) next = std::min(next, helenBluetoothWakeUntil);
        for (const auto& timer : mpuTimers)
            if (timer.deadline) next = std::min(next, timer.deadline);
        if (osTimer.deadline) next = std::min(next, (osTimer.deadline - 1) / 32768 + 1);
        return next;
    }

    void tick() {
        if (helenCamera && cycle >= helenCamera->deadline()) {
            helenCamera->advance(cycle, board.cpuHz);
            moveCameraDma();
            updateCameraIrq();
        }
        if (cycle >= usbResetEnd) {
            usbResetEnd = UINT64_MAX;
            usb.finishReset();
            usb.poke();
            updateUsbInterrupts();
        }
        if (helenWifi && cycle >= helenWifi->deadline()) {
            helenWifi->tick(cycle);
            updateWifiIrq();
        }
        if (helenCxWifi && cycle >= cxWifiDeadline()) {
            helenCxWifi->tick(wifiNs(cycle));
            updateWifiIrq();
        }
        if (cycle >= nextDma) tickDma();
        if (cycle >= nextPanelWord) movePanelWord();
        if (cycle >= extras.mmc.nextWords) moveCardWords();
        if (!hostIoPaused && cycle >= bluetoothDeadline()) {
            if (helenBluetooth) helenBluetooth->poll(cycle);
            else bluetooth.poll(cycle);
            scheduleBluetooth(cycle);
        } else if (helenBluetoothWakeUntil && cycle >= helenBluetoothWakeUntil) {
            scheduleBluetooth(cycle);
        }
        if (cycle >= uart1.deadline()) {
            uart1.tick(cycle, highUartClock(false), hostIoPaused || (!board.tungstenT && !board.helen) ? nullptr : &bluetoothPeer);
            scheduleBluetooth(cycle);
            setPending(level2, 14, uart1.irq());
        }
        if (cycle >= uart3.deadline()) {
            uart3.tick(cycle, highUartClock(true), cradlePeer());
            if (board.helen) moveInfraredDma();
            setPending(level1, 15, uart3.irq());
        }
        const bool radioDue = !hostIoPaused && extras.phone && cycle >= extras.phone->services().radioDeadline();
        if (radioDue) extras.phone->services().pollRadio(cycle, extras.phone->link().canSendData());
        const bool phoneDue = extras.phone && cycle >= extras.phone->link().deadline();
        if (phoneDue) {
            // Lower the line first, so a computer that missed the last wake-up gets another.
            mpuio.setInput(helenPhoneWake, false);
            extras.phone->link().tick(cycle);
        }
        if (board.helen && (phoneDue || radioDue || cycle >= extras.uart2.deadline())) {
            extras.uart2.tick(cycle, phoneUartClock(), extras.phone ? &phonePeer : nullptr);
            movePhoneDma();
            updatePhoneLines();
        }
        if (board.helen && cycle >= extras.mmc.finish) {
            extras.mmc.tick();
            scheduleCardWords(cycle);
            setPending(level2, 23, extras.mmc.irq());
        }
        if (board.tungstenT) dsp.tick(dspShared(), cycle, i2c.dacOn(), i2c.adcOn());
        if (sound) {
            auto* isi = extras.phone ? &extras.phone->services() : nullptr;
            auto* line = isi && !hostIoPaused ? &isi->phoneLine() : nullptr;
            if (line && line->VoiceActive() && sound->deadline() == UINT64_MAX) sound->startTone(cycle);
            if (cycle >= sound->deadline()) {
                const uint8_t amplifier = mcbsp2.registers[3];
                const uint32_t callGain = line && line->VoiceActive() ? i2c.helenCallGain(amplifier) : 0;
                if (dsp.tickSound(dspShared(), cycle, i2c.helenRoute(amplifier), isi ? &isi->tone() : nullptr, line, callGain))
                    isi->toneEnded(cycle);
            }
        }
        if (dsp.irq) level1.pending |= 1u << 10;
        if (cycle >= lcd.nextFrame) {
            updateFrameRate();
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
            if (timer.expire(cycle, 2, mpuRate(timer.control))) {
                level1.pending |= 1u << mpuTimerIrq[n];
                extras.stoppedCount[n] = 0;
            }
        }
        updateInterrupts();
    }

    bool access(uint32_t address, unsigned size, bool write, uint32_t& value, uint64_t now) {
        if (size != 2 && size != 4 && size != 1) return false;
        if (helenWifi && address >= HelenWifi::base && address < HelenWifi::base + HelenWifi::bytes) {
            helenWifi->access(address - HelenWifi::base, size, write, value, now);
            updateWifiIrq();
            return true;
        }
        if (helenCamera && address >= HelenCamera::base && address <= HelenCamera::base + 0x18) {
            const bool mapped = helenCamera->access(address - HelenCamera::base, size, write, value, now, board.cpuHz);
            updateCameraIrq();
            return mapped;
        }
        if (address >= uWireBase && address <= uWireBase + 0x18 && !(address & 3) && size == 2) {
            const unsigned index = (address - uWireBase) / 4;
            if (!write) {
                value = uWire[index];
                if (index == 0) uWire[1] &= ~0x8000u;
            } else if (index == 1) {
                uWire[1] = (uWire[1] & 0x8000) | (value & 0x1fff);
                if (value & 0x2000) {
                    const unsigned txBits = (value >> 5) & 31;
                    const unsigned rxBits = value & 31;
                    const uint16_t tx = uWire[0];
                    uWire[0] = 0;
                    if (board.helen) {
                        uWire[0] = extras.panels.transfer((value >> 10) & 3, tx, txBits, rxBits);
                        uWire[1] |= 0x8000;
                        // With interrupts on, a word in raises source 3 and a word out alone source 2.
                        if (uWire[6] & 2) level2.pending |= rxBits ? 1u << 3 : 1u << 2;
                        return true;
                    }
                    if (txBits == 6) adcCommand = (tx >> 8) & 0xfc;
                    if (txBits == 2 && rxBits == 12) {
                        const unsigned command = adcCommand | (tx >> 14);
                        uWire[0] = convertAdc(command);
                    }
                    uWire[1] |= 0x8000;
                }
            } else {
                uWire[index] = value;
                if (board.helen) {
                    // With automatic sending on, a word goes out when it is written.
                    if (index == 0 && (uWire[6] & 4))
                        extras.panels.transfer((uWire[1] >> 10) & 3, value, (uWire[1] >> 5) & 31, 0);
                    schedulePanelWord(now);
                }
            }
            return true;
        }
        if (address >= uart1Base && address < uart1Base + 0x60) {
            const bool clock = highUartClock(false);
            const auto baud = uart1.baud(clock);
            const bool mapped = uart1.access(address - uart1Base, size, write, value, now, clock);
            if (helenBluetooth && baud != uart1.baud(clock)) helenBluetooth->speedChanged();
            scheduleBluetooth(now);
            setPending(level2, 14, uart1.irq());
            return mapped;
        }
        if (address >= uart3Base && address < uart3Base + 0x60) {
            if (address == uart3Base + 0x14 && !write && uart3.registers[3] != 0xbf) {
                value = uart3.readLineStatus();
                if (board.helen) setPending(level1, 15, uart3.irq());
                return true;
            }
            const bool mapped = uart3.access(address - uart3Base, size, write, value, now, highUartClock(true));
            if (board.helen && write && (address == uart3Base + 0x40 || address == uart3Base + 8))
                moveInfraredDma();
            if (write && address != uart3Base && infrared.modeChanged && !hostIoPaused)
                infrared.modeChanged(infrared.context);
            scheduleCradle(now);
            setPending(level1, 15, uart3.irq());
            return mapped;
        }
        if (address >= usbBase && address < usbBase + 0x100) {
            const bool mapped = usb.access(address - usbBase, size, write, value);
            updateUsbInterrupts();
            return mapped;
        }
        if (address >= mcbsp2Base && address <= mcbsp2Base + 0x24)
            return accessMcbsp2(address - mcbsp2Base, size, write, value, now);
        if (address >= 0xe1017000 && address <= 0xe1017024)
            return mcbsp3.access(address - 0xe1017000, size, write, value, nullptr);
        if (address >= i2cBase && address < i2cBase + 0x40)
        {
            const unsigned waiting = extras.keyboard.count;
            const bool mapped = i2c.access(address - i2cBase, size, write, value, rtc);
            if (board.helen) {
                setPending(level2, 4, i2c.status & i2c.registers[1]);
                // The line drops after each byte and rises again for the next.
                if (extras.keyboard.count < waiting) mpuio.setInput(helenKeyboardPin, false);
                updateKeyboardPin();
            }
            return mapped;
        }
        if (address >= rtcBase && address < rtcBase + 0x54)
            return rtc.access(address - rtcBase, size, write, value, now);
        if (address >= lcdBase && address <= lcdBase + 0x14) {
            updateFrameRate();
            return lcd.access(address - lcdBase, size, write, value, now);
        }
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
        if (address >= gpioBase && address < gpioBase + 0x1c)
            return accessGpio(address - gpioBase, size, write, value, now);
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
                            if (asleep != dsp.asleep && !board.helen) i2c.setDspCodecPower(!dsp.asleep);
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
                    value = dsp.irq ? dsp.layout.doorbell : 0;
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
            // Bit 0 resets the CPU and bit 3 the whole chip.
            if (board.helen && (value & 9)) requestRestart(now);
            uint32_t previous = 0;
            accessRegisters(registers, address, false, previous);
            if ((board.tungstenT || board.helen) && ((previous ^ value) & 2)) dsp.reset(dspShared(), value & 2);
        }
        if (address == 0xfffece18 && !write) {
            accessRegisters(registers, address, false, value);
            // Released in the idle boot mode, the DSP goes straight to sleep.
            const bool idleBoot = board.helen && (registerValue(0xfffece10) & 2) && (registerValue(0xfffec918) & 15) == 2;
            value = (value & ~0x40u) | (dsp.asleep || idleBoot ? 0x40 : 0);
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
            const unsigned index = (address - 0xfffec500) >> 8;
            auto& timer = mpuTimers[index];
            switch (address & 0xff) {
                case 0:
                    if (write && timer.deadline)
                        extras.stoppedCount[index] = timer.read(now, mpuRate(timer.control));
                    if (write) timer.setControl(value & 0x3f, 0x21, mpuRate(value), now);
                    else value = timer.control;
                    return true;
                case 4:
                    if (write) timer.load = value;
                    else value = timer.load;
                    return true;
                case 8:
                    if (write) return false;
                    if (board.helen && !timer.deadline) value = extras.stoppedCount[index];
                    else value = timer.read(now, mpuRate(timer.control));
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
        if (board.helen) {
            // The chip decodes 8 KB, so it repeats over the whole select.
            if (address < helenDiskBytes && extras.disk) {
                // The kernel restarts by jumping to the boot loader's select.
                if (memIsInstructionFetch(mem)) {
                    requestRestart(now);
                    value = 0;
                    return true;
                }
                // The driver reads the loader area to pass time and ignores the value.
                if (!write && (address & 0x1fff) < 0x800) {
                    value = 0xffffffff;
                    return true;
                }
                uint8_t bytes[4]{};
                if (write) std::memcpy(bytes, &value, sizeof(bytes));
                if (!extras.disk->Access(address & 0x1fff, size, write, bytes)) return false;
                if (!write) std::memcpy(&value, bytes, sizeof(bytes));
                return true;
            }
            if (address >= uart2Base && address < uart2Base + 0x60) {
                const bool mapped = extras.uart2.access(address - uart2Base, size, write, value, now, phoneUartClock());
                extras.uart2.arm(now, phoneUartClock(), phoneSending());
                setPending(level2, 15, extras.uart2.irq());
                if (write) updatePhoneLines();
                return mapped;
            }
            if (address >= mmcBase && address < mmcBase + 0x60) {
                const bool mapped = extras.mmc.access(address - mmcBase, size, write, value, now, board.cpuHz);
                scheduleCardWords(now);
                setPending(level2, 23, extras.mmc.irq());
                return mapped;
            }
            if (accessRegisters(extras.registers, address, write, value)) return true;
        }
        const bool mapped = accessRegisters(registers, address, write, value);
        if (write && (address == funcMux || address == ulpdSoftRequest)) {
            updateUsb();
            updateUsbInterrupts();
        }
        if (write && address == modConf) {
            scheduleCradle(now);
            if (helenBluetooth) scheduleBluetooth(now);
        }
        if (!write && address == ulpdDpll && (value & 0x10) && (registerValue(ulpdSoftRequest) & 1))
            value |= 1;
        return mapped;
    }

    uint16_t convertAdc(unsigned command) const {
        // ADS7846, with a 2.5 V reference and a 4:1 battery divider.
        switch ((command >> 4) & 7) {
            case 0: return 600 * 4095 / 2500;
            case 1: return penY;
            case 2: return (4100 / 4) * 4095 / 2500;
            case 3: return penDown ? 2048 : 0;
            case 4: return penDown ? 2047 : 4095;
            case 5: return penX;
            case 6: return 0;
            case 7: return 675 * 4095 / 2500;
        }
        return 0;
    }

    // The controller holds MPUIO2 low while it has a byte.
    void updateKeyboardPin() {
        mpuio.setInput(helenKeyboardPin, extras.keyboard.ready());
        setPending(level2, 5, mpuio.status & ~mpuio.mask);
    }

    bool accessMpuio(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now) {
        if ((offset & 3) || (size != 2 && size != 4)) return false;
        switch (offset) {
            case 0x00:
                if (write) return false;
                value = mpuio.inputs;
                return true;
            case 0x04:
            case 0x08: {
                const bool wasActive = sdSelected();
                auto& reg = offset == 4 ? mpuio.output : mpuio.direction;
                readWrite(reg, write, value);
                if (write && wasActive && !sdSelected()) sd.deselect();
                if (write && helenCxWifi) updateCxWifiPins(now);
                return true;
            }
            case 0x0c: return readWrite(mpuio.extra, write, value);
            case 0x10:
                if (write) return false;
                value = keypad.rows();
                return true;
            case 0x14:
                readWrite(keypad.columns, write, value);
                if (write) {
                    if (keypad.update()) level2.pending |= 1u << 1;
                    const bool powered = board.tungstenT && (keypad.columns & bluetoothPower);
                    if (powered != bluetooth.powered) {
                        bluetooth.setPower(powered, hostIoPaused);
                        uart1.setModem(powered ? hostUartCts : 0);
                        scheduleBluetooth(now);
                        setPending(level2, 14, uart1.irq());
                    }
                }
                return true;
            case 0x18: return readWrite(mpuio.event, write, value);
            case 0x1c: return readWrite(mpuio.edge, write, value);
            case 0x20:
                if (write) return false;
                value = keypad.status;
                keypad.status = 0;
                return true;
            case 0x24:
                if (write) return false;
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
                if (write) return false;
                value = mpuio.latch;
                return true;
            default: return false;
        }
    }

    bool accessGpio(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now) {
        if ((offset & 3) || (size != 2 && size != 4)) return false;
        switch (offset) {
            case 0x00:
                if (write) return false;
                value = gpio.inputs;
                return true;
            case 0x04:
            case 0x08: {
                const bool wasActive = sdPowered();
                auto& reg = offset == 4 ? gpio.output : gpio.direction;
                readWrite(reg, write, value);
                if (write && wasActive && !sdPowered()) sd.reset();
                if (write && board.helen) {
                    extras.keyboard.setReset(!(gpio.direction & (1u << helenKeyboardReset)) &&
                                             !(gpio.output & (1u << helenKeyboardReset)));
                    updateKeyboardPin();
                    updateCardPower(now);
                    if (helenWifi) {
                        helenWifi->setPins(gpio.output & ~gpio.direction);
                        updateWifiIrq();
                    }
                    if (helenCxWifi) updateCxWifiPins(now);
                    scheduleBluetooth(now);
                    if (extras.phone)
                        extras.phone->link().setRequest(gpio.output & ~gpio.direction & (1u << helenPhoneRequest), now);
                }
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
            case 0x18: return readWrite(gpio.extra, write, value);
            default: return false;
        }
    }

    // Reads on the Helen board that change no interrupt and no deadline.
    static bool quietRead(uint32_t address) {
        return address < helenDiskBytes || (address >= 0xfffec500 && address < 0xfffec800) ||
               (address >= osTimerBase && address <= osTimerBase + 8);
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
        // Writes can move a deadline. Reading MPUIO's interrupt status clears a pending source.
        if (!mapped || write || address == mpuioBase + 0x24 || address == 0xfffcf00c ||
            address == uart1Base || address == uart3Base ||
            (self.board.helen && (address == uart2Base || address == mmcData || (address >= i2cBase && address < i2cBase + 0x40))) ||
            (address >= dmaBase && address < dmaBase + self.dma.size() * 0x40 && (address & 0x3f) == 6) ||
            (address >= usbBase && address < usbBase + 0x100) ||
            (self.batching && !quietRead(address)))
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

HelenOmap1510::HelenOmap1510(uint8_t* flash, uint32_t bootOffset, uint32_t dramSize)
    : impl(std::make_unique<Impl>(flash, bootOffset, dramSize > sdramSize ? helenTungstenT2Board : helenTungstenTBoard)) {}
HelenOmap1510::HelenOmap1510(const HelenOmap1510Board& board) : impl(std::make_unique<Impl>(nullptr, 0, board)) {}
HelenOmap1510::~HelenOmap1510() = default;
ArmCpu* HelenOmap1510::cpu() const { return impl->core; }
ArmMem* HelenOmap1510::bus() const { return impl->mem; }
uint8_t* HelenOmap1510::sdram() { return impl->sdram.data.buffer; }
const uint8_t* HelenOmap1510::sdram() const { return impl->sdram.data.buffer; }
void HelenOmap1510::preserveSramFrom(const HelenOmap1510& previous) {
    std::memcpy(impl->sram.data.buffer, previous.impl->sram.data.buffer, sramSize);
}
uint64_t HelenOmap1510::cycles() const { return impl->cycle; }
bool HelenOmap1510::stopped() const { return impl->fault; }
bool HelenOmap1510::waiting() const { return cpuArm920Waiting(impl->core); }
uint64_t HelenOmap1510::osTimerExpirations() const { return impl->osExpirations; }

void HelenOmap1510::skippedCycles(uint64_t& idle, uint64_t& poll) const {
    idle = impl->idleSkipped;
    poll = impl->pollSkipped;
}

bool HelenOmap1510::readFrame(uint16_t* rgb565) const {
    return impl->lcd.readFrame(impl->sdram, impl->sram, rgb565);
}

void HelenOmap1510::setDiskOnChip(DiskOnChip* chip) { impl->extras.disk = chip; }

void HelenOmap1510::pressHelenKey(unsigned number, bool down) {
    if (!impl->board.helen) return;
    if (HelenKeys::inLid(number)) {
        const unsigned place = number - HelenKeys::matrix;
        const uint32_t bit = 1u << (5 * (place % 5) + place / 5);
        auto& keys = impl->keypad;
        keys.cover = down ? keys.cover | bit : keys.cover & ~bit;
        impl->inputChanged = true;
        if (keys.update()) impl->level2.pending |= 1u << 1;
        return;
    }
    if (number >= HelenKeys::matrix) return;
    impl->inputChanged = true;
    impl->extras.keyboard.push(number << 1 | (down ? 0 : 1));
    impl->updateKeyboardPin();
}

void HelenOmap1510::setHelenLid(bool open) {
    if (!impl->board.helen) return;
    // Before the first instruction only the controller knows. It tells when it starts.
    if (!impl->cycle) {
        impl->extras.keyboard.open = open;
        return;
    }
    impl->inputChanged = true;
    impl->extras.keyboard.setLid(open);
    impl->updateKeyboardPin();
}

bool HelenOmap1510::helenLidOpen() const { return impl->extras.keyboard.open; }
HelenCover& HelenOmap1510::helenCover() { return impl->extras.panels.cover; }
const HelenCover& HelenOmap1510::helenCover() const { return impl->extras.panels.cover; }

void HelenOmap1510::setHelenBatteryCover(bool open) {
    if (!impl->board.helen) return;
    impl->inputChanged = true;
    impl->mpuio.setInput(helenBatteryCover, open);
    impl->setPending(impl->level2, 5, impl->mpuio.status & ~impl->mpuio.mask);
}
bool HelenOmap1510::helenBatteryCoverOpen() const { return impl->mpuio.inputs & (1u << helenBatteryCover); }

HelenMmc& HelenOmap1510::helenCard() { return impl->extras.mmc; }

bool HelenOmap1510::insertHelenCard(bool locked) {
    if (!impl->board.helen || !impl->extras.mmc.slot.mount(locked)) return false;
    setHelenCardPin(true);
    return true;
}

void HelenOmap1510::ejectHelenCard() {
    if (!impl->board.helen) return;
    impl->extras.mmc.slot.unmount();
    setHelenCardPin(false);
}

void HelenOmap1510::setHelenCardPin(bool present) {
    // A card that is in from the start makes no edge.
    if (!impl->cycle) {
        const uint16_t bit = 1u << helenCardDetect;
        impl->gpio.inputs = present ? impl->gpio.inputs & ~bit : impl->gpio.inputs | bit;
        return;
    }
    impl->inputChanged = true;
    impl->gpio.setInput(helenCardDetect, !present);
    impl->setPending(impl->level1, 14, impl->gpio.status & ~impl->gpio.mask);
    impl->updateCardPower(impl->cycle);
}

unsigned HelenOmap1510::helenKeysWaiting() const { return impl->extras.keyboard.count; }
bool HelenOmap1510::restarting() const { return impl->restarting; }
uint64_t HelenOmap1510::restartClock() const { return impl->restartAt; }
uint64_t HelenOmap1510::frameCycles() const { return impl->lcd.frameCycles; }

void HelenOmap1510::setPhone(NokiaCmt* phone) {
    impl->extras.phone = phone;
    impl->extras.uart2.setModem(phone ? hostUartCts : 0);
    if (phone && impl->helenBluetooth) phone->services().setBluetoothAddress(impl->helenBluetooth->localAddress());
    if (phone && impl->helenCxWifi) phone->services().setWlanAddress(helenCxAddress);
}

uint8_t HelenOmap1510::backlight() const { return impl->pwl[1] & 1 ? impl->pwl[0] : 0; }

void HelenOmap1510::setPen(int x, int y, bool down) {
    impl->inputChanged = true;
    impl->penDown = down;
    if (down) {
        // The panel extends 120 pixels below the LCD into the silkscreen.
        impl->penX = 3570 - std::clamp(x, 0, 319) * 175 / 20;
        impl->penY = 3750 - std::clamp(y, 0, 439) * 158 / 20;
    }
    impl->gpio.setInput(6, !down);
    impl->setPending(impl->level1, 14, impl->gpio.status & ~impl->gpio.mask);
}

void HelenOmap1510::setKey(unsigned row, unsigned column, bool down) {
    if (row >= 5 || column >= 3) return;
    impl->inputChanged = true;
    auto& keys = impl->keypad;
    const uint16_t bit = 1u << (column * 5 + row);
    keys.pressed = down ? keys.pressed | bit : keys.pressed & ~bit;
    if (keys.update()) impl->level2.pending |= 1u << 1;
}

bool HelenOmap1510::sliderOpen() const { return !(impl->mpuio.inputs & (1u << sliderPin)); }

void HelenOmap1510::setSliderOpen(bool open) {
    impl->inputChanged = true;
    impl->mpuio.setInput(sliderPin, !open);
    impl->setPending(impl->level2, 5, impl->mpuio.status & ~impl->mpuio.mask);
}

void HelenOmap1510::setTrace(Trace trace, void* context) {
    impl->trace = trace;
    impl->traceContext = context;
}

bool HelenOmap1510::enableFast() {
    return impl->fast = cpuArm925EnableJit(cpu());
}

void HelenOmap1510::setAudioQueue(AudioQueue* queue, uint64_t earlier) {
    if (impl->sound) impl->sound->setQueue(queue, earlier);
    else impl->dsp.queue = queue;
}

NokiaDsp& HelenOmap1510::helenSound() { return *impl->sound; }

void HelenOmap1510::setMicrophoneSource(const AudioInputSource* source) {
    if (impl->dsp.input.disarm) impl->dsp.input.disarm(impl->dsp.input.context);
    impl->dsp.input = source ? *source : AudioInputSource{};
}

void HelenOmap1510::setMicrophoneFenced(bool fenced) {
    impl->dsp.microphoneFenced = fenced;
}

void HelenOmap1510::setSerialHooks(bool infrared, const SerialHostHooks* hooks) {
    (infrared ? impl->infrared : impl->serial) = hooks ? *hooks : SerialHostHooks{};
    if (infrared && !hooks) impl->uart3.wire.Reset();
    kickSerial();
}

void HelenOmap1510::setSerialInputs(uint8_t inputs) {
    impl->uart3.setModem(inputs);
    impl->setPending(impl->level1, 15, impl->uart3.irq());
    kickSerial();
}

HostUartMode HelenOmap1510::serialMode(bool infrared) const {
    const auto& uart = impl->uart3;
    const unsigned speed = uart.baud(impl->highUartClock(true));
    const bool selected = infrared ? impl->infraredPowered() && uart.sir() : !impl->infraredSelected() && !uart.sir();
    const bool enabled = selected && speed && !uart.loopback();
    // Keep complete optical frames queued across SCR's transmit turnaround.
    // The UART only consumes them when its receiver is enabled again.
    return {speed, uint32_t(uart.registers[3] & 0x3f), enabled, enabled};
}

bool HelenOmap1510::serialWantsInput() const { return impl->uart3.takesInput(); }
bool HelenOmap1510::serialDtr() const { return !impl->infraredSelected() && impl->uart3.dtr(); }

void HelenOmap1510::kickSerial() {
    impl->scheduleCradle(impl->cycle);
    impl->updateInterrupts();
}

void HelenOmap1510::saveHelenWifi(StateWriter& archive) {
    if (impl->helenWifi) impl->helenWifi->state(archive);
    if (impl->helenCxWifi) impl->helenCxWifi->state(archive);
}

void HelenOmap1510::loadHelenWifi(StateReader& archive) {
    if (impl->helenWifi) impl->helenWifi->state(archive);
    if (impl->helenCxWifi) {
        impl->helenCxWifi->state(archive);
        if (archive.ok() && !impl->hostIoPaused && impl->helenCxWifi->isPowered())
            impl->helenCxWifi->setNetwork(true);
    }
    impl->updateWifiIrq();
}

void HelenOmap1510::saveHelenCamera(StateWriter& archive) {
    if (impl->helenCamera) impl->helenCamera->state(archive);
}

void HelenOmap1510::loadHelenCamera(StateReader& archive) {
    if (!impl->helenCamera) return;
    impl->helenCamera->state(archive);
    impl->updateCameraIrq();
}

void HelenOmap1510::setHelenCameraSource(const CameraSource* source) {
    if (impl->helenCamera) impl->helenCamera->setSource(source);
}

void HelenOmap1510::setHostIoPaused(bool paused) {
    if (impl->helenCamera) impl->helenCamera->fence(paused);
    impl->hostIoPaused = paused;
    if (impl->helenWifi) impl->helenWifi->pauseHost(paused);
    if (impl->helenCxWifi) {
        impl->helenCxWifi->pauseHost(paused);
        if (!paused) impl->helenCxWifi->setNetwork(impl->helenCxWifi->isPowered());
    }
    if (!paused) {
        if (impl->bluetooth.powerChangedWhilePaused) impl->bluetooth.resetLink();
        impl->scheduleBluetooth(impl->cycle);
        kickSerial();
    }
}

void HelenOmap1510::preserveSerialPeerFrom(HelenOmap1510& previous) {
    impl->uart3.wire = std::move(previous.impl->uart3.wire);
    impl->uart3.modem = previous.impl->uart3.modem;
    impl->uart3.modemDelta = previous.impl->uart3.modemDelta;
}

UsbDevicePort HelenOmap1510::usbPort() { return impl->usb.port(); }

void HelenOmap1510::setUsbCable(bool attached) {
    impl->usbCable = attached;
    impl->gpio.setInput(0, attached);
    impl->setPending(impl->level1, 14, impl->gpio.status & ~impl->gpio.mask);
    impl->updateUsb();
    updateUsbIrqs();
}

void HelenOmap1510::updateUsbIrqs() {
    impl->updateUsbInterrupts();
    impl->updateInterrupts();
}

bool HelenOmap1510::powerSleeping() const {
    return impl->dsp.asleep && !(impl->lcd.control & 1);
}

AudioInputDemand HelenOmap1510::microphoneDemand() const {
    const auto& dsp = impl->dsp;
    if (impl->sound) {
        const auto* phone = impl->extras.phone;
        const bool calling = phone && phone->services().phoneLine().VoiceActive();
        return {calling || impl->sound->recording(), dsp.microphoneFenced,
                AudioInputRoute::internalMic, NokiaDsp::recorderRate, 1};
    }
    return {dsp.capture.running && !dsp.asleep && impl->i2c.adcOn(), dsp.microphoneFenced, AudioInputRoute::internalMic,
            dsp.capture.rate, 1};
}

bool HelenOmap1510::passWait(uint64_t end) {
    if (!waiting()) return false;
    // A key can end the wait. Nothing else changes until the next deadline.
    if (impl->inputChanged) impl->updateInterrupts();
    if (!waiting()) return false;
    impl->cycle = std::max(impl->cycle + 1, std::min(end, impl->nextDeadline()));
    impl->tick();
    return true;
}

// Exact on the Helen board. The guest sees the time and its interrupt lines only at a deadline or a register
// access, and each of those ends the CPU's run, so this gives what stepping gives.
void HelenOmap1510::runExact(uint64_t end) {
    auto& board = *impl;
    // Input from outside reaches the interrupt lines after one instruction.
    board.inputChanged = true;
    board.batching = true;
    while (board.cycle < end && !stopped() && !board.restarting) {
        if (passWait(end)) continue;
        if (board.inputChanged) {
            step();
            continue;
        }
        const uint64_t until = std::min(end, board.nextDeadline());
        const uint32_t budget = std::clamp<uint64_t>(until > board.cycle ? until - board.cycle : 0, 1, 65536);
        const uint32_t clocks = cpuCycle<ARM_MEMORY_SYSTEM_ARM925T, false>(cpu(), budget);
        board.cycle += clocks ? clocks : 1;
        board.tick();
    }
    board.batching = false;
}

void HelenOmap1510::runUntil(uint64_t end) {
    if (impl->board.helen && !impl->fast) return runExact(end);
    while (impl->cycle < end && !stopped() && !impl->restarting) {
        if (impl->board.helen && passWait(end)) continue;
        if (!impl->fast || impl->bootWindow || impl->inputChanged) {
            step();
            continue;
        }
        const uint64_t until = std::min(end, impl->nextDeadline());
        uint32_t budget = std::clamp<uint64_t>(until > impl->cycle ? until - impl->cycle : 0, 1, 65536);
        const uint32_t idle = impl->skipIdle(budget);
        const uint32_t skipped = idle ? idle : impl->skipMpu2Poll(budget);
        const uint32_t batched = skipped ? skipped : impl->skipSirTransmitPoll(budget);
        const uint32_t clocks = batched ? batched : cpuCycle<ARM_MEMORY_SYSTEM_ARM925T, false>(cpu(), budget);
        impl->cycle += clocks ? clocks : 1;
        impl->tick();
    }
}

void HelenOmap1510::step() {
    if (stopped() || impl->restarting) return;
    impl->inputChanged = false;
    const auto clocks = cpuCycle<ARM_MEMORY_SYSTEM_ARM925T, false>(cpu(), 1);
    impl->cycle += clocks ? clocks : 1;
    if (impl->bootWindow && (*cpuStepView(cpu()).controlWord & 1)) {
        impl->bootWindow = false;
        memRegionRemove(bus(), loaderFlashBase, flashSize, impl->rom);
    }
    impl->tick();
}

#include "helen_omap1510_state.ipp"

bool HelenOmap1510::setBluetooth(const std::string& path, std::string& error) {
    if (auto* radio = impl->helenBluetooth.get()) {
        if (!radio->configure(path, error)) return false;
        if (!path.empty() && radio->localAddress() == NokiaIsi::defaultBluetoothAddress) {
            auto address = NokiaIsi::defaultBluetoothAddress;
            std::random_device random;
            for (unsigned i = 0; i < address.size() - 1; ++i) address[i] = uint8_t(random());
            radio->setLocalAddress(address);
            if (auto* phone = impl->extras.phone) phone->services().setBluetoothAddress(address);
        }
        return true;
    }
    return impl->bluetooth.configure(path, error);
}

std::string HelenOmap1510::bluetoothState() const {
    if (impl->helenBluetooth) return impl->helenBluetooth->status();
    return impl->bluetooth.state();
}

void HelenOmap1510::preserveBluetoothFrom(HelenOmap1510& previous, bool checkpoint) {
    if (auto* radio = impl->helenBluetooth.get(); radio && previous.impl->helenBluetooth) {
        auto& old = *previous.impl->helenBluetooth;
        if (radio->localAddress() == NokiaIsi::defaultBluetoothAddress)
            radio->setLocalAddress(old.localAddress());
        if (auto* phone = impl->extras.phone) phone->services().setBluetoothAddress(radio->localAddress());
        radio->preserveEndpoint(old);
    } else impl->bluetooth.preserveHost(previous.impl->bluetooth, checkpoint);
}

void HelenOmap1510::setSdCard(bool inserted) {
    auto& sd = impl->sd;
    sd.reset();
    sd.sectors = inserted ? sdCardSectorCount() : 0;
    sd.id = {};
    if (inserted) std::strncpy(sd.id.data(), sdCardGetId(), sd.id.size() - 1);
    impl->setSdDetect();
}

void HelenOmap1510::setSdWriteProtect(bool on) {
    impl->sd.writeProtected = on;
    impl->setSdDetect();
}

bool HelenOmap1510::sdInserted() const { return impl->sd.sectors != 0; }
const char* HelenOmap1510::sdIdentity() const { return impl->sd.id.data(); }
