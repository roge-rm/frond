#include "soc_OMAP1710.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string_view>

#include "CPU.h"
#include "arm926_mixed.h"
#include "HostUartPort.h"
#include "RAM.h"
#include "UsbDevicePort.h"
#include "nand.h"
#include "omap1_peripherals.h"
#include "omap1710_display.h"
#include "omap1710_dsp.h"
#include "omap1710_mmc.h"
#include "omap1710_bluetooth.h"
#include "omap1710_wifi.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "xscale_cost.h"
#include "../../common/ir/Sir.h"

namespace {
using namespace omap1;

#include "soc_OMAP1510_uart.ipp"
#include "soc_OMAP1510_usb.ipp"

constexpr uint32_t dramBase = 0x10000000;
constexpr uint32_t dramSize = 64 * 1024 * 1024;
constexpr uint32_t sramBase = 0x20000000;
constexpr uint32_t sramSize = 16 * 1024;
constexpr uint32_t kernelOffset = 0x8000;
constexpr uint32_t tagsOffset = 0x100;
constexpr uint32_t dmaBase = 0xfffed800;
constexpr uint32_t nandBase = 0xfffbcc00;
constexpr uint32_t osTimerBase = 0xfffb9000;
// The 32 kHz clocks count in units of 1/(128 * 984375) s: a CPU cycle is 128 of them and a
// 32 kHz tick 984375, the 32768 / 252 MHz ratio in lowest terms. That keeps cycle * scale
// inside 64 bits for about 18 years of guest time.
constexpr uint32_t osTimerScale = 128;
constexpr uint32_t osTimerRate = Omap1710::cpuHz / 256;
static_assert(Omap1710::cpuHz % 256 == 0 && osTimerScale * 256 == 32768);
constexpr uint32_t interruptBase = 0xfffe0000;
constexpr uint32_t mpuInterruptBase = 0xfffecb00;
constexpr uint32_t otgBase = 0xfffb0400;
constexpr uint32_t usbBase = 0xfffb4000;
constexpr uint32_t ulpdSoftRequest = 0xfffe0834;
constexpr uint32_t mpuioBase = 0xfffb5000;
constexpr uint32_t sossiBase = 0xfffbac00;
constexpr uint32_t lcdDmaBase = 0xfffee3c0;
constexpr std::array<uint32_t, 3> uartBases{0xfffb0000, 0xfffb0800, 0xfffb9800};
constexpr std::array<uint32_t, 3> mcbspBases{0xe1011800, 0xfffb1000, 0xe1017000};
constexpr std::array<unsigned, 4> gpioIrqs{14, 72, 73, 80};
constexpr std::array<uint32_t, 4> gpioBases{0xfffbe400, 0xfffbec00, 0xfffbb400, 0xfffbbc00};
constexpr std::array<unsigned, 3> mpuTimerIrqs{26, 30, 16};
constexpr unsigned machineType = 755;
constexpr uint32_t kernelDelayPc = 0xc01002c0;  // Maemo 2.2 __delay
constexpr uint32_t kernelBlankCheckPc = 0xc00e4658;  // JFFS2 erased-word verification
constexpr uint32_t kernelDmaInvalidatePc = 0xc002a4d8, kernelDmaCleanPc = 0xc002a4f4;
constexpr unsigned consoleUart = 0;
constexpr unsigned cbusClock = 9, cbusData = 10, cbusSelect = 11;
constexpr unsigned mpuioGpioBase = 192;
constexpr unsigned retuIrqGpio = 62, tahvoIrqGpio = 40;
constexpr unsigned penIrqGpio = 15, mmcPowerGpio = 41, mmcCoverGpio = 23;
constexpr unsigned jffs2Initfs = 0x1f03, jffs2Root = 0x1f04;

// Retu ADC values for 3.30–4.20 V with stock BME's default calibration.
constexpr unsigned batteryAdc(unsigned percent) {
    constexpr unsigned empty = 267, full = 577;
    return empty + (std::min(percent, 100u) * (full - empty) + 50) / 100;
}

bool checkExactWord(void*, uint32_t word, uint8_t* note, uint8_t bit) {
    if ((word & 0x0c000000) == 0x0c000000 || word >> 28 == 15 ||
        (word & 0x0fb000f0) == 0x01200000 || (word & 0x0fb00000) == 0x03200000 ||
        (word & 0x0e400000) == 0x08400000 ||
        ((word & 0x0c000000) == 0 && ((word >> 12) & 15) == 15 && (word & 0x00100000))) return false;
    note[2] |= bit;
    return true;
}

void storeWord(uint8_t* dest, uint32_t value) {
    for (unsigned byte = 0; byte < 4; ++byte) dest[byte] = value >> (byte * 8);
}

void bootTags(uint8_t* dest, Omap1710::Boot boot) {
    auto word = [&dest](uint32_t value) {
        storeWord(dest, value);
        dest += 4;
    };
    auto data = [&](const char* bytes, size_t length) {
        const size_t padded = (length + 3) & ~size_t(3);
        std::memcpy(dest, bytes, length);
        std::memset(dest + length, 0, padded - length);
        dest += padded;
    };
    const bool root = boot != Omap1710::Boot::initfs;
    constexpr std::array<std::string_view, 3> commands{
        "root=1f03 rootfstype=jffs2 init=/linuxrc rw console=ttyS0,115200n8",
        "root=1f04 rootfstype=jffs2 init=/sbin/init rw console=ttyS0,115200n8",
        "root=1f04 rootfstype=jffs2 init=/bin/sh rw console=ttyS0,115200n8"};
    const auto command = commands[static_cast<unsigned>(boot)];
    constexpr char partitions[] = "omap-nand:128k(bootloader)ro,384k(config),2048k(kernel)ro,2048k(initfs),-(root)";
    constexpr char reason[12] = "pwr_key";
    constexpr char product[24] = "product\0\0\0\0\0SU-18";
    constexpr char lcd[] =
        "ls041y3\0\0\0\0\0\0\0\0\0"
        "hwa742\0\0\0\0\0\0\0\0\0\0"
        "\xff\xff\x10";  // No panel reset GPIO, 16 data lines.
    static_assert(sizeof(lcd) == 36);
    constexpr unsigned partitionBytes = (sizeof(partitions) + 3) & ~3u;

    word(5); word(0x54410001);  // ATAG_CORE
    word(1); word(4096); word(root ? jffs2Root : jffs2Initfs);
    word(4); word(0x54410002);  // ATAG_MEM
    word(dramSize); word(dramBase);
    word(2 + (command.size() + 4) / 4); word(0x54410009);  // ATAG_CMDLINE
    data(command.data(), command.size() + 1);
    constexpr unsigned boardBytes = 8 + 8 + 12 + 12 + 8 + 20 + 16 + 12 + 4 + sizeof(reason) +
                                    4 + partitionBytes + 4 + sizeof(product) + 4 + sizeof(lcd);
    word(2 + boardBytes / 4);
    word(0x414f4d50);  // ATAG_BOARD, followed by OMAP tag headers and data.
    word(0x00044f01); word(0);  // 12 MHz reference clock
    word(0x00044f07); word(1u << consoleUart);
    word(0x00084f03); word(consoleUart + 1); word(115200);
    word(0x00084e03); word((mpuioGpioBase + cbusClock) | ((mpuioGpioBase + cbusData) << 16));
    word(mpuioGpioBase + cbusSelect);
    word(0x00044e04); word(retuIrqGpio | (tahvoIrqGpio << 16));
    word(0x000c4e01);
    word(2 | ((mpuioGpioBase + Brf6150::wakeMpuio) << 8) | (Brf6150::hostWakeGpio << 16) |
         (Brf6150::resetGpio << 24));
    word((Brf6150::uart + 1) | (Brf6150::address[0] << 8) | (Brf6150::address[1] << 16) |
         (Brf6150::address[2] << 24));
    word(Brf6150::address[3] | (Brf6150::address[4] << 8) | (Brf6150::address[5] << 16) | (2u << 24));
    word(0x00084e02); word((Cx3110x::powerGpio << 16) | 0x21);
    word(Cx3110x::irqGpio | (Cx3110x::selectGpio << 16));
    word(0x00104f02);  // MMC1 is unused. MMC2 uses the power GPIO and cover switch.
    word(0xffff0000); word(0xffffffff);
    word((mmcPowerGpio << 16) | 1); word(0xffff0000 | mmcCoverGpio);
    word(sizeof(lcd) << 16 | 0x4f05); data(lcd, sizeof(lcd));
    word(sizeof(reason) << 16 | 0x4f80); data(reason, sizeof(reason));
    word(partitionBytes << 16 | 0x4f81); data(partitions, sizeof(partitions));
    word(sizeof(product) << 16 | 0x4f82); data(product, sizeof(product));
    word(0); word(0);  // ATAG_NONE
}

struct GpioBank {
    uint16_t direction = 0xffff, output = 0, input = 0, wake = 0, irqEnable = 0, irqStatus = 0;
    uint32_t sysconfig = 0, edgeLow = 0, edgeHigh = 0;

    bool access(unsigned offset, bool write, uint32_t& value) {
        switch (offset) {
            case 0x00: if (!write) value = 0x18; return true;
            case 0x10: return readWrite(sysconfig, write, value);
            case 0x14: if (!write) value = 1; return true;
            case 0x18: if (write) irqStatus &= ~value; else value = irqStatus; return true;
            case 0x1c: return readWrite(irqEnable, write, value);
            case 0x28: return readWrite(wake, write, value);
            case 0x2c: if (!write) value = (input & direction) | (output & ~direction); return true;
            case 0x30: return readWrite(output, write, value);
            case 0x34: return readWrite(direction, write, value);
            case 0x38: return readWrite(edgeLow, write, value);
            case 0x3c: return readWrite(edgeHigh, write, value);
            case 0x9c: if (write) irqEnable &= ~value; else value = irqEnable; return true;
            case 0xa8: if (write) wake &= ~value; else value = wake; return true;
            case 0xb0: if (write) output &= ~value; else value = output; return true;
            case 0xdc: if (write) irqEnable |= value; else value = irqEnable; return true;
            case 0xe8: if (write) wake |= value; else value = wake; return true;
            case 0xf0: if (write) output |= value; else value = output; return true;
            default: return false;
        }
    }
};

}  // namespace

struct Omap1710::Impl {
    BoardMemory dram{dramSize}, sram{MEMORY_BUFFER_GRANULARITY}, nandPage{MEMORY_BUFFER_GRANULARITY};
    BoardMemory dspRam{Omap1710Dsp::ramSize};
    ArmMem* mem = memInit();
    ArmRam *mainRam = nullptr, *internalRam = nullptr, *dspMemory = nullptr;
    SystemState* state = createSystemState();
    PatchDispatch* patches = initPatchDispatch();
    ArmCpu* core = nullptr;
    bool branchTiming = false;
    NAND* nand = nullptr;
    uint64_t cycle = 0;
    uint64_t instructions = 0, idleCycles = 0;
    uint64_t nextEvent = 0;
    bool ioAccessed = false;
    std::unique_ptr<Arm926MixedState> mixed;
    bool fast = false, fastBlocks = false, irq = false, fiq = false;
    bool poweredOff = false;
    std::array<Interrupts, 4> interrupts;
    std::array<int, 2> cascadeBank{-1, -1};
    uint64_t rtcNext = cpuHz;
    unsigned rtcDay = 0, rtcHour = 0, rtcMinute = 0, rtcSecond = 0;
    uint64_t nextAdcSample = UINT64_MAX;
    uint16_t adcResult = 0;
    unsigned batteryVoltageAdc = batteryAdc(100);
    bool batteryLevelSet = false;
    uint16_t rtcTemperatureShutdown = 0;
    OmapUsbDevice usb;
    uint64_t usbResetEnd = UINT64_MAX;
    Omap1710Mmc mmc;
    bool usbCable = false, charger = false;
    std::array<uint32_t, 9> otg{};
    std::array<std::array<uint16_t, 32>, 3> mcbsp{};
    Omap1710Dsp dsp{dspRam.data.buffer, dram.data.buffer, dramBase, dramSize, cpuHz};
    std::array<uint32_t, 8> mpui{};
    std::array<OmapUart, 3> uart{OmapUart{cpuHz}, OmapUart{cpuHz}, OmapUart{cpuHz}};
    SerialHostHooks console;
    Brf6150 bluetooth;
    Cx3110x wifi;
    SerialHostHooks bluetoothPeer{this,
        [](void* ctx) { return static_cast<Impl*>(ctx)->bluetooth.read(); },
        [](uint_fast16_t byte, void* ctx) {
            auto& board = *static_cast<Impl*>(ctx);
            board.bluetooth.write(byte, board.cycle);
        },
        [](void* ctx) { return static_cast<Impl*>(ctx)->bluetooth.pending(); }};

    const SerialHostHooks* uartPeer(unsigned index) const {
        if (index == consoleUart) return &console;
        if (index == Brf6150::uart) return &bluetoothPeer;
        return nullptr;
    }

    void armUart(unsigned index, uint64_t now) {
        const auto* peer = uartPeer(index);
        auto& port = uart[index];
        if (index == Brf6150::uart) {
            const bool awake = mpuio[1] & ~mpuio[2] & (1u << Brf6150::wakeMpuio);
            port.setModem(bluetooth.clearToSend(port.rts(), awake) ? hostUartCts : 0);
        }
        port.arm(now, true, peer && peer->pending && peer->pending(peer->context));
    }
    std::array<GpioBank, 4> gpio;
    std::array<Timer, 3> mpuTimers;
    Timer osTimer;
    std::array<uint16_t, 14> mpuio{};
    std::array<uint8_t, 8> keyRows{};
    std::array<std::array<uint16_t, 32>, 2> cbus{};
    unsigned cbusBits = 0, cbusHeader = 0;
    uint16_t cbusWord = 0;
    std::array<uint16_t, 7> uWire{};
    uint16_t uWireTx = 0;
    bool uWireReady = false;
    Omap1710Display display;
    std::array<uint8_t, 4> panelRead{};
    unsigned panelReadIndex = 0;
    bool panelAwake = true, panelEnabled = true, panelSelfTest = false;
    unsigned touchX = 0, touchY = 0, touchResult = 0, touchReadIndex = 0;
    bool touchPressed = false, penIrqEnabled = true, touchPressureHigh = false;
    std::array<uint32_t, 70> pinMux{};
    std::array<uint16_t, 16> i2c{};
    std::array<uint16_t, 16> codec{};
    std::array<std::array<uint32_t, 17>, 8> gpTimers{};
    std::array<uint32_t, 32> ulpd{};
    std::array<uint32_t, 8> dspClocks{};
    uint16_t dspCkctl = 0, secureClock = 0;
    std::array<uint32_t, 12> clkm{};
    std::array<uint32_t, 24> tc{};
    std::array<uint32_t, 37> nandRegs{};
    std::array<uint32_t, 4> nandEcc{};
    unsigned eccBytes = 2048, eccRow = 0;
    uint8_t nandCommand = 0xff;
    uint8_t eccColumns = 0;
    uint64_t nandReadyAt = UINT64_MAX;
    std::array<std::array<uint16_t, 32>, 16> dma{};
    std::array<uint16_t, 48> dmaGlobal{};
    std::array<uint64_t, 16> dmaDone{};
    uint16_t dpll = (21u << 7) | 0x2013;
    UnsupportedAccess unsupported = nullptr;
    void* traceContext = nullptr;

    void initialise(uint8_t* flash, const uint8_t* kernel, size_t kernelSize, Boot boot) {
        mainRam = ramInit(mem, nullptr, dramBase, dramSize, &dram.data, true);
        internalRam = ramInit(mem, nullptr, sramBase, sramSize, &sram.data, false);
        dspMemory = ramInit(mem, nullptr, Omap1710Dsp::ramBase, Omap1710Dsp::ramSize, &dspRam.data, false);
        if (!mainRam || !internalRam || !dspMemory || !memRegionAdd(mem, 0xfff00000, 0x0fffff, accessIo, this) ||
            !memRegionAdd(mem, 0xe1000000, 0x20000, accessIo, this))
            throw std::runtime_error("could not map OMAP1710 memory");
        ramSetNoFramebuffer(mainRam);
        ramSetNoFramebuffer(internalRam);
        ramSetNoFramebuffer(dspMemory);
        std::memcpy(dram.data.buffer + kernelOffset, kernel, kernelSize);
        bootTags(dram.data.buffer + tagsOffset, boot);
        core = cpuInit(dramBase + kernelOffset, mem, ARM_MEMORY_SYSTEM_MMU, false, false, -1,
                       0, 0, patches, nullptr, state, ArmCpuModel::arm926ejs);
        if (!core) throw std::runtime_error("could not initialise ARM926");
        patchDispatchSetCpu(patches, core);
        cpuArm920EnableWait(core);
        cpuSetAbortLogLimit(core, true);
        cpuSetReg(core, 0, 0);
        cpuSetReg(core, 1, machineType);
        cpuSetReg(core, 2, dramBase + tagsOffset);
        const NandSpecs specs{2112, 1024, 6, NAND_HAS_SECOND_READ_CMD, 5, {0xec, 0xf1, 0x00, 0x95, 0x40}};
        nand = nandInit(flash, &nandPage.data, {[](void*, uint32_t) {}, nullptr}, rawNandSize, &specs,
                        nullptr, nullptr);
        if (!nand) throw std::runtime_error("could not initialise Nokia 770 NAND");
        nandReadyAt = 16;
        dmaDone.fill(UINT64_MAX);
        gpio[0].input = (1u << 14) | (1u << penIrqGpio);
        mpuio[1] = 1u << cbusSelect;
        mpuio[2] = 0xffff;
        cbus[0][0] = 0x0020;
        cbus[0][2] = cbus[1][3] = 0xffff;
        cbus[0][8] = 0x0300;
        cbus[0][0x16] = 1 | (1u << 5);
        cbus[1][0] = 0x0350;
        usb.resetContext = this;
        usb.resetStarted = [](void* context) {
            auto& board = *static_cast<Impl*>(context);
            board.usbResetEnd = board.cycle + cpuHz / 100;
            board.nextEvent = board.nextDeadline();
        };
        mpuio[5] = mpuio[10] = mpuio[11] = 0xffff;
        clkm[0] = 0x3000;
        clkm[1] = 0x0400;
        clkm[2] = 0x0100;
        clkm[6] = 0x0038;
        tc[8] = 0x00618800;
        nextEvent = nextDeadline();
    }

    ~Impl() {
        if (nand) nandDestroy(nand);
        cpuArm920Destroy(core);
        destroyPatchDispatch(patches);
        std::free(state);
        std::free(dspMemory);
        std::free(internalRam);
        std::free(mainRam);
        std::free(mem);
    }

    void setIrq(unsigned source, bool on) {
        auto& bank = interrupts[source / 32];
        const uint32_t bit = 1u << (source % 32);
        if (on) bank.pending |= bit;
        else bank.pending &= ~bit;
    }

    void updateIrq() {
        auto& ih1 = interrupts[0];
        for (unsigned i = 1; i < interrupts.size(); ++i) interrupts[i].select();
        for (unsigned line = 0; line < cascadeBank.size(); ++line) {
            if (cascadeBank[line] < 0) {
                unsigned best = 32;
                for (unsigned i = 1; i < interrupts.size(); ++i) {
                    const auto& bank = interrupts[i];
                    const int selected = bank.active[line];
                    if (selected < 0) continue;
                    const unsigned priority = (bank.level[selected] >> 2) & 31;
                    if (priority < best) {
                        best = priority;
                        cascadeBank[line] = i;
                    }
                }
            }
            setIrq(line == 0 ? 0 : 2, cascadeBank[line] >= 0);
        }
        ih1.select();
        const bool newIrq = ih1.active[0] >= 0;
        const bool newFiq = ih1.active[1] >= 0;
        if (newIrq != irq) cpuIrq(core, false, irq = newIrq);
        if (newFiq != fiq) cpuIrq(core, true, fiq = newFiq);
        if (irq || fiq) cpuArm920EndWait(core);
    }

    bool accessCascade(unsigned offset, bool write, uint32_t& value) {
        if (offset == 0x10 || offset == 0x14) {
            if (write) return false;
            const int bank = cascadeBank[(offset - 0x10) / 4];
            if (bank < 0) { value = 0; return true; }
            const bool ok = interrupts[bank].access(offset, false, value);
            value += (bank - 1) * 32;
            return ok;
        }
        if (offset == 0x18 && write) {
            for (unsigned line = 0; line < cascadeBank.size(); ++line) {
                const int bank = cascadeBank[line];
                if (!(value & (1u << line)) || bank < 0) continue;
                interrupts[bank].active[line] = -1;
                cascadeBank[line] = -1;
            }
            return true;
        }
        return interrupts[1 + (offset >> 8)].access(offset & 0xff, write, value);
    }

    void setGpioInput(unsigned pin, bool on) {
        auto& bank = gpio[pin / 16];
        const unsigned index = pin % 16, mask = 1u << index;
        const bool before = bank.input & mask;
        if (on) bank.input |= mask;
        else bank.input &= ~mask;
        const auto edges = index < 8 ? bank.edgeLow : bank.edgeHigh;
        if (on != before && (edges & ((on ? 2u : 1u) << (2 * (index & 7))))) bank.irqStatus |= mask;
    }

    void updateCbusIrq() {
        setGpioInput(retuIrqGpio, cbus[0][1] & ~cbus[0][2]);
        setGpioInput(tahvoIrqGpio, cbus[1][1] & ~cbus[1][3]);
    }

    void updateUsbIrqs() {
        setIrq(52, usb.generalIrq());
        setIrq(61, usb.isoIrq());
        setIrq(62, usb.nonIsoIrq());
    }

    void updateUsb() {
        constexpr uint16_t slaveSwitch = 1u << 2, masterSwitches = 3u << 3;
        const auto transceiver = cbus[1][6];
        usb.setConnection(ulpd[(ulpdSoftRequest - 0xfffe0800) / 4] & (1u << 4),
                          usbCable && (transceiver & slaveSwitch) && !(transceiver & masterSwitches));
        if (!usb.listening()) usbResetEnd = UINT64_MAX;
        updateUsbIrqs();
    }

    void tickRtc() {
        auto& irqStatus = cbus[0][1];
        irqStatus |= 1u << 2;
        if (++rtcSecond != 60) return;
        rtcSecond = 0;
        irqStatus |= 1u << 3;
        if (++rtcMinute == 60) {
            rtcMinute = 0;
            if (++rtcHour == 24) {
                rtcHour = 0;
                rtcDay = (rtcDay + 1) & 255;
                irqStatus |= 1u << 4;
            }
        }
        if (((rtcHour << 8) | rtcMinute) == (cbus[0][5] & 0x1f3f)) irqStatus |= 1u << 5;
    }

    uint64_t adcSamplePeriod() const {
        return (uint64_t(cbus[0][9] & 0xff) * cpuHz + 32767) / 32768;
    }

    void sampleAdc(unsigned channel) {
        unsigned sample = 0;
        switch (channel) {
            case 1: sample = 620; break;  // Rechargeable battery ID.
            case 2: sample = 326; break;  // 298 K with the stock BME thermistor calibration.
            case 3: sample = charger ? 290 : 0; break;  // 5 V AC-4.
            case 8: sample = batteryVoltageAdc; break;
            case 12: sample = 750; break;
        }
        adcResult = (channel << 10) | sample;
    }

    uint16_t readCbus(unsigned chip, unsigned index) const {
        if (chip == 2 && index == 0x0d) {
            const auto& tahvo = cbus[1];
            // BME divides the signed current accumulator by the programmed period count.
            const int periods = tahvo[0x0c] & 0xff;
            const int pwm = tahvo[4] & 0xff;
            return charger && (tahvo[8] & 1) ? -std::min(32767, periods * pwm / 2) : 0;
        }
        if (chip == 1) {
            if (index == 3) return (rtcDay << 8) | rtcTemperatureShutdown | rtcSecond;
            if (index == 4) return (rtcHour << 8) | rtcMinute;
            if (index == 8) return adcResult;
        }
        return cbus[chip == 2][index];
    }

    void writeCbus(unsigned chip, unsigned index, uint16_t value, uint64_t now) {
        auto& reg = cbus[chip == 2][index];
        if (index == 1) {
            reg &= ~value;
        } else if (chip == 1 && index == 3) {
            rtcDay = 0;
            rtcTemperatureShutdown = value & 0x40;
        } else if (chip == 1 && index == 0x0d) {
            if (!(reg & 1) && (value & 1)) {
                rtcDay = rtcHour = rtcMinute = rtcSecond = 0;
            }
            reg = value;
        } else if (chip == 1 && index == 0x17) {
            reg = value;
            // Stock Retu shutdown ignores PwrOnX, then expires the watchdog.
            if (!value && (cbus[0][0x0d] & 2)) poweredOff = true;
        } else if (chip == 1 && index == 8) {
            sampleAdc((value >> 10) & 15);
        } else if (chip == 1 && index == 9) {
            reg = value;
            const auto period = adcSamplePeriod();
            nextAdcSample = period ? now + period : UINT64_MAX;
        } else if (index != 0 && !(chip == 1 && (index == 4 || index == 0x16)) &&
                   !(chip == 2 && (index == 2 || index == 0x0d))) {
            reg = value;
        }
        if (chip == 2 && index == 6) updateUsb();
        updateCbusIrq();
    }

    static unsigned mpuRate(unsigned control) { return 21u << (1 + ((control >> 2) & 7)); }

    static uint64_t radioNs(uint64_t cycles) {
        return cycles / 63 * 250 + cycles % 63 * 250 / 63;
    }

    void updateWifi(uint64_t now) {
        const auto& powerBank = gpio[Cx3110x::powerGpio / 16];
        const auto& selectBank = gpio[Cx3110x::selectGpio / 16];
        constexpr auto power = 1u << (Cx3110x::powerGpio % 16);
        constexpr auto select = 1u << (Cx3110x::selectGpio % 16);
        wifi.setPins(powerBank.output & ~powerBank.direction & power,
                     ~(selectBank.output | selectBank.direction) & select, radioNs(now));
        setGpioInput(Cx3110x::irqGpio, wifi.irq());
    }

    uint64_t nextDeadline() const {
        uint64_t next = std::min({rtcNext, usbResetEnd, nextAdcSample, bluetooth.deadline()});
        const auto wifiNs = wifi.deadlineNs();
        if (wifiNs != UINT64_MAX) next = std::min(next, wifiNs / 250 * 63 + (wifiNs % 250 * 63 + 249) / 250);
        if (osTimer.deadline) next = std::min(next, (osTimer.deadline - 1) / osTimerScale + 1);
        for (const auto& timer : mpuTimers) if (timer.deadline) next = std::min(next, timer.deadline);
        for (const auto& port : uart) next = std::min(next, port.deadline());
        next = std::min(next, nandReadyAt);
        next = std::min(next, display.deadline);
        next = std::min(next, dsp.deadline());
        for (const auto deadline : dmaDone) next = std::min(next, deadline);
        return next;
    }

    bool uartAccess(unsigned index, unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now) {
        auto& port = uart[index];
        if (offset == 0x54 && write && (value & 2)) {
            port = OmapUart{cpuHz};
            armUart(index, now);
            return true;
        }
        const bool done = port.access(offset, size, write, value, now, true);
        armUart(index, now);
        return done;
    }

    void tick() {
        if (cycle >= rtcNext) {
            rtcNext += cpuHz;
            tickRtc();
            if (!batteryLevelSet && charger && (cbus[1][8] & 1) && cbus[1][4] && batteryVoltageAdc < batteryAdc(100) &&
                rtcSecond == 0) ++batteryVoltageAdc;
            updateCbusIrq();
        }
        if (cycle >= nextAdcSample) {
            nextAdcSample += adcSamplePeriod();
            cbus[0][1] |= 1u << 8;
            updateCbusIrq();
        }
        const auto& btBank = gpio[Brf6150::resetGpio / 16];
        constexpr auto btReset = 1u << (Brf6150::resetGpio % 16);
        bluetooth.setReset(btBank.output & ~btBank.direction & btReset);
        bluetooth.poll(cycle);
        setGpioInput(Brf6150::hostWakeGpio, bluetooth.pending());
        wifi.tick(radioNs(cycle));
        updateWifi(cycle);
        for (unsigned i = 0; i < gpio.size(); ++i)
            setIrq(gpioIrqs[i], gpio[i].irqStatus & gpio[i].irqEnable);
        setIrq(33, (mpuio[10] & 1) == 0 && (keypadRows() & 0xff) != 0xff);
        if (cycle >= display.deadline) display.finishDma(dram.data.buffer, dramBase, dramSize);
        setIrq(25, display.irq());
        if (cycle >= nandReadyAt) {
            nandPeriodic(nand);
            nandReadyAt = nandTaskRequired(nand) ? cycle + 16 : UINT64_MAX;
        }
        if (cycle >= usbResetEnd) {
            usbResetEnd = UINT64_MAX;
            usb.finishReset();
            usb.poke();
            updateUsbIrqs();
        }
        const auto& powerBank = gpio[mmcPowerGpio / 16];
        constexpr unsigned power = 1u << (mmcPowerGpio % 16);
        mmc.power(powerBank.output & ~powerBank.direction & power);
        for (unsigned i = 0; i < dmaDone.size(); ++i)
            if (cycle >= dmaDone[i] && dmaAddress(dma[i], 6) == Cx3110x::txAddress) completeDma(i);
        for (unsigned i = 0; i < dmaDone.size(); ++i) {
            if (cycle >= dmaDone[i]) completeDma(i);
            if (dmaDone[i] == UINT64_MAX && (dma[i][1] & 0x80)) scheduleDma(i, cycle);
        }
        setIrq(Omap1710Mmc::irq, mmc.irqPending());
        constexpr std::array<unsigned, 3> uartIrq{46, 47, 15};
        for (unsigned i = 0; i < uart.size(); ++i) {
            if (cycle >= uart[i].deadline()) uart[i].tick(cycle, true, uartPeer(i));
            if (i == Brf6150::uart) armUart(i, cycle);
            setIrq(uartIrq[i], uart[i].irq());
        }
        if (osTimer.expire(cycle * osTimerScale, 8, osTimerRate) && (osTimer.control & 4)) setIrq(54, true);
        for (unsigned i = 0; i < mpuTimers.size(); ++i) {
            auto& timer = mpuTimers[i];
            if (timer.expire(cycle, 2, mpuRate(timer.control))) setIrq(mpuTimerIrqs[i], true);
        }
        if (cycle >= dsp.deadline()) dsp.tick(cycle);
        setIrq(Omap1710Dsp::mailboxIrq, dsp.irq());
        updateIrq();
        nextEvent = nextDeadline();
        ioAccessed = false;
    }

    bool accessTimer(uint32_t address, bool write, uint32_t& value, uint64_t now) {
        if (address == osTimerBase) return readWrite(osTimer.load, write, value);
        if (address == osTimerBase + 4) {
            if (!write) value = osTimer.read(now * osTimerScale, osTimerRate);
            return true;
        }
        if (address == osTimerBase + 8) {
            if (write) osTimer.setControl(value & 15, 1, osTimerRate, now * osTimerScale);
            else value = osTimer.control;
            return true;
        }
        auto& timer = mpuTimers[(address - 0xfffec500) >> 8];
        switch (address & 0xff) {
            case 0:
                if (write) timer.setControl(value & 0x3f, 0x21, mpuRate(value), now);
                else value = timer.control;
                return true;
            case 4: return readWrite(timer.load, write, value);
            case 8: if (!write) value = timer.read(now, mpuRate(timer.control)); return true;
            default: return false;
        }
    }

    void accumulateEcc(uint8_t byte) {
        if (eccBytes >= 2048) return;
        const unsigned row = eccBytes & 511;
        eccColumns ^= byte;
        if (__builtin_parity(byte)) eccRow ^= row;
        if (row == 511) {
            const unsigned odd = (eccRow << 3) | __builtin_parity(eccColumns & 0xaa) |
                                  (__builtin_parity(eccColumns & 0xcc) << 1) |
                                  (__builtin_parity(eccColumns & 0xf0) << 2);
            const unsigned even = odd ^ (__builtin_parity(eccColumns) ? 0xfff : 0);
            nandEcc[eccBytes / 512] = even | (odd << 16);
            eccRow = eccColumns = 0;
        }
        ++eccBytes;
    }

    bool transferNand(unsigned size, bool write, uint32_t& value) {
        for (unsigned i = 0; i < size; ++i) {
            uint8_t byte = value >> (8 * i);
            if (write ? !nandWrite(nand, false, false, byte) : !nandRead(nand, false, false, &byte))
                return false;
            if (!write) {
                if (nandCommand == 0x70) byte |= 0x80;
                value |= uint32_t(byte) << (8 * i);
            }
            accumulateEcc(byte);
        }
        return true;
    }

    bool accessNand(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now) {
        auto& reg = nandRegs[offset / 4];
        switch (offset) {
            case 0x00: if (!write) value = 0x10; return true;
            case 0x04:
            case 0x54: return transferNand(size, write, value);
            case 0x18:
                if (!write) value = nandRegs[0x10 / 4] & (1u << 17) ? 4 : 0;
                return true;
            case 0x1c: if (!write) value = nandIsReady(nand); return true;
            case 0x20:
            case 0x24: {
                if (!write) return false;
                const uint8_t command = nandCommand = value;
                if (!nandWrite(nand, true, false, command)) return false;
                if (offset == 0x20) {
                    // READ ID uses a zero address cycle. Linux passes page -1 before geometry is known.
                    const uint32_t address = command == 0x90 ? 0 : nandRegs[0x08 / 4];
                    const unsigned count = command == 0x90 ? 1 : command == 0x60 ? 2 : 4;
                    for (unsigned i = 0; i < count; ++i)
                        if (!nandWrite(nand, false, true, address >> (i * 8))) return false;
                }
                if (nandTaskRequired(nand)) nandReadyAt = now + 16;
                return true;
            }
            case 0x2c:
            case 0x30:
            case 0x34:
            case 0x38: if (!write) value = nandEcc[(offset - 0x2c) / 4]; return true;
            case 0x50:
                if (write && (value & 1)) {
                    eccBytes = eccRow = eccColumns = 0;
                    nandEcc.fill(0);
                }
                return true;
            case 0x64:
                if (write && (value & 2)) nandRegs.fill(0);
                return readWrite(reg, write, value);
            case 0x68: if (!write) value = 1; return true;
            default: return readWrite(reg, write, value);
        }
    }

    unsigned dmaIrq(unsigned channel) const { return channel < 6 ? 19 + channel : 85 + channel - 6; }

    unsigned dmaDevice(uint16_t control) const {
        const unsigned request = control & 31;
        constexpr unsigned dmaMux = (0xfffe10ec - 0xfffe1000) / 4;
        return request ? ((pinMux[dmaMux + (request - 1) / 5] >> ((request - 1) % 5 * 6)) & 0x3f) + 1 : 0;
    }

    static bool isMmcDma(unsigned device) {
        return device == Omap1710Mmc::dmaRx || device == Omap1710Mmc::dmaTx;
    }

    static unsigned dmaWordCount(const std::array<uint16_t, 32>& reg, unsigned device) {
        const unsigned frames = isMmcDma(device) ? reg[9] : reg[9] & 0x7ff;
        return unsigned(reg[8]) * frames;
    }

    static uint32_t dmaAddress(const std::array<uint16_t, 32>& reg, unsigned index) {
        return reg[index] | (uint32_t(reg[index + 1]) << 16);
    }

    void scheduleDma(unsigned channel, uint64_t now) {
        const auto& reg = dma[channel];
        const unsigned device = dmaDevice(reg[1]);
        const bool mmcTransfer = isMmcDma(device);
        if (mmcTransfer && !mmc.dmaReady(device == Omap1710Mmc::dmaTx)) return;
        if (dmaAddress(reg, 4) == Cx3110x::rxAddress) {
            // The SPI master clocks each receive word through the transmit DMA.
            for (unsigned tx = 0; tx < dma.size(); ++tx) {
                if (dmaAddress(dma[tx], 6) != Cx3110x::txAddress || !(dma[tx][1] & 0x80)) continue;
                dmaDone[channel] = dmaDone[tx];
                return;
            }
            return;
        }
        const unsigned clocks = mmcTransfer ? mmc.clocksPerWord() : 4;
        dmaDone[channel] = now + uint64_t(dmaWordCount(reg, device)) * clocks;
    }

    bool transferMmcDma(unsigned device, const std::array<uint16_t, 32>& reg,
                        uint32_t source, uint32_t dest, unsigned count) {
        const bool writing = device == Omap1710Mmc::dmaTx;
        const uint32_t memory = writing ? source : dest;
        if ((writing ? dest : source) != mmc.dataAddress || (reg[0] & 3) != 1 ||
            count > dramSize / 2 || memory < dramBase || memory - dramBase > dramSize - count * 2)
            return false;
        for (unsigned i = 0; i < count; ++i) {
            uint32_t value = 0;
            if (writing && !memAccess(mem, memory + i * 2, 2, false, &value)) return false;
            if (!mmc.data(writing, value)) return false;
            if (!writing && !memAccess(mem, memory + i * 2, 2, true, &value)) return false;
        }
        return true;
    }

    bool transferWifiDma(bool tx, uint32_t memory, unsigned count, unsigned increment) {
        if (count > 16384 || !wifi.dmaSelected()) return false;
        const bool dataFifo = tx != wifi.dmaReadsChip();
        const bool mapped = memory >= dramBase &&
                            memory - dramBase <= dramSize - (count && increment ? count * 2 : 2);
        // The stock driver pairs each data channel with a constant scratch address for dummy words.
        if (!mapped && (dataFifo || increment)) return false;
        for (unsigned i = 0; i < count; ++i) {
            uint32_t value = 0;
            if (tx) {
                if (mapped && !memAccess(mem, memory, 2, false, &value)) return false;
                wifi.dmaTransmit(value);
            } else {
                value = wifi.dmaReceive();
                if (mapped && !memAccess(mem, memory, 2, true, &value)) return false;
            }
            memory += increment;
        }
        return true;
    }

    void completeDma(unsigned channel) {
        auto& reg = dma[channel];
        dmaDone[channel] = UINT64_MAX;
        const auto source = dmaAddress(reg, 4);
        const auto dest = dmaAddress(reg, 6);
        const unsigned device = dmaDevice(reg[1]);
        const unsigned count = dmaWordCount(reg, device);
        // The NAND controller sends one 32-bit word at a time through its FIFO.
        bool ok = (reg[0] & 3) == 2 && device == 23 &&
                  source == nandBase + 0x54 && count <= 528 &&
                  dest >= dramBase && dest - dramBase <= dramSize - count * 4;
        if (ok) {
            for (unsigned i = 0; i < count; ++i) {
                uint32_t value = 0;
                if (!transferNand(4, false, value) || !memAccess(mem, dest + i * 4, 4, true, &value)) {
                    ok = false;
                    break;
                }
            }
        }
        if (isMmcDma(device))
            ok = transferMmcDma(device, reg, source, dest, count);
        if ((reg[0] & 3) == 1 && dest == Cx3110x::txAddress)
            ok = transferWifiDma(true, source, count, (reg[1] >> 12 & 3) == 1 ? 2 : 0);
        if ((reg[0] & 3) == 1 && source == Cx3110x::rxAddress)
            ok = transferWifiDma(false, dest, count, (reg[1] >> 14 & 3) == 1 ? 2 : 0);
        if ((device == 16 || device == 17) && std::getenv("FROND_MAEMO_RADIO_LOG")) {
            static unsigned logged = 0;
            if (logged++ < 70)
                std::fprintf(stderr, "McBSP DMA ch=%u dev=%u src=%08x dst=%08x ctr=%04x ds=%04x words=%u ok=%u\n",
                             channel, device, source, dest, reg[1], reg[0], count, ok);
        }
        reg[1] &= ~0x80;
        reg[3] |= ok ? 0x20 : 1;
        setIrq(dmaIrq(channel), reg[2] & reg[3]);
    }

    bool accessDma(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if (offset >= 0x400) {
            if (offset >= 0x400 + dmaGlobal.size() * 2) return false;
            return readWrite(dmaGlobal[(offset - 0x400) / 2], write, value);
        }
        const unsigned channel = offset >> 6, index = (offset & 63) / 2;
        auto& reg = dma[channel];
        if (index == 3 && !write) {
            value = reg[3];
            reg[3] = 0;
            setIrq(dmaIrq(channel), false);
            return true;
        }
        if (index == 1 && write) {
            reg[index] = value;
            dmaDone[channel] = UINT64_MAX;
            if (value & 0x80) scheduleDma(channel, now);
            return true;
        }
        return readWrite(reg[index], write, value);
    }

    bool accessI2c(unsigned offset, bool write, uint32_t& value) {
        auto& status = i2c[0x08 / 4];
        auto& control = i2c[0x24 / 4];
        auto& count = i2c[0x18 / 4];
        auto& reg = i2c[offset / 4];
        switch (offset) {
            case 0x00: if (!write) value = 0x34; break;
            case 0x08: if (write) status &= ~value; else value = status; break;
            case 0x10: if (!write) value = 1; break;
            case 0x1c:
                if (!write) value = 0;
                if (write && count >= 2) {
                    const unsigned index = (value & 0xff) >> 1;
                    if (index < codec.size()) codec[index] = ((value & 1) << 8) | ((value >> 8) & 0xff);
                }
                count -= std::min<uint16_t>(count, 2);
                status = count ? (write ? 16 : 8) : 4;
                break;
            case 0x20:
                if (write && (value & 2)) i2c.fill(0);
                readWrite(reg, write, value);
                break;
            case 0x24:
                if (write) {
                    control = value & ~3;
                    if (value & 1) {
                        const bool codecSelected = i2c[0x2c / 4] == 0x1a;
                        status = codecSelected ? ((value & 0x200) ? 16 : 8) : 2;
                    }
                } else value = control;
                break;
            default: readWrite(reg, write, value); break;
        }
        setIrq(36, status & i2c[0x04 / 4]);
        return true;
    }

    void cbusPins(uint16_t before, uint16_t after, uint64_t now) {
        constexpr uint16_t clock = 1u << cbusClock, data = 1u << cbusData, select = 1u << cbusSelect;
        if (after & select) {
            cbusBits = cbusHeader = cbusWord = 0;
            return;
        }
        if (!(after & clock) || (before & clock)) return;
        const bool bit = after & data;
        if (++cbusBits <= 9) {
            cbusHeader = (cbusHeader << 1) | bit;
            return;
        }
        const unsigned chip = cbusHeader >> 6, index = cbusHeader & 31;
        if (chip < 1 || chip > cbus.size()) return;
        if (cbusHeader & 32) {
            // The first clock after the header presents the most significant bit.
            if (cbusBits <= 25) {
                if (cbusBits == 10) cbusWord = readCbus(chip, index);
                if (cbusWord & (1u << (25 - cbusBits))) mpuio[0] |= data;
                else mpuio[0] &= ~data;
            }
        } else if (cbusBits <= 25) {
            cbusWord = (cbusWord << 1) | bit;
            if (cbusBits == 25) writeCbus(chip, index, cbusWord, now);
        }
    }

    uint8_t keypadRows() const {
        uint8_t rows = 0xff;
        for (unsigned column = 0; column < keyRows.size(); ++column)
            if (!(mpuio[5] & (1u << column))) rows &= ~keyRows[column];
        return rows;
    }

    void panelCommand(unsigned command) {
        panelRead.fill(0);
        panelReadIndex = 0;
        switch (command) {
            case 0x04: panelRead = {0x83, 0, 0, 0}; break;  // Sharp LS041Y3.
            case 0x06: panelRead[0] = ((display.pixels[0] >> 11) & 31) << 1; break;
            case 0x07: panelRead[0] = (display.pixels[0] >> 5) & 63; break;
            case 0x08: panelRead[0] = (display.pixels[0] & 31) << 1; break;
            case 0x09:
                panelRead[1] = panelAwake ? 2 : 0;
                panelRead[2] = panelEnabled ? 4 : 0;
                break;
            case 0x0f: panelRead[0] = panelSelfTest ? 0x40 : 0; break;
            case 0x10: panelAwake = false; break;
            case 0x11: panelAwake = true; panelSelfTest = !panelSelfTest; break;
            case 0x28: panelEnabled = false; break;
            case 0x29: panelEnabled = true; break;
            default: break;
        }
    }

    void touchCommand(unsigned command) {
        if (!(command & 0x80)) return;
        touchReadIndex = 0;
        // Keep each conversion burst stable for the driver's median filter.
        // Change contact resistance between bursts so evdev keeps reporting a held pen.
        if (touchPressed && !penIrqEnabled && command == 0x90) touchPressureHigh = !touchPressureHigh;
        penIrqEnabled = !(command & 1);
        setGpioInput(penIrqGpio, !touchPressed || !penIrqEnabled);
        // Keep contact resistance nearly constant as X varies. Maemo inverts it before Xomap
        // selects a button, so a normal tap needs resistance above 140 across the LCD.
        const auto z1 = std::max(1u, (touchX + 2) / 4);
        switch ((command >> 4) & 7) {
            case 0: touchResult = 1500; break;  // Temperature diode.
            case 1: touchResult = touchY; break;
            case 3: touchResult = touchPressed ? z1 : 0; break;
            case 4: touchResult = touchPressed ? z1 + (touchPressureHigh ? 740 : 680) : 0; break;
            case 5: touchResult = touchX; break;
            case 7: touchResult = 1900; break;  // Temperature diode, second current.
            default: touchResult = 0; break;
        }
        touchResult <<= 3;
    }

    uint16_t uWireReceive(unsigned chip) {
        if (chip == 0 && touchReadIndex < 2)
            return (touchResult >> (8 * (1 - touchReadIndex++))) & 0xff;
        if (chip == 3 && panelReadIndex < panelRead.size())
            return panelRead[panelReadIndex++];
        return 0;
    }

    bool accessUwire(unsigned offset, bool write, uint32_t& value) {
        auto& reg = uWire[offset / 4];
        if (!write) {
            value = reg;
            if (offset == 0) uWireReady = false;
            if (offset == 4 && uWireReady) value |= 0x8000;
            return true;
        }
        if (offset == 0) {
            uWireTx = value;
            return true;
        }
        if (offset == 4) {
            reg = value & 0x1fff;
            if (value & 0x2000) {
                const unsigned chip = (value >> 10) & 3;
                const unsigned send = (value >> 5) & 31, receive = value & 31;
                if (send && send <= 16) {
                    const unsigned data = uWireTx >> (16 - send);
                    if (chip == 0) touchCommand(data);
                    if (chip == 3 && !(data & 0x100)) panelCommand(data & 0xff);
                }
                if (receive) {
                    uWire[0] = uWireReceive(chip);
                    uWireReady = true;
                }
            }
            return true;
        }
        return readWrite(reg, write, value);
    }

    bool access(uint32_t address, unsigned size, bool write, uint32_t& value, uint64_t now) {
        for (unsigned i = 0; i < uart.size(); ++i)
            if (address - uartBases[i] < 0x60)
                return uartAccess(i, address - uartBases[i], size, write, value, now);
        for (unsigned i = 0; i < gpio.size(); ++i)
            if (address - gpioBases[i] < 0x100)
                return gpio[i].access(address - gpioBases[i], write, value);
        if (address - otgBase < otg.size() * 4 && !(address & 3)) {
            const unsigned index = (address - otgBase) / 4;
            if (index == 0) { if (!write) value = 0x10; return true; }
            if (index == 4 && write) { otg[index] &= ~value; return true; }
            return readWrite(otg[index], write, value);
        }
        if (address - usbBase < 0x100) {
            const bool mapped = usb.access(address - usbBase, size, write, value);
            updateUsbIrqs();
            return mapped;
        }
        if (address - 0xfffb3800 < 0x40) return accessI2c(address - 0xfffb3800, write, value);
        constexpr uint32_t firstGpTimer = 0xfffb1400;
        const uint32_t timerOffset = address - firstGpTimer;
        if (timerOffset < gpTimers.size() * 0x800 && (timerOffset & 0x7ff) <= 0x40) {
            auto& timer = gpTimers[timerOffset / 0x800];
            const unsigned offset = timerOffset & 0x7ff;
            if (!write && offset == 0x14) { value = 1; return true; }
            if (!write && offset == 0x34) { value = 0; return true; }
            if (write && offset == 0x10 && (value & 2)) timer.fill(0);
            return readWrite(timer[offset / 4], write, value);
        }
        if (address - mmc.base < 0x6c) return mmc.access(address - mmc.base, size, write, value);
        if (address - nandBase < 0x94) return accessNand(address - nandBase, size, write, value, now);
        if (address - dmaBase < 0x500) return accessDma(address - dmaBase, write, value, now);
        if (address - sossiBase <= 0x20) return display.accessSossi(address - sossiBase, size, write, value);
        if (address - lcdDmaBase <= 0x34) return display.accessDma(address - lcdDmaBase, write, value, now);
        if (address - 0xfffb3000 <= 0x18) return accessUwire(address - 0xfffb3000, write, value);
        if (address - mpuioBase < 0x38) {
            if (write && address == mpuioBase + 4) cbusPins(mpuio[1], value, now);
            if (!write && address == mpuioBase + 0x10) { value = keypadRows(); return true; }
            if (!write && address == mpuioBase + 0x20) { value = keypadRows() != 0xff; return true; }
            return readWrite(mpuio[(address - mpuioBase) / 4], write, value);
        }
        if (address - mpuInterruptBase < 0xa0)
            return interrupts[0].access(address - mpuInterruptBase, write, value);
        if (address - interruptBase < 0x300) return accessCascade(address - interruptBase, write, value);
        if (address == osTimerBase || address == osTimerBase + 4 || address == osTimerBase + 8 ||
            address - 0xfffec500 < 0x300)
            return accessTimer(address, write, value, now);
        for (unsigned i = 0; i < mcbsp.size(); ++i) {
            if (address - mcbspBases[i] >= 0x40) continue;
            const unsigned offset = (address - mcbspBases[i]) / 2;
            auto& reg = mcbsp[i][offset];
            if (!write && (offset == 4 || (i == Cx3110x::mcbsp && offset == 5))) {
                value = reg | (reg & 1 ? 2u : 0u);
                return true;
            }
            if (i == Cx3110x::mcbsp && offset == 3 && write) mcbsp[i][1] = wifi.transfer(value);
            return readWrite(reg, write, value);
        }
        if (address - Omap1710Dsp::mmuBase < 0x58)
            return dsp.mmu(address - Omap1710Dsp::mmuBase, write, value);
        if (address - Omap1710Dsp::mailboxBase < 0x28)
            return dsp.mailbox(address - Omap1710Dsp::mailboxBase, write, value, now);
        if (address - 0xfffec900 < mpui.size() * 4)
            return readWrite(mpui[(address - 0xfffec900) / 4], write, value);
        if (address == 0xfffece10 && write && (clkm[4] & 2) && !(value & 2)) dsp.reset();
        if (address - 0xe1008000 < dspClocks.size() * 4)
            return readWrite(dspClocks[(address - 0xe1008000) / 4], write, value);
        if (address == 0xfffed308) return readWrite(dspCkctl, write, value);
        if (address == 0xfffeca08) return readWrite(secureClock, write, value);
        if (address == 0xfffbc410) { if (!write) value = now * osTimerScale / osTimerRate; return true; }
        if (address == 0xfffed400) { if (!write) value = 0x03330000; return true; }
        if (address == 0xfffed404) { if (!write) value = 0x0b5f702f; return true; }
        if (address == 0xfffe1800 || address == 0xfffe1804 ||
            address == 0xfffe2000 || address == 0xfffe2004) { if (!write) value = 0; return true; }
        if (address == 0xfffecf00) {
            if (write) dpll = (value & 0x2ffc) | 2 | ((value >> 4) & 1);
            else value = dpll;
            return true;
        }
        if (address - 0xfffe1000 < pinMux.size() * 4) return readWrite(pinMux[(address - 0xfffe1000) / 4], write, value);
        if (address - 0xfffe0800 < ulpd.size() * 4) {
            readWrite(ulpd[(address - 0xfffe0800) / 4], write, value);
            if (write && address == ulpdSoftRequest) updateUsb();
            return true;
        }
        if (address - 0xfffece00 < clkm.size() * 4) return readWrite(clkm[(address - 0xfffece00) / 4], write, value);
        if (address - 0xfffecc00 < tc.size() * 4) return readWrite(tc[(address - 0xfffecc00) / 4], write, value);
        return false;
    }

    static bool accessIo(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& self = *static_cast<Impl*>(context);
        if (size != 1 && size != 2 && size != 4) return false;
        self.ioAccessed = true;
        uint32_t value = 0;
        if (write) std::memcpy(&value, data, size);
        const uint32_t progress = cpuCyclesInProgress(self.core);
        const uint64_t now = self.cycle + (progress ? progress - 1 : 0);
        const bool mapped = self.access(address, size, write, value, now);
        if (!mapped && self.unsupported)
            self.unsupported(self.traceContext, {cpuGetCurInstrPC(self.core), address, value, size, write});
        if (write) cpuSetSlowPath(self.core, SLOW_PATH_REASON_RESCHEDULE);
        else std::memcpy(data, &value, size);
        return true;
    }
};

Omap1710::Omap1710(uint8_t* nand, const uint8_t* kernel, size_t size, Boot boot, Timing timing) {
    if (!kernel || !size || size > maxKernelSize) throw std::invalid_argument("invalid Nokia 770 firmware");
    impl = std::make_unique<Impl>();
    impl->initialise(nand, kernel, size, boot);
    if (timing == Timing::branchRefill) {
        impl->branchTiming = true;
        cpuSetCostModel(cpu(), true, static_cast<uint8_t>(cost::Core::arm926BranchRefill), false);
    }
}
Omap1710::~Omap1710() = default;

ArmCpu* Omap1710::cpu() const { return impl->core; }
NAND* Omap1710::flash() const { return impl->nand; }

void Omap1710::reboot(const uint8_t* kernel, size_t size, bool powerCycle) {
    auto fresh = std::make_unique<Impl>();
    fresh->initialise(nullptr, kernel, size, Boot::initfs);
    fresh->rtcDay = impl->rtcDay;
    fresh->rtcHour = impl->rtcHour;
    fresh->rtcMinute = impl->rtcMinute;
    fresh->rtcSecond = impl->rtcSecond;
    fresh->rtcNext = impl->rtcNext > impl->cycle ? impl->rtcNext - impl->cycle : 1;
    fresh->cbus[0][5] = impl->cbus[0][5];
    fresh->cbus[0][6] = impl->cbus[0][6];
    fresh->nextEvent = fresh->nextDeadline();
    if (powerCycle) {
        if (!nandRestoreController(impl->nand, fresh->nand, fresh->nandPage.data))
            throw std::runtime_error("could not power-cycle Nokia 770 NAND");
    } else {
        nandSetPageBuffer(impl->nand, fresh->nandPage.data);
        nandWrite(impl->nand, true, false, 0xff);
    }
    std::swap(fresh->nand, impl->nand);
    impl.swap(fresh);
}

bool Omap1710::setFast(bool enabled) {
    // Use the timed interpreter until ARM926 translations can report clocks and instructions separately.
    if (impl->branchTiming) return true;
    const char* blocks = std::getenv("FROND_NOKIA770_JIT_BLOCKS");
    const bool useBlocks = blocks && std::string_view(blocks) == "1";
    const bool supported = cpuArm926SetJit(cpu(), enabled, useBlocks);
    impl->fast = enabled && supported;
    impl->fastBlocks = impl->fast && useBlocks;
    return supported;
}
bool Omap1710::mountMmc(bool writeProtected) {
    if (!impl->mmc.mount(writeProtected)) return false;
    setMmcCoverOpen(false);
    return true;
}

void Omap1710::unmountMmc() {
    impl->mmc.unmount();
    setMmcCoverOpen(true);
}

void Omap1710::setMmcWriteProtect(bool enabled) { impl->mmc.setWriteProtect(enabled); }

void Omap1710::setMmcCoverOpen(bool open) {
    impl->setGpioInput(mmcCoverGpio, open);
    impl->tick();
}

UsbDevicePort Omap1710::usbPort() { return impl->usb.port(); }

void Omap1710::setUsbCable(bool connected) {
    if (impl->usbCable == connected) return;
    impl->usbCable = connected;
    auto& tahvo = impl->cbus[1];
    tahvo[2] = (tahvo[2] & ~1) | connected;
    tahvo[1] |= 1;
    impl->updateCbusIrq();
    impl->updateUsb();
    impl->tick();
}

void Omap1710::setBatteryLevel(unsigned percent) {
    impl->batteryVoltageAdc = batteryAdc(percent);
    impl->batteryLevelSet = true;
}

void Omap1710::setPowerButton(bool pressed) {
    auto& retu = impl->cbus[0];
    constexpr uint16_t powerReleased = 1u << 5;
    const bool alreadyPressed = !(retu[0x16] & powerReleased);
    if (alreadyPressed == pressed) return;
    retu[0x16] = (retu[0x16] & ~powerReleased) | (pressed ? 0 : powerReleased);
    retu[1] |= 1;
    impl->updateCbusIrq();
    impl->tick();
}

bool Omap1710::poweredOff() const { return impl->poweredOff; }

void Omap1710::setHeadphones(bool inserted) {
    constexpr unsigned headphoneGpio = 14;
    impl->setGpioInput(headphoneGpio, !inserted);
    impl->tick();
}

void Omap1710::setChargerConnected(bool connected) {
    if (impl->charger == connected) return;
    impl->charger = connected;
    auto& retu = impl->cbus[0];
    constexpr uint16_t chargerStatus = 1u << 12;
    retu[0x16] = (retu[0x16] & ~chargerStatus) | (connected ? chargerStatus : 0);
    retu[1] |= 1u << 1;
    impl->updateCbusIrq();
    impl->tick();
}

void Omap1710::updateUsbIrqs() {
    impl->updateUsbIrqs();
    impl->updateIrq();
}

void Omap1710::setConsole(const SerialHostHooks& hooks) {
    impl->console = hooks;
    impl->uart[consoleUart].arm(impl->cycle, true, hooks.pending && hooks.pending(hooks.context));
    impl->nextEvent = impl->nextDeadline();
}
bool Omap1710::setBluetooth(const std::string& path, std::string& error) {
    const bool configured = impl->bluetooth.configure(path, error);
    impl->tick();
    return configured;
}

std::string Omap1710::bluetoothStatus() const { return impl->bluetooth.status(); }

bool Omap1710::setWifiNetwork(bool enabled) {
    const bool configured = impl->wifi.setNetwork(enabled);
    impl->tick();
    return configured;
}

void Omap1710::setAudioQueue(AudioQueue* queue) { impl->dsp.output = queue; }

void Omap1710::setAudioInput(const AudioInputSource* source) {
    auto& dsp = impl->dsp;
    if (dsp.input.disarm) dsp.input.disarm(dsp.input.context);
    dsp.input = source ? *source : AudioInputSource{};
}

void Omap1710::setMicrophoneFence(bool fenced) {
    auto& dsp = impl->dsp;
    dsp.microphoneFenced = fenced;
    if (dsp.input.fence) dsp.input.fence(dsp.input.context, fenced);
}

AudioInputDemand Omap1710::audioInputDemand() const { return impl->dsp.inputDemand(); }

void Omap1710::setUnsupportedAccess(UnsupportedAccess callback, void* context) {
    impl->unsupported = callback;
    impl->traceContext = context;
}
const uint16_t* Omap1710::displayPixels() const { return impl->display.pixels.data(); }
unsigned Omap1710::displayUpdates() const { return impl->display.frames; }
bool Omap1710::displayOn() const { return !impl->poweredOff && impl->panelAwake && impl->panelEnabled; }
void Omap1710::setTouch(unsigned adcX, unsigned adcY, bool pressed) {
    impl->touchX = std::min(adcX, 4095u);
    impl->touchY = std::min(adcY, 4095u);
    if (pressed && !impl->touchPressed) impl->touchPressureHigh = false;
    impl->touchPressed = pressed;
    impl->setGpioInput(penIrqGpio, !pressed || !impl->penIrqEnabled);
    impl->tick();
}
void Omap1710::setKey(unsigned column, unsigned row, bool pressed) {
    if (column >= 8 || row >= 8) return;
    if (pressed) impl->keyRows[column] |= 1u << row;
    else impl->keyRows[column] &= ~(1u << row);
    impl->tick();
}

void Omap1710::runUntil(uint64_t end) {
    auto& board = *impl;
    const auto view = cpuStepView(cpu());
#if defined(__aarch64__) && defined(__ANDROID__)
    constexpr bool countOnlyDefault = true;
#else
    constexpr bool countOnlyDefault = false;
#endif
    const char* countOnlyFastOption = std::getenv("FROND_NOKIA770_FAST_COUNT_ONLY");
    const bool countOnlyFast = countOnlyFastOption ? std::strcmp(countOnlyFastOption, "1") == 0 : countOnlyDefault;
    static const bool useMixed = [] {
        const char* value = std::getenv("FROND_NOKIA770_JIT_MIXED");
        return value && std::strcmp(value, "1") == 0;
    }();
    if (board.fastBlocks && useMixed && !board.mixed) board.mixed = std::make_unique<Arm926MixedState>();
    const char* skip = std::getenv("FROND_DELAY_SKIP");
    const uint32_t delayPc = skip && std::strcmp(skip, "0") == 0 ? UINT32_MAX : kernelDelayPc;
    while (board.cycle < end) {
        const uint64_t until = std::min(end, board.nextEvent);
        const uint32_t budget = std::clamp<uint64_t>(until > board.cycle ? until - board.cycle : 0, 1, 65536);
        if (board.poweredOff || *view.waiting) {
            const auto idle = until > board.cycle ? until - board.cycle : 1;
            board.idleCycles += idle;
            board.cycle += idle;
            board.tick();
            continue;
        }
        uint32_t consumed = 0;
        if (budget > 1 && !cpuStepInterruptDue(view)) {
            uint32_t executed;
            const uint32_t pc = view.regs[15];
            if (pc == kernelDmaInvalidatePc || pc == kernelDmaCleanPc)
                consumed = cpuArm926RunDmaCacheLoop(cpu(), budget, pc == kernelDmaCleanPc);
            if (consumed) {
                executed = consumed;
            } else if (board.fastBlocks && board.mixed) {
                consumed = cpuArm926RunMixed(cpu(), *board.mixed, budget, checkExactWord, nullptr, executed,
                                            delayPc, kernelBlankCheckPc);
            } else if (board.fastBlocks) {
                consumed = cpuArm926RunBlocks(cpu(), budget);
                executed = consumed;
                if (!consumed)
                    consumed = cpuArm926RunExactCount(cpu(), std::min(8u, budget), checkExactWord, nullptr, executed);
            } else if (board.fast && countOnlyFast) {
                consumed = cpuArm926RunBoardFastCount(cpu(), budget, checkExactWord, nullptr, executed,
                                                       delayPc, kernelBlankCheckPc);
            } else if (board.fast) {
                ArmExactRun run{};
                consumed = cpuArm926RunBoardFast(cpu(), budget, checkExactWord, nullptr, &run, delayPc, kernelBlankCheckPc);
                executed = run.count;
            } else {
                consumed = cpuArm926RunExactCount(cpu(), budget, checkExactWord, nullptr, executed, delayPc,
                                                  kernelBlankCheckPc);
            }
            board.instructions += executed;
        }
        if (!consumed) {
            consumed = cpuCycle<ARM_MEMORY_SYSTEM_ARM926EJS, false>(cpu(), 1);
            ++board.instructions;
        }
        board.cycle += std::max(consumed, 1u);
        // I/O can change deadlines or IRQs. RAM-only slices keep the existing schedule.
        if (board.ioAccessed || board.cycle >= board.nextEvent) board.tick();
        else if (*view.waiting && (board.irq || board.fiq)) cpuArm920EndWait(cpu());
    }
}

Omap1710::Counts Omap1710::counts() const {
    return {impl->cycle, impl->instructions, impl->idleCycles};
}

#include "omap1710_snapshot.ipp"
