#include "soc_OMAP2420.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "CPU.h"
#include "CardBacking.h"
#include "HostUartPort.h"
#include "RAM.h"
#include "sdcard.h"
#include "omap1710_bluetooth.h"
#include "omap1710_dsp.h"
#include "omap1710_mmc.h"
#include "omap1710_wifi.h"
#include "omap1_peripherals.h"
#include "omap2420_audio.h"
#include "omap2420_camera.h"
#include "omap2420_display.h"
#include "omap2420_input.h"
#include "omap2420_mcspi.h"
#include "omap2420_peripherals.h"
#include "omap2420_power.h"
#include "omap_onenand.h"
#include "nokia_e90_dsp_bridge.h"
#include "nokia_e90_io.h"
#include "nokia_e90_secure.h"
#include "patch_dispatch.h"
#include "pxa270_OHCI.h"
#include "system_state.h"
#include "tusb6010.h"
#include "../../common/ir/Sir.h"

extern bool cpuArm1136BusPages();
extern void cpuArm1136BusRemap(ArmCpu*);
extern thread_local const uint8_t* (*arm1136ReadBusPage)(ArmCpu*, uint32_t);

namespace {
using omap1::readWrite;
#include "soc_OMAP1510_uart.ipp"

constexpr uint32_t kernelDelayPc = 0xc010a940;  // Diablo __delay on RX-34 and RX-44.
constexpr uint32_t tagsAddress = 0x80000100, sramAddress = 0x40200000, sramSize = 0xa0000;
constexpr uint32_t controlBase = 0x48000000, counterBase = 0x48004000, prcmBase = 0x48008000;
constexpr uint32_t gpioBase = 0x48018000, dmaBase = 0x48056000, intcBase = 0x480fe000;
constexpr uint32_t dspRamBase = 0x58000000, dspIpiBase = 0x59000000, dspMmuBase = 0x5a000000,
                   ivaMailboxBase = 0x5c060000, ivaMmuBase = 0x5d000000;
constexpr uint32_t stiBase = 0x48068000, stiChannels = 0x54000000;
constexpr uint32_t sdrcBase = 0x68009000, gpmcBase = 0x6800a000;
constexpr uint32_t mmcBase = 0x4809c000, mmcData = mmcBase + 0x20;
constexpr uint32_t wifiSpi = 0x4809a000, wifiTx = wifiSpi + 0x38, wifiRx = wifiSpi + 0x3c;
constexpr unsigned wifiDmaTx = 43, wifiDmaRx = 44, wifiPower = 97, wifiIrq = 87, wifiSelect = 37;
constexpr unsigned btWake = 61, btHostWake = 98, btReset = 92, btUart = 1, fmPower = 93;
constexpr unsigned gpsReset = 12, gpsWake = 95, cameraReset = 53;
constexpr unsigned cameraOpen = 95, cameraTurn = 12, headphoneDetect = 107;
constexpr std::array<uint8_t, 6> btAddress(Omap2420::Model model) {
    return {uint8_t(model == Omap2420::Model::n810 ? 0x44 : 0x34), 0x08, 0x00, 0, 0, 0x02};
}
constexpr uint64_t radioNs(uint64_t cycles) {
    return cycles / 33 * 100 + cycles % 33 * 100 / 33;
}
constexpr uint64_t radioCycles(uint64_t ns) {
    return ns / 100 * 33 + (ns % 100 * 33 + 99) / 100;
}
constexpr unsigned mmcDmaTx = 61, mmcDmaRx = 62, n800BatteryCover = 110;
constexpr std::array<unsigned, 6> usbDmaRequests{2, 3, 14, 15, 16, 64};
constexpr unsigned cbusBank = 2, cbusSelect = 0, cbusData = 1, cbusClock = 2;
constexpr unsigned retuBank = 3, retuPin = 12, tahvoPin = 15;
constexpr uint32_t systemHz = 12000000, lowHz = 32768;
constexpr std::array<uint32_t, 3> uartBases{0x4806a000, 0x4806c000, 0x4806e000};
constexpr std::array<uint32_t, 12> timerBases{
    0x48028000, 0x4802a000, 0x48078000, 0x4807a000, 0x4807c000, 0x4807e000,
    0x48080000, 0x48082000, 0x48084000, 0x48086000, 0x48088000, 0x4808a000};

struct TagData {
    std::vector<uint8_t> bytes;

    void word(uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes.push_back(value >> (8 * i));
    }
    void text(const std::string& value, size_t count) {
        if (value.size() >= count) throw std::invalid_argument("OMAP2420 boot string is too long");
        bytes.insert(bytes.end(), value.begin(), value.end());
        bytes.resize(bytes.size() + count - value.size());
    }
    void append(const TagData& data) { bytes.insert(bytes.end(), data.bytes.begin(), data.bytes.end()); }
    void add(uint32_t tag, const TagData& data) {
        word(2 + data.bytes.size() / 4);
        word(tag);
        append(data);
    }
};

TagData bootTags(Omap2420::Model model, const std::vector<Omap2420::Partition>& partitions,
                 const std::string& commandLine, unsigned consoleUart) {
    TagData tags, header, memory, command, board;
    header.word(1); header.word(4096); header.word(0x1f03);
    tags.add(0x54410001, header);
    memory.word(Omap2420::ramSize); memory.word(Omap2420::ramBase);
    tags.add(0x54410002, memory);
    command.text(commandLine, (commandLine.size() + 4) & ~size_t(3));
    tags.add(0x54410009, command);

    board.word(0x00044f07); board.word(5);                       // UARTs
    board.word(0x00084f03); board.word(consoleUart + 1); board.word(115200);
    const auto address = btAddress(model);
    board.word(0x000c4e01);
    board.word(1 | (btWake << 8) | (btHostWake << 16) | (btReset << 24));
    board.word((btUart + 1) | (address[0] << 8) | (address[1] << 16) | (uint32_t(address[2]) << 24));
    board.word(address[3] | (address[4] << 8) | (address[5] << 16) | (2u << 24));
    board.word(0x00084e02); board.word((wifiPower << 16) | 0x25);
    board.word(wifiIrq | (wifiSelect << 16));
    if (model == Omap2420::Model::n800) {
        board.word(0x00044f10); board.word(fmPower);
        board.word(0x00144f06); board.text("cam_act", 12);
        board.word(cameraOpen | (0x20u << 16)); board.word(0);
        board.word(0x00144f06); board.text("cam_turn", 12);
        board.word(cameraTurn | (0x21u << 16)); board.word(0);
        board.word(0x00144f06);
        board.text("bat_cover", 12);
        board.word(n800BatteryCover | (1u << 16));              // Active-low switch.
        board.word(0);
    }
    board.word(0x00144f06); board.text("headphone", 12);
    board.word(headphoneDetect | (0x11u << 16)); board.word(0);
    board.word(0x00084e03); board.word(66 | (65u << 16)); board.word(64);
    board.word(0x00044e04); board.word(108 | (111u << 16));
    board.word(0x000c4f80); board.text("pwr_key", 12);
    board.word(0x00184f82);
    board.text("product", 12);
    board.text(model == Omap2420::Model::n800 ? "RX-34" : "RX-44", 12);
    board.word(0x00184f82);
    board.text("hw-build", 12);
    board.text(model == Omap2420::Model::n800 ? "1601" : "0902", 12);
    board.word(0x00244f05);                                    // LCD panel and external controller
    board.text(model == Omap2420::Model::n800 ? "lph8923" : "ls041y3", 16);
    board.text("blizzard", 16);
    board.word(0x0018ffff);

    if (model == Omap2420::Model::n810) {
        board.word(0x00144f06); board.text("gps_reset", 12);
        board.word(gpsReset | (0x22u << 16)); board.word(0);
        board.word(0x00144f06); board.text("gps_wakeup", 12);
        board.word(gpsWake | (0x22u << 16)); board.word(0);
        board.word(0x00144f06); board.text("slide", 12);
        board.word(110 | (1u << 16)); board.word(0);
        board.word(0x00144f06); board.text("kb_lock", 12);
        board.word(102 | (1u << 16)); board.word(0);
    }

    for (const auto& partition : partitions) {
        board.word(0x001c4f0b);
        board.text(partition.name, 16);
        board.word(partition.size); board.word(partition.offset); board.word(partition.mask);
    }
    if (board.bytes.size() > 1024) throw std::invalid_argument("OMAP2420 board tags exceed the kernel limit");
    tags.add(0x414f4d50, board);
    tags.word(0); tags.word(0);
    return tags;
}
}  // namespace

struct Omap2420::Impl {
    std::unique_ptr<ArmMem, decltype(&std::free)> mem{memInit(), std::free};
    omap1::BoardMemory dram{ramSize}, sram{sramSize}, dspRam{Omap1710Dsp::ramSize};
    std::unique_ptr<ArmRam, decltype(&std::free)> mainRam{nullptr, std::free}, internalRam{nullptr, std::free};
    std::unique_ptr<ArmRam, decltype(&std::free)> dspMemory{nullptr, std::free};
    std::unique_ptr<SystemState, decltype(&std::free)> state{createSystemState(), std::free};
    std::unique_ptr<PatchDispatch, decltype(&destroyPatchDispatch)> patches{initPatchDispatch(), destroyPatchDispatch};
    std::unique_ptr<ArmCpu, decltype(&cpuArm920Destroy)> core{nullptr, cpuArm920Destroy};
    std::unique_ptr<OmapOneNand> flash;
    std::array<OmapUart, 3> uart{OmapUart{cpuHz}, OmapUart{cpuHz}, OmapUart{cpuHz}};
    std::array<Omap2420I2c, 2> i2c{Omap2420I2c{true}, Omap2420I2c{}};
    Omap1710Dsp dsp{dspRam.data.buffer, dram.data.buffer, ramBase, ramSize, cpuHz, Omap1710Dsp::Gateway::diablo};
    Omap2420DspMailbox dspMailbox{dsp};
    Omap2420Eac eac;
    NokiaN810Aic33 aic33;
    bool aicReset = false;
    std::array<uint32_t, 0x54 / 4> dspIpi{};
    std::array<uint32_t, 3> ivaIdle{};
    struct Slot {
        std::shared_ptr<CardBacking> backing;
        std::unique_ptr<VSD, decltype(&std::free)> card{nullptr, std::free};
        bool powered = false;
    };
    std::array<Slot, 2> storage;
    Omap1710Mmc mmc;
    NokiaN8x0Cbus cbus{cpuHz};
    NokiaN8x0Tmp105 temperature;
    NokiaN810Tsl2563 light;
    NokiaN800Tea5761 fm;
    Omap2420FmSource fmSource;
    uint64_t fmAudioAt = UINT64_MAX, fmLastCommit = 0;
    NokiaN810SerialGps gps;
    SerialHostHooks gpsPeer{&gps, [](void* context) { return static_cast<NokiaN810SerialGps*>(context)->read(); },
                            nullptr, [](void* context) { return static_cast<NokiaN810SerialGps*>(context)->pending(); }};
    NokiaH4Radio bluetooth;
    Cx3110x wifi;
    bool wifiSelected = false;
    uint64_t wifiNow = 0;
    const unsigned consoleUart;
    SerialHostHooks bluetoothPeer{this,
        [](void* context) { return static_cast<Impl*>(context)->bluetooth.read(); },
        [](uint_fast16_t byte, void* context) {
            auto& self = *static_cast<Impl*>(context);
            self.bluetooth.write(byte, self.cycle);
        },
        [](void* context) { return static_cast<Impl*>(context)->bluetooth.pending(); }};
    NokiaN8x0Tcm825x cameraSensor;
    Omap2420Camera camera{cameraSensor, cpuHz};
    Tusb6010 usb;
    omap2420::Interrupts intc;
    std::array<omap2420::Timer, 12> timers;
    std::array<omap2420::Gpio, 4> gpio;
    std::array<uint32_t, 1024> prcm{}, systemControl{};
    std::array<uint32_t, 16> vrfb{};
    std::array<uint32_t, 9> mbxTranslation{};
    std::array<uint32_t, 64> sdrc{}, sti{};
    std::array<uint32_t, 128> gpmc{};
    std::array<omap2420::McSpi, 2> spi{omap2420::McSpi{4}, omap2420::McSpi{2}};
    const bool n810;
    std::unique_ptr<NokiaE90Io> e90;
    NokiaE90DspBridge e90Dsp{dsp, cpuHz};
    Omap2420Display display;
    NokiaN8x0Input input;
    bool touchReset = false;
    uint32_t clockSlice = 512;
    bool exactOptimisations = false;
    bool fast = false;
    bool skipDelay = true;
    std::array<uint32_t, 800> dma{};
    std::array<uint64_t, 32> mmcDmaAt{};
    uint32_t pendingMmcDma = 0;
    SerialHostHooks serial{};
    UnsupportedAccess unsupported = nullptr;
    // Answers the E90's secure calls. Follows from the core, so a save doesn't need it.
    const nokiaE90Secure::Core* e90Secure = nullptr;
    void* traceContext = nullptr;
    uint64_t cycle = 0, idle = 0;
    bool irq = false, fiq = false;

    Impl(Model model, const std::vector<uint8_t>& kernel, std::vector<uint8_t> oneNand,
         const std::vector<Partition>& partitions, const std::string& commandLine, std::vector<uint8_t> otp,
         const SymbianCore* symbianCore = nullptr)
        : bluetooth(cpuHz, model == Model::n810 ? "Nokia N810" : "Nokia N800", btAddress(model),
                    NokiaH4Radio::Firmware::csr),
          consoleUart(commandLine.find("console=ttyS1") != std::string::npos ? 2 : 0),
          cameraSensor(model == Model::n810), n810(model == Model::n810),
          display(n810), input(n810) {
        const char* skip = std::getenv("FROND_DELAY_SKIP");
        skipDelay = !skip || std::strcmp(skip, "0") != 0;
        spi[0].attach(0, {&input,
                          [](void* device, bool selected) { static_cast<NokiaN8x0Input*>(device)->spiSelect(selected); },
                          [](void* device, uint32_t word, unsigned bits, bool) {
                              return static_cast<NokiaN8x0Input*>(device)->spiTransfer(word, bits);
                          }});
        spi[0].attach(1, {&display,
                          [](void* device, bool selected) { static_cast<Omap2420Display*>(device)->selectPanel(selected); },
                          [](void* device, uint32_t word, unsigned bits, bool read) {
                              return static_cast<Omap2420Display*>(device)->exchangePanel(word, bits, read);
                          }});
        spi[1].attach(0, {this,
                          [](void* context, bool select) {
                              auto& self = *static_cast<Impl*>(context);
                              self.wifiSelected = select;
                              self.refreshWifiPins(self.wifiNow);
                          },
                          [](void* context, uint32_t word, unsigned bits, bool) -> uint32_t {
                              auto& self = *static_cast<Impl*>(context);
                              return bits == 16 ? self.wifi.transfer(word) : 0;
                          }});
        i2c[0].attachKeyboard(input.keyboard());
        i2c[0].attachCamera(&cameraSensor);
        i2c[0].attachTemperature(&temperature);
        if (n810) {
            i2c[0].attachCodec(&aic33);
            i2c[1].attachLight(&light);
        } else {
            i2c[1].attachRadio(&fm);
        }
        gpio[headphoneDetect / 32].set(headphoneDetect % 32, true);
        if (n810) gpio[3].set(102 % 32, true);                  // Lock switch released.
        else gpio[cameraTurn / 32].set(cameraTurn % 32, true);
        updateInput(0);
        updateSensors();
        updateStorage();
        const auto tags = bootTags(model, partitions, commandLine, consoleUart);
        if (kernel.empty() || kernel.size() > (symbianCore ? ramBase + ramSize - symbianLoad : 4u * 1024 * 1024))
            throw std::invalid_argument("invalid OMAP2420 kernel size");
        if (!symbianCore && tags.bytes.size() > kernelAddress - tagsAddress)
            throw std::invalid_argument("OMAP2420 tags overlap the kernel");
        if (symbianCore) {
            // The SSI version field is provisional.
            e90 = std::make_unique<NokiaE90Io>(*mem, 0x10000fff);
            e90->setModemPower(true, 0);
            e90->setSim(symbianCore->sim);
            spi[0].attach(2, {&e90->innerPanel(),
                              [](void* device, bool selected) { static_cast<Omap2420Display*>(device)->selectPanel(selected); },
                              [](void* device, uint32_t word, unsigned bits, bool read) {
                                  return static_cast<Omap2420Display*>(device)->exchangePanel(word, bits, read);
                              }});
        }
        if (!oneNand.empty()) flash = std::make_unique<OmapOneNand>(std::move(oneNand), std::move(otp));

        if (e90 && flash) enableFlashIrq();

        mainRam.reset(ramInit(mem.get(), nullptr, ramBase, ramSize, &dram.data, true));
        internalRam.reset(ramInit(mem.get(), nullptr, sramAddress, sramSize, &sram.data, false));
        dspMemory.reset(ramInit(mem.get(), nullptr, dspRamBase, Omap1710Dsp::ramSize, &dspRam.data, false));
        if (!mainRam || !internalRam || !dspMemory ||
            !memRegionAdd(mem.get(), dspIpiBase, 0x1000, accessBus, this) ||
            !memRegionAdd(mem.get(), dspMmuBase, 0x1000, accessBus, this) ||
            !memRegionAdd(mem.get(), 0, 0x40000000, accessBus, this) ||
            !memRegionAdd(mem.get(), controlBase, 0x100000, accessBus, this) ||
            !memRegionAdd(mem.get(), stiChannels, 0x10000, accessStiChannel, this) ||
            (symbianCore && !memRegionAdd(mem.get(), 0x50000000, 0x10000, accessBus, this)) ||
            (symbianCore && !memRegionAdd(mem.get(), ivaMailboxBase, 0x11000, accessBus, this)) ||
            (symbianCore && !memRegionAdd(mem.get(), ivaMmuBase, 0x1000, accessBus, this)) ||
            (symbianCore && !memRegionAdd(mem.get(), 0x70000000, 0x10000000, accessVrfb, this)) ||
            !memRegionAdd(mem.get(), 0x68000000, 0x20000, accessBus, this))
            throw std::runtime_error("could not map OMAP2420 memory");
        ramSetNoFramebuffer(mainRam.get());
        ramSetNoFramebuffer(internalRam.get());
        ramSetNoFramebuffer(dspMemory.get());
        if (symbianCore) {
            std::memcpy(dram.data.buffer + symbianLoad - ramBase, kernel.data(), kernel.size());
            // The records keep the places the stock loader gives them.
            constexpr uint32_t certificatesAddress = ramBase + 0xf0000, protectedAppsAddress = ramBase + 0xf1000;
            const auto& certificates = symbianCore->certificates;
            const auto& apps = symbianCore->protectedApps;
            if (certificates.size() > certificatesMax || apps.size() > protectedAppsMax)
                throw std::invalid_argument("invalid E90 boot record size");
            std::copy(certificates.begin(), certificates.end(), dram.data.buffer + certificatesAddress - ramBase);
            std::copy(apps.begin(), apps.end(), dram.data.buffer + protectedAppsAddress - ramBase);
        } else {
            std::memcpy(dram.data.buffer + tagsAddress - ramBase, tags.bytes.data(), tags.bytes.size());
            std::memcpy(dram.data.buffer + kernelAddress - ramBase, kernel.data(), kernel.size());
        }

        prcm[0] = 0x10;
        prcm[0x60 / 4] = 1u << 6;                               // SYS_CLK = 12 MHz.
        prcm[0x140 / 4] = 2;
        prcm[0x240 / 4] = 6 | (1u << 5) | (6u << 8) | (11u << 12) | (3u << 20) | (6u << 25);
        prcm[0x340 / 4] = 12;
        prcm[0x500 / 4] = 0xff;
        prcm[0x540 / 4] = (3u << 23) | (55u << 12) | (1u << 8);
        prcm[0x544 / 4] = 2;                                    // DPLL x2 gives a 660 MHz core clock.
        prcm[0x840 / 4] = 3 | (2u << 5) | (4u << 8);
        sdrc[0] = 0x20;
        sdrc[0x14 / 4] = 1;
        sdrc[0x64 / 4] = sdrc[0x6c / 4] = 4;
        gpmc[0] = 0x20;
        gpmc[0x14 / 4] = 1;
        gpmc[0x54 / 4] = 1;
        gpmc[0x78 / 4] = symbianCore ? 0x0f48 : 0x0f44;  // CS0 at 0x08000000 on the E90.
        updateUsbPins();
        uart[consoleUart].setModem(hostUartCts | hostUartDsr | hostUartDcd);

        core.reset(cpuInit(symbianCore ? symbianLoad + 0x200 : kernelAddress, mem.get(), ARM_MEMORY_SYSTEM_MMU, false, false, -1, 0x4107b362,
                           0x1d192992, patches.get(), nullptr, state.get(), ArmCpuModel::arm1136jfs,
                           false, CpuDelayProfile::common, false));
        if (!core) throw std::runtime_error("could not initialise ARM1136");
        patchDispatchSetCpu(patches.get(), core.get());
        cpuArm920EnableWait(core.get());
        cpuSetAbortLogLimit(core.get(), true);
        if (symbianCore) {
            e90Secure = nokiaE90Secure::knownCore(kernel);
            if (e90Secure) cpuArm1136SetCallStop(core.get(), e90Secure->gateway);
            return;  // The core's bootstrap takes no register arguments.
        }
        cpuSetReg(core.get(), 0, 0);
        cpuSetReg(core.get(), 1, model == Model::n800 ? 1271 : 1548);
        cpuSetReg(core.get(), 2, tagsAddress);
    }

    // The E90's direct boot needs OneNAND completion interrupts on GPIO26.
    void enableFlashIrq() {
        uint16_t config = 0;
        flash->access(0x1e442, 2, false, &config);
        config |= 0x20;
        flash->access(0x1e442, 2, true, &config);
    }

    uint32_t timerSource(unsigned n) const {
        const unsigned select = n == 0 ? prcm[0x440 / 4] : prcm[0x244 / 4] >> (2 * n);
        switch (select & 3) {
            case 0: return lowHz;
            case 1: return systemHz;
            default: return 0;  // No external timer clock.
        }
    }

    const SerialHostHooks* uartPeer(unsigned index) const {
        if (index == btUart) return &bluetoothPeer;
        if (index == 0 && gps.enabled()) return &gpsPeer;
        if (index == consoleUart) return &serial;
        return nullptr;
    }

    void armUart(unsigned index, uint64_t now) {
        auto& port = uart[index];
        if (index == btUart) {
            port.setModem(bluetooth.clearToSend(port.rts(), gpioOutput(btWake)) ? hostUartCts : 0);
        } else if (index == consoleUart) {
            port.setModem(hostUartCts | hostUartDsr | hostUartDcd);
        }
        const auto* peer = uartPeer(index);
        port.arm(now, true, peer && peer->pending && peer->pending(peer->context));
    }

    void refreshWifiPins(uint64_t now) {
        wifi.setPins(gpioOutput(wifiPower), wifiSelected, radioNs(now));
        gpio[wifiIrq / 32].set(wifiIrq % 32, wifi.irq());
    }

    void updateBluetoothWake(uint64_t now) {
        gpio[btHostWake / 32].set(btHostWake % 32, bluetooth.pending());
        armUart(btUart, now);
    }

    void updateRadioPins(uint64_t now) {
        refreshWifiPins(now);
        bluetooth.setReset(gpioOutput(btReset));
        updateBluetoothWake(now);
        if (!n810) fm.setPower(gpioOutput(fmPower));
    }

    void updateFmAudio(uint64_t now) {
        constexpr unsigned blockMs = 10, framesPerBlock = 441;
        if (!fm.audioEnabled() || !dsp.output) {
            fmAudioAt = UINT64_MAX;
            return;
        }
        if (fmAudioAt == UINT64_MAX) {
            fmAudioAt = now + (cpuHz / 1000) * blockMs;
            fmLastCommit = audioQueueAccounting(dsp.output).committed;
            return;
        }
        if (now < fmAudioAt) return;
        fmAudioAt += (cpuHz / 1000) * blockMs;
        const auto committed = audioQueueAccounting(dsp.output).committed;
        if (committed != fmLastCommit) {
            // A DSP block already supplies audio for this interval.
            fmLastCommit = committed;
            return;
        }
        fmLastCommit += framesPerBlock;
        for (unsigned i = 0; i < framesPerBlock; ++i) {
            uint32_t sample = fmSource.readStereo(fmSource.context);
            if (fm.mono()) {
                const uint16_t average = (int16_t(sample) + int16_t(sample >> 16)) / 2;
                sample = average | (uint32_t(average) << 16);
            }
            audioQueuePush(dsp.output, sample);
        }
        audioQueueMark(dsp.output, radioNs(now));
    }

    void updateSensors() {
        gpio[3].set(125 % 32, temperature.level());
        if (n810) gpio[0].set(8, !light.irq());
    }

    void updateUsbPins() {
        usb.setPowered(gpioOutput(0));
        gpio[1].set(26, !usb.irq());
    }

    bool gpioOutput(unsigned index) const {
        const auto& bank = gpio[index / 32];
        const unsigned pin = index % 32;
        return !(bank.oe & (1u << pin)) && bank.out(pin);
    }

    void updateStorage() {
        auto& power = i2c[0].power();
        for (unsigned slot = 0; slot < storage.size(); ++slot) {
            const bool powered = n810 && slot == 1 ? gpioOutput(23) && gpioOutput(9) : power.slotPowered(slot);
            auto& socket = storage[slot];
            if (!powered && socket.powered && socket.card) vsdPowerOff(socket.card.get());
            socket.powered = powered;
        }
        const auto& socket = storage[gpioOutput(96) ? 1 : 0];
        mmc.selectCard(socket.card.get(), socket.powered);
    }

    void updateCbus(uint64_t now) {
        auto& pins = gpio[cbusBank];
        cbus.advance(now / cpuHz);
        cbus.advanceAdc(now);
        cbus.pins(pins.out(cbusClock), pins.out(cbusSelect), pins.out(cbusData), now);
        pins.set(cbusData, cbus.data());
        gpio[retuBank].set(retuPin, cbus.retuIrq());
        gpio[retuBank].set(tahvoPin, cbus.tahvoIrq());
    }

    void updateInput(uint64_t now) {
        const unsigned resetGpio = n810 ? 94 : 118;
        const auto& resetBank = gpio[resetGpio / 32];
        const unsigned resetPin = resetGpio % 32;
        const bool reset = !(resetBank.oe & (1u << resetPin)) && resetBank.out(resetPin) != n810;
        if (reset && !touchReset) input.resetTouch();
        touchReset = reset;
        input.advance(now);
        gpio[3].set((n810 ? 106 : 103) % 32, !input.touchIrq());
        gpio[3].set(109 % 32, !input.keyIrq());
    }

    void updateCameraPower(uint64_t now) {
        camera.setPowered(gpioOutput(cameraReset) && cbus.cameraPowered() && i2c[0].power().cameraPowered(), now);
    }

    static bool writeCameraDma(void* context, uint32_t address, size_t size, uint8_t* data) {
        if (address - ramBase >= ramSize || size > ramSize - (address - ramBase)) return false;
        auto* memory = static_cast<ArmMem*>(context);
        std::array<uint64_t, 8> burst;
        while (size) {
            unsigned amount = 64;
            while (size < amount || (address & (amount - 1))) amount /= 2;
            std::memcpy(burst.data(), data, amount);
            if (!memAccess(memory, address, amount, true, burst.data())) return false;
            address += amount;
            data += amount;
            size -= amount;
        }
        return true;
    }

    void updateInterrupts() {
        auto& controller = e90 ? e90->interrupts() : intc;
        if (e90) {
            spi[0].clockReceive();
            controller.set(65, spi[0].irq());
            controller.set(26, e90Dsp.irq());
            if (flash) e90->setFlashIrq(flash->irq());
        } else {
            intc.set(7, i2c[0].power().irq());
            intc.set(24, camera.irq());
            intc.set(25, display.irq());
            intc.set(26, dspMailbox.irq());
            for (unsigned i = 0; i < spi.size(); ++i) intc.set(65 + i, spi[i].irq());
            for (unsigned i = 0; i < gpio.size(); ++i) intc.set(29 + i, gpio[i].irq());
            for (unsigned i = 0; i < i2c.size(); ++i) intc.set(56 + i, i2c[i].irq());
            for (unsigned i = 0; i < uart.size(); ++i) intc.set(72 + i, uart[i].irq());
            intc.set(83, mmc.irqPending());
        }
        for (unsigned i = 0; i < timers.size(); ++i) controller.set(37 + i, timers[i].irq());
        for (unsigned i = 0; i < 4; ++i) controller.set(12 + i, (dma[2 + i] & dma[6 + i]) != 0);
        controller.select();
        const bool nextIrq = e90 ? e90->irq() : intc.signal(0);
        if (nextIrq != irq) cpuIrq(core.get(), false, irq = nextIrq);
        const bool nextFiq = e90 ? e90->fiq() : intc.signal(1);
        if (nextFiq != fiq) cpuIrq(core.get(), true, fiq = nextFiq);
        if (irq || fiq) cpuArm920EndWait(core.get());
    }

    void tick(uint64_t now) {
        for (auto pending = pendingMmcDma; pending; pending &= pending - 1) {
            const unsigned channel = __builtin_ctz(pending);
            if (now >= mmcDmaAt[channel]) {
                pendingMmcDma &= ~(1u << channel);
                runDma(channel, (0x80 + channel * 0x60) / 4);
            }
        }
        if (usb.tickHost(now)) resumeUsbDma();
        updateUsbPins();
        if (flash) gpio[0].set(26, flash->irq());
        for (unsigned i = 0; i < timers.size(); ++i) timers[i].advance(now, cpuHz, timerSource(i));
        if (e90) {
            e90->advance(now);
            e90Dsp.tick(now);
            updateInterrupts();
            return;
        }
        if (now >= bluetooth.deadline()) {
            bluetooth.poll(now);
            updateBluetoothWake(now);
        }
        if (const auto ns = radioNs(now); ns >= wifi.deadlineNs()) {
            wifi.tick(ns);
            gpio[wifiIrq / 32].set(wifiIrq % 32, wifi.irq());
        }
        if (gps.enabled()) {
            gps.tick(now / cpuHz);
            armUart(0, now);
        }
        for (unsigned i = 0; i < uart.size(); ++i) {
            if (now < uart[i].deadline()) continue;
            uart[i].tick(now, true, uartPeer(i));
            if (i == btUart) updateBluetoothWake(now);
        }
        display.tick(now);
        if (now >= camera.deadline()) camera.tick(now, writeCameraDma, mem.get());
        if (now >= dsp.deadline()) dsp.tick(now);
        if (!n810) updateFmAudio(now);
        updateInput(now);
        updateCbus(now);
        updateInterrupts();
    }

    uint64_t nextEvent() const {
        uint64_t event = std::min((cycle / cpuHz + 1) * cpuHz, usb.hostDeadline());
        for (unsigned i = 0; i < timers.size(); ++i)
            event = std::min(event, timers[i].deadline(cpuHz, timerSource(i)));
        for (auto pending = pendingMmcDma; pending; pending &= pending - 1)
            event = std::min(event, mmcDmaAt[__builtin_ctz(pending)]);
        if (e90) return std::min({event, e90->deadline(), e90Dsp.deadline()});
        for (const auto& port : uart) event = std::min(event, port.deadline());
        if (const auto wifiNs = wifi.deadlineNs(); wifiNs != UINT64_MAX) event = std::min(event, radioCycles(wifiNs));
        return std::min({event, display.deadline(), input.deadline(), dsp.deadline(), cbus.adcDeadline(),
                         bluetooth.deadline(), fmAudioAt, camera.deadline()});
    }

    bool accessPrcm(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now) {
        if (offset >= sizeof(prcm) || (offset & 3) || size != 4) return false;
        if (offset >= 0x220 && offset <= 0x22c) {
            if (!write) {
                value = prcm[(offset - 0x10) / 4];
                if (offset != 0x22c) value &= prcm[(offset - 0x20) / 4];
            }
            return true;
        }
        if (offset == 0x320 || offset == 0x420 || offset == 0x820) {
            if (!write) value = prcm[(offset - 0x20) / 4] & prcm[(offset - 0x10) / 4];
            // The secure watchdog has no functional clock to turn on, only its interface clock.
            if (!write && e90 && offset == 0x420) value |= prcm[0x410 / 4] & (1u << 4);
            if (!write && e90 && offset == 0x820) value |= e90Dsp.awake();  // ST_DSP
            return true;
        }
        if (offset == 0x84) { if (!write) value = 0; return true; }
        if (offset == 0x520) {
            if (!write) {
                const auto enabled = prcm[0x500 / 4];
                const unsigned dpll = enabled & 3;
                value = (dpll == 3 ? 2 : dpll == 2 ? 1 : 0) |
                        ((enabled & 0xc) == 0xc ? 1u << 8 : 0) |
                        ((enabled & 0xc0) == 0xc0 ? 1u << 6 : 0);
            }
            return true;
        }
        if (e90 && offset == 0x3e4) {
            if (!write) value = prcm[0x3e0 / 4] & 3;  // GFX power transitions complete immediately.
            return true;
        }
        if (e90 && offset == 0x8e4) {
            // With FORCESTATE set the DSP domain takes the requested state, once released it wakes up.
            const uint32_t control = prcm[0x8e0 / 4];
            if (!write) value = control & (1u << 18) ? control & 3 : 0;
            return true;
        }
        if (e90 && write && offset == 0x850) e90Dsp.setReset(value & 1);
        if (offset == 0x2e4 || offset == 0x1e4 || offset == 0x8e4) {
            if (!write) value = 3;
            return true;
        }
        if (write && (offset == 0x244 || offset == 0x440)) {
            for (unsigned i = 0; i < timers.size(); ++i) {
                timers[i].advance(now, cpuHz, timerSource(i));
                timers[i].anchor = now;
            }
        }
        return omap2420::reg(prcm[offset / 4], write, value);
    }

    uint32_t usbRegisterOffset(uint32_t address) const {
        for (const unsigned cs : {1u, 4u}) {
            const uint32_t config = gpmc[(0x78 + 0x30 * cs) / 4];
            const uint32_t base = (config & 0x3f) << 24;
            if ((config & 0x40) && address - base < Tusb6010::window) return address - base;
        }
        return UINT32_MAX;
    }

    static unsigned dmaRequest(uint32_t control) { return (control & 0x1f) | ((control >> 14) & 0x60); }

    Omap1710Mmc& cardHost() { return e90 ? e90->cardHost() : mmc; }

    void startDma(unsigned channel, unsigned base, uint64_t now) {
        const unsigned request = dmaRequest(dma[base]);
        if (request == mmcDmaTx || request == mmcDmaRx) {
            const uint64_t words = uint64_t(dma[base + 5] & 0xffffff) * (dma[base + 6] & 0xffff);
            constexpr unsigned sourceHz = 96000000;
            const auto clocks = words <= 1024 * 1024 ? cardHost().transferClocks(words, cpuHz, sourceHz) : 0;
            mmcDmaAt[channel] = now + std::max<uint64_t>(1, clocks);
            pendingMmcDma |= 1u << channel;
        } else {
            runDma(channel, base);
        }
    }

    void resumeWifiDma() {
        for (unsigned channel = 0; channel < 32; ++channel) {
            const unsigned index = (0x80 + channel * 0x60) / 4;
            const unsigned request = dmaRequest(dma[index]);
            if ((dma[index] & (1u << 7)) && (request == wifiDmaTx || request == wifiDmaRx))
                runDma(channel, index);
        }
    }

    void resumeUsbDma() {
        for (unsigned channel = 0; channel < 32; ++channel) {
            const unsigned index = (0x80 + 0x60 * channel) / 4;
            const unsigned ccr = dma[index];
            const unsigned request = dmaRequest(ccr);
            if ((ccr & (1u << 7)) && std::find(usbDmaRequests.begin(), usbDmaRequests.end(), request) != usbDmaRequests.end())
                runDma(channel, index);
        }
    }

    void runDma(unsigned channel, unsigned index) {
        const unsigned control = dma[index], dataType = dma[index + 4] & 3;
        const unsigned count = dma[index + 5] & 0xffffff, frames = dma[index + 6] & 0xffff;
        const unsigned sourceMode = (control >> 12) & 3, destMode = (control >> 14) & 3;
        const unsigned size = 1u << dataType;
        uint32_t source = dma[index + 7], dest = dma[index + 8];
        const uint32_t flashBase = (gpmc[0x78 / 4] & 0x3f) << 24;
        const auto isRam = [](uint32_t addr, unsigned length) {
            return addr - ramBase < ramSize && length <= ramSize - (addr - ramBase);
        };
        const unsigned request = dmaRequest(control);
        const bool mmcWrite = request == mmcDmaTx && dest == mmcData && destMode == 0;
        const bool mmcRead = request == mmcDmaRx && source == mmcData && sourceMode == 0;
        const bool mmcTransfer = (mmcWrite || mmcRead) && size == 2;
        const bool spiWrite = request == wifiDmaTx && dest == wifiTx && destMode == 0;
        const bool spiRead = request == wifiDmaRx && source == wifiRx && sourceMode == 0;
        const bool spiTransfer = spiWrite || spiRead;
        if (spiTransfer && !spi[1].dmaRequest(0, spiWrite)) return;
        const auto usbLine = std::find(usbDmaRequests.begin(), usbDmaRequests.end(), request);
        const bool usbWrite = destMode == 3;
        const bool usbRead = sourceMode == 3;
        const uint32_t usbAddress = usbWrite ? dest : source;
        const uint32_t usbOffset = usbRegisterOffset(usbAddress);
        const bool usbTransfer = usbLine != usbDmaRequests.end() && (usbWrite || usbRead) &&
                                 usbOffset - Tusb6010::fifoBase < 16 * Tusb6010::fifoStride;
        const uint64_t wordCount = uint64_t(count) * frames;
        unsigned ep = 0;
        if (usbTransfer) {
            ep = (usbOffset - Tusb6010::fifoBase) / Tusb6010::fifoStride;
            if (wordCount > 1024 / size || !usb.dmaRequest(usbLine - usbDmaRequests.begin(), ep, usbWrite) ||
                !usb.dmaReady(ep, usbWrite, wordCount * size)) return;
        }
        const auto isSafe = [&](uint32_t addr) {
            return isRam(addr, size) || (mmcTransfer && addr == mmcData) ||
                   (usbTransfer && addr == usbAddress) ||
                   (spiWrite && addr == wifiTx) || (spiRead && addr == wifiRx) ||
                   (addr - flashBase < 0x10000 && size <= 0x10000 - (addr - flashBase));
        };
        bool ok = dataType < 3 && (sourceMode < 2 || (usbTransfer && usbRead)) &&
                  (destMode < 2 || (usbTransfer && usbWrite)) && wordCount <= 1024 * 1024 &&
                  (usbTransfer || spiTransfer || (mmcTransfer ? cardHost().dmaReady(mmcWrite) : !(control & 0x00f8001fu))) &&
                  (isRam(source, size) || isRam(dest, size));
        // Peripheral DMA leaves the FIFO address fixed.
        for (unsigned frame = 0; frame < frames && ok; ++frame)
            for (unsigned element = 0; element < count; ++element) {
                uint32_t data = 0;
                ok = isSafe(source) && isSafe(dest);
                if (ok) {
                    if (spiRead) data = spi[1].dmaRead(0);
                    else ok = memAccess(mem.get(), source, size, false, &data);
                }
                if (ok) {
                    if (spiWrite) spi[1].dmaWrite(0, data);
                    else ok = memAccess(mem.get(), dest, size, true, &data);
                }
                if (!ok) break;
                if (sourceMode == 1) source += size;
                if (destMode == 1) dest += size;
            }
        if (ok && usbTransfer && usbWrite) usb.completeTxDma(ep);
        dma[index + 13] = source;
        dma[index + 14] = dest;
        dma[index + 3] |= ok ? 1u << 5 : 1u << 8;
        dma[index] &= ~(1u << 7);
        for (unsigned level = 0; level < 4; ++level)
            if ((dma[index + 3] & dma[index + 2]) && (dma[6 + level] & (1u << channel)))
                dma[2 + level] |= 1u << channel;
    }

    bool accessDma(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now) {
        if (offset >= sizeof(dma) || (offset & 3)) return false;
        if (size != 4 && offset != 0 && offset != 0x2c) return false;
        if (!write && offset == 0) { value = 0x40; return true; }
        if (!write && offset == 0x28) { value = 1; return true; }
        if (offset == 0x2c && write && (value & 2)) {
            dma = {};
            pendingMmcDma = 0;
            return true;
        }
        if (offset >= 0x80) {
            const unsigned channel = (offset - 0x80) / 0x60;
            const unsigned base = (0x80 + channel * 0x60) / 4;
            if (write && (offset / 4 == base + 3)) { dma[base + 3] &= ~value; return true; }
            if (write && (offset / 4 == base)) {
                const bool start = (value & (1u << 7)) && !(dma[base] & (1u << 7));
                dma[base] = value;
                if (!(value & (1u << 7))) pendingMmcDma &= ~(1u << channel);
                if (start) startDma(channel, base, now);
                return true;
            }
        }
        if (offset >= 0x08 && offset <= 0x14 && write) { dma[offset / 4] &= ~value; return true; }
        return omap2420::reg(dma[offset / 4], write, value);
    }

    bool io(uint32_t address, uint_fast8_t size, bool write, uint32_t& value, uint64_t now) {
        if (e90 && address - 0x50000000 < 0x4000 && size == 4 && !(address & 3)) {
            const unsigned offset = address - 0x50000000;
            // The driver writes eight page bases and waits for the table to become active.
            if (offset - 0x1000 < sizeof(mbxTranslation)) {
                auto& word = mbxTranslation[(offset - 0x1000) / 4];
                if (write) word = offset == 0x1020 ? (value & 1) * 0x10001 : value;
                else value = word;
                return true;
            }
            // Provisional MBX revision 1.3 for the E90 driver probe.
            if (!write && (offset == 0xf00 || offset == 0xf10 || offset - 0xff0 < 16)) {
                value = offset == 0xf00 ? 0x01010000 : offset == 0xf10 ? 0x00010300 : 0;
                return true;
            }
        }
        if (e90 && e90->access(address, size, write, value, now)) return true;
        if (address - dspMmuBase < 0x1000 && size == 4) return dsp.mmu24xx(address - dspMmuBase, write, value);
        if (address - dspIpiBase < sizeof(dspIpi) && size == 4 && !(address & 3)) {
            if (address == dspIpiBase && !write) { value = 0x10; return true; }
            return omap2420::reg(dspIpi[(address - dspIpiBase) / 4], write, value);
        }
        // The DSP driver puts the video processor, its MMU and its mailbox in standby before it stops the DSP domain.
        if (e90 && size == 4) {
            constexpr std::array idle{ivaMailboxBase + 0x10000, ivaMmuBase + 0x10, ivaMailboxBase + 0x10};
            for (unsigned i = 0; i < idle.size(); ++i)
                if (address == idle[i]) return omap2420::reg(ivaIdle[i], write, value);
        }
        if (e90 && address - Omap2420DspMailbox::base < 0x120 && size == 4)
            return e90Dsp.access(address - Omap2420DspMailbox::base, write, value, now);
        if (address - Omap2420DspMailbox::base < 0x120 && size == 4)
            return dspMailbox.access(address - Omap2420DspMailbox::base, write, value, now);
        if (address - Omap2420Eac::base < 0x10a && size == 2)
            return eac.access(address - Omap2420Eac::base, write, value);
        if (address - intcBase < 0x280 && size == 4) return intc.access(address - intcBase, write, value);
        if (address - stiBase < sizeof(sti) && size == 4 && !(address & 3)) {
            const auto offset = address - stiBase;
            if (!write && offset == 0) { value = 0x21; return true; }
            if (!write && offset == 0x14) { value = 0x101; return true; }
            if (write && offset == 0x10 && (value & 2)) { sti = {}; return true; }
            return omap2420::reg(sti[offset / 4], write, value);
        }
        if (address - counterBase < 0x20) {
            if (!write) value = address == counterBase + 0x10 ? omap2420::scale(now, cpuHz, lowHz)
                                                            : (address == counterBase ? 0x10 : 0);
            return true;
        }
        if (address - prcmBase < sizeof(prcm)) return accessPrcm(address - prcmBase, size, write, value, now);
        if (address - Omap2420Camera::base < Omap2420Camera::window && size == 4)
            return camera.access(address - Omap2420Camera::base, write, value, now);
        if (address - 0x48014000 < 0x400 && !write) {
            value = address == 0x48014204 ? 0x2b5d902f : 0;
            return true;
        }
        if (address - controlBase < sizeof(systemControl) && (address & 3) + size <= 4) {
            auto& word = systemControl[(address - controlBase) / 4];
            const unsigned shift = (address & 3) * 8;
            const uint32_t mask = UINT32_MAX >> (32 - size * 8);
            if (write) word = (word & ~(mask << shift)) | ((value & mask) << shift);
            else value = (word >> shift) & mask;
            return true;
        }
        if (e90 && address - 0x68008100 < sizeof(vrfb) && size == 4)
            return omap2420::reg(vrfb[(address - 0x68008100) / 4], write, value);
        if (address - sdrcBase < sizeof(sdrc) && size == 4)
            return omap2420::reg(sdrc[(address - sdrcBase) / 4], write, value);
        if (address - gpmcBase < sizeof(gpmc) && size == 4) {
            const auto offset = address - gpmcBase;
            if (write && offset == 0x78 && value != gpmc[offset / 4] && arm1136ReadBusPage)
                cpuArm1136BusRemap(core.get());
            if (write && offset == 0x18) gpmc[6] &= ~value;
            else return omap2420::reg(gpmc[offset / 4], write, value);
            return true;
        }
        if (address - gpioBase < 0x8000 && (size == 4 || (address & 0x1fff) == 0x10))
            return gpio[(address - gpioBase) / 0x2000].access((address - gpioBase) % 0x2000, write, value);
        for (unsigned i = 0; i < uart.size(); ++i) {
            const auto offset = address - uartBases[i];
            if (offset >= 0x100) continue;
            auto& port = uart[i];
            if (offset == 0x54 && write && (value & 2)) port = OmapUart{cpuHz};
            else if (!port.access(offset, size, write, value, now, true)) return false;
            if (i == btUart && write && offset == 0x20 && (value & 7) != 7) bluetooth.speedChanged();
            armUart(i, now);
            return true;
        }
        if (address - 0x48070000 < 0x40) return i2c[0].access(address - 0x48070000, size, write, value);
        if (address - 0x48072000 < 0x40) return i2c[1].access(address - 0x48072000, size, write, value);
        if (address - Omap2420Display::base < Omap2420Display::aperture)
            return display.access(address, size, write, value, now, mem.get());
        if (address - 0x48098000 < 0x100) return spi[0].access(address - 0x48098000, size, write, value);
        if (address - wifiSpi < 0x100) {
            wifiNow = now;
            if (!spi[1].access(address - wifiSpi, size, write, value)) return false;
            if (write && address == wifiSpi + 0x2c) resumeWifiDma();
            refreshWifiPins(now);
            return true;
        }
        if (address - mmcBase <= 0x68) return mmc.access(address - mmcBase, size, write, value);
        if (address - dmaBase < sizeof(dma)) return accessDma(address - dmaBase, size, write, value, now);
        for (unsigned i = 0; i < timers.size(); ++i) {
            const auto offset = address - timerBases[i];
            if (offset < 0x100 && size == 4)
                return timers[i].access(offset, write, value, now, cpuHz, timerSource(i));
        }
        return false;
    }

    static bool accessStiChannel(void*, uint32_t, uint_fast8_t size, bool write, void* data) {
        if (!write) std::memset(data, 0, size);
        return true;
    }

    uint32_t flashOffset(uint32_t address) const {
        const uint32_t config = gpmc[0x78 / 4];
        const uint32_t base = (config & 0x3f) << 24;
        return flash && (config & 0x40) ? address - base : OmapOneNand::windowBytes;
    }

    // Each SMS context has four 16 MiB views with a pitch of 2048 pixels.
    static bool accessVrfb(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& self = *static_cast<Impl*>(context);
        const auto* regs = self.vrfb.data() + ((address >> 26) & 3) * 4;
        const unsigned shift = regs[0] & 3;
        const unsigned width = regs[1] & 0xffff, height = regs[1] >> 16;
        const unsigned pixel = (address & 0xffffff) >> shift;
        unsigned x = pixel % 2048, y = pixel / 2048;
        switch ((address >> 24) & 3) {
            case 1: std::swap(x, y); y = height - 1 - y; break;
            case 2: x = width - 1 - x; y = height - 1 - y; break;
            case 3: std::swap(x, y); x = width - 1 - x; break;
        }
        if (x >= width || y >= height) return false;
        const uint64_t pa = regs[2] + ((uint64_t(y) * width + x) << shift) + (address & ((1u << shift) - 1));
        if (pa < ramBase || pa + size > ramBase + ramSize) return false;
        return memAccess(self.mem.get(), pa, size, write, data);
    }

    static bool accessBus(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& self = *static_cast<Impl*>(context);
        const uint64_t now = self.cycle + cpuCyclesInProgress(self.core.get());
        if (size != 1 && size != 2 && size != 4) return false;
        if (address < 0x40000000) {
            const uint32_t offset = self.flashOffset(address);
            if (offset < OmapOneNand::windowBytes) {
                const bool watchMode = write && arm1136ReadBusPage;
                const auto* before = watchMode ? self.flash->mainReadPage(0) : nullptr;
                const bool ok = self.flash->access(offset, size, write, data);
                if (watchMode && before != self.flash->mainReadPage(0)) cpuArm1136BusRemap(self.core.get());
                // Reads leave the OneNAND interrupt pin unchanged.
                if (write || !self.exactOptimisations) {
                    self.gpio[0].set(26, self.flash->irq());
                    self.updateInterrupts();
                }
                return ok;
            }
            const uint32_t usbOffset = self.usbRegisterOffset(address);
            if (usbOffset < Tusb6010::window) {
                uint32_t value = 0;
                if (write) std::memcpy(&value, data, size);
                if (!self.usb.access(usbOffset, size, write, value)) return false;
                if (write && usbOffset >= 0x90c && usbOffset < 0x988) self.resumeUsbDma();
                if (!write) std::memcpy(data, &value, size);
                self.updateUsbPins();
                self.updateInterrupts();
                return true;
            }
            if (self.e90 && self.unsupported && !write && address < 0x10000)
                self.unsupported(self.traceContext, {cpuGetRegExternal(self.core.get(), 15), address, 0, size, false});
            return false;
        }
        const bool inputBus = address - 0x48098000 < 0x100 || address - 0x48070000 < 0x40;
        if (inputBus) self.input.advance(now);
        uint32_t value = 0;
        if (write) std::memcpy(&value, data, size);
        if (!self.io(address, size, write, value, now) && self.unsupported)
            self.unsupported(self.traceContext, {cpuGetRegExternal(self.core.get(), 15), address, value, size, write});
        // The Symbian probe also sees TAP IDCODE reads, which pick the core's silicon table.
        if (self.e90 && self.unsupported && !write && address == 0x48014204)
            self.unsupported(self.traceContext, {cpuGetRegExternal(self.core.get(), 15), address, value, size, write});
        if (inputBus || (write && address - gpioBase < 0x8000)) self.updateInput(now);
        if (self.n810 && write && address - (gpioBase + 0x6000) < 0x2000) {
            const auto& pins = self.gpio[3];
            const bool reset = !pins.out(118 % 32);
            if (reset && !self.aicReset) self.aic33.reset();
            self.aicReset = reset;
        }
        if (address - 0x48070000 < 0x2040) self.updateSensors();
        if (write && (address - gpioBase < 0x8000 || address - 0x48070000 < 0x40)) self.updateStorage();
        if (!self.n810 && address - 0x48072000 < 0x40) self.updateFmAudio(now);
        if (write && address - gpioBase < 0x8000) {
            self.updateUsbPins();
            self.updateRadioPins(now);
        }
        if (write) self.updateCbus(now);
        if (write && (address - gpioBase < 0x8000 || address - 0x48070000 < 0x40)) self.updateCameraPower(now);
        self.updateInterrupts();
        if (!write) std::memcpy(data, &value, size);
        if (write && self.nextEvent() < now + self.clockSlice) cpuSetSlowPath(self.core.get(), SLOW_PATH_REASON_RESCHEDULE);
        return true;
    }
};

Omap2420::Omap2420(Model model, const std::vector<uint8_t>& kernel, std::vector<uint8_t> oneNand,
                   const std::vector<Partition>& partitions, const std::string& commandLine, std::vector<uint8_t> otp, Engine engine)
    : impl(std::make_unique<Impl>(model, kernel, std::move(oneNand), partitions, commandLine, std::move(otp))) {
    if (!setFast(engine != Engine::exact)) {
        if (engine == Engine::fast) throw std::runtime_error("ARM1136 Fast engine is unavailable");
        setFast(false);
    }
}
Omap2420::Omap2420(Model model, const std::vector<uint8_t>& kernel, uint8_t* oneNand,
                   const std::vector<Partition>& partitions, const std::string& commandLine)
    : impl(std::make_unique<Impl>(model, kernel, std::vector<uint8_t>{}, partitions, commandLine,
                                 std::vector<uint8_t>{})) {
    impl->flash = std::make_unique<OmapOneNand>(oneNand);
}

Omap2420::Omap2420(SymbianCore options, const std::vector<uint8_t>& core, std::vector<uint8_t> oneNand, Engine engine)
    : impl(std::make_unique<Impl>(Model::n800, core, std::move(oneNand), std::vector<Partition>{}, std::string{},
                                 std::vector<uint8_t>{}, &options)) {
    if (!setFast(engine != Engine::exact)) {
        if (engine == Engine::fast) throw std::runtime_error("ARM1136 Fast engine is unavailable");
        setFast(false);
    }
}

Omap2420::Omap2420(SymbianCore options, const std::vector<uint8_t>& core, uint8_t* oneNand, Engine engine)
    : Omap2420(std::move(options), core, std::vector<uint8_t>{}, engine) {
    impl->flash = std::make_unique<OmapOneNand>(oneNand);
    impl->enableFlashIrq();
}

Omap2420::~Omap2420() = default;

void Omap2420::rebootSymbian(SymbianCore options, const std::vector<uint8_t>& core, bool powerCycle) {
    auto next = std::make_unique<Impl>(Model::n800, core, std::vector<uint8_t>{}, std::vector<Partition>{},
                                      std::string{}, std::vector<uint8_t>{}, &options);
    next->e90->keepFrom(*impl->e90, impl->cycle);
    next->storage[0].card = std::move(impl->storage[0].card);
    next->flash = std::move(impl->flash);
    const bool fast = impl->fast;
    impl = std::move(next);
    if (impl->flash) {
        if (powerCycle) impl->flash->powerOn();
        else impl->flash->warmReset();
        impl->enableFlashIrq();
    }
    setFast(fast);
}

void Omap2420::reboot(const std::vector<uint8_t>& kernel, const std::vector<Partition>& partitions,
                     const std::string& commandLine, bool fast, bool powerCycle) {
    const auto model = impl->n810 ? Model::n810 : Model::n800;
    auto next = std::make_unique<Impl>(model, kernel, std::vector<uint8_t>{}, partitions, commandLine,
                                      std::vector<uint8_t>{});
    next->cbus.retainClock(impl->cbus);
    next->flash = std::move(impl->flash);
    impl = std::move(next);
    if (impl->flash) {
        if (powerCycle) impl->flash->powerOn();
        else impl->flash->warmReset();
    }
    setFast(fast);
}

bool Omap2420::resetRequested() const { return impl->e90 && (impl->prcm[0x450 / 4] & 2); }

NAND* Omap2420::flashStorage() const { return impl->flash ? impl->flash->storage() : nullptr; }
void Omap2420::powerOnFlash() { if (impl->flash) impl->flash->powerOn(); }
uint64_t Omap2420::instructions() const { return impl->cycle - impl->idle; }

ArmCpu* Omap2420::cpu() const { return impl->core.get(); }
uint64_t Omap2420::idleCycles() const { return impl->idle; }
uint64_t Omap2420::nextEvent() const { return impl->nextEvent(); }
uint64_t Omap2420::cycles() const { return impl->cycle; }
bool Omap2420::setFast(bool fast) {
    if (!cpuArm1136SetJit(cpu(), fast)) return false;
    impl->clockSlice = fast ? 4096 : 512;
    impl->fast = fast;
    const char* exact = std::getenv("FROND_N8X0_EXACT_OPTIMISATIONS");
    impl->exactOptimisations = !fast && (!exact || std::strcmp(exact, "0") != 0);
    cpuArm1136SetExactOptimisations(cpu(), impl->exactOptimisations);
    return true;
}

const uint16_t* Omap2420::displayPixels() const { return (impl->e90 ? impl->e90->screen() : impl->display).pixels(); }
const uint16_t* Omap2420::coverPixels() const { return impl->e90 ? impl->e90->screen().coverPixels() : nullptr; }
bool Omap2420::displayVisible() const { return (impl->e90 ? impl->e90->screen() : impl->display).panelVisible(); }
bool Omap2420::coverVisible() const { return impl->e90 && impl->e90->coverVisible(); }
unsigned Omap2420::displayFrames() const { return (impl->e90 ? impl->e90->screen() : impl->display).frames(); }

void Omap2420::setTouchRaw(unsigned x, unsigned y, bool pressed) {
    impl->input.setTouchRaw(x, y, pressed);
    impl->updateInput(impl->cycle);
    impl->updateInterrupts();
}

bool Omap2420::setKey(unsigned linuxKey, bool pressed) {
    const bool mapped = impl->input.setKey(linuxKey, pressed);
    impl->updateInput(impl->cycle);
    impl->updateInterrupts();
    return mapped;
}

bool Omap2420::setSlideOpen(bool open) {
    if (!impl->n810) return false;
    impl->gpio[3].set(110 % 32, open);
    impl->updateInterrupts();
    return true;
}

bool Omap2420::setKeyboardLocked(bool locked) {
    if (!impl->n810) return false;
    impl->gpio[3].set(102 % 32, !locked);
    impl->updateInterrupts();
    return true;
}

bool Omap2420::setStorage(unsigned slot, std::shared_ptr<CardBacking> backing, bool writeProtected) {
    if (slot >= impl->storage.size()) return false;
    decltype(impl->storage[slot].card) card{nullptr, std::free};
    if (backing) {
        const bool internal = impl->n810 && slot == 1;
        const uint64_t sectors = backing->Size() / 512;
        uint32_t multiplier, size;
        if (internal) {
            const uint64_t blocks = sectors > 2097152 ? sectors / 2 : sectors;
            if (sectors > 4194304 || (sectors > 2097152 && (sectors & 1)) ||
                !legacyCardLayout(blocks, multiplier, size, true)) return false;
        }
        card.reset(vsdInit(*backing, internal));
        if (!card) return false;
        if (internal) vsdSetLegacyMmc(card.get(), true);
        vsdSetWriteProtect(card.get(), writeProtected);
    }
    auto& socket = impl->storage[slot];
    if (impl->e90 && slot == 0) impl->e90->setCard(card.get(), bool(card));
    socket.card = std::move(card);
    socket.backing = std::move(backing);
    impl->updateStorage();
    impl->updateInterrupts();
    return true;
}

bool Omap2420::setStorageSlot(unsigned slot, bool inserted, bool writeProtected) {
    if (slot >= impl->storage.size()) return false;
    if (!inserted) return setStorage(slot, nullptr);
    const auto sectors = sdCardStore(slot).sectorCount();
    if (!sectors || sectors > UINT32_MAX || (impl->e90 && slot)) return false;
    const bool internal = impl->n810 && slot == 1;
    if (internal && sectors != 4194304) return false;
    auto card = slot == 0 ? vsdInit(sdCardRead, sdCardWrite, sectors, false)
                         : vsdInit(sdCardStore1Read, sdCardStore1Write, sectors, internal);
    if (!card) return false;
    if (internal) vsdSetLegacyMmc(card, true);
    vsdSetWriteProtect(card, writeProtected);
    auto& socket = impl->storage[slot];
    if (impl->e90) impl->e90->setCard(card, true);
    socket.card.reset(card);
    socket.backing.reset();
    impl->updateStorage();
    impl->updateInterrupts();
    return true;
}

void Omap2420::setStorageWriteProtect(unsigned slot, bool enabled) {
    if (slot < impl->storage.size() && impl->storage[slot].card)
        vsdSetWriteProtect(impl->storage[slot].card.get(), enabled);
}

bool Omap2420::setStorageCover(unsigned slot, bool open) {
    if (slot >= impl->storage.size() || (impl->n810 && slot == 1)) return false;
    if (!impl->n810 && slot == 0) impl->gpio[n800BatteryCover / 32].set(n800BatteryCover % 32, open);
    else impl->i2c[0].power().setCover(slot, open);
    impl->updateInterrupts();
    return true;
}

void Omap2420::setBatteryLevel(unsigned percent) { impl->cbus.setBatteryLevel(percent); }

bool Omap2420::batteryCharging() const { return impl->cbus.batteryCharging(); }

void Omap2420::setChargerConnected(bool connected) {
    impl->cbus.setChargerConnected(connected);
    impl->updateCbus(impl->cycle);
    impl->updateInterrupts();
}

void Omap2420::forwardClock(uint64_t seconds) {
    impl->cbus.forwardClock(seconds);
    impl->updateCbus(impl->cycle);
    impl->updateInterrupts();
}

void Omap2420::setHeadphones(bool inserted) {
    impl->gpio[headphoneDetect / 32].set(headphoneDetect % 32, !inserted);
    impl->updateInterrupts();
}

void Omap2420::setPowerButton(bool held) {
    impl->cbus.setPowerButton(held);
    impl->updateCbus(impl->cycle);
    impl->updateInterrupts();
}

void Omap2420::setUsbHostPeripheral(Pxa270Ohci* peripheral) {
    Tusb6010::HostPeripheral port;
    if (peripheral) {
        port = {peripheral,
            [](void* p, unsigned address, unsigned endpoint, unsigned pid, bool toggle, uint8_t* data, unsigned bytes) {
                return static_cast<Pxa270Ohci*>(p)->PeripheralPacket(address, endpoint, pid, toggle, data, bytes);
            },
            [](void* p) { static_cast<Pxa270Ohci*>(p)->ResetMedia(); }};
    }
    impl->usb.setHostPeripheral(port, impl->cycle);
    impl->updateUsbPins();
    impl->updateInterrupts();
}

void Omap2420::setUsbCable(bool connected) {
    impl->usb.setCable(connected);
    impl->updateUsbPins();
    impl->updateInterrupts();
}

UsbDevicePort Omap2420::usbPort() { return impl->usb.port(); }

void Omap2420::setTemperature(int milliCelsius) {
    impl->temperature.setTemperature(milliCelsius);
    impl->updateSensors();
    impl->updateInterrupts();
}

bool Omap2420::setAmbientLight(uint16_t broad, uint16_t infrared) {
    if (!impl->n810) return false;
    impl->light.setLight(broad, infrared);
    impl->updateSensors();
    impl->updateInterrupts();
    return true;
}

void Omap2420::setAudioQueue(AudioQueue* queue) { impl->dsp.output = queue; }

void Omap2420::setAudioInputSource(const AudioInputSource* source) {
    auto& dsp = impl->dsp;
    if (dsp.input.disarm) dsp.input.disarm(dsp.input.context);
    dsp.input = source ? *source : AudioInputSource{};
}

void Omap2420::fenceAudioInput(bool fenced) {
    auto& dsp = impl->dsp;
    dsp.microphoneFenced = fenced;
    if (dsp.input.fence) dsp.input.fence(dsp.input.context, fenced);
}

AudioInputDemand Omap2420::audioInputDemand() const { return impl->dsp.inputDemand(); }

void Omap2420::setCameraSource(const CameraSource* source) { impl->camera.setSource(source); }

void Omap2420::fenceCameraSource(bool fenced) { impl->camera.fence(fenced); }

bool Omap2420::setCameraOpen(bool open) {
    if (impl->n810) return false;
    impl->gpio[cameraOpen / 32].set(cameraOpen % 32, open);
    impl->updateInterrupts();
    return true;
}

bool Omap2420::setCameraTurned(bool turned) {
    if (impl->n810) return false;
    impl->gpio[cameraTurn / 32].set(cameraTurn % 32, !turned);
    impl->updateInterrupts();
    return true;
}

bool Omap2420::setBluetooth(const std::string& endpoint, std::string& error) {
    return impl->bluetooth.configure(endpoint, error);
}

std::string Omap2420::bluetoothStatus() const { return impl->bluetooth.status(); }

bool Omap2420::setWifiNetwork(bool enabled) { return impl->wifi.setNetwork(enabled); }

bool Omap2420::setGpsPosition(const std::string& position) {
    return impl->n810 && impl->consoleUart != 0 && impl->gps.setPosition(position);
}

bool Omap2420::useHostGps() {
    if (!impl->n810 || impl->consoleUart == 0) return false;
    impl->gps.useHost();
    return true;
}

bool Omap2420::setGpsHostFix(const std::string& position) { return impl->gps.setHostFix(position); }

void Omap2420::disableGps() { impl->gps.disable(); }

bool Omap2420::setFmStation(unsigned frequencyHz, Omap2420FmSource source) {
    if (impl->n810 || (source.readStereo && (frequencyHz < 87500000 || frequencyHz > 108000000)))
        return false;
    impl->fmSource = source;
    impl->fm.setStation(frequencyHz, source.readStereo != nullptr);
    impl->updateFmAudio(impl->cycle);
    return true;
}

void Omap2420::setConsole(const SerialHostHooks& hooks) {
    impl->serial = hooks;
    impl->armUart(impl->consoleUart, impl->cycle);
}

bool Omap2420::setE90InnerKey(unsigned number, bool pressed) {
    return impl->e90 && impl->e90->setInnerKey(number, pressed);
}
bool Omap2420::e90InnerKeyRoom() const { return impl->e90 && impl->e90->innerKeyRoom(); }
bool Omap2420::setE90CoverKey(unsigned row, unsigned column, bool pressed) {
    return impl->e90 && impl->e90->setCoverKey(row, column, pressed);
}
void Omap2420::setE90LidOpen(bool open) {
    if (impl->e90) impl->e90->setLidOpen(open);
}
bool Omap2420::e90LidOpen() const { return impl->e90 && impl->e90->lidOpen(); }
NokiaIsi* Omap2420::e90Phone() const { return impl->e90 ? &impl->e90->phoneSide() : nullptr; }

void Omap2420::setUnsupportedAccess(UnsupportedAccess callback, void* context) {
    impl->unsupported = callback;
    impl->traceContext = context;
}

// The native probe samples completed CPU batches without changing device deadlines.
thread_local void (*omap2420ProfileBatch)(uint32_t clocks, uint32_t pc) = nullptr;

template <typename Board, typename Sample>
static void runOmap2420Until(Board& board, ArmCpu* cpu, uint64_t end, Sample sample) {
    const uint32_t* regs = cpuGetRegisters(cpu);
    while (board.cycle < end) {
        board.tick(board.cycle);
        // The kernel gets there from ARM code, which ends a batch in both engines.
        if (board.e90Secure && regs[15] == board.e90Secure->gateway && cpuIsThumb(cpu) &&
            nokiaE90Secure::answer(cpu, *board.e90Secure))
            continue;
        const uint64_t next = std::min(end, std::max(board.nextEvent(), board.cycle + 1));
        if (cpuArm920Waiting(cpu)) {
            board.idle += next - board.cycle;
            board.cycle = next;
            continue;
        }
        if (board.skipDelay && regs[15] - kernelDelayPc <= 4) {
            const auto available = std::min<uint64_t>(next - board.cycle, UINT32_MAX);
            if (const auto skipped = cpuArm1136SkipDelay(cpu, kernelDelayPc, available)) {
                board.cycle += skipped;
                continue;
            }
        }
        const uint32_t budget = std::min<uint64_t>(next - board.cycle, board.clockSlice);
        const auto ran = cpuCycleAnyKind(cpu, budget);
        board.cycle += ran ? ran : 1;
        sample(ran, regs[15]);
    }
    board.tick(board.cycle);
}

extern thread_local bool (*arm1136ReadBuffer)(ArmCpu*, uint32_t, unsigned, void*);

void Omap2420::runUntil(uint64_t end) {
    // Bind the reader only while this board runs, including nested board calls.
    static thread_local Impl* active = nullptr;
    struct RestoreReader {
        Impl* board = active;
        decltype(arm1136ReadBuffer) reader = arm1136ReadBuffer;
        decltype(arm1136ReadBusPage) pageReader = arm1136ReadBusPage;
        ~RestoreReader() {
            active = board;
            arm1136ReadBuffer = reader;
            arm1136ReadBusPage = pageReader;
        }
    } restore;
    active = impl.get();
    arm1136ReadBusPage = nullptr;
    if (impl->fast && cpuArm1136BusPages()) {
        arm1136ReadBusPage = [](ArmCpu* caller, uint32_t pa) -> const uint8_t* {
            if (caller != active->core.get() || !active->flash) return nullptr;
            return active->flash->mainReadPage(active->flashOffset(pa));
        };
    }
    arm1136ReadBuffer = [](ArmCpu* caller, uint32_t pa, unsigned size, void* data) {
        if (caller != active->core.get()) return false;
        // A transmit poll cannot change before the board's next UART deadline.
        // Leave receive scheduling, IrDA status and alternate registers on the bus.
        if (pa == uartBases[active->consoleUart] + 0x14 && size == 1 && !active->serial.pending) {
            const auto& port = active->uart[active->consoleUart];
            if (port.txAt && !port.sir() && !port.irLastRead && port.registers[3] != 0xbf &&
                port.modem == (hostUartCts | hostUartDsr | hostUartDcd)) {
                *static_cast<uint8_t*>(data) = port.lineStatus();
                return true;
            }
        }
        const uint32_t offset = active->flashOffset(pa);
        return offset < OmapOneNand::windowBytes &&
               (active->flash->readBuffer(offset, size, data) ||
                (arm1136ReadBusPage && active->flash->readRegisters(offset, size, data)));
    };

    if (omap2420ProfileBatch)
        runOmap2420Until(*impl, cpu(), end, omap2420ProfileBatch);
    else
        runOmap2420Until(*impl, cpu(), end, [](uint32_t, uint32_t) {});
}

#include "omap2420_snapshot.ipp"
