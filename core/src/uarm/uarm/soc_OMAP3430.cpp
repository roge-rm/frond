#include "soc_OMAP3430.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <random>
#include <stdexcept>
#include <utility>

#include "CPU.h"
#include "CardBacking.h"
#include "HostUartPort.h"
#include "RAM.h"
#include "maemo_gpu_mailbox.h"
#include "omap1_peripherals.h"
#include "omap1710_bluetooth.h"
#include "omap2420_input.h"
#include "omap2420_mcspi.h"
#include "omap2420_peripherals.h"
#include "omap3430_audio.h"
#include "omap3430_display.h"
#include "omap3430_camera.h"
#include "omap3430_i2c.h"
#include "omap3430_fm.h"
#include "omap3430_ir.h"
#include "omap3430_mmc.h"
#include "omap3430_musb_idle.h"
#include "omap3430_peripherals.h"
#include "omap3430_ssi.h"
#include "omap3430_iva.h"
#include "omap3430_wl1251.h"
#include "omap_onenand.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "../../common/ir/Sir.h"

namespace {
using omap1::readWrite;
using omap2420::reg;
#include "soc_OMAP1510_uart.ipp"

constexpr uint32_t tagsAddress = 0x80000100, kernelAddress = 0x80008000;
constexpr uint32_t sramAddress = 0x40200000, sramSize = 0x10000;
constexpr uint32_t controlBase = 0x48002000, cmBase = 0x48004000, prmBase = 0x48306000;
constexpr uint32_t dssBase = 0x48050000, dispcBase = 0x48050400;
constexpr uint32_t sgxBase = 0x50000000;
constexpr uint32_t watchdogBase = 0x48314000;
constexpr uint32_t sync32kBase = 0x48320000, intcBase = 0x48200000, dmaBase = 0x48056000;
constexpr uint32_t sdrcBase = 0x6d000000, smsBase = 0x6c000000, gpmcBase = 0x6e000000;
constexpr uint32_t lowHz = 32768, systemHz = 19200000;
constexpr unsigned console = 2, flashGpio = 65, headphoneEnable = 98;
constexpr unsigned btUart = 1, btWakeGpio = 37, btHostWakeGpio = 101, btResetGpio = 91;
constexpr unsigned fmRxIrqGpio = 43, fmTxIrqGpio = 53, fmTxResetGpio = 163;
constexpr unsigned wifiPowerGpio = 87, wifiIrqGpio = 42, wifiSpi = 3;
constexpr unsigned wifiDmaTx = 70, wifiDmaRx = 71;
constexpr unsigned codecResetGpio = 60, jackGpio = 177, eci0Gpio = 61, eci1Gpio = 62;
constexpr unsigned eciSwitch1 = 178, eciSwitch2 = 182;
constexpr unsigned sdCoverGpio = 160, proximityGpio = 89, usbPhyEnableGpio = 67;
constexpr unsigned ledEnableGpio = 41, ledIrqGpio = 55, accelIrq1 = 181, accelIrq2 = 180;
constexpr unsigned cameraRearReset = 102, cameraFrontReset = 97, cameraFlashEnable = 88;
constexpr unsigned cameraCoverGpio = 110, cameraFocusGpio = 68, cameraShutterGpio = 69;
constexpr unsigned slideGpio = 71, panelResetGpio = 90, touchDavGpio = 100, touchResetGpio = 104;
constexpr unsigned cmtSleepGpio = 70, cmtResetRequestGpio = 73, cmtPowerGpio = 74;
constexpr unsigned cmtResetGpio = 75, cmtBsiGpio = 157;
constexpr unsigned vcBypass = 0x123c, vcValid = 1u << 24;
constexpr std::array<uint32_t, 3> mmcBases{0x4809c000, 0x480b4000, 0x480ad000};
constexpr std::array<uint32_t, 3> i2cBases{0x48070000, 0x48072000, 0x48060000};
constexpr std::array<unsigned, 3> i2cIrqs{56, 57, 61};
constexpr std::array<uint32_t, 3> uartBases{0x4806a000, 0x4806c000, 0x49020000};
constexpr std::array<uint32_t, 6> gpioBases{
    0x48310000, 0x49050000, 0x49052000, 0x49054000, 0x49056000, 0x49058000};
constexpr std::array<uint32_t, 12> timerBases{
    0x48318000, 0x49032000, 0x49034000, 0x49036000, 0x49038000, 0x4903a000,
    0x4903c000, 0x4903e000, 0x49040000, 0x48086000, 0x48088000, 0x48304000};
constexpr std::array<unsigned, 12> timerIrqs{37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 95};
constexpr std::array<uint32_t, 4> spiBases{0x48098000, 0x4809a000, 0x480b8000, 0x480ba000};
constexpr std::array<unsigned, 4> spiIrqs{65, 66, 91, 48};

struct Tags {
    std::vector<uint8_t> bytes;

    void word(uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes.push_back(value >> (8 * i));
    }
    void text(const std::string& value, size_t width) {
        if (value.size() >= width) throw std::invalid_argument("RX-51 boot string is too long");
        bytes.insert(bytes.end(), value.begin(), value.end());
        bytes.resize(bytes.size() + width - value.size());
    }
    void add(uint32_t tag, const Tags& payload) {
        word(2 + payload.bytes.size() / 4);
        word(tag);
        bytes.insert(bytes.end(), payload.bytes.begin(), payload.bytes.end());
    }
};

Tags bootTags(const Omap3430::BootConfig& config) {
    Tags tags, core, command, revision, board;
    core.word(1); core.word(4096); core.word(0);
    tags.add(0x54410001, core);
    for (unsigned chipSelect = 0; chipSelect < 2; ++chipSelect) {
        Tags memory;
        memory.word(Omap3430::ramSize / 2);
        memory.word(Omap3430::ramBase + chipSelect * (Omap3430::ramSize / 2));
        tags.add(0x54410002, memory);
    }
    revision.word(config.hardwareRevision);
    tags.add(0x54410007, revision);
    command.text(config.commandLine, (config.commandLine.size() + 4) & ~size_t(3));
    tags.add(0x54410009, command);

    board.word(0x00044f07); board.word(7u & ~(1u << btUart));  // Reserve UART2 for the H4+ driver.
    board.word(0x00084f03); board.word(console + 1); board.word(115200);
    board.word(0x000c4f80); board.text("pwr_key", 12);
    board.word(0x00244f05); board.text("acx565akm", 16); board.text("internal", 16);
    board.word(panelResetGpio | (24u << 16));
    board.word(0x00144f06); board.text("slide", 12);
    board.word(slideGpio | (1u << 16)); board.word(0);  // Inverted cover switch.
    board.word(0x00144f06); board.text("proximity", 12);
    board.word(proximityGpio); board.word(0);
    board.word(0x00144f06); board.text("cam_shutter", 12);
    board.word(cameraCoverGpio | (1u << 16)); board.word(0);
    for (const auto& input : {std::pair<const char*, unsigned>{"cam_focus", cameraFocusGpio},
                              {"cam_launch", cameraShutterGpio}}) {
        board.word(0x00144f06); board.text(input.first, 12);
        board.word(input.second | (0x21u << 16)); board.word(0);  // Active-low button.
    }
    for (const auto& output : {std::pair<const char*, unsigned>{"cmt_apeslpx", cmtSleepGpio},
                               {"cmt_rst_rq", cmtResetRequestGpio}, {"cmt_en", cmtPowerGpio},
                               {"cmt_rst", cmtResetGpio}, {"cmt_bsi", cmtBsiGpio}}) {
        board.word(0x00144f06); board.text(output.first, 12);
        board.word(output.second | (0x22u << 16)); board.word(0);  // Activity output.
    }
    for (const auto& version : {std::pair<std::string, std::string>{"product", "RX-51"},
                               {"hw-build", config.hardwareBuild}, {"nolo", config.noloVersion},
                               {"boot-mode", "normal"}}) {
        board.word(0x00184f82);
        board.text(version.first, 12);
        board.text(version.second, 12);
    }
    for (const auto& partition : config.partitions) {
        board.word(0x001c4f0b);
        board.text(partition.name, 16);
        board.word(partition.size); board.word(partition.offset); board.word(partition.mask);
    }
    if (board.bytes.size() > 1024) throw std::invalid_argument("RX-51 board tags exceed the kernel limit");
    tags.add(0x414f4d50, board);
    tags.word(0); tags.word(0);
    return tags;
}

bool wordLane(uint32_t& storage, unsigned address, unsigned size, bool write, uint32_t& value) {
    const unsigned shift = (address & 3) * 8;
    if (shift + size * 8 > 32) return false;
    const uint32_t mask = UINT32_MAX >> (32 - size * 8);
    if (write) storage = (storage & ~(mask << shift)) | ((value & mask) << shift);
    else value = (storage >> shift) & mask;
    return true;
}
}  // namespace

struct Omap3430::Impl {
    std::unique_ptr<ArmMem, decltype(&std::free)> mem{memInit(), std::free};
    omap1::BoardMemory dram{ramSize}, sram{sramSize};
    std::unique_ptr<ArmRam, decltype(&std::free)> mainRam{nullptr, std::free}, internalRam{nullptr, std::free};
    std::unique_ptr<SystemState, decltype(&std::free)> state{createSystemState(), std::free};
    std::unique_ptr<PatchDispatch, decltype(&destroyPatchDispatch)> patches{initPatchDispatch(), destroyPatchDispatch};
    std::unique_ptr<ArmCpu, decltype(&cpuArm920Destroy)> core{nullptr, cpuArm920Destroy};
    std::unique_ptr<maemo_gpu::Mailbox> graphics;
    std::unique_ptr<OmapOneNand> flash;
    std::shared_ptr<CardBacking> emmc, microSdBacking;
    std::unique_ptr<VSD, decltype(&std::free)> microSd{nullptr, std::free};
    bool microSdCoverOpen = true, microSdPower = false;
    std::array<OmapUart, 3> uart{OmapUart{cpuHz}, OmapUart{cpuHz}, OmapUart{cpuHz}};
    omap3430::Twl4030 twl{cpuHz};
    omap3430::Rx51Audio audio{cpuHz};
    NokiaH4Radio bluetooth{cpuHz, "Nokia N900", {0x51, 0x09, 0x77, 0, 0, 0x02},
                           NokiaH4Radio::Firmware::bcm};
    SerialHostHooks btSerial{this,
        [](void* context) { return static_cast<Impl*>(context)->bluetooth.read(); },
        [](uint_fast16_t value, void* context) {
            auto& board = *static_cast<Impl*>(context);
            board.bluetooth.write(value, board.cycle + cpuCyclesInProgress(board.core.get()));
        },
        [](void* context) { return static_cast<Impl*>(context)->bluetooth.pending(); }};
    omap3430::Bcm2048Fm fmRx{cpuHz};
    omap3430::Si4713 fmTx{cpuHz};
    FmInput fmInput = nullptr;
    FmOutput fmOutput = nullptr;
    void* fmInputContext = nullptr;
    void* fmOutputContext = nullptr;
    omap3430::Rx51Infrared infrared;
    omap3430::Wl1251 wifi;
    omap3430::Rx51Light light;
    omap3430::Lis302dl acceleration{cpuHz};
    omap3430::Lp5523 led{cpuHz};
    omap3430::Bq24150a charger;
    static constexpr int batteryCapacity = 1320 * 3600;
    int batteryCharge = batteryCapacity * 80 / 100;
    uint64_t batteryNext = cpuHz;
    omap3430::Bq27200 fuelGauge;
    omap3430::Dss display{cpuHz};
    omap3430::Rx51Isp camera{cpuHz};
    omap3430::Vrfb vrfb;
    std::unique_ptr<omap3430::MusbIdle> idleUsb;
    omap3430::Acx565akm panel;
    NokiaN8x0Input touch{true, cpuHz};
    bool touchReset = false, penDown = false;
    uint16_t touchZ1 = 272;
    std::array<omap3430::I2c, 3> i2c;
    std::array<omap3430::HsMmc, 3> mmc;
    omap2420::Interrupts intc;
    std::array<omap2420::Timer, 12> timers{};
    std::array<omap2420::Gpio, 6> gpio{};
    omap3430::Iva2 iva{std::getenv("FROND_N900_TRACE_IVA") != nullptr};
    omap3430::Ssi ssi{cpuHz / 1000, std::getenv("FROND_N900_TRACE_SSI") != nullptr};
    std::array<omap2420::McSpi, 4> spi{
        omap2420::McSpi{4}, omap2420::McSpi{2}, omap2420::McSpi{2}, omap2420::McSpi{1}};
    std::array<uint32_t, 1536> cm{}, prm{};
    std::array<uint32_t, 2048> control{};
    std::array<uint32_t, 128> sdrc{}, sms{}, gpmc{};
    std::array<uint32_t, 20> watchdog{};
    std::array<uint32_t, (0x80 + 32 * 0x60) / 4> dma{};
    uint32_t activeDma = 0, audioDma = 0;
    std::array<unsigned, 32> audioDmaFrame{}, audioDmaElement{};
    uint64_t cycle = 0, idle = 0, voltageFinish = UINT64_MAX;
    bool irq = false, fiq = false, rngRunning = false;
    SerialHostHooks serial{};
    void (*unsupported)(void*, const BusAccess&) = nullptr;
    void (*trace)(void*, const BusAccess&) = nullptr;
    void* unsupportedContext = nullptr;
    void* traceContext = nullptr;

    Impl(const std::vector<uint8_t>& kernel, std::vector<uint8_t> image,
         std::vector<uint8_t> otp, std::shared_ptr<CardBacking> storage, const BootConfig& config,
         std::unique_ptr<maemo_gpu::Renderer> renderer)
        : flash(std::make_unique<OmapOneNand>(std::move(image), std::move(otp))), emmc(std::move(storage)) {
        const auto tags = bootTags(config);
        if (kernel.empty() || kernel.size() > 4u << 20 || tags.bytes.size() > kernelAddress - tagsAddress)
            throw std::invalid_argument("invalid RX-51 kernel or tags");

        mainRam.reset(ramInit(mem.get(), nullptr, ramBase, ramSize, &dram.data, true));
        internalRam.reset(ramInit(mem.get(), nullptr, sramAddress, sramSize, &sram.data, false));
        if (!mainRam || !internalRam ||
            !memRegionAdd(mem.get(), 0, 0x40000000, accessBus, this) ||
            !memRegionAdd(mem.get(), 0x48000000, 0x02000000, accessBus, this) ||
            !memRegionAdd(mem.get(), 0x6c000000, 0x04000000, accessBus, this) ||
            !memRegionAdd(mem.get(), omap3430::Vrfb::lowBase, omap3430::Vrfb::lowSize, accessVrfb, this) ||
            !memRegionAdd(mem.get(), omap3430::Vrfb::highBase, omap3430::Vrfb::highSize - 1, accessVrfb, this) ||
            !memRegionAdd(mem.get(), sgxBase, 0x4000, accessBus, this) ||
            !memRegionAdd(mem.get(), omap3430::Iva2::mmuBase, omap3430::Iva2::mmuSize, accessBus, this) ||
            !memRegionAdd(mem.get(), omap3430::Iva2::l2Base, omap3430::Iva2::l2Size, accessIvaMemory, this) ||
            !memRegionAdd(mem.get(), omap3430::Iva2::l1pBase, omap3430::Iva2::l1pSize, accessIvaMemory, this) ||
            !memRegionAdd(mem.get(), omap3430::Iva2::l1dBase, omap3430::Iva2::l1dSize, accessIvaMemory, this))
            throw std::runtime_error("could not map OMAP3430 memory");
        if (renderer) {
            graphics = std::make_unique<maemo_gpu::Mailbox>(std::move(renderer), config.saveGraphics);
            if (!memRegionAdd(mem.get(), FROND_GPU_BUFFER_ADDRESS, FROND_GPU_BUFFER_BYTES,
                              accessGraphicsBuffer, graphics.get()) ||
                !memRegionAdd(mem.get(), FROND_GPU_CONTROL_ADDRESS, 0x1000,
                              accessGraphicsControl, graphics.get()))
                throw std::runtime_error("could not map Frond graphics device");
        }
        if (config.probeDisconnectedUsb) idleUsb = std::make_unique<omap3430::MusbIdle>();
        ramSetNoFramebuffer(mainRam.get());
        ramSetNoFramebuffer(internalRam.get());
        std::memcpy(dram.data.buffer + tagsAddress - ramBase, tags.bytes.data(), tags.bytes.size());
        std::memcpy(dram.data.buffer + kernelAddress - ramBase, kernel.data(), kernel.size());

        // High-security OMAP3430 ES3.1. The board starts with SDRAM and the DPLLs running.
        control[0x2f0 / 4] = 2u << 8;
        cm[0x040 / 4] = (1u << 19) | (300u << 8) | 19;
        cm[0x044 / 4] = 1;
        cm[0x004 / 4] = 7;
        cm[0x940 / 4] = (1u << 19) | (625u << 8) | 23;
        cm[0x944 / 4] = 1;
        cm[0x904 / 4] = 7;
        cm[0xa10 / 4] = 1u << 1;  // SDRC interface clock.
        cm[0xa40 / 4] = 0x10a;  // L3 and L4 divide by two.
        cm[0xd40 / 4] = (1u << 27) | (415u << 16) | (23u << 8);
        cm[0xd44 / 4] = (432u << 8) | 11;
        cm[0xd48 / 4] = 9;
        cm[0xd4c / 4] = (75u << 8) | 11;
        cm[0xd50 / 4] = 1;
        cm[0xd00 / 4] = 0x00370037;
        cm[0xd04 / 4] = 7;
        cm[0xe40 / 4] = (16u << 8) | 16;
        cm[0xf40 / 4] = 16;
        cm[0x1140 / 4] = (1u << 24) | (1u << 16) | (1u << 11) | (2u << 8) |
                           (1u << 6) | (1u << 4) | 1;  // Emulation and trace clock dividers.
        cm[0xc40 / 4] = (1u << 3) | (1u << 1);  // USIM and resource manager clock sources.
        prm[0xd40 / 4] = 2;      // 19.2 MHz oscillator, divided by one.
        prm[0x1270 / 4] = 1u << 6;
        sdrc[0] = 0x20;
        sdrc[0x14 / 4] = 1;
        sdrc[0x64 / 4] = sdrc[0x6c / 4] = 4;
        gpmc[0] = 0x50;
        gpmc[0x14 / 4] = 1;
        gpmc[0x54 / 4] = 1;
        gpmc[0x78 / 4] = 0x0f44;
        i2c[0].connect(twl);
        i2c[1].connect(audio.headphones);
        i2c[1].connect(audio.first);
        i2c[1].connect(audio.second);
        i2c[1].connect(light);
        i2c[1].connect(led);
        i2c[1].connect(fmTx);
        i2c[2].connect(acceleration);
        i2c[2].connect(fmRx);
        i2c[1].connect(camera.front);
        i2c[1].connect(camera.flash);
        i2c[2].connect(camera.rear);
        i2c[2].connect(camera.lens);
        gpio[cameraFocusGpio / 32].set(cameraFocusGpio % 32, true);
        gpio[cameraShutterGpio / 32].set(cameraShutterGpio % 32, true);
        updateJack();
        if (config.probeCharger) i2c[1].connect(charger);
        if (config.probeFuelGauge) i2c[1].connect(fuelGauge);
        mmc[1].connect(emmc.get());
        cm[0x1040 / 4] = 0xff;
        mmc[0].connectSd(nullptr);
        gpio[sdCoverGpio / 32].set(sdCoverGpio % 32, true);
        spi[0].attach(0, {this,
            [](void* context, bool active) { static_cast<Impl*>(context)->touch.spiSelect(active); },
            [](void* context, uint32_t word, unsigned bits, bool) {
                auto& board = *static_cast<Impl*>(context);
                return board.touchReset ? 0 : board.touch.spiTransfer(word, bits);
            }});
        spi[0].attach(2, {&panel,
            [](void* context, bool active) { static_cast<omap3430::Acx565akm*>(context)->select(active); },
            [](void* context, uint32_t word, unsigned bits, bool read) {
                return static_cast<omap3430::Acx565akm*>(context)->exchange(word, bits, read);
            }});
        spi[wifiSpi].attach(0, {this,
            [](void* context, bool active) { static_cast<Impl*>(context)->wifi.select(active); },
            [](void* context, uint32_t word, unsigned bits, bool read) {
                auto& board = *static_cast<Impl*>(context);
                return board.wifi.exchange(word, bits, read,
                    (board.cycle + cpuCyclesInProgress(board.core.get())) * 2);
            }});
        uart[console].divisorLow = 26;
        uart[console].registers[3] = 3;  // NOLO leaves the console at 115200 8N1.
        uart[console].setModem(hostUartCts | hostUartDsr | hostUartDcd);

        core.reset(cpuInit(kernelAddress, mem.get(), ARM_MEMORY_SYSTEM_MMU, false, false, -1, 0x411fc083,
                           0, patches.get(), nullptr, state.get(), ArmCpuModel::cortexA8, false,
                           CpuDelayProfile::common, false));
        if (!core) throw std::runtime_error("could not initialise Cortex-A8");
        patchDispatchSetCpu(patches.get(), core.get());
        cpuArm920EnableWait(core.get());
        cpuSetAbortLogLimit(core.get(), true);
        cpuSetReg(core.get(), 0, 0);
        cpuSetReg(core.get(), 1, 1955);
        cpuSetReg(core.get(), 2, tagsAddress);
        cpuSetCortexA8SecureCall(core.get(), secureCall, this);
    }

    unsigned rngService(uint32_t address) {
        constexpr size_t maxBytes = 4096;
        const auto inRam = [](uint32_t addr, uint32_t len) {
            return addr - ramBase <= ramSize && len <= ramSize - (addr - ramBase);
        };
        std::array<uint32_t, 4> request{};
        if (!inRam(address, sizeof(request))) return 1;
        std::memcpy(request.data(), dram.data.buffer + address - ramBase, sizeof(request));
        const auto [argumentCount, destination, length, operation] = request;
        if (argumentCount != 3) return 1;
        switch (operation) {
            case 1: rngRunning = false; return 0;
            case 2: rngRunning = true; return 0;
            case 8: break;
            default: return 1;
        }
        if (!rngRunning || !length || length > maxBytes || !inRam(destination, length)) return 1;
        try {
            std::random_device entropy;
            for (uint32_t offset = 0; offset < length; offset += 4) {
                uint32_t word = entropy();
                const unsigned remaining = length - offset;
                if (remaining >= 4) {
                    if (!memAccess(mem.get(), destination + offset, 4, true, &word)) return 1;
                } else {
                    for (unsigned byte = 0; byte < remaining; ++byte) {
                        uint8_t value = word >> (byte * 8);
                        if (!memAccess(mem.get(), destination + offset + byte, 1, true, &value)) return 1;
                    }
                }
            }
        } catch (const std::exception&) {
            return 1;
        }
        return 0;
    }

    static bool secureCall(void* context, ArmCpu* cpu, uint8_t monitor) {
        if (monitor != 1) return false;
        auto& self = *static_cast<Impl*>(context);
        switch (cpuGetRegExternal(cpu, 12)) {
            case 25:
                // PPA saves the secure context for resume. The board remains powered.
                cpuSetReg(cpu, 0, 0);
                return true;
            case 29:
                cpuSetReg(cpu, 0, self.rngService(cpuGetRegExternal(cpu, 3)));
                return true;
            default: return false;
        }
    }

    uint32_t timerSource(unsigned timer) const {
        if (timer == 0) return (cm[0xc40 / 4] & 1) ? systemHz : lowHz;
        if (timer < 9) return (cm[0x1040 / 4] & (1u << (timer - 1))) ? systemHz : lowHz;
        if (timer < 11) return (cm[0xa40 / 4] & (1u << (timer - 3))) ? systemHz : lowHz;
        return 32768;
    }

    const SerialHostHooks* uartPeer(unsigned index) const {
        return index == btUart ? &btSerial : index == console ? &serial : nullptr;
    }

    bool gpioOutput(unsigned pin) const {
        const auto& bank = gpio[pin / 32];
        return (bank.output & ~bank.oe) & (1u << (pin % 32));
    }

    void armBluetooth(uint64_t now) {
        auto& port = uart[btUart];
        port.setModem(bluetooth.clearToSend(port.rts(), gpioOutput(btWakeGpio)) ? hostUartCts : 0);
        port.arm(now, true, bluetooth.pending());
    }

    void updateInfrared(uint64_t now) {
        constexpr auto index = omap3430::Rx51Infrared::timerIndex;
        const bool clocked = cm[0x1000 / 4] & (1u << omap3430::Rx51Infrared::functionalClockBit);
        infrared.update(timers[index], clocked ? timerSource(index) : 0, now);
    }

    void signals() {
        gpio[flashGpio / 32].set(flashGpio % 32, flash->irq());
        gpio[touchDavGpio / 32].set(touchDavGpio % 32, touch.touchIrq());
        gpio[omap3430::Ssi::apeResetGpio / 32].set(omap3430::Ssi::apeResetGpio % 32,
                                               ssi.apeResetReleased());
        gpio[omap3430::Ssi::cawakeGpio / 32].set(omap3430::Ssi::cawakeGpio % 32, ssi.cawake());
        gpio[ledIrqGpio / 32].set(ledIrqGpio % 32, !led.irq());
        gpio[accelIrq1 / 32].set(accelIrq1 % 32, acceleration.interrupt(0));
        gpio[accelIrq2 / 32].set(accelIrq2 % 32, acceleration.interrupt(1));
        gpio[btHostWakeGpio / 32].set(btHostWakeGpio % 32, bluetooth.pending());
        gpio[fmRxIrqGpio / 32].set(fmRxIrqGpio % 32, !fmRx.irq());
        gpio[fmTxIrqGpio / 32].set(fmTxIrqGpio % 32, !fmTx.irq());
        gpio[wifiIrqGpio / 32].set(wifiIrqGpio % 32, wifi.irq());
        if (idleUsb) {
            intc.set(92, idleUsb->irq());
            intc.set(93, idleUsb->dmaIrq());
        }
        intc.set(67, ssi.portIrq());
        intc.set(71, ssi.dmaIrq());
        intc.set(25, display.irq());
        intc.set(omap3430::Rx51Isp::irq, camera.pending());
        for (unsigned i = 0; i < gpio.size(); ++i) intc.set(29 + i, gpio[i].irq());
        for (unsigned i = 0; i < timers.size(); ++i) intc.set(timerIrqs[i], timers[i].irq());
        for (unsigned i = 0; i < spi.size(); ++i) intc.set(spiIrqs[i], spi[i].irq());
        for (unsigned i = 0; i < uart.size(); ++i) intc.set(72 + i, uart[i].irq());
        for (unsigned i = 0; i < i2c.size(); ++i) intc.set(i2cIrqs[i], i2c[i].irq());
        intc.set(7, twl.irq());
        intc.set(83, mmc[0].irq());
        intc.set(86, mmc[1].irq());
        intc.set(94, mmc[2].irq());
        for (unsigned level = 0; level < 4; ++level)
            intc.set(12 + level, (dma[2 + level] & dma[6 + level]) != 0);
        intc.select();
        if (intc.signal(0) != irq) cpuIrq(core.get(), false, irq = intc.signal(0));
        if (intc.signal(1) != fiq) cpuIrq(core.get(), true, fiq = intc.signal(1));
        if (irq || fiq) cpuArm920EndWait(core.get());
    }

    void updateJack() {
        gpio[jackGpio / 32].set(jackGpio % 32, !audio.inserted);
        const auto& switches = gpio[eciSwitch1 / 32];
        const bool tx = switches.out(eciSwitch1 % 32), bias = switches.out(eciSwitch2 % 32);
        gpio[eci0Gpio / 32].set(eci0Gpio % 32, audio.inserted && audio.mic && bias && (audio.second.reg(25) & 0xc0));
        gpio[eci1Gpio / 32].set(eci1Gpio % 32, false);
        // ADCIN2 measures the bias line with the switch in codec or ECI sense mode.
        unsigned adc = 0;
        if (audio.inserted) adc = audio.mic ? (bias && !tx ? 850 : 310) : 12;
        twl.setJackAdc(adc);
    }

    static bool usbDmaMemory(void* context, uint32_t address, void* bytes, unsigned size, bool write) {
        auto& self = *static_cast<Impl*>(context);
        if (address < ramBase || uint64_t(address - ramBase) + size > ramSize) return false;
        auto* buffer = static_cast<uint8_t*>(bytes);
        for (unsigned i = 0; i < size; ++i)
            if (!memAccess(self.mem.get(), address + i, 1, write, buffer + i)) return false;
        return true;
    }

    int batteryCurrent() const {
        const int net = int(charger.currentLimit()) - 120;
        return batteryCharge == batteryCapacity ? std::min(net, 0) : net;
    }

    void updateBattery() {
        const unsigned percent = (batteryCharge * 100 + batteryCapacity / 2) / batteryCapacity;
        const unsigned mv = percent < 80 ? 3200 + 660 * percent / 80 : 3860 + 340 * (percent - 80) / 20;
        charger.setFull(batteryCharge == batteryCapacity);
        fuelGauge.setPack(percent, mv, batteryCurrent());
        twl.setBatteryAdc(mv * 658 / 3860);
    }

    void updateCameraPower(uint64_t now) {
        const bool power = twl.camerasPowered();
        const bool front = gpioOutput(cameraFrontReset);
        const bool rear = power && !front && gpioOutput(cameraRearReset);
        camera.rear.power(rear);
        camera.front.power(power && front);
        camera.lens.power(rear);
        camera.flash.power(gpioOutput(cameraFlashEnable));
        camera.sync(now);
    }

    void tick() {
        if (cycle >= batteryNext) {
            const uint64_t elapsed = (cycle - batteryNext) / cpuHz + 1;
            const int64_t charge = batteryCharge + int64_t(elapsed) * batteryCurrent();
            batteryCharge = std::clamp<int64_t>(charge, 0, batteryCapacity);
            batteryNext += elapsed * cpuHz;
            updateBattery();
        }
        if (idleUsb && idleUsb->dmaPending()) idleUsb->serviceDma(usbDmaMemory, this);
        if (led.deadline() <= cycle) led.advance(cycle);
        if (acceleration.deadline() <= cycle) acceleration.advance(cycle);
        if (fmRx.deadline() <= cycle) fmRx.advance(cycle);
        if (fmTx.deadline() <= cycle) fmTx.advance(cycle);
        if (bluetooth.deadline() <= cycle) bluetooth.poll(cycle);
        if (wifi.deadlineNs() <= cycle * 2) wifi.advance(cycle * 2);
        if (audio.deadline() <= cycle) advanceAudio(cycle);
        advanceVoltage(cycle);
        twl.advance(cycle);
        touch.advance(cycle);
        if (ssi.deadline() <= cycle) ssi.advance(cycle);
        if (camera.deadline() <= cycle) {
            camera.advance(cycle, {dram.data.buffer, ramBase, ramSize, mainRam.get(),
                [](void* context, uint32_t address, uint32_t size) {
                    ramMarkDirty(static_cast<ArmRam*>(context), address, size);
                }});
        }
        if (display.deadline() <= cycle)
            display.advance(cycle, dram.data.buffer, ramBase, ramSize, vrfb);
        for (unsigned i = 0; i < timers.size(); ++i) timers[i].advance(cycle, cpuHz, timerSource(i));
        uart[console].arm(cycle, true, serial.pending && serial.pending(serial.context));
        armBluetooth(cycle);
        for (unsigned i = 0; i < uart.size(); ++i)
            if (cycle >= uart[i].deadline()) uart[i].tick(cycle, true, uartPeer(i));
        signals();
    }

    uint64_t nextEvent(uint64_t end) const {
        if (idleUsb && idleUsb->dmaPending()) end = std::min(end, cycle + 1);
        end = std::min({end, twl.deadline(), voltageFinish, touch.deadline(), display.deadline(),
                        audio.deadline(), ssi.deadline(), led.deadline(), acceleration.deadline(), batteryNext,
                        fmRx.deadline(), fmTx.deadline(), bluetooth.deadline(), camera.deadline()});
        for (unsigned i = 0; i < timers.size(); ++i)
            end = std::min(end, timers[i].deadline(cpuHz, timerSource(i)));
        for (const auto& port : uart) end = std::min(end, port.deadline());
        if (const auto ns = wifi.deadlineNs(); ns != UINT64_MAX)
            end = std::min(end, (ns + 1) / 2);
        return std::max(end, cycle + 1);
    }

    static unsigned dmaRequest(uint32_t ccr) { return (ccr & 31) | ((ccr >> 14) & 0x60); }

    static unsigned dmaIndex(unsigned channel) { return (0x80 + channel * 0x60) / 4; }

    void dmaStatus(unsigned channel, unsigned status) {
        const unsigned index = dmaIndex(channel);
        dma[index + 3] |= status;
        if (dma[index + 3] & dma[index + 2])
            for (unsigned level = 0; level < 4; ++level)
                if (dma[6 + level] & (1u << channel)) dma[2 + level] |= 1u << channel;
    }

    void startDma(unsigned channel, uint32_t control) {
        const uint32_t bit = 1u << channel;
        activeDma &= ~bit;
        audioDma &= ~bit;
        if (!(control & (1u << 7))) return;
        const auto request = dmaRequest(control);
        if (request == omap3430::McBsp2::txRequest || request == omap3430::McBsp2::rxRequest) {
            audioDma |= bit;
            const unsigned index = dmaIndex(channel);
            audioDmaFrame[channel] = audioDmaElement[channel] = 0;
            dma[index + 13] = dma[index + 7];
            dma[index + 14] = dma[index + 8];
            dma[index + 15] = dma[index + 16] = 0;
        } else activeDma |= bit;
    }

    void runAudioDma() {
        for (uint32_t pending = audioDma; pending; pending &= pending - 1) {
            const unsigned channel = __builtin_ctz(pending);
            const unsigned index = dmaIndex(channel);
            const unsigned control = dma[index];
            const bool capture = dmaRequest(control) == omap3430::McBsp2::rxRequest;
            if (!audio.serial.dmaEnabled(capture)) continue;
            const unsigned elements = dma[index + 5] & 0xffffff, frames = dma[index + 6] & 0xffff;
            const bool frameSync = control & (1u << 5);
            const unsigned port = capture ? omap3430::McBsp2::rxData : omap3430::McBsp2::txData;
            const unsigned modes = control >> 12 & 15;
            const uint32_t bit = 1u << channel;
            auto& address = dma[index + (capture ? 14 : 13)];
            auto& frame = audioDmaFrame[channel];
            auto& element = audioDmaElement[channel];
            bool ok = elements && frames && (dma[index + 4] & 3) == 1 &&
                dma[index + (capture ? 7 : 8)] == port && modes == (capture ? 4 : 1) &&
                (!frameSync || elements <= omap3430::McBsp2::bufferWords);
            while (ok && audio.serial.available(capture) >=
                   (frameSync ? audio.serial.threshold(capture) : 1)) {
                unsigned count = frameSync ? elements - element : 1;
                if (audio.serial.available(capture) < count) break;
                for (; count; --count) {
                    if (address & 1 || address - ramBase > ramSize - 2) {
                        ok = false;
                        break;
                    }
                    uint16_t sample = capture ? audio.serial.rxWord() : 0;
                    ok = memAccess(mem.get(), address, 2, capture, &sample);
                    if (!ok) break;
                    if (!capture) audio.serial.txWord(sample);
                    address += 2;
                    ++element;
                }
                if (count) break;
                if (element == elements) {
                    element = 0;
                    if (++frame == frames) {
                        const uint32_t link = dma[index + 1];
                        dma[index] &= ~(1u << 7);
                        audioDma &= ~bit;
                        dmaStatus(channel, 0x28);  // End of frame and block.
                        if (link & (1u << 15)) {
                            const unsigned next = link & 31;
                            auto& nextControl = dma[dmaIndex(next)];
                            nextControl |= 1u << 7;
                            startDma(next, nextControl);
                        }
                        break;
                    }
                    dmaStatus(channel, 1u << 3);
                }
            }
            dma[index + 15] = element;
            dma[index + 16] = frame;
            if (!ok) {
                dma[index] &= ~(1u << 7);
                audioDma &= ~bit;
                dmaStatus(channel, 1u << 8);
            }
        }
    }

    bool captureDmaActive() const {
        for (uint32_t pending = audioDma; pending; pending &= pending - 1)
            if (dmaRequest(dma[dmaIndex(__builtin_ctz(pending))]) == omap3430::McBsp2::rxRequest)
                return true;
        return false;
    }

    void advanceAudio(uint64_t now) {
        while (audio.deadline() <= now) {
            audio.frame(twl.speakerEnabled(), captureDmaActive(), fmRx.audible(), fmTx.transmitting());
            if (audioDma) runAudioDma();
        }
    }

    void runDma() {
        const uint32_t flashBase = (gpmc[0x78 / 4] & 0x3f) << 24;
        for (uint32_t pending = activeDma; pending; pending &= pending - 1) {
            const unsigned channel = __builtin_ctz(pending);
            const unsigned index = (0x80 + channel * 0x60) / 4;
            const unsigned control = dma[index];
            const unsigned request = dmaRequest(control);
            const unsigned sourceMode = control >> 12 & 3, destMode = control >> 14 & 3;
            const unsigned width = 1u << (dma[index + 4] & 3);
            uint32_t source = dma[index + 7], dest = dma[index + 8];
            const auto count = uint64_t(dma[index + 5] & 0xffffff) * (dma[index + 6] & 0xffff);
            const bool mmcWrite = request == 47 || request == 61;
            const bool mmcRead = request == 48 || request == 62;
            const unsigned port = request < 61 ? 1 : 0;
            const uint32_t mmcData = mmcBases[port] + 0x120;
            const bool cardInput = mmcWrite && dest == mmcData && destMode == 0;
            const bool cardOutput = mmcRead && source == mmcData && sourceMode == 0;
            const bool cardTransfer = cardInput || cardOutput;
            const bool spiTx = request == wifiDmaTx && dest == spiBases[wifiSpi] + 0x38 && destMode == 0;
            const bool spiRx = request == wifiDmaRx && source == spiBases[wifiSpi] + 0x3c && sourceMode == 0;
            const bool spiTransfer = spiTx || spiRx;
            if (spiTransfer && !spi[wifiSpi].dmaRequest(0, spiTx)) continue;
            if (cardTransfer && !mmc[port].dmaReady(cardInput)) continue;
            const auto within = [width](uint32_t addr, uint32_t base, uint32_t span) {
                return addr - base <= span - width;
            };
            const auto ram = [&](uint32_t addr) { return within(addr, ramBase, ramSize); };
            const auto nand = [&](uint32_t addr) {
                const uint32_t offset = addr - flashBase;
                return (gpmc[0x78 / 4] & 0x40) && offset <= OmapOneNand::windowBytes - width;
            };
            bool ok = count <= 1024 * 1024 && width <= 4 && sourceMode <= 1 && destMode <= 1 &&
                      (!request || ((cardTransfer || spiTransfer) && width == 4));
            for (uint64_t unit = 0; unit < count && ok; ++unit) {
                uint32_t data = 0;
                if (spiRx) data = spi[wifiSpi].dmaRead(0);
                else if (cardOutput) ok = mmc[port].transfer(false, data);
                else if (ram(source)) ok = memAccess(mem.get(), source, width, false, &data);
                else if (nand(source)) ok = flash->access(source - flashBase, width, false, &data);
                else ok = false;
                if (!ok) break;
                if (spiTx) spi[wifiSpi].dmaWrite(0, data);
                else if (cardInput) ok = mmc[port].transfer(true, data);
                else if (ram(dest)) ok = memAccess(mem.get(), dest, width, true, &data);
                else if (nand(dest)) ok = flash->access(dest - flashBase, width, true, &data);
                else ok = false;
                if (sourceMode) source += width;
                if (destMode) dest += width;
            }
            dma[index + 13] = source;
            dma[index + 14] = dest;
            dma[index] &= ~(1u << 7);
            activeDma &= ~(1u << channel);
            dmaStatus(channel, ok ? 1u << 5 : 1u << 8);
        }
    }

    bool accessDma(unsigned offset, bool write, uint32_t& value) {
        if (!write && offset == 0) { value = 0x40; return true; }
        if (!write && offset == 0x28) { value = 1; return true; }
        if (write && offset == 0x2c && (value & 2)) {
            dma.fill(0);
            activeDma = audioDma = 0;
            return true;
        }
        const unsigned regIndex = offset / 4;
        if (write && offset >= 0x80) {
            const unsigned channel = (offset - 0x80) / 0x60;
            const unsigned channelOffset = (offset - 0x80) % 0x60;
            if (channelOffset == 0x0c) { dma[regIndex] &= ~value; return true; }
            if (channelOffset == 0 && ((dma[regIndex] ^ value) & (1u << 7)))
                startDma(channel, value);
        }
        if (write && offset >= 0x08 && offset <= 0x14) {
            dma[regIndex] &= ~value;
            return true;
        }
        return reg(dma[regIndex], write, value);
    }

    void updateDssClock() {
        const uint32_t perDpll = cm[0xd44 / 4], divider = cm[0xe40 / 4] & 31;
        const unsigned multiplier = (perDpll >> 8) & 0x7ff, inputDivisor = (perDpll & 0x7f) + 1;
        display.setFunctionalClock(divider ? uint64_t(systemHz) * multiplier * 2 / inputDivisor / divider : 0);
    }

    bool accessCm(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        const unsigned module = offset & ~0xff;
        const unsigned index = offset & 0xff;
        const auto& regs = cm;
        if (!write && offset == 0xa20) {
            const bool ssiClocked = (regs[0xa00 / 4] & regs[0xa10 / 4] & 1) != 0;
            const auto sdrcIdle = (~regs[0xa10 / 4]) & (1u << 1);
            const unsigned usbStandby = (!idleUsb || idleUsb->standby()) ? 1u << 4 : 0;
            value = sdrcIdle | (ssiClocked ? 1u : 1u << 8) | usbStandby;
            return true;
        }
        if (!write && module == 0xd00 && index == 0x20) {
            const auto ctrl = regs[module / 4];
            value = ((ctrl & 7) == 7) | (((ctrl >> 16 & 7) == 7) << 1);
            return true;
        }
        if (!write && (index == 0x20 || index == 0x24 || index == 0x28)) {
            if (module == 0x000 || module == 0x900 || (module == 0xd00 && index == 0x24)) {
                value = (regs[(module + 4) / 4] & 7) == 7;
            } else value = 0;
            return true;
        }
        if (!write && index == 0x4c && module != 0xd00 && module != 0x1100) {
            value = 0x1f;
            return true;
        }
        if (write && index == 0x40)
            for (unsigned i = 0; i < timers.size(); ++i) timers[i].advance(now, cpuHz, timerSource(i));
        const bool ok = reg(cm[offset / 4], write, value);
        if (write && (offset == 0xd44 || offset == 0xe40)) updateDssClock();
        if (write && (offset == 0x1000 || offset == 0x1040)) updateInfrared(now);
        return ok;
    }

    void advanceVoltage(uint64_t now) {
        if (voltageFinish > now) return;
        uint32_t& request = prm[vcBypass / 4];
        twl.setVoltage(request & 0x7f, (request >> 8) & 0xff, request >> 16);
        request &= ~vcValid;
        voltageFinish = UINT64_MAX;
    }

    bool accessPrm(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if (offset == 0x50 && write) {
            const auto oldValue = prm[offset / 4];
            prm[offset / 4] = value & 7;
            iva.resetLines(oldValue, value, control[0x400 / 4], control[0x404 / 4],
                [this](uint32_t physical, bool store, uint32_t& word) {
                    return (physical & 3) == 0 && physical - ramBase <= ramSize - 4 &&
                           memAccess(mem.get(), physical, 4, store, &word);
                });
            return true;
        }
        if (offset == vcBypass) {
            advanceVoltage(now);
            if (write && (value & vcValid) && voltageFinish == UINT64_MAX)
                voltageFinish = now + 27ull * cpuHz / 400000;  // Three I2C bytes at 400 kHz.
        }
        const unsigned index = offset & 0xff;
        if (index == 0xe4 || index == 0xe8) {
            if (!write) value = 3;  // Current and previous power state are ON.
            return true;
        }
        if (index == 0x58 || index == 0xb0 || index == 0xb8 || offset == 0x818) {
            if (write) prm[offset / 4] &= ~value;
            else value = prm[offset / 4];
            return true;
        }
        return reg(prm[offset / 4], write, value);
    }

    bool io(uint32_t address, unsigned size, bool write, uint32_t& value, uint64_t now) {
        for (unsigned i = 0; i < uart.size(); ++i) {
            const unsigned offset = address - uartBases[i];
            if (offset >= 0x60) continue;
            auto& port = uart[i];
            if (now >= port.deadline()) port.tick(now, true, uartPeer(i));
            if (i == btUart && offset == 0x54 && write && (value & 2)) port = OmapUart{cpuHz};
            else if (!port.access(offset, size, write, value, now, true)) return false;
            if (i == btUart) armBluetooth(now);
            return true;
        }
        for (unsigned i = 0; i < i2c.size(); ++i)
            if (address - i2cBases[i] < 0x44 && size >= 2) {
                const unsigned offset = address - i2cBases[i];
                const bool ok = i2c[i].access(offset, write, value, now);
                if (write && offset == 0x1c) {
                    if (i == 0 && microSdPower != twl.microSdPowered()) {
                        microSdPower = twl.microSdPowered();
                        if (!microSdPower && microSd) vsdPowerOff(microSd.get());
                        mmc[0].connectSd(microSdPower ? microSd.get() : nullptr);
                    }
                    if (i == 0) updateCameraPower(now);
                    else camera.sync(now);
                    if (i == 1) {
                        audio.clock(now);
                        updateJack();
                    }
                }
                return ok;
            }
        if (address - omap3430::McBsp2::base < 0xc0 && size >= 2) {
            const bool ok = audio.serial.access(address - omap3430::McBsp2::base, write, value);
            if (write) audio.clock(now);
            return ok;
        }
        if (address - omap3430::McBsp2::sidetoneBase < 0x30 && size >= 2)
            return audio.serial.sideAccess(address - omap3430::McBsp2::sidetoneBase, write, value);
        for (unsigned i = 0; i < spi.size(); ++i)
            if (address - spiBases[i] < 0x100 && size == 4)
                return spi[i].access(address - spiBases[i], size, write, value);
        if (idleUsb && address - 0x480ab000 < 0x2000)
            return idleUsb->access(address - 0x480ab000, size, write, value);
        if (address - controlBase < sizeof(control))
            return wordLane(control[(address - controlBase) / 4], address, size, write, value);
        for (unsigned i = 0; i < gpio.size(); ++i)
            if (address - gpioBases[i] < 0x100 && !(address & 3) && size >= 2) {
                const auto offset = address - gpioBases[i];
                if (!write && offset == 0) { value = 0x25; return true; }
                auto& bank = gpio[i];
                const bool ok = bank.access(offset, write, value);
                if (write && (i == cameraRearReset / 32 || i == cameraFlashEnable / 32))
                    updateCameraPower(now);
                if (write && i == ledEnableGpio / 32)
                    led.setEnabled((bank.output & ~bank.oe) & (1u << (ledEnableGpio % 32)));
                if (idleUsb && write && i == usbPhyEnableGpio / 32)
                    idleUsb->setPhyEnabled((bank.output & ~bank.oe) & (1u << (usbPhyEnableGpio % 32)));
                if (write && i == headphoneEnable / 32)
                    audio.headphones.setPower((bank.output & ~bank.oe) & (1u << (headphoneEnable % 32)));
                if (write && i == codecResetGpio / 32) {
                    audio.setReset(!bank.out(codecResetGpio % 32));
                    audio.clock(now);
                }
                if (write && i == cmtResetGpio / 32) {
                    const uint32_t outputs = bank.output & ~bank.oe;
                    ssi.modemPins(outputs & (1u << (cmtPowerGpio % 32)),
                                  outputs & (1u << (cmtResetGpio % 32)),
                                  outputs & (1u << (cmtResetRequestGpio % 32)), now);
                }
                if (write && i == eciSwitch1 / 32) updateJack();
                if (write && i == fmTxResetGpio / 32) fmTx.setReset(gpioOutput(fmTxResetGpio));
                if (write && i == wifiPowerGpio / 32) wifi.setPower(gpioOutput(wifiPowerGpio));
                if (write && (i == btWakeGpio / 32 || i == btResetGpio / 32)) {
                    bluetooth.setReset(gpioOutput(btResetGpio));
                    armBluetooth(now);
                }
                if (write && i == panelResetGpio / 32)
                    panel.setReset(!bank.out(panelResetGpio % 32));
                if (write && i == touchResetGpio / 32) {
                    const bool reset = !bank.out(touchResetGpio % 32);
                    if (reset && !touchReset) touch.resetTouch();
                    touchReset = reset;
                }
                return ok;
            }
        if (address - omap3430::Ssi::base < omap3430::Ssi::size)
            return ssi.access(address - omap3430::Ssi::base, size, write, value, now,
                [this](uint32_t physical, bool store, uint32_t& word) {
                    return (physical & 3) == 0 && physical - ramBase <= ramSize - 4 &&
                           memAccess(mem.get(), physical, 4, store, &word);
                });
        if (address - omap3430::Iva2::mmuBase < omap3430::Iva2::mmuSize)
            return iva.mmu(address - omap3430::Iva2::mmuBase, size, write, value);
        if ((address & 3) || size != 4) return false;
        if (address - cmBase < sizeof(cm)) return accessCm(address - cmBase, write, value, now);
        if (address - prmBase < sizeof(prm)) return accessPrm(address - prmBase, write, value, now);
        for (unsigned i = 0; i < mmc.size(); ++i)
            if (address - mmcBases[i] < 0x200) return mmc[i].access(address - mmcBases[i], write, value);
        if (address - dmaBase < sizeof(dma)) return accessDma(address - dmaBase, write, value);
        if (address - watchdogBase < sizeof(watchdog)) {
            const auto offset = address - watchdogBase;
            if (!write && offset == 0x00) { value = 0x31; return true; }
            if (!write && offset == 0x14) { value = 1; return true; }
            if (!write && offset == 0x34) { value = 0; return true; }
            return reg(watchdog[offset / 4], write, value);
        }
        if (address - omap3430::Rx51Isp::base < omap3430::Rx51Isp::size)
            return camera.access(address - omap3430::Rx51Isp::base, write, value, now);
        if (address - dssBase < 0x200) return display.dssAccess(address - dssBase, write, value, now);
        if (address - dispcBase < 0x400) return display.dispcAccess(address - dispcBase, write, value, now);
        if (address - intcBase < 0x280) {
            const auto offset = address - intcBase;
            if (!write && offset == 0) { value = 0x40; return true; }
            return intc.access(offset, write, value);
        }
        if (address == 0x4830a204 && !write) { value = 0x4b7ae02f; return true; }
        if (address - sync32kBase < 0x20) {
            if (!write) value = address == sync32kBase + 0x10 ? omap2420::scale(now, cpuHz, lowHz) : 0;
            return true;
        }
        for (unsigned i = 0; i < timers.size(); ++i)
            if (address - timerBases[i] < 0x80) {
                const bool ok = timers[i].access(address - timerBases[i], write, value, now, cpuHz, timerSource(i));
                if (ok && write && i == omap3430::Rx51Infrared::timerIndex) updateInfrared(now);
                return ok;
            }
        if (address - sdrcBase < sizeof(sdrc)) {
            const unsigned offset = address - sdrcBase;
            if (!write && offset == 0x64) { value = (~sdrc[0x60 / 4]) & 4; return true; }
            return reg(sdrc[offset / 4], write, value);
        }
        if (vrfb.access(address - smsBase, write, value)) return true;
        if (address - smsBase < sizeof(sms)) return reg(sms[(address - smsBase) / 4], write, value);
        if (address - gpmcBase < sizeof(gpmc)) return reg(gpmc[(address - gpmcBase) / 4], write, value);
        return false;
    }

    static bool accessGraphicsBuffer(void* context, uint32_t address, uint_fast8_t size,
                                     bool write, void* bytes) {
        return static_cast<maemo_gpu::Mailbox*>(context)->accessBuffer(
            address - FROND_GPU_BUFFER_ADDRESS, size, write, bytes);
    }

    static bool accessGraphicsControl(void* context, uint32_t address, uint_fast8_t size,
                                      bool write, void* bytes) {
        return static_cast<maemo_gpu::Mailbox*>(context)->accessControl(
            address - FROND_GPU_CONTROL_ADDRESS, size, write, bytes);
    }

    static bool accessVrfb(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& self = *static_cast<Impl*>(context);
        const auto view = self.vrfb.view(address);
        uint32_t physical;
        if (size <= view.contiguousBytes(address) && view.address(address, physical) &&
            physical - ramBase <= ramSize - size)
            return memAccess(self.mem.get(), physical, size, write, data);
        auto* bytes = static_cast<uint8_t*>(data);
        for (unsigned i = 0; i < size; ++i) {
            uint32_t physical;
            if (!view.address(address + i, physical) || physical - ramBase >= ramSize ||
                !memAccess(self.mem.get(), physical, 1, write, bytes + i)) return false;
        }
        return true;
    }

    static bool accessIvaMemory(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        return static_cast<Impl*>(context)->iva.memory(address, size, write, data);
    }

    static bool accessBus(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& self = *static_cast<Impl*>(context);
        if (size != 1 && size != 2 && size != 4) return false;
        if (address < 0x40000000) {
            for (unsigned cs = 0; cs < 8; ++cs) {
                const uint32_t config = self.gpmc[(0x78 + cs * 0x30) / 4];
                const uint32_t offset = address - ((config & 0x3f) << 24);
                const uint32_t span = (16 - ((config >> 8) & 15)) << 24;
                if (!(config & 0x40) || offset > span - size) continue;
                if (cs == 0 && offset < OmapOneNand::windowBytes) {
                    const bool ok = self.flash->access(offset, size, write, data);
                    self.signals();
                    return ok;
                }
                // Enabled GPMC windows with no connected chip read as open bus.
                if (!write) std::memset(data, 0xff, size);
                return true;
            }
            return false;
        }
        uint32_t value = 0;
        if (write) std::memcpy(&value, data, size);
        const uint64_t now = self.cycle + cpuCyclesInProgress(self.core.get());
        const bool modelled = self.io(address, size, write, value, now);
        if (self.trace || (!modelled && self.unsupported)) {
            BusAccess access{cpuGetRegExternal(self.core.get(), 15), address, value, unsigned(size), write};
            if (self.trace) self.trace(self.traceContext, access);
            if (!modelled && self.unsupported) self.unsupported(self.unsupportedContext, access);
        }
        if (!write) std::memcpy(data, &value, size);
        if (self.activeDma) self.runDma();
        if (self.audioDma && modelled &&
            (address - dmaBase < sizeof(dma) || address - omap3430::McBsp2::base < 0xc0))
            self.runAudioDma();
        self.signals();
        return true;
    }
};

Omap3430::Omap3430(const std::vector<uint8_t>& kernel, std::vector<uint8_t> flash,
                   std::vector<uint8_t> otp, std::shared_ptr<CardBacking> emmc, const BootConfig& config)
    : Omap3430(kernel, std::move(flash), std::move(otp), std::move(emmc), config, nullptr) {}

Omap3430::Omap3430(const std::vector<uint8_t>& kernel, std::vector<uint8_t> flash,
                   std::vector<uint8_t> otp, std::shared_ptr<CardBacking> emmc, const BootConfig& config,
                   std::unique_ptr<maemo_gpu::Renderer> graphics)
    : impl(std::make_unique<Impl>(kernel, std::move(flash), std::move(otp), std::move(emmc), config,
                                  std::move(graphics))) {}
Omap3430::~Omap3430() = default;
ArmCpu* Omap3430::cpu() const { return impl->core.get(); }
bool Omap3430::setFast(bool enabled) { return cpuCortexA8SetJit(cpu(), enabled); }
void Omap3430::setSerial(const SerialHostHooks& hooks) { impl->serial = hooks; }
void Omap3430::traceUnsupported(void (*trace)(void*, const BusAccess&), void* context) {
    impl->unsupported = trace;
    impl->unsupportedContext = context;
}
void Omap3430::traceBus(void (*trace)(void*, const BusAccess&), void* context) {
    impl->trace = trace;
    impl->traceContext = context;
}
void Omap3430::setTouchRaw(unsigned x, unsigned y, bool pressed) {
    // The stock driver ignores identical ADC samples at the start of a contact.
    if (pressed && !impl->penDown) impl->touchZ1 = impl->touchZ1 == 256 ? 272 : 256;
    impl->penDown = pressed;
    impl->touch.setTouchRaw(x, y, pressed, impl->touchZ1);
}
bool Omap3430::setKey(unsigned linuxCode, bool pressed) { return impl->twl.setKey(linuxCode, pressed); }
void Omap3430::setPowerButton(bool pressed) {
    impl->twl.setPowerButton(pressed);
    impl->signals();
}
bool Omap3430::powered() const { return impl->twl.powerOn(); }
void Omap3430::setSlideOpen(bool open) { impl->gpio[slideGpio / 32].set(slideGpio % 32, open); }
bool Omap3430::setCameraSource(unsigned camera, const CameraSource& source) {
    return impl->camera.setSource(camera, source);
}
void Omap3430::fenceCameraSource(bool fenced) { impl->camera.fenceSource(fenced); }
void Omap3430::setCameraCover(bool open) {
    impl->gpio[cameraCoverGpio / 32].set(cameraCoverGpio % 32, open);
}
void Omap3430::setCameraButton(bool focus, bool shutter) {
    impl->gpio[cameraFocusGpio / 32].set(cameraFocusGpio % 32, !(focus || shutter));
    impl->gpio[cameraShutterGpio / 32].set(cameraShutterGpio % 32, !shutter);
}
bool Omap3430::setMicroSd(std::shared_ptr<CardBacking> backing, bool writeProtected) {
    decltype(impl->microSd) replacement{nullptr, std::free};
    if (backing) {
        if (backing->Size() % 512) return false;
        replacement.reset(vsdInit(*backing));
        if (!replacement) return false;
        vsdEnableSwitchStatus(replacement.get());
        vsdSetWriteProtect(replacement.get(), writeProtected);
    }
    impl->mmc[0].connectSd(impl->microSdPower ? replacement.get() : nullptr);
    impl->microSd = std::move(replacement);
    impl->microSdBacking = std::move(backing);
    return true;
}

void Omap3430::setMicroSdWriteProtect(bool enabled) {
    if (impl->microSd) vsdSetWriteProtect(impl->microSd.get(), enabled);
}

void Omap3430::setMicroSdCover(bool open) {
    if (impl->microSdCoverOpen == open) return;
    impl->microSdCoverOpen = open;
    impl->gpio[sdCoverGpio / 32].set(sdCoverGpio % 32, open);
}

void Omap3430::setAcceleration(int x, int y, int z) {
    impl->acceleration.setAcceleration({x, y, z}, impl->cycle);
}

void Omap3430::setAmbientLight(uint16_t broad, uint16_t infrared) {
    impl->light.setLight(broad, infrared);
}

void Omap3430::setProximity(bool near) {
    impl->gpio[proximityGpio / 32].set(proximityGpio % 32, near);
}

uint8_t Omap3430::ledBrightness(unsigned channel) const {
    return channel < 9 ? impl->led.brightness(channel) : 0;
}

int Omap3430::vibrationPwm() const { return impl->twl.vibrationPwm(); }

void Omap3430::setUsbCable(UsbCable cable) {
    if (!impl->idleUsb) return;
    using Cable = omap3430::MusbIdle::Cable;
    impl->idleUsb->setCable(cable == UsbCable::data ? Cable::Data :
                            cable == UsbCable::charger ? Cable::Charger : Cable::None);
    impl->twl.setUsbVbus(impl->idleUsb->vbusPresent());
    impl->charger.setInputLimit(cable == UsbCable::data ? 500 : cable == UsbCable::charger ? 800 : 0);
    impl->updateBattery();
}

UsbDevicePort Omap3430::usbPort() {
    return impl->idleUsb ? impl->idleUsb->port() : UsbDevicePort{};
}

void Omap3430::setBatteryLevel(unsigned percent) {
    impl->batteryCharge = Impl::batteryCapacity * std::min(percent, 100u) / 100;
    impl->updateBattery();
}

bool Omap3430::batteryCharging() const { return impl->batteryCurrent() > 0; }

void Omap3430::setHeadphones(bool inserted, bool microphone) {
    impl->audio.inserted = inserted;
    impl->audio.mic = microphone;
    impl->updateJack();
}
bool Omap3430::setBluetooth(const std::string& endpoint, std::string& error) {
    return impl->bluetooth.configure(endpoint, error);
}
std::string Omap3430::bluetoothStatus() const { return impl->bluetooth.status(); }

void Omap3430::setFmStation(unsigned khz) { impl->fmRx.setStation(khz); }
void Omap3430::setFmInput(void* context, FmInput input) {
    impl->fmInput = input;
    impl->fmInputContext = context;
    impl->audio.setFmInput(impl.get(), [](void* owner, unsigned rate) {
        auto& board = *static_cast<Impl*>(owner);
        return board.fmInput ? board.fmInput(board.fmInputContext, rate) & board.fmRx.dacMask() : 0u;
    });
}

void Omap3430::setFmOutput(void* context, FmOutput output) {
    impl->fmOutput = output;
    impl->fmOutputContext = context;
    impl->audio.setFmOutput(impl.get(), [](void* owner, uint64_t clock, unsigned rate, uint32_t sample) {
        auto& board = *static_cast<Impl*>(owner);
        if (board.fmOutput) board.fmOutput(board.fmOutputContext, clock, rate, sample & board.fmTx.lineMask());
    });
}
bool Omap3430::setWifiNetwork(bool enabled) { return impl->wifi.setNetwork(enabled); }

void Omap3430::setInfraredOutput(void* context, InfraredOutput output) {
    impl->infrared.setOutput(context, output, impl->cycle);
}

void Omap3430::setAudioQueue(AudioQueue* queue) { impl->audio.queue = queue; }
void Omap3430::setAudioInputSource(const AudioInputSource* source) { impl->audio.input = source; }
void Omap3430::fenceAudioInput(bool fenced) {
    impl->audio.fenced = fenced;
    const auto* source = impl->audio.input;
    if (source && source->fence) source->fence(source->context, fenced);
}
AudioInputDemand Omap3430::audioInputDemand() const {
    auto demand = impl->audio.demand();
    demand.active &= impl->captureDmaActive();
    return demand;
}
const std::vector<uint32_t>& Omap3430::displayPixels() const { return impl->display.frame(); }
unsigned Omap3430::displayBrightness() const {
    return impl->display.lcdActive() ? impl->panel.brightness() : 0;
}
uint64_t Omap3430::displayFrameNumber() const { return impl->display.frameNumber(); }
uint64_t Omap3430::clocks() const { return impl->cycle; }
uint64_t Omap3430::idleClocks() const { return impl->idle; }

void Omap3430::runUntil(uint64_t end) {
    while (impl->cycle < end) {
        impl->tick();
        const uint64_t next = impl->nextEvent(end);
        if (!impl->twl.powerOn()) {
            impl->idle += end - impl->cycle;
            impl->cycle = end;
        } else if (cpuArm920Waiting(cpu())) {
            impl->idle += next - impl->cycle;
            impl->cycle = next;
        } else {
            const uint32_t budget = std::min<uint64_t>(next - impl->cycle, 512);
            const auto ran = cpuCycleAnyKind(cpu(), budget);
            impl->cycle += ran ? ran : 1;
        }
    }
    impl->tick();
}

#include "omap3430_snapshot.ipp"
