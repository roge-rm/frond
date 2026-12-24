#include "pxa3xx_Registers.h"
#include "savestate/savestateAll.h"

#include "CPU.h"
#include "cputil.h"
#include "mem.h"
#include "pxa_IC.h"
#include "xscale_cost.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace {
constexpr uint32_t gpioBase = 0x40e00000, mfpBase = 0x40e10000;
constexpr uint32_t servicePowerBase = 0x40f50000, appPowerBase = 0x40f40000;
constexpr uint32_t oneWireBase = 0x41b00000, clockBase = 0x41340000, oscillator = 0x41350000;
constexpr uint32_t miniLcdBase = 0x46000000, dmcBase = 0x48100000, smcBase = 0x4a000000;
constexpr uint32_t wtmControlAddress = 0x43000010;
constexpr uint32_t d0cs = 1u << 26;
constexpr unsigned oneWireIrq = 44;
constexpr uint32_t pmuEnable = 1, pmuResetEvents = 2, pmuResetCycles = 4, pmuDivide = 8;
constexpr uint32_t rdh = 1u << 31, mts = 0x7700, dStatus = 7;

struct Region {
    uint32_t address, size;
};

constexpr Region regions[] = {
    {gpioBase, 0x1000}, {mfpBase, 0x10000}, {servicePowerBase, 0xc0}, {servicePowerBase + 0xe4, 0x3c},
    {appPowerBase, 0x1000}, {oneWireBase, 0x1000}, {clockBase, 0x1000}, {oscillator, 0x1000},
    {wtmControlAddress, 4}, {0x54100000, 0x600}, {0x54101080, 4}, {miniLcdBase, 0x10000}, {dmcBase, 0x1000}, {smcBase, 0x1000},
};

// PXA31x pad addresses, Vol. I table 16.
constexpr uint16_t mfpRanges[][2] = {
    {0x0b4, 0x0cc}, {0x200, 0x248}, {0x250, 0x2ec}, {0x400, 0x538}, {0x600, 0x678},
};
constexpr std::array<uint16_t, 17> dmcOffsets{{
    0x00, 0x04, 0x40, 0x50, 0x60, 0x68, 0x70, 0x78, 0x80, 0x90, 0x100, 0x110, 0x114, 0x118, 0x11c, 0x120, 0x124,
}};
constexpr std::array<uint16_t, 14> smcOffsets{{
    0x08, 0x0c, 0x14, 0x1c, 0x28, 0x30, 0x38, 0x68, 0x80, 0x84, 0x88, 0x8c, 0x90, 0xa0,
}};
constexpr std::array<uint16_t, 11> servicePowerOffsets{{
    0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x88, 0x94, 0x98, 0x100,
}};
constexpr std::array<uint16_t, 14> appPowerOffsets{{
    0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x2c, 0x30, 0x34, 0x38,
}};

void valueRegister(uint32_t& reg, bool write, uint32_t& value, uint32_t mask = 0xffffffff) {
    if (write)
        reg = value & mask;
    else
        value = reg;
}

template <size_t N>
bool tableRegister(const std::array<uint16_t, N>& offsets, std::array<uint32_t, N>& regs,
                   uint32_t offset, bool write, uint32_t& value, bool clearOnWrite = false) {
    const auto entry = std::find(offsets.begin(), offsets.end(), offset);
    if (entry == offsets.end()) return false;
    auto& reg = regs[entry - offsets.begin()];
    if (write && clearOnWrite)
        reg &= ~value;
    else
        valueRegister(reg, write, value);
    return true;
}
}

Pxa3xxRegisters::Pxa3xxRegisters(ArmMem* memory, ArmCpu* cpu, PxaIc* interrupt)
    : memory(memory), cpu(cpu), ic(interrupt) {
    for (const auto& region : regions)
        if (!memRegionAdd(memory, region.address, region.size, Access, this))
            ERR("cannot map PXA310 registers");
    pinControl.fill(0x0840);
    servicePower[1] = 1;
    applicationPower[0] = rdh | 0x2200;
    applicationPower[1] = 1;
    cycleAnchor = cpuCoreCycles(cpu);
    pxaIcSetWakeCallback(ic, [](void* context) {
        auto& regs = *static_cast<Pxa3xxRegisters*>(context);
        if (regs.powerMode == 1) {
            regs.powerMode = 0;
            cpuWakeup(regs.cpu);
        }
    }, this);
    ArmCoprocessor coprocessor{};
    coprocessor.regXfer = Cp14;
    coprocessor.userData = this;
    cpuCoprocessorRegister(cpu, 14, &coprocessor);
    SyncCost();
}

Pxa3xxRegisters::~Pxa3xxRegisters() {
    pxaIcSetWakeCallback(ic, nullptr, nullptr);
    ArmCoprocessor coprocessor{};
    cpuCoprocessorRegister(cpu, 14, &coprocessor);
    for (const auto& region : regions)
        memRegionRemove(memory, region.address, region.size, this);
}

bool Pxa3xxRegisters::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer) {
    auto& regs = *static_cast<Pxa3xxRegisters*>(context);
    uint32_t value = 0;
    if (write && size == 4) std::memcpy(&value, buffer, 4);
    if (size != 4 || (address & 3) || !regs.Transfer(address, write, value)) {
        std::fprintf(stderr, "PXA310: unsupported %s at 0x%08x\n", write ? "write" : "read", address);
        return false;
    }
    if (!write) std::memcpy(buffer, &value, 4);
    return true;
}

bool Pxa3xxRegisters::Transfer(uint32_t address, bool write, uint32_t& value) {
    // CTMCR is used by the OAL before storing the suspend hand-off in SRAM.
    if (address == wtmControlAddress) {
        valueRegister(wtmControl, write, value, 0x0d);
        return true;
    }
    const uint32_t base = address & ~0xfffu, offset = address & 0xfff;
    if (address >= mfpBase && address < mfpBase + 0x10000) {
        const auto pad = address - mfpBase;
        for (const auto& range : mfpRanges) {
            if (pad < range[0] || pad > range[1]) continue;
            if (write) pinControl[pad / 4] = value;
            else value = pinControl[pad / 4];
            return true;
        }
        // Unimplemented pads are read as zero and writes are ignored (Vol. I 4.7.2).
        if (!write) value = 0;
        return true;
    }
    switch (base) {
        case gpioBase: return Gpio(offset, write, value);
        case servicePowerBase:
        case appPowerBase: return Power(address, write, value);
        case oneWireBase: return OneWire(offset, write, value);
        case clockBase:
        case oscillator: return Clock(address, write, value);
        case miniLcdBase:
            if (offset > 0x10) return false;
            valueRegister(miniLcd[offset / 4], write, value);
            if (write && offset == 0x10) miniLcdFrames = value & 0x3ffff;
            return true;
        case 0x4600f000:
            if (offset == 0xe00 || offset == 0xe04 || offset == 0xe80) {
                valueRegister(arbiter[(offset & 0x80) ? 2 : (offset & 4) / 4], write, value);
                return true;
            }
            if (offset < 0xf00 || offset > 0xf0c) return false;
            valueRegister(monitorEvents[(offset - 0xf00) / 4], write, value);
            return true;
        case 0x54100000:
            // Disconnected U2DC. Complete FIFO allocation and keep endpoints idle.
            if (offset == 0) {
                valueRegister(usbControl, write, value, (1u << 29) | 1);
            } else if (offset == 0x04 || offset == 0x08) {
                valueRegister(usbIrqEnable[offset / 4 - 1], write, value);
            } else if (offset == 0x0c || offset == 0x10 || (offset >= 0x100 && offset < 0x140)) {
                if (!write) value = 0;
            } else if (offset == 0x20) {
                // U2DOTGCR has no negotiated HNP or pending synchronous-mode switch.
                if (write && (value & 2)) {
                    usbUlpiConfig[0] |= 0x40;
                    usbUlpiConfig[1] &= ~7;
                }
                valueRegister(usbOtgControl, write, value, 0x8000003d);
            } else if (offset == 0x24) {
                valueRegister(usbOtgIrqEnable, write, value, 0x00037f7f);
            } else if (offset == 0x28) {
                if (!write) value = 0;  // No interrupt edge from the idle ULPI transceiver.
            } else if (offset == 0x2c) {
                if (write) return false;
                const auto modes = usbUlpiConfig[1];
                value = (usbUlpiConfig[0] & 0x40 ? 0u : 1u << 31) |
                        ((modes & 1u) << 30) | ((modes & 2u) << 28) | ((modes & 4u) << 26);
            } else if (offset == 0x30) {
                if (write) {
                    usbUlpiAccess = value & 0x013fff00;  // RUN clears at the end of the PHY access.
                    const unsigned reg = value >> 16 & 0x3f;
                    if ((value & (1u << 25)) && reg >= 4 && reg < 22) {
                        auto& config = usbUlpiConfig[(reg - 4) / 3];
                        const uint8_t byte = value >> 8;
                        if (value & (1u << 24)) usbUlpiAccess |= config;
                        else if ((reg - 4) % 3 == 0) config = byte;
                        else if ((reg - 4) % 3 == 1) config |= byte;
                        else config &= ~byte;
                    }
                } else value = usbUlpiAccess;
            } else if (offset == 0x34) {
                valueRegister(usbHostPortControl, write, value, 0x367);
            } else if (offset >= 0x404 && offset < 0x444) {
                valueRegister(usbEndpointConfig[(offset - 0x404) / 4], write, value);
            } else if (offset >= 0x504 && offset < 0x544) {
                valueRegister(usbEndpointInfo[(offset - 0x504) / 4], write, value);
            } else {
                return false;
            }
            return true;
        case 0x54101000:
            // The OBM configures the idle USB device DMA controller.
            valueRegister(usbDmaControl, write, value);
            return true;
        case dmcBase:
            // The OBM writes these reserved offsets during DMC setup.
            if (offset == 0x128 || offset == 0x12c || offset == 0xffc) {
                if (!write) value = 0;
                return true;
            }
            // RCOMP calibration completes before the next register read.
            if (offset == 0x100 && write) value &= ~(1u << 31);
            return tableRegister(dmcOffsets, dmc, offset, write, value, offset == 0x78);
        case smcBase:
            return tableRegister(smcOffsets, smc, offset, write, value);
        default: return false;
    }
}

bool Pxa3xxRegisters::Gpio(uint32_t offset, bool write, uint32_t& value) {
    if (offset >= 0x400) {
        const unsigned operation = (offset - 0x400) / 0x20;
        if (operation >= 6 || (offset & 0x1f) >= 0x10) return false;
        auto& bank = banks[(offset & 0xf) / 4];
        auto& reg = operation < 2 ? bank.direction : operation < 4 ? bank.rise : bank.fall;
        if (write) {
            if (operation & 1)
                reg &= ~value;
            else
                reg |= value;
        } else {
            value = 0;
        }
        return true;
    }
    if (offset > 0x148) return false;
    const unsigned bank = offset >= 0x100 ? 3 : (offset / 4) % 3;
    if (bank == 3 && ((offset - 0x100) % 12)) return false;
    auto& gpio = banks[bank];
    switch ((offset & 0xff) / 12) {
        case 0:
            if (write) return false;
            value = gpio.Level();
            if (gpioLevels) value = gpioLevels(gpioContext, bank, value, gpio.outputs & gpio.direction);
            return true;
        case 1: valueRegister(gpio.direction, write, value); return true;
        case 2:
            if (write) gpio.outputs |= value;
            else value = 0;
            return true;
        case 3:
            if (write) gpio.outputs &= ~value;
            else value = 0;
            return true;
        case 4: valueRegister(gpio.rise, write, value); return true;
        case 5: valueRegister(gpio.fall, write, value); return true;
        case 6:
            if (write) {
                gpio.edges &= ~value;
                GpioIrq();
            } else {
                value = gpio.edges;
            }
            return true;
        default: return false;
    }
}

void Pxa3xxRegisters::SetGpioInput(unsigned pin, bool level) {
    if (pin >= banks.size() * 32) return;
    auto& gpio = banks[pin / 32];
    const uint32_t mask = 1u << (pin % 32), old = gpio.Level();
    if (level)
        gpio.inputs |= mask;
    else
        gpio.inputs &= ~mask;
    const uint32_t changed = old ^ gpio.Level();
    gpio.edges |= changed & (level ? gpio.rise : gpio.fall);
    GpioIrq();
}

bool Pxa3xxRegisters::GpioOutput(unsigned pin) const {
    const auto& bank = banks[pin / 32];
    return (bank.outputs & bank.direction) & (1u << (pin % 32));
}

void Pxa3xxRegisters::GpioIrq() {
    pxaIcInt(ic, PXA_I_GPIO_0, banks[0].edges & 1);
    pxaIcInt(ic, PXA_I_GPIO_1, banks[0].edges & 2);
    pxaIcInt(ic, PXA_I_GPIO_all, (banks[0].edges & ~3u) || banks[1].edges || banks[2].edges || banks[3].edges);
}

bool Pxa3xxRegisters::Clock(uint32_t address, bool write, uint32_t& value) {
    switch (address) {
        case clockBase:
            if (write) {
                if (accr != value) cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
                accr = value;
                SyncCost();
            } else {
                value = accr;
            }
            return true;
        case clockBase + 4:
            if (write) return false;
            // XPLL and SPLL lock when enabled. ACSR reports the running PLL ratios.
            value = (accr & ~0x3000071fu) | activeCoreRatios | ((accr & 0xc0000000u) ^ 0xc0000000u) >> 2;
            return true;
        case clockBase + 8:
            if (write)
                aicsr = (value & 0x11) | ((aicsr & 0x22) & ~value);
            else
                value = aicsr;
            return true;
        case clockBase + 0xc: valueRegister(cken[0], write, value); return true;
        case clockBase + 0x10:
            valueRegister(cken[1], write, value);
            if (write && powerChange) powerChange(powerContext);
            return true;
        case clockBase + 0x14: valueRegister(ac97Div, write, value); return true;
        case oscillator:
            if (write)
                oscc = value & 0xfff;
            else
                value = oscc | (1u << 12);
            return true;
        default: return false;
    }
}

bool Pxa3xxRegisters::ClockEnabled(unsigned line) const {
    return line < 64 && (cken[line / 32] & (1u << (line % 32)));
}

uint32_t Pxa3xxRegisters::CoreClockHz() const {
    if (accr & d0cs) return 60000000;
    const uint32_t xl = activeCoreRatios & 0x1f, xn = (activeCoreRatios >> 8) & 7;
    return 13000000 * xl * xn;
}

Pxa3xxRegisters::Clocks Pxa3xxRegisters::RunningClocks() const {
    const auto clocks = cost::pxa310Clocks(activeCoreRatios, accr);
    return {uint32_t(clocks.core), uint32_t(clocks.bus), uint32_t(clocks.memory)};
}

// The cost model's clocks follow every change of these registers. They aren't saved.
void Pxa3xxRegisters::SyncCost() {
    const auto clocks = RunningClocks();
    cpuSetCostClocks(cpu, clocks.core, clocks.bus, clocks.memory);
}

bool Pxa3xxRegisters::Power(uint32_t address, bool write, uint32_t& value) {
    const uint32_t offset = address & 0xfff;
    if (address >= servicePowerBase && offset == 0x18) {
        constexpr uint32_t input = 1u, edge = 1u << 29;
        auto& pecr = servicePower[6];
        if (write) {
            pecr = (value & ~(input | edge)) | (pecr & input) | ((pecr & edge) & ~value);
            UpdateExternalWakeIrq();
        } else {
            value = pecr;
        }
        return true;
    }
    if (address >= servicePowerBase)
        return tableRegister(servicePowerOffsets, servicePower, offset, write, value,
                             offset == 0x04 || offset == 0x14);
    if (offset == 0) {
        auto& ascr = applicationPower[0];
        if (write)
            ascr = (value & (rdh | mts)) | ((ascr & dStatus) & ~value);
        else
            value = ascr;
        return true;
    }
    return tableRegister(appPowerOffsets, applicationPower, offset, write, value,
                         offset == 0x04 || offset == 0x0c || offset == 0x14 ||
                         offset == 0x1c || offset == 0x24);
}

void Pxa3xxRegisters::UpdateExternalWakeIrq() {
    constexpr uint32_t enabled = 1u << 28, edge = 1u << 29;
    pxaIcInt(ic, 49, (servicePower[6] & (enabled | edge)) == (enabled | edge));
}

void Pxa3xxRegisters::SetExternalWakeInput(bool level, bool reportEdge) {
    constexpr uint32_t input = 1u, output = 1u << 4, edge = 1u << 29;
    auto& pecr = servicePower[6];
    if ((pecr & output) || bool(pecr & input) == level) return;
    pecr = (pecr & ~input) | (level ? input : 0);
    if (!reportEdge) return;
    pecr |= edge;
    UpdateExternalWakeIrq();
    SetApplicationWake(1u);
    SetSystemWake(level ? 1u : 4u);
}

void Pxa3xxRegisters::ResumeSleep() {
    const bool deep = DeepSleeping();
    powerMode = 0;
    if (deep) {
        // S2/D3 wakes at the boot ROM hand-off with retained SRAM and DDR.
        if (resume) resume(resumeContext, true);
        else cpuWakeup(cpu);
    } else {
        cpuWakeup(cpu);
        if (resume) resume(resumeContext, false);
    }
}

void Pxa3xxRegisters::SetSystemWake(uint32_t sources) {
    const uint32_t enabled = sources & servicePower[4];  // PWER
    servicePower[5] |= enabled;                        // PWSR
    const uint32_t source = (enabled & 5 ? 1u : 0) | (enabled & (1u << 31));
    if (DeepSleeping() && enabled) {
        applicationPower[3] |= source & applicationPower[2];
        ResumeSleep();
    }
}

void Pxa3xxRegisters::SetApplicationWake(uint32_t sources) {
    size_t enable;
    switch (powerMode) {
        case 2: enable = 8; break;
        case 3: enable = 4; break;
        case 6: enable = 2; break;
        default: return;  // S3 (mode 7) wakes only through PWER.
    }
    const uint32_t enabled = sources & applicationPower[enable];
    applicationPower[enable + 1] |= enabled;
    if (enabled) ResumeSleep();
}

void Pxa3xxRegisters::TickMiniLcd() {
    if (!(miniLcd[4] & (1u << 31)) || !miniLcdFrames) return;
    if (!--miniLcdFrames) SetApplicationWake(1u << 18);
}

void Pxa3xxRegisters::AttachOneWire(OneWireTransfer transfer, void* context) {
    oneWireTransfer = transfer;
    oneWireContext = context;
}

bool Pxa3xxRegisters::OneWire(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            if (write) {
                oneWireCommand = value & 0x06;
                if (value & 1) {
                    oneWireStatus = oneWireTransfer ? 0x0d : 0x0f;
                    if (oneWireTransfer) oneWireTransfer(oneWireContext, true, 0);
                    oneWireCommand &= ~2u;
                }
            } else {
                value = oneWireCommand | 8;  // The bus is pulled high between transfers.
            }
            break;
        case 0x04:
            if (write) {
                oneWireData = oneWireTransfer ? oneWireTransfer(oneWireContext, false, value) : 0xff;
                oneWireStatus |= 0x1c;
            } else {
                value = oneWireData;
                oneWireStatus &= ~0x10;
            }
            break;
        case 0x08:
            if (write) return false;
            value = oneWireStatus;
            oneWireStatus &= ~1u;
            break;
        case 0x0c:
            if (write) oneWireEnable = value & 0x9d;
            else value = oneWireEnable;
            break;
        case 0x10:
            if (write) oneWireDiv = value & 0x1f;
            else value = oneWireDiv;
            break;
        default: return false;
    }
    OneWireIrq();
    return true;
}

void Pxa3xxRegisters::OneWireIrq() {
    pxaIcInt(ic, oneWireIrq, oneWireStatus & oneWireEnable & 0x1d);
}

void Pxa3xxRegisters::SyncCycleCounter() {
    const uint64_t now = cpuCoreCycles(cpu);
    if ((perfControl & pmuEnable) && now >= cycleAnchor) {
        uint64_t elapsed = now - cycleAnchor;
        if (perfControl & pmuDivide) {
            elapsed += cycleDividerPhase;
            cycleDividerPhase = elapsed & 63;
            elapsed >>= 6;
        }
        const uint64_t sum = cycleCount + elapsed;
        cycleCount = sum;
        if (sum >> 32) perfOverflow |= 1;
    }
    cycleAnchor = now;
}

bool Pxa3xxRegisters::PerfCounter(uint8_t crn, uint8_t crm, bool read, uint32_t& value) {
    SyncCycleCounter();
    if (crm == 1) {
        switch (crn) {
            case 0:
                if (read) {
                    value = 0x14000000 | perfControl;
                } else {
                    if (value & pmuResetEvents) eventCounters.fill(0);
                    if (value & pmuResetCycles) cycleCount = 0;
                    if ((value & pmuResetCycles) || ((value ^ perfControl) & pmuDivide)) cycleDividerPhase = 0;
                    perfControl = value & (pmuEnable | pmuDivide);
                }
                break;
            case 1: valueRegister(cycleCount, !read, value); break;
            case 4: valueRegister(perfIrqEnable, !read, value, 0x1f); break;
            case 5:
                if (read) value = perfOverflow;
                else perfOverflow &= ~value;
                break;
            case 8: valueRegister(perfEventSelect, !read, value); break;
            default: return false;
        }
    } else if (crm == 2 && crn < eventCounters.size()) {
        valueRegister(eventCounters[crn], !read, value);
    } else {
        return false;
    }
    pxaIcInt(ic, PXA_I_PMU, perfIrqEnable & perfOverflow);
    return true;
}

bool Pxa3xxRegisters::Cp14(ArmCpu* cpu, void* context, bool two, bool read, uint8_t op1,
                           uint8_t rx, uint8_t crn, uint8_t crm, uint8_t op2) {
    auto& regs = *static_cast<Pxa3xxRegisters*>(context);
    if (two || op1 || op2) return false;
    uint32_t value = read ? 0 : cpuGetRegExternal(cpu, rx);
    if (crm) {
        if (!regs.PerfCounter(crn, crm, read, value)) return false;
    } else switch (crn) {
        case 6:
            if (read) {
                value = regs.clkcfg;
            } else {
                regs.clkcfg = value & 1;
                // F changes XL and XN. T changes only the divider XN.
                const uint32_t mask = value & 2 ? 0x71f : value & 1 ? 0x700 : 0;
                const uint32_t ratios = (regs.activeCoreRatios & ~mask) | (regs.accr & mask);
                if ((ratios & 0x1f) && (ratios & 0x700) && ratios != regs.activeCoreRatios) {
                    regs.activeCoreRatios = ratios;
                    regs.SyncCost();
                    cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
                }
                if ((value & 2) && (regs.aicsr & 1)) regs.aicsr |= 2;
            }
            break;
        case 7:
            if (!read) {
                const uint32_t mode = value & 7;
                if (mode == 4) return false;
                if (mode == 5) {
                    regs.accr |= d0cs;
                    regs.SyncCost();
                    cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
                    break;
                }
                if (mode == 1 && pxaIcIdleWakePending(regs.ic)) {
                    regs.powerMode = 0;
                    cpuWakeup(cpu);
                    break;
                }
                regs.powerMode = mode;
                if (mode == 2) regs.applicationPower[0] |= 4;
                if (mode == 3) regs.applicationPower[0] |= 2;
                // S3 takes the same retained boot path as D3 (ASSUMPTION, no S3 resume evidence).
                if (mode == 6 || mode == 7) {
                    regs.applicationPower[0] |= rdh | 1;
                    regs.servicePower[1] |= 1;  // PSR[SS2S] selects the retained boot path.
                }
                if (mode) cpuSetSleeping(cpu);
                if (regs.powerChange) regs.powerChange(regs.powerContext);
            }
            break;
        case 10:
            // The OAL sets trace mode in DCSR. The trace buffer stays empty.
            valueRegister(regs.debugControl, !read, value, 0x80000003);
            break;
        case 11:
        case 12:
        case 13:
            value = 0;
            break;
        default: return false;
    }
    if (read) cpuSetReg(cpu, rx, value);
    return true;
}

template <typename T>
void Pxa3xxRegisters::DoSaveLoad(T& state) {
    for (auto& bank : banks)
        state.Do32(bank.inputs).Do32(bank.outputs).Do32(bank.direction)
            .Do32(bank.rise).Do32(bank.fall).Do32(bank.edges);
    for (auto& value : pinControl) state.Do16(value);
    for (auto& value : miniLcd) state.Do32(value);
    for (auto& value : dmc) state.Do32(value);
    for (auto& value : usbIrqEnable) state.Do32(value);
    for (auto& value : usbEndpointConfig) state.Do32(value);
    for (auto& value : usbEndpointInfo) state.Do32(value);
    for (auto& value : smc) state.Do32(value);
    for (auto& value : servicePower) state.Do32(value);
    for (auto& value : applicationPower) state.Do32(value);
    for (auto& value : monitorEvents) state.Do32(value);
    for (auto& value : arbiter) state.Do32(value);
    for (auto& value : cken) state.Do32(value);
    for (auto& value : eventCounters) state.Do32(value);
    state.Do32(miniLcdFrames).Do32(usbDmaControl).Do32(usbControl).Do32(debugControl)
        .Do32(accr).Do32(aicsr).Do32(ac97Div).Do32(oscc).Do32(activeCoreRatios).Do32(clkcfg).Do32(powerMode)
        .Do32(perfControl).Do32(cycleCount).Do32(perfEventSelect).Do32(perfIrqEnable).Do32(perfOverflow)
        .Do64(cycleAnchor).Do32(cycleDividerPhase)
        .Do8(oneWireCommand).Do8(oneWireData).Do8(oneWireStatus).Do8(oneWireEnable).Do8(oneWireDiv);
}

template <typename T>
void Pxa3xxRegisters::Save(T& state) {
    SaveChunkHelper helper(*state.GetChunk(ChunkType::pxa3xxRegisters, 3));
    DoSaveLoad(helper);
    helper.Do32(wtmControl).Do32(usbOtgControl).Do32(usbOtgIrqEnable)
        .Do32(usbUlpiAccess).Do32(usbHostPortControl).DoBuffer(usbUlpiConfig.data(), usbUlpiConfig.size());
}

void Pxa3xxRegisters::Load(SavestateLoader<ChunkType>& loader) {
    uint32_t version;
    auto* chunk = loader.GetChunkOrFail(ChunkType::pxa3xxRegisters, 3, "PXA310 registers", version);
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper);
    if (version >= 2) helper.Do32(wtmControl);
    else wtmControl = 0;
    if (version >= 3)
        helper.Do32(usbOtgControl).Do32(usbOtgIrqEnable)
            .Do32(usbUlpiAccess).Do32(usbHostPortControl).DoBuffer(usbUlpiConfig.data(), usbUlpiConfig.size());
    else {
        usbOtgControl = usbOtgIrqEnable = usbUlpiAccess = usbHostPortControl = 0;
        usbUlpiConfig.fill(0);
        usbUlpiConfig[0] = 0x41;
    }
    if (!CoreClockHz() || cycleDividerPhase > 63) loader.NotifyError();
    else SyncCost();
}
template void Pxa3xxRegisters::Save(Savestate<ChunkType>&);
template void Pxa3xxRegisters::Save(SavestateProbe<ChunkType>&);
