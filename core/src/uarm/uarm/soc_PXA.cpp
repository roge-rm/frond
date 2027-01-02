#include "mmiodev_MemoryStickController.h"
#include "CPU.h"
#include "icache.h"
// clang-format off
#include "soc_generic_impl.h" // IWYU pragma: keep
// clang-format on

#include "clie_nx_cf.h"
#include "soc_PXA.h"
#include "h4350_board.h"
#include "a300_board.h"
#include "x51v_board.h"
#include "x51v_boot.h"
#include "lifedrive_board.h"
#include "palm_doc_board.h"
#include "treo650_board.h"
#include "treo650_firmware.h"
#include "treo680_import.h"
#include "TreoCellularNetwork.h"
#include "xscale_cost.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>

#include "CPU.h"
#include "MMU.h"
#include "RAM.h"
#include "ROM.h"
#include "cputil.h"
#include "device.h"
#include "device_configuration.h"
#include "keys.h"
#include "net/WifiRouter.h"
#include "pace_patch.h"
#include "patch68k.h"
#include "patch_dispatch.h"
#include "patches.h"
#include "peephole.h"
#include "pxa255_DSP.h"
#include "pxa255_UDC.h"
#include "pxa270_IMC.h"
#include "pxa270_KPC.h"
#include "pxa270_OHCI.h"
#include "Bcm2045Usb.h"
#include "machine_state_archive.h"
#include "pxa270_UDC.h"
#include "pxa270_WMMX.h"
#include "pxa_AC97.h"
#include "pxa_DMA.h"
#include "poodle_peripherals.h"
#include "pxa_GPIO.h"
#include "pxa_I2C.h"
#include "pxa_I2S.h"
#include "pxa_IC.h"
#include "pxa_LCD.h"
#include "w100_display.h"
#include "pxa_MMC.h"
#include "pxa_MemCtrl.h"
#include "pxa_PWM.h"
#include "pxa_PwrClk.h"
#include "spitz_nand.h"
#include "tosa_board.h"
#include "tosa_wifi.h"
#include "tungsten_t3_board.h"
#include "spitz_pcmcia.h"
#include "pxa_RTC.h"
#include "pxa_SSP.h"
#include "pxa_TIMR.h"
#include "pxa_UART.h"
#include "reschedule.h"
#include "rom_info5.h"
#include "syscall_dispatch.h"
#include "native_boundary.h"
#include "deviceSonyTG50.h"
#include "md5.h"
#include "sync/Sha256.h"
#include "audio_queue.h"
#include "PalmSdioWifi.h"

#define SAVESTATE_VERSION 2

#define CPUID_PXA210 0x69052922ul
#define CPUID_PXA250 0x69052902ul
#define CPUID_PXA255 0x69052D06ul  // spepping A0
#define CPUID_PXA260 0x69052D06ul  // spepping B1
#define CPUID_PXA270 0x69054114ul  // stepping C0

#define SRAM_BASE 0x5c000000ul
#define SRAM_SIZE 0x00040000ul

#define ROM_BASE 0x00000000UL
#define RAM_BASE 0xA0000000UL

// The Treo 650's PACE, run in place like the ROM PACE of the Zodiac, Z22, T and CLIÉ (paceDiscoverZodiac sites), at
// the virtual address Palm OS runs it from. Guest runs stop with the native pc break, which keeps Fast's translated
// code out of the run, so Exact and Fast run a guest call the same way and the blocks stay valid.
class SocPXA::TreoPace final : public RomPace {
   public:
    explicit TreoPace(SocPXA& soc) : soc(soc) {}

    const ZodiacPaceSites& PaceSites() const override { return sites; }
    bool GuestCallPending() const override { return guestCall; }

    bool GuestRegisters(uint32_t (&registers)[16], uint32_t* cpsr = nullptr) const override {
        std::memcpy(registers, cpuGetRegisters(soc.cpu), sizeof(registers));
        if (cpuIsThumb(soc.cpu)) registers[15] |= 1;
        if (cpsr) *cpsr = cpuGetRegExternal(soc.cpu, ARM_REG_NUM_CPSR);
        return true;
    }

    bool SetGuestRegister(unsigned reg, uint32_t value) override {
        if (!guestCall || cpuIsThumb(soc.cpu) || reg > ARM_REG_NUM_CPSR) return false;
        // The call sites and the return stop are ARM. Flags and interrupt masks go back in the same mode.
        if (reg == ARM_REG_NUM_CPSR) {
            if ((value & 0x3f) != (cpuGetRegExternal(soc.cpu, ARM_REG_NUM_CPSR) & 0x3f)) return false;
        } else if (reg == 15 && (value & 3)) {
            return false;
        }
        cpuSetReg(soc.cpu, reg, value);
        return true;
    }

    bool ReadGuest(uint32_t address, void* data, uint32_t size) override { return Access(address, data, size, false); }
    bool WriteGuest(uint32_t address, const void* data, uint32_t size) override {
        return Access(address, const_cast<void*>(data), size, true);
    }
    void SetTrap0Hook(std::function<bool()> hook) override { trap0Hook = std::move(hook); }
    bool SkipTrap0Callout() override { return SetGuestRegister(15, sites.trap0Site + 4); }
    // Runs to the DAL doze, which the kernel idle loop calls with the scheduler's idle flag set, and calls EvtWakeup
    // there in its place, as an interrupt routine would, so a UI task waiting with no timeout gets a nilEvent.
    // EvtWakeup returns to the idle loop. A CPU already dozing is let out first, as by a spurious wake, which the
    // idle loop takes like any other. At most half a second of guest time; false with nothing changed past that wake
    // if the code differs or the guest doesn't idle.
    bool WakeIdle() override {
        if (guestCall || !sites.entry || soc.PowerSleeping() || syscallDispatchInProgress(soc.syscallDispatch) ||
            !FindDoze())
            return false;
        if (soc.sleeping) soc.Wakeup(0);
        const uint64_t end = soc.GetTime() + 500000000;
        while (RunTo(&doze, 1, end, 100000000)) {
            const auto* r = cpuGetRegisters(soc.cpu);
            // ARM, SVC mode, IRQs off, called from the OS: Thumb code on the 650, ARM code on the later Treos.
            if ((cpuGetRegExternal(soc.cpu, ARM_REG_NUM_CPSR) & 0xbf) != 0x93 ||
                (soc.GetDeviceType() == deviceTypeTreo650 ? !(r[14] & 1) : (r[14] & 3) != 0) || !InOs(r[14] & ~1u, 2)) {
                if (!Leave(doze, end, 100000000)) return false;
                continue;
            }
            // The EvtWakeup entry from the Boot table r9 points at, while it is still the OS's ARM glue to its
            // Thumb code (ldr ip, [pc, #4]; add ip, ip, pc; bx ip).
            uint32_t boot = 0, hook = 0, glue[3]{};
            if (!cpuInspectRead(soc.cpu, r[9] - 8, &boot, 4) || !cpuInspectRead(soc.cpu, boot + 0x2e8, &hook, 4) ||
                (hook & 3) || !InOs(hook, sizeof(glue)) || !cpuInspectRead(soc.cpu, hook, glue, sizeof(glue)) ||
                glue[0] != 0xe59fc004 || glue[1] != 0xe08cc00f || glue[2] != 0xe12fff1c)
                return false;
            if (std::getenv("FROND_TRACE_WAKE"))
                std::fprintf(stderr, "treo wake: doze %08x lr %08x r9 %08x boot %08x hook %08x\n", doze, r[14], r[9],
                             boot, hook);
            cpuSetReg(soc.cpu, 15, hook);
            return true;
        }
        return false;
    }

    // A reset or session load: the guest is no longer at a call, and PACE and the doze may be elsewhere.
    void Forget() {
        guestCall = false;
        sites = {};
        code.clear();
        doze = 0;
    }

    // Whether PACE is where it was found, else looks for it again: one copy in RAM, or in the 700p's NOR, mapped
    // with the MMU.
    bool Prepare() {
        if (soc.PowerSleeping() || !mmuIsOn(cpuGetMMU(soc.cpu))) return false;
        if (sites.entry) {
            std::vector<uint8_t> now(code.size());
            if (cpuInspectRead(soc.cpu, sites.entry, now.data(), uint32_t(now.size())) && now == code) return true;
            sites = {};
            code.clear();
        }
        ZodiacPaceSites physical;
        const bool inNor = deviceTypeIsTreo700p5(soc.GetDeviceType());
        const auto* image = inNor ? static_cast<const uint8_t*>(romGetData(soc.rom)) : soc.bufferMemory.buffer;
        const uint32_t imageSize = inNor ? romGetSize(soc.rom) : soc.ramSize, imageBase = inNor ? ROM_BASE : RAM_BASE;
        if (!paceDiscoverZodiac(&physical, 0, image, imageSize)) return false;
        // The code from the entry to the syscall callout, and an RTS inside it for the stubs.
        constexpr uint32_t span = 0x10000;
        const uint32_t entry = physical.entry;
        if (physical.calloutSyscall < entry || physical.calloutSyscall + 4 - entry > span || entry + span > imageSize)
            return false;
        const uint32_t size = physical.calloutSyscall + 4 - entry;
        // The virtual address it runs at: the same offset in some 1 MiB section, which maps it whole.
        ArmMmu* mmu = cpuGetMMU(soc.cpu);
        for (uint32_t section = 0; section < 4096; ++section) {
            const uint32_t va = section << 20 | (entry & 0xfffff);
            const auto mapping = mmuTranslateInspect(mmu, va, false);
            if (!MMU_TRANSLATE_RESULT_OK(mapping) || MMU_TRANSLATE_RESULT_PA(mapping) != imageBase + entry) continue;
            std::vector<uint8_t> mapped(span);
            if (!cpuInspectRead(soc.cpu, va, mapped.data(), span) || std::memcmp(mapped.data(), image + entry, span))
                continue;
            // The OS is mapped in one piece around PACE. In RAM the RTS is the next one after PACE's entry, as the
            // first in all of RAM may not be the OS's. It can be far from PACE.
            uint32_t rts = physical.rts68k;
            if (!inNor)
                for (rts = entry; rts + 2 <= imageSize && (image[rts] != 0x4e || image[rts + 1] != 0x75);) rts += 2;
            if (rts + 2 > imageSize) return false;
            ZodiacPaceSites found = physical;
            found.rts68k = rts;
            for (auto* site : {&found.entry, &found.syscallSite, &found.syscallReturn, &found.calloutSyscall,
                               &found.trap0Site, &found.rts68k})
                *site += va - entry;
            const auto rtsMapping = mmuTranslateInspect(mmu, found.rts68k, false);
            if (!MMU_TRANSLATE_RESULT_OK(rtsMapping) || MMU_TRANSLATE_RESULT_PA(rtsMapping) != imageBase + rts) continue;
            if (std::getenv("FROND_TRACE_TREO_PACE"))
                std::fprintf(stderr, "treo pace: entry %08x (offset %08x) syscall %08x callout %08x trap0 %08x rts %08x\n",
                             found.entry, entry, found.syscallSite, found.calloutSyscall, found.trap0Site, found.rts68k);
            sites = found;
            code.assign(mapped.begin(), mapped.begin() + size);
            return true;
        }
        return false;
    }

    bool RunToSyscall(uint16_t trap, uint64_t maxCycles, uint64_t cyclesPerSecond) {
        if (!sites.entry || !cyclesPerSecond || soc.PowerSleeping()) return false;
        const uint64_t end = soc.GetTime() + std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * 1000000000 / cyclesPerSecond));
        while (RunTo(&sites.syscallSite, 1, end, cyclesPerSecond)) {
            uint32_t regs[16];
            if (GuestRegisters(regs) && regs[15] == sites.syscallSite && (regs[1] & 0xffff) == trap && !(regs[0] & 3) &&
                cpuInspectWritableRamRange(soc.cpu, regs[0], 0x4c, true)) {
                guestCall = true;
                return true;
            }
            if (!Leave(sites.syscallSite, end, cyclesPerSecond)) break;
        }
        guestCall = false;
        return false;
    }

    bool Execute(uint64_t maxCycles, uint64_t cyclesPerSecond) {
        if (!guestCall || !cyclesPerSecond) return false;
        const uint64_t end = soc.GetTime() + std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * 1000000000 / cyclesPerSecond));
        for (;;) {
            const uint32_t stops[] = {injectedReturn, sites.trap0Site};
            if (!RunTo(stops, trap0Hook ? 2 : 1, end, cyclesPerSecond)) return false;
            if (cpuGetRegisters(soc.cpu)[15] == injectedReturn) return true;
            // A host callback can run a nested call, which leaves the pc where it found it.
            if (!trap0Hook() && !Leave(sites.trap0Site, end, cyclesPerSecond)) return false;
        }
    }

   private:
    bool Access(uint32_t address, void* data, uint32_t size, bool write) {
        if (!size) return true;
        // The 700p's ROM databases are in the NOR.
        if (!write && data && guestCall && deviceTypeIsTreo700p5(soc.GetDeviceType()) &&
            !cpuInspectRamRange(soc.cpu, address, size))
            return cpuInspectRead(soc.cpu, address, data, size);
        if (!data || !guestCall ||
            !(write ? cpuInspectWritableRamRange(soc.cpu, address, size, true) : cpuInspectRamRange(soc.cpu, address, size)))
            return false;
        auto* bytes = static_cast<uint8_t*>(data);
        for (uint32_t i = 0; i < size;) {
            const uint32_t at = address + i;
            const uint_fast8_t width = !(at & 3) && size - i >= 4 ? 4 : !(at & 1) && size - i >= 2 ? 2 : 1;
            if (!cpuMemOpExternal(soc.cpu, bytes + i, at, width, write)) return false;
            i += width;
        }
        return true;
    }

    // Runs until the pc is at a stop (before it runs) or guest time reaches end (ns); false then, or once the
    // Palm sleeps. RunToNativePc takes at most 50M cycles a run.
    bool RunTo(const uint32_t* stops, unsigned count, uint64_t end, uint64_t cyclesPerSecond) {
        while (!soc.PowerSleeping()) {
            const uint64_t now = soc.GetTime();
            if (now >= end) return false;
            const uint64_t cycles = std::clamp<uint64_t>(uint64_t(__uint128_t(end - now) * cyclesPerSecond / 1000000000),
                                                         1, 40000000);
            if (soc.RunToNativePc(stops[0], count > 1 ? stops[1] : 0, cycles, cyclesPerSecond)) return true;
            if (soc.GetTime() == now) return false;
        }
        return false;
    }

    // Past a stop on an ARM site: runs to a bl's target, or else to the next instruction (the stops that aren't a bl
    // don't branch).
    bool Leave(uint32_t site, uint64_t end, uint64_t cyclesPerSecond) {
        uint32_t word;
        if (!cpuInspectRead(soc.cpu, site, &word, 4)) return false;
        const uint32_t next = (word >> 24) == 0xeb ? site + 8 + uint32_t(int32_t(word << 8) >> 6) : site + 4;
        return RunTo(&next, 1, end, cyclesPerSecond);
    }

    // Palm OS runs from RAM at osBase once the MMU is on.
    static constexpr uint32_t osBase = 0x20000000, osSize = 0x400000;
    static bool InOs(uint32_t address, uint32_t size) { return address >= osBase && address - osBase + size <= osSize; }

    // The DAL doze: saves SPSR and lr, sets the idle flag word, enters PXA idle (CP14 PWRMODE 1), then opens IRQs once.
    // Found once in the OS image, checked again at each use.
    bool FindDoze() {
        static constexpr uint32_t pattern[] = {0xe14f2000, 0xe92d4004, 0, 0xe3a01001, 0xe5801000, 0xe3a00001, 0xee070e10};
        const auto matches = [](const uint32_t* words) {
            for (unsigned i = 0; i < std::size(pattern); ++i)
                if (i == 2 ? (words[i] & 0xfffff000) != 0xe59f0000 : words[i] != pattern[i]) return false;
            return true;
        };
        uint32_t words[std::size(pattern)];
        if (doze) {
            if (cpuInspectRead(soc.cpu, doze, words, sizeof(words)) && matches(words)) return true;
            doze = 0;
        }
        std::vector<uint32_t> image(osSize / 4);
        // Unmapped pages stay zero.
        for (uint32_t at = 0; at < osSize; at += 0x1000)
            if (!cpuInspectRead(soc.cpu, osBase + at, image.data() + at / 4, 0x1000))
                std::fill_n(image.data() + at / 4, 0x400, 0u);
        for (size_t i = 0; i + std::size(pattern) <= image.size(); ++i) {
            if (!matches(image.data() + i)) continue;
            if (doze) {
                doze = 0;
                return false;
            }
            doze = osBase + uint32_t(i * 4);
        }
        return doze != 0;
    }

    SocPXA& soc;
    ZodiacPaceSites sites{};
    // PACE's code from its entry to the syscall callout, as found.
    std::vector<uint8_t> code;
    std::function<bool()> trap0Hook;
    // The DAL doze's entry, 0 until found.
    uint32_t doze = 0;
    bool guestCall = false;
};


#define PXA_I2C_BASE 0x40301680UL
#define PXA_PWR_I2C_BASE 0x40F00180UL

#define PCM_HZ_ENABLED 44300
#define PCM_HZ_DISABLED (44100 / 3)

namespace {
constexpr unsigned corgiIrShutdown = 22;
constexpr unsigned corgiSdPower = 33;
constexpr unsigned corgiUsbPullup = 45;

// The backlight PWM sets the light, and screen values aren't linear in light. The 700p's ROM
// starts at half duty, which is a white of about 186. Its lowest slider setting is no duty at all, with the LCD
// still on, and the transflective panel is visible in ambient light then.
uint8_t TreoPanelLevel(unsigned duty) {
    static const auto levels = [] {
        std::array<uint8_t, 256> table{};
        for (unsigned i = 0; i < table.size(); ++i)
            table[i] = uint8_t(std::max(64l, std::lround(255 * std::pow(i / 255.0, 1 / 2.2))));
        return table;
    }();
    return levels[duty];
}


}

SocPXA::SocPXA(enum DeviceType5 deviceType, uint32_t ramSize, void *romData, const uint32_t romSize,
               uint8_t *nandContent, size_t nandSize, int gdbPort, uint_fast8_t socRev,
               bool resumeSession, bool spitzFactoryReset, bool spitzUpdateMode,
               std::unique_ptr<CardBacking> h4350Backing) {
    RomInfo5 romInfo(romData, romSize);
    const auto* variant = romInfo.GetFirmwareVariant();
    disableSleep = variant && variant->deviceType == deviceType && variant->disableSleep;

    struct Reschedule rescheduleCb = {.rescheduleCb = RescheduleCB, .ctx = this};
    struct GetEmuTime getEmuTime = {.getTimeF = GetTimeCB, .userdata = this};

    const bool spitz = deviceTypeIsZaurus5(deviceType);
    const bool corgi = deviceTypeIsCorgi5(deviceType);
    const bool tosa = deviceType == deviceTypeTosa;
    const bool zaurus = spitz || tosa;
    const bool poodle = deviceTypeIsPoodle5(deviceType);
    const bool zire31 = deviceType == deviceTypeZire31;
    const bool tungstenC = deviceType == deviceTypePalmTungstenC;
    const bool tungstenT3 = deviceType == deviceTypePalmTungstenT3;
    const bool treo = deviceTypeIsPxaTreo5(deviceType), treo700 = deviceTypeIsTreo700p5(deviceType);
    const bool lifeDrive = deviceType == deviceTypePalmLifeDrive;
    // The later palmOne boards: a PXA270 whose boot loader sets up the RAM and keeps the clock over a reset.
    const bool latePalm = deviceType == deviceTypePalmTungstenT5 || lifeDrive;
    const bool h4350 = deviceType == deviceTypeH4350;
    const bool a300 = deviceType == deviceTypeA300;
    if (h4350 || a300) socRev = 0;
    // PXA263. The other CLIEs on this board have a PXA250.
    if (deviceTypeIsClieNx73Board5(deviceType)) socRev = 1;
    const bool x51v = deviceType == deviceTypeAximX51v;
    const bool winCe = h4350 || x51v;
    if ((spitz && !corgi && !poodle) || treo || latePalm || x51v) socRev = 2;
    if (corgi || poodle) socRev = 0;
    if (tungstenT3) socRev = 1;
    if (tosa) socRev = 0;
    this->socRev = socRev;

    if (!ramSize && (deviceType == deviceTypeZaurusC700 || poodle)) ramSize = 32u << 20;
    if (ramSize == 0) ramSize = a300 || zaurus || winCe || lifeDrive || deviceTypeIsTreo6805(deviceType) ? 64 << 20 : treo || latePalm ? 32 << 20 : 16 << 20;
    if (!deviceConfigurationSupportsRamSize(deviceType, ramSize))
        ERR("unsupported RAM size %u\n", ramSize);

    this->ramSize = ramSize;
    // The TG50 has 16 MiB fitted; uARM uses 17 MiB of backing for its RAM probe.
    ramBackingSize = deviceTypeIsClieTg5(deviceType) ? tg50RamBackingSize(deviceType) : ramSize;
    const auto* profile = deviceProfile5(deviceType);
    checkpointFence = profile && profile->capabilities.microphone;
    backgroundPanel = profile && profile->capabilities.backgroundPanel;
    this->ramBase = x51v ? X51vBoot::ramBase : RAM_BASE;

    AllocateBuffers();
    SetupScheduler();

    const bool e2Dal = deviceType == deviceTypeE2 || deviceType == deviceTypeFrankenE2;
    const auto delayProfile = deviceTypeIsTreo6805(deviceType) ? CpuDelayProfile::treo680
                              : treo ? CpuDelayProfile::treo650
                              : zire31 ? CpuDelayProfile::zire31
                              : e2Dal  ? CpuDelayProfile::e2
                              : tungstenC ? CpuDelayProfile::tungstenC
                              : tungstenT3 ? CpuDelayProfile::tungstenT3
                              : deviceType == deviceTypeTX ? CpuDelayProfile::tx
                              : zaurus ? CpuDelayProfile::zaurus
                              : h4350  ? CpuDelayProfile::h4350
                              : x51v   ? CpuDelayProfile::x51v
                              : latePalm ? CpuDelayProfile::t5 : CpuDelayProfile::common;
    cpu = cpuInit(ROM_BASE, mem, ARM_MEMORY_SYSTEM_MMU, true /* xscale */, false /* omap */,
                  gdbPort, a300 ? CPUID_PXA210 : ((deviceTypeIsClieTg5(deviceType) && socRev == 0) || deviceType == deviceTypeZaurusC700 || poodle) ? CPUID_PXA250
                      : socRev ? ((socRev == 1) ? CPUID_PXA260 : CPUID_PXA270) : CPUID_PXA255,
                  socRev == 2 ? 0x0B1AA1AAUL : 0x0B16A16AUL, patchDispatch, pacePatch, systemState,
                  ArmCpuModel::armv5te, false, delayProfile, !winCe);

    // Their DALs wait for a DMA interrupt right after they unmask IRQs with FIQs still masked.
    if (deviceTypeIsPxaTungsten5(deviceType)) cpuSetSeparateIrqMask(cpu, true);

    if (winCe) {
        // The abort handler reads CPAR with CRm=0 and restores it with CRm=1.
        cpuEnableXscaleCparReadAlias(cpu);
        cpuArm920SetJitFcseMva(cpu, true);
        cpuSetJitWordHide(cpu, true);
        cpuSetDelayWide(cpu, true);
        cpuSetJitXscaleKernelOps(cpu, true);
    }
    if (zaurus && gdbPort < 0) cpuSetAbortLogLimit(cpu, true);
#if defined(__ANDROID__) && defined(__aarch64__)
    if (deviceType == DeviceType5::deviceTypeTX && socRev == 2 && gdbPort < 0)
        cpuSetAbortLogLimit(cpu, true);
#endif

    // XScale cost model: the table, region and data cache charges; PwrClk sets the clocks.
    cpuSetCostModel(cpu, true, uint8_t(socRev == 2 ? cost::Core::pxa27x : cost::Core::pxa25x), true);
    // The X51v defaults to full cost for boot timing parity. FROND_PXA_LITE=1 enables its lite model.
    const char* x51vLite = x51v ? std::getenv("FROND_PXA_LITE") : nullptr;
    if ((h4350 && cpuCostLiteAllowed()) || (x51vLite && std::strcmp(x51vLite, "1") == 0))
        cpuSetCostLite(cpu, true);
    // Late charges in Fast, where the profile turns them on.
    if (profile && profile->lateStepUs) cpuSetLateCharges(cpu, true, profile->lateStepUs);

    // Fast skips programs' idle loops (spin_skip.h). FROND_SPIN_SKIP=0 runs them in full.
    const char* spin = std::getenv("FROND_SPIN_SKIP");
    if (cpuJitOn(cpu) && (h4350 || x51v) && (!spin || std::strcmp(spin, "0") != 0)) {
        cpuSetSpinSkip(cpu, true);
        spinSkip = true;
    }

    cpuSetDebugSoc(cpu,this);
    if (!a300 && !zaurus && !winCe) cpuSetM68kSyscallHandler(cpu, NetworkSimulation::Dispatch, &networkSimulation);
    patchDispatchSetCpu(patchDispatch, cpu);

    syscallDispatch = initSyscallDispatch(this);
    // TX boots through IPL/NAND. E2 ROM patches are not validated for this layout.
    // Retail E2 keeps SysSleep and auto-off. Firmware with Power disabled uses
    // the inherited no-sleep patch, as does the patched FrankenE2 ROM.
    // The Zire, Tungsten C and T3 ROMs boot directly from NOR.
    const bool patchPalmRom = !treo && !a300 && !zaurus && !zire31 && !tungstenC && !tungstenT3 && !winCe && !deviceTypeIsClieTg5(deviceType) &&
                              !deviceTypeIsPalmTxBoard5(deviceType) && deviceType != deviceTypeZire72;
    if (patchPalmRom)
        patchContext = registerPatches(patchDispatch, syscallDispatch, cpu, systemState,
            deviceType == DeviceType5::deviceTypeE2 && !disableSleep ? PATCH_FEATURE_ALL & ~PATCH_FEATURE_NO_SLEEP
                                                     : PATCH_FEATURE_ALL);

    if (lifeDrive || a300) {
        // Two 32 MiB banks on SDRAM chip selects 0 and 1.
        const uint32_t bank = ramSize / 2;
        MemoryBuffer low, high;
        if (!memoryBufferGetSubBuffer(&bufferMemory, &low, 0, bank) ||
            !memoryBufferGetSubBuffer(&bufferMemory, &high, bank, bank)) ERR("cannot split the SDRAM banks");
        ram = ramInit(mem, this, ramBase, bank, &low, true);
        ramInit(mem, this, ramBase + 0x04000000, bank, &high, false);
        if (lifeDrive) {
            lifeDriveBoard = std::make_unique<LifeDriveBoard>(romData, romSize);
            romData = lifeDriveBoard->NorData();
        }
    } else {
        ram = ramInit(mem, this, ramBase, ramBackingSize, &bufferMemory, true);
    }
    // The X51v panel scans the 2700G's local memory.
    if (x51v) ramSetNoFramebuffer(ram);
    if (deviceType == deviceTypeFrankenE2 && romSize == 0x800000) {
        constexpr size_t loopbackExportCount = 0x5178e0;
        const auto* bytes = static_cast<const uint8_t*>(romData);
        const auto digest = frondSync::Sha256Hex(bytes, romSize);
        if (digest == "e3b8f76070f9e58942aa5b6d730c2b9fb3f3ba670dcee292aaac894305fd62ee") {
            // Loopback NetIF uses only exports present in the E3's 68-entry Net Library.
            e3WifiRom.assign(bytes, bytes + romSize);
            e3WifiRom[loopbackExportCount] = 0x44;
            romData = e3WifiRom.data();
            e3WifiCompatible = true;
        } else {
            e3WifiCompatible = digest == "e89a61e98807e5b1a2a61df4f761520b3cb93a2e13a55330833d637a50aefefa";
        }
    }
    H4350Doc::ImageLayout h4350Image;
    if (h4350) {
        const auto* error = h4350Backing ? H4350Doc::InspectStoredImage(*h4350Backing, h4350Image)
                                        : H4350Doc::InspectImage(nandContent, nandSize, h4350Image);
        if (error) ERR("%s", error);
        h4350DirectBoot = h4350Image.directKernel;
    } else if (!x51v) {
        rom = romInit(mem, ROM_BASE, romData, romSize, !lifeDrive);
    }
    if (treo700) {
        // The image ends with the ROM. The rest of chip select 0 reads erased.
        if (!memRegionAdd(mem, romSize, 0x04000000 - romSize,
                [](void*, uint32_t, uint_fast8_t size, bool write, void* data) {
                    if (!write) std::memset(data, 0xff, size);
                    return !write;
                }, nullptr)) ERR("cannot map the Treo NOR");
    }
    if (spitz) {
        // Sharp writes to CS0 before entering power sleep. The boot flash is read-only.
        romSetProtectedFlash(rom);
        if (!memRegionAdd(mem, 0x00800000, 0x03800000,
                [](void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
                    // Stock software reads the 8 MiB chip through higher CS0 addresses.
                    return memAccess(static_cast<ArmMem*>(context), address & 0x007fffff, size, write, data);
                }, mem)) {
            ERR("cannot map the Spitz CS0 alias");
        }
    } else if (tosa) {
        romSetProtectedFlash(rom);
    } else if (zire31) {
        // The 4 MiB flash repeats in the 32 MiB NOR window. Sleep checks its contents at 6 MiB.
        constexpr uint32_t chipSize = 4u << 20;
        constexpr uint32_t norWindow = 32u << 20;
        if (!memRegionAdd(mem, romSize, norWindow - romSize,
                [](void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
                    auto* flash = static_cast<ArmRom*>(context);
                    const auto offset = address & (chipSize - 1);
                    const auto sizeInDump = romGetSize(flash);
                    if (offset < sizeInDump)
                        return size <= sizeInDump - offset && romAccessF(flash, offset, size, write, data);
                    if (write) return false;
                    // The dump ends at the last Palm card. The rest of the chip reads erased.
                    std::memset(data, 0xff, size);
                    return true;
                }, rom)) {
            ERR("cannot map the Zire 31 CS0 alias");
        }
    } else if (tungstenC) {
        // The dump ends at the big card's last byte. The rest of the 16 MiB flash reads erased.
        constexpr uint32_t flashSize = 16u << 20;
        if (!memRegionAdd(mem, romSize, flashSize - romSize,
                [](void*, uint32_t, uint_fast8_t size, bool write, void* data) {
                    if (!write) std::memset(data, 0xff, size);
                    return !write;
                }, nullptr)) {
            ERR("cannot map the end of the Tungsten C flash");
        }
    }


    void *peepholeBuffer = rom ? romGetPeepholeBuffer(rom) : nullptr;

    if (patchPalmRom) {
        pacePatchInit(pacePatch, ROM_BASE, peepholeBuffer, romSize);
        peepholeOptimize((uint32_t *)peepholeBuffer, romSize);
    }
    // The Zires' 5.2.8 PACE uses the standard entry. The NOR mirror carries the native bridge.
    if (zire31 || tungstenC || tungstenT3 || deviceType == deviceTypeZire72) pacePatchInit(pacePatch, ROM_BASE, peepholeBuffer, romSize);
    if (deviceTypeIsClieTg5(deviceType))
        pacePatchInitTg50(pacePatch, ROM_BASE, romGetData(rom), peepholeBuffer, romSize);
    patch68kInit(!treo && !a300 && !zaurus && !winCe && !deviceTypeIsClieTg5(deviceType) && !deviceTypeIsPalmTxBoard5(deviceType) && romInfo.NeedsNandPatch()
                     ? PATCH_68K_NVFS : 0);

    vSD = vsdInit(sdCardRead, sdCardWrite, 0, zaurus);
    // The stock h4350 sends only five ACMD41 polls after selecting a voltage.
    if (h4350) vsdSetInitializationPolls(vSD, 0);

    switch ((a300 || zaurus || treo || latePalm || winCe || tungstenC || tungstenT3) ? RamTerminationNone : deviceGetRamTerminationStyle()) {
        case RamTerminationMirror:

            // ram mirror for ram probe code
            ramMirror = ramInit(mem, this, RAM_BASE + ramBackingSize, ramBackingSize, &bufferMemory, false);
            break;

        case RamTerminationWriteIgnore:
            ERR("termination not supported");
            break;

        case RamTerminationNone:
            break;

        default:
            __builtin_unreachable();
            break;
    }

    ic = pxaIcInit(cpu, mem, this, socRev);
    dma = pxaDmaInit(mem, rescheduleCb, ic);

    if (socRev == 0 || socRev == 1) {
        dsp = pxa255dspInit(cpu);
    } else if (socRev == 2) {
        wmmx = pxa270wmmxInit(cpu);
        imc = pxaImcInit(mem);
        kpc = pxaKpcInit(mem, ic);
        sram = ramInit(mem, this, SRAM_BASE, SRAM_SIZE, &bufferSram, false);
        sramFb = sram;
        sramBase = SRAM_BASE;
        sramSize = SRAM_SIZE;
    }

    gpio = pxaGpioInit(mem, ic, socRev);
    tmr = pxaTimrInit(mem, ic);
    if (corgi || poodle) pxaTimrSetWatchdogReset(tmr, [](void* context) {
        auto& soc = *static_cast<SocPXA*>(context);
        soc.corgiWatchdogReset = soc.guestResetRequested = true;
        cpuSetSlowPath(soc.cpu, SLOW_PATH_REASON_RESCHEDULE);
    }, this);
    // The OS timer runs in batches up to its next match, synchronised on register access,
    // so the CPU runs longer stretches between scheduler updates. Every PXA device does this.
    pxaTimrEnableBatching(tmr, TimerElapsedCB, TimerRescheduleCB, this);
    // The Treo 680 and Centro load their OS with a match left pending.
    timerPassPending = deviceTypeIsTreo6805(deviceType);
    cpuSetDelayTimer(cpu, kPxaTimrOscrPa, OscrPeekCB, this, delayProfile);
    // GPIO levels change only at scheduler events, for the Fast poll skip.
    cpuSetPollPeek(cpu, GpioPeekCB, this);
    rtc = pxaRtcInit(mem, ic, zaurus);
    if (treo || latePalm || winCe) pxaRtcUseGuestClock(rtc, [](void* context) {
        // Guest seconds for runs that must repeat. The front end makes it host-timed (SetRtcHostTimed), as the
        // other PXA Palms read the host's clock.
        return uint32_t(static_cast<SocPXA*>(context)->GetTime() / 1_sec);
    }, this);
    // Fast on the X51v can use the same timer and DMA wake-ups as the T5 and LifeDrive.
    if (latePalm || (x51v && cpuJitOn(cpu))) {
        timerBatch = 3250;
        pxaDmaSetWaitForRequest(dma);
    }
    if (latePalm) {
        pcmBatching = true;
        pxaDmaSetBeforeWrite(dma, SyncPcmCB, this);
    }
    ffUart = pxaUartInit(mem, rescheduleCb, ic, PXA_FFUART_BASE, PXA_I_FFUART, socRev == 2);
    stUart = pxaUartInit(mem, rescheduleCb, ic, PXA_STUART_BASE, PXA_I_STUART, socRev == 2);
    btUart = pxaUartInit(mem, rescheduleCb, ic, PXA_BTUART_BASE, PXA_I_BTUART, socRev == 2);

    if (socRev != 2) {
        hwUart = pxaUartInit(mem, rescheduleCb, ic, PXA_HWUART_BASE, PXA_I_HWUART, true);
    }

    if (socRev == 2) {
        // DRCMR request lines: RX, then TX at the next number (PXA27x table 5-13).
        const std::pair<PxaUart*, uint8_t> lines[] = {
            {ffUart, DMA_CMR_FFUART_RX}, {btUart, DMA_CMR_BTUART_RX}, {stUart, DMA_CMR_STUART_RX}};
        for (size_t i = 0; i < 3; i++) {
            uartDma[i] = {dma, lines[i].second};
            pxaUartSetDma(lines[i].first, [](void* context, bool receive, bool requested) {
                auto* line = static_cast<UartDmaLine*>(context);
                pxaDmaExternalReq(line->dma, line->rxRequest + (receive ? 0 : 1), requested);
            }, &uartDma[i]);
            const PxaDmaPeripheral handshake{
                [](void* uart) -> uint_fast8_t { return pxaUartDmaValidBytes(static_cast<PxaUart*>(uart)); },
                [](void* uart) { return pxaUartDmaEndOfReceive(static_cast<PxaUart*>(uart)); },
                [](void* uart) { pxaUartDmaEndOfChain(static_cast<PxaUart*>(uart)); }, lines[i].first};
            pxaDmaSetPeripheral(dma, lines[i].second, &handshake);
            pxaDmaSetPeripheral(dma, lines[i].second + 1, &handshake);
        }
    }

    pwrClk = pxaPwrClkInit(cpu, mem, this, socRev == 2, corgi || poodle || tosa);

    if (socRev == 2) {
        pwrI2c = pxaI2cInit(mem, ic, dma, PXA_PWR_I2C_BASE, PXA_I_PWR_I2C);
        if (spitz && !pxaI2cDeviceAdd(pwrI2c, [](void* context, ActionI2C action, uint_fast8_t byte) -> uint_fast8_t {
                auto& soc = *static_cast<SocPXA*>(context);
                switch (action) {
                    case i2cStart:
                    case i2cRestart:
                        soc.spitzRegulatorPhase = 1;
                        break;
                    case i2cStop:
                        soc.spitzRegulatorPhase = 0;
                        break;
                    case i2cTx:
                        if (soc.spitzRegulatorPhase == 1) {
                            // The ISL6271A takes a write to address 0x0c.
                            soc.spitzRegulatorPhase = byte == 0x18 ? 2 : 0;
                            return soc.spitzRegulatorPhase == 2;
                        }
                        if (soc.spitzRegulatorPhase == 2) {
                            soc.spitzRegulatorVoltage = byte;
                            return 1;
                        }
                        break;
                    case i2cRx:
                        break;
                }
                return 0;
            }, this)) {
            ERR("cannot attach the Spitz core regulator");
        }
    }

    i2c = pxaI2cInit(mem, ic, dma, PXA_I2C_BASE, PXA_I_I2C);
    memCtrl = pxaMemCtrlrInit(mem, cpu, socRev);
    ac97 = pxaAC97Init(mem, ic, dma);
    if (pcmBatching) pxaAC97SetBeforeAccess(ac97, SyncPcmCB, this);

    // SSP/SSP1
    ssp[0] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_SSP1_BASE, PXA_I_SSP, DMA_CMR_SSP_RX);

    if (socRev == 0 || socRev == 1) {
        // NSSP
        ssp[1] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_NSSP_BASE, PXA_I_NSSP, DMA_CMR_NSSP_RX);
        udc1 = pxa255UdcInit(mem, ic, dma);
        pxaPwrClkConnectUdc(pwrClk, udc1);
    }

    if (socRev == 1) {
        // ASSP
        ssp[2] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_ASSP_BASE, PXA_I_ASSP, DMA_CMR_ASSP_RX);
    }

    if (socRev == 2) {
        // SSP2
        ssp[1] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_SSP2_BASE, PXA_I_SSP2, DMA_CMR_SSP2_RX);

        // SSP3
        ssp[2] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_SSP3_BASE, PXA_I_SSP3, DMA_CMR_SSP3_RX);

        udc2 = pxa270UdcInit(mem, ic, dma);
    }

    i2s = pxaI2sInit(mem, ic, dma);
    pxaPwrClkConnectI2s(pwrClk, i2s);

    pwm[0] = pxaPwmInit(mem, PXA_PWM0_BASE);
    pwm[1] = pxaPwmInit(mem, PXA_PWM1_BASE);

    if (socRev == 2) {
        pwm[2] = pxaPwmInit(mem, PXA_PWM2_BASE);
        pwm[3] = pxaPwmInit(mem, PXA_PWM3_BASE);
    }

    mmc = pxaMmcInit(mem, ic, dma, socRev == 2);
    if (tungstenC || deviceProfileIsE2Board5(deviceType)) {
        // The slot driver re-arms the active-low GPIO40 interrupt by toggling CCCR master enable.
        pxaMmcSetSdioIrq(mmc, [](void* context, bool asserted) {
            pxaGpioSetState(static_cast<PxaGpio*>(context), 40, !asserted);
        }, gpio);
    }

    displayConfiguration =
        deviceConfigurationDisplayConfigForDevice(deviceType, deviceConfigurationDefaultDisplayMode(deviceType));

    lcd = pxaLcdInit(mem, x51v ? nullptr : this, ic, &bufferLcd,
                     poodle ? displayConfiguration.height : displayConfiguration.width,
                     poodle ? displayConfiguration.width : displayConfiguration.height, socRev == 2, spitz);

    kp = keypadInit(gpio, !zaurus);

    struct SocPeriphs sp = {};
    sp.mem = mem;
    sp.memCtrl = memCtrl;
    sp.soc = this;
    sp.gpio = gpio;
    sp.ic = ic;
    sp.dma = dma;
    sp.i2c = i2c;
    sp.i2s = i2s;
    sp.pwm0 = pwm[0];
    sp.pwrClk = pwrClk;
    sp.ac97 = ac97;
    sp.ssp = ssp[0];
    sp.ssp2 = ssp[1];
    sp.ssp3 = ssp[2];
    if (socRev == 2) sp.kpc = kpc;
    irUart = deviceTypeIsClieTg5(deviceType) ? ffUart : stUart;
    // The virtual cable queues bytes before delivery. Leave SIR on the baud clock.
    if (treo) pxaUartSetBufferedSerialReceive(stUart);
    // The E2's FFUART is its serial port (the T|X's runs paced as a PXA27x); a host endpoint needs the paced model.
    if (deviceProfileIsE2Board5(deviceType) || h4350 || corgi || poodle ||
        deviceType == deviceTypePalmTungstenC) pxaUartSetPacing(ffUart, true);
    if (deviceType == deviceTypePalmTungstenT3) {
        pxaUartSetPacing(hwUart, true);
        pxaUartEnableHostEndpoint(hwUart);
    }
    if (profile && profile->capabilities.infrared) {
        pxaUartSetPacing(irUart,true);
        pxaUartSetModeObserver(irUart,RefreshIrConfiguration,this);
        pxaGpioSetConfigurationObserver(gpio,RefreshIrConfiguration,this);
        pxaUartSetFuncs(irUart,
            [](void* ctx) -> uint_fast16_t {
                auto* soc=static_cast<SocPXA*>(ctx);
                if (!soc->tosaBoard && soc->serialHostHooks.read && soc->SerialEnabled()) return soc->serialHostHooks.read(soc->serialHostHooks.context);
                if (!pxaUartIrReceiveEnabled(soc->irUart) ||
                    (deviceTypeIsClieTg5(soc->GetDeviceType()) && !soc->IrPowerEnabled())) return UART_CHAR_NONE;
                if (soc->irHostHooks.read) return soc->IrPowerEnabled() ? soc->irHostHooks.read(soc->irHostHooks.context) : UART_CHAR_NONE;
                return soc->irKeyboard.Read(soc->GetTime());
            }, [](uint_fast16_t value,void* ctx) {
                auto* soc=static_cast<SocPXA*>(ctx);
                if (!soc->tosaBoard && soc->serialHostHooks.write && soc->SerialEnabled())
                    soc->serialHostHooks.write(value,soc->serialHostHooks.context);
                if (soc->irHostHooks.write && soc->IrPowerEnabled() && pxaUartIrTransmitEnabled(soc->irUart))
                    soc->irHostHooks.write(value,soc->irHostHooks.context);
            },
            [](void* ctx) {
                auto* soc=static_cast<SocPXA*>(ctx);
                if (!soc->tosaBoard && soc->serialHostHooks.pending && soc->SerialEnabled()) return soc->serialHostHooks.pending(soc->serialHostHooks.context);
                if (!pxaUartIrReceiveEnabled(soc->irUart) ||
                    (deviceTypeIsClieTg5(soc->GetDeviceType()) && !soc->IrPowerEnabled())) return false;
                return soc->irHostHooks.pending ? soc->IrPowerEnabled() && soc->irHostHooks.pending(soc->irHostHooks.context) : soc->irKeyboard.Pending();
            },
            nullptr, this);
    }
    sp.uarts[0] = ffUart;
    sp.uarts[1] = hwUart;
    sp.uarts[2] = stUart;
    sp.uarts[3] = btUart;

    dev = deviceSetup(deviceType, &sp, rescheduleCb, getEmuTime, kp, vSD, nandContent, nandSize,
                      &bufferNand, treo);
    if (tosa) {
        tosaBoard = std::make_unique<TosaBoard>();
        if (!tosaBoard->Attach(mem, gpio, rescheduleCb, getEmuTime, nandContent, nandSize, &bufferNand) ||
            !tosaBoard->AttachControls(i2c, deviceTosaCodec(dev), battery))
            ERR("cannot initialize Tosa peripherals");
        pxaGpioSetPolledInput(gpio, 27, [](void* context) {
            auto& soc = *static_cast<SocPXA*>(context);
            const auto now = soc.GetTime() + soc.scheduler->ElapsedNsec(
                cpuCyclesInProgress(soc.cpu), soc.runningCyclesPerSecond);
            return soc.tosaBoard->Display().LineSync(now);
        }, this);
        sp.nand = tosaBoard->GetNand();
        tosaBoard->Slots().ObserveSdPower([](void* context) {
            static_cast<SocPXA*>(context)->OnTosaSdPowerChanged();
        }, this);
        tosaWifi = std::make_unique<TosaWifi>(networkSimulation, getEmuTime, [this] { KickUsbHost(); });
        tosaBoard->Usb().Host().SetInternalDevice(tosaWifi.get());
        ObserveTosaTransports();
    } else if (a300) {
        a300Board = std::make_unique<A300Board>();
        if (!a300Board->Attach(mem)) ERR("cannot map the SL-A300 board");
        a300Board->AttachNor(rom);
        a300Board->AttachAdc(ssp[0], gpio);
        if (!a300Board->AttachAudio(i2c, i2s)) ERR("cannot connect the SL-A300 audio codec");
        a300Board->SetBattery(battery);
        pxaGpioSetNotif(gpio, 50, [](void* context, uint32_t, bool, bool) {
            RefreshTransportPins(context);
        }, this);
        pxaGpioSetConfigurationObserver(gpio, RefreshTransportPins, this);
        pxaPwrClkSetClockObserver(pwrClk, this, RefreshTransportPins);
        pxaUartSetFuncs(ffUart, nullptr, [](uint_fast16_t value, void*) {
            std::fputc(value & 0xff, stderr);
        }, nullptr, nullptr, nullptr);
    }
    if (h4350) {
        sp.nand = H4350Doc::InitNand(nandContent, nandSize, &bufferNand, rescheduleCb);
        if (!sp.nand) ERR("cannot initialize h4350 DiskOnChip");
        if (h4350Backing && !nandAdoptBacking(sp.nand, std::move(h4350Backing), H4350Doc::dataBytes))
            ERR("cannot attach h4350 DiskOnChip");
        h4350Board = std::make_unique<H4350Board>(sp.nand, h4350Image.kernelFirstPage);
        if (!h4350Board->Attach(mem, gpio, ssp[0], *this, rescheduleCb)) ERR("cannot map the h4350 boot board");
        deviceAttachH4350Bluetooth(dev, *h4350Board, hwUart, getEmuTime);
        if (!h4350Board->AttachAudio(i2c, i2s)) ERR("cannot connect the h4350 audio codec");
    }
    if (x51v) {
        const auto* firmware = static_cast<const uint8_t*>(romData);
        if (!X51vBoot::Kernel(firmware, romSize).size) ERR("missing X51v kernel partition");
        x51vFirmware.assign(firmware, firmware + romSize);
        x51vBoard = std::make_unique<X51vBoard>(x51vFirmware.data(), x51vFirmware.size(),
                                               bufferNand, rescheduleCb, resumeSession);
        uint64_t jittedBlocks, jittedClocks;
        if (cpuJitExecutionCounts(cpu, &jittedBlocks, &jittedClocks)) x51vBoard->Graphics().EnableHostGpu();
        GetEmuTime graphicsTime{[](void* context) {
            auto* self = static_cast<SocPXA*>(context);
            return self->GetTime() + self->scheduler->ElapsedNsec(
                cpuCyclesInProgress(self->cpu), self->runningCyclesPerSecond);
        }, this};
        if (!x51vBoard->Attach(mem, gpio, ssp[0], kpc, ffUart, mmc, graphicsTime, *this, rescheduleCb, [this] {
                if (!UsbHostIoPaused() && usbHostHooks.pinsChanged) usbHostHooks.pinsChanged(usbHostHooks.context);
            })) ERR("cannot map the X51v boot board");
        deviceAttachX51vBluetooth(dev, *x51vBoard, btUart, getEmuTime);
        pxaPwrClkSetClockObserver(pwrClk, this, RefreshIrConfiguration);
        if (!x51vBoard->AttachAudio(i2c, i2s)) ERR("cannot connect the X51v audio codec");
        sp.nand = x51vBoard->Nand();
    }
    if (I2sTaskFollowsClock()) {
        i2sBatching = x51vBoard && cpuJitOn(cpu);
        const auto sync = i2sBatching ? SyncI2sCB : nullptr;
        if (sync) x51vBoard->SetBeforeCodecWrite(this, sync);
        pxaI2sSetClockChangeHandler(i2s, this, [](void* context, bool clocking) {
            auto& soc = *static_cast<SocPXA*>(context);
            if (clocking && !soc.PowerSleeping()) {
                const uint64_t now = soc.GetTime() + soc.scheduler->ElapsedNsec(
                    cpuCyclesInProgress(soc.cpu), soc.runningCyclesPerSecond);
                soc.scheduler->ScheduleTaskFrom(SCHEDULER_TASK_I2S, 20_usec, now);
            } else soc.scheduler->UnscheduleTask(SCHEDULER_TASK_I2S);
            cpuSetSlowPath(soc.cpu, SLOW_PATH_REASON_RESCHEDULE);
        }, sync);
    }
    if (treo) {
        if (!treo700) {
            static constexpr NandSpecs g3{DiskOnChip::rowSize,
                DiskOnChip::rowCount / DiskOnChip::rowsPerBlockPair, 7, 0, 0, {}};
            static constexpr NandSpecs g4{DiskOnChipG4::rowSize, DiskOnChipG4::blockCount, 9, 0, 0, {}};
            sp.nand = nandInit(nandContent, &bufferNand, rescheduleCb, nandSize,
                               deviceTypeIsTreo6805(deviceType) ? &g4 : &g3, nullptr, nullptr);
            if (!sp.nand) ERR("cannot initialize Treo DiskOnChip");
        }
        treoBoard = std::make_unique<Treo650BootBoard>(treo700 ? nullptr : sp.nand, treoPins(deviceType));
        // The battery wire's pulses are shorter than a batch.
        const GetEmuTime wireTime{[](void* context) {
            auto* self = static_cast<SocPXA*>(context);
            return self->GetTime() + self->scheduler->ElapsedNsec(
                cpuCyclesInProgress(self->cpu), self->runningCyclesPerSecond);
        }, this};
        if (!treoBoard->Attach(mem, gpio, getEmuTime, wireTime, rescheduleCb)) ERR("cannot map Treo boot board");
        treoPace = std::make_unique<TreoPace>(*this);
        syscallDispatchSetRomPace(syscallDispatch, treoPace.get());
    }
    if (deviceTypeIsTreo6805(deviceType) && romSize >= DiskOnChipG4::bootBytes)
        treoBoard->SetBootBlock(static_cast<const uint8_t*>(romData));
    if (deviceTypeIsTreo6805(deviceType) || deviceTypeIsTreo700p5(deviceType)) {
        // Palm uses the first root port for the internal controller.
        if (deviceType == deviceTypePalmTreo680) treoUsbBluetooth = std::make_unique<Bcm2045Usb>(0x2045);
        usbHost = std::make_unique<Pxa270Ohci>(mem, [this](bool active) { pxaIcInt(ic, PXA_I_USBH1, active); },
                                               [this] { KickUsbHost(); }, true);
        if (treoUsbBluetooth) usbHost->SetDevice(treoUsbBluetooth.get());
        pxaPwrClkSetClockObserver(pwrClk, this, [](void* context) {
            auto& soc = *static_cast<SocPXA*>(context);
            RefreshIrConfiguration(context);
            if (!soc.restoringPowerState) soc.RefreshUsbHost();
        });
    }
    if (deviceType == deviceTypeTreo650) deviceAttachTreoBluetooth(dev, *treoBoard, getEmuTime);
    if (deviceTypeIsPxaTreo5(deviceType)) {
        auto network = std::make_unique<TreoCellularNetwork>();
        treoNetwork = network.get();
        const auto firmware = treo650Firmware::identifyIpl(static_cast<const uint8_t*>(romData), romSize);
        if (deviceTypeIsTreo700p5(deviceType) || deviceType == deviceTypePalmCentro) {
            using Protocol = frondRadio::CdmaModem::Protocol;
            const auto protocol = deviceType == deviceTypePalmCentro ? Protocol::centro : Protocol::treo700p;
            auto modem = std::make_unique<frondRadio::CdmaModem>(std::move(network), protocol);
            if (protocol == Protocol::centro) {
                modem->SetCentroVariant([nand = sp.nand] {
                    return treo680Firmware::IsVerizonCentro([nand](size_t row, uint8_t* dest) {
                        return nandPageBytes(nand) == treo680Firmware::rowBytes && nandReadRawPage(nand, row, dest);
                    });
                });
            }
            deviceAttachTreoRadio(dev, modem.get());
            treoBoard->ConnectUsbRadio(ffUart, std::move(modem), std::getenv("FROND_TREO_CDMA_TRACE") != nullptr,
                                      [this] { RefreshUsbHost(); });
            // Attach once so restoring the port never resets the saved USB address before power returns.
            usbHost->SetDevice(treoBoard->UsbRadio());
        } else if (deviceType == deviceTypeTreo650 && firmware == treo650Firmware::Variant::Sprint112) {
            treoBoard->ConnectRadio(btUart, ffUart, std::make_unique<frondRadio::CdmaModem>(std::move(network)),
                std::getenv("FROND_TREO_CDMA_TRACE") != nullptr);
        } else {
            std::unique_ptr<frondRadio::CellularLink> cellularLink;
            if (const auto ports = std::getenv("FROND_TREO_GSM_LINK")) {
                cellularLink = frondRadio::CellularLink::Local(ports);
                if (!cellularLink) std::fprintf(stderr, "Treo GSM could not open its local link\n");
            }
            auto radio = std::make_unique<frondRadio::GsmModem>(std::move(network), std::move(cellularLink),
                deviceType == deviceTypePalmTreo680 ? frondRadio::GsmModem::Protocol::treo680
                                                    : frondRadio::GsmModem::Protocol::broadcom);
            deviceAttachTreoRadio(dev, radio.get());
            treoBoard->ConnectRadio(ffUart, std::move(radio),
                std::getenv("FROND_TREO_GSM_TRACE") != nullptr);
        }
    }
    if (lifeDrive && !lifeDriveBoard->Attach(mem, gpio, rom, cpu)) ERR("cannot map the LifeDrive's flash and drive");
    if (deviceType == deviceTypePalmTungstenT5) {
        constexpr unsigned floors = tungstenT5Firmware::floors;
        static constexpr NandSpecs specs{DiskOnChip::rowSize,
            floors * (DiskOnChip::rowCount / DiskOnChip::rowsPerBlockPair), 7, 0, 0, {}};
        sp.nand = nandInit(nandContent, &bufferNand, rescheduleCb, nandSize, &specs, nullptr, nullptr);
        if (!sp.nand) ERR("cannot initialize Palm DiskOnChip");
        palmDocBoard = std::make_unique<PalmDocBoard>(sp.nand, floors);
        if (!palmDocBoard->Attach(mem)) ERR("cannot map Palm DiskOnChip");
    }
    deviceSetTransportObserver(dev, RefreshTransportPins, this);
    if (corgi || poodle) {
        pxa255UdcUseEarlyOutAck(udc1);
        pxaPwrClkSetClockObserver(pwrClk, this, RefreshIrConfiguration);
        pxaGpioSetNotif(gpio, poodle ? zaurus::poodle::usbPullup : corgiUsbPullup, [](void* context, uint32_t, bool, bool high) {
            auto& soc = *static_cast<SocPXA*>(context);
            if (soc.restoringPowerState || soc.irReplacementDepth) return;
            if (!high && soc.spitzUsbCableAttached) pxa255UdcHostSuspend(soc.udc1);
            RefreshTransportPins(context);
        }, this);
        pxaGpioSetNotif(gpio, poodle ? zaurus::poodle::irShutdown : corgiIrShutdown, [](void* context, uint32_t, bool, bool) {
            RefreshIrConfiguration(context);
        }, this);
    }
    if (corgi) {
        w100Display = std::make_unique<W100Display>([](void* context) {
            return static_cast<SocPXA*>(context)->GetTime();
        }, this);
        if (!w100Display->Attach(mem)) ERR("cannot map Corgi W100");
        pxaGpioSetPolledInput(gpio, 44, [](void* context) {
            auto* self = static_cast<SocPXA*>(context);
            const uint64_t now = self->GetTime() + self->scheduler->ElapsedNsec(
                cpuCyclesInProgress(self->cpu), self->runningCyclesPerSecond);
            return self->w100Display->Hsync(now);
        }, this);
    }
    if (deviceTypeIsSpitz5(deviceType)) {
        usbHost = std::make_unique<Pxa270Ohci>(mem, [this](bool active) { pxaIcInt(ic, PXA_I_USBH1, active); },
                                                   [this] { KickUsbHost(); });
        pxa270UdcUsePort2(udc2, [](void* context) {
            auto& soc = *static_cast<SocPXA*>(context);
            return !soc.PowerSleeping() && (pxaPwrClkClockMask(soc.pwrClk) & (1u << 11)) &&
                   pxaGpioInputLevel(soc.gpio, spitzUsbDeviceRole) && soc.UsbTestCableAttached() &&
                   pxaGpioGetState(soc.gpio, spitzUsbHostPower) != PxaGpioStateHigh;
        }, this, [](void* context) {
            static_cast<SocPXA*>(context)->RefreshUsbHost();
        });
        pxaGpioSetConfigurationObserver(gpio, [](void* context) {
            auto& soc = *static_cast<SocPXA*>(context);
            RefreshIrConfiguration(context);
            if (!soc.irReplacementDepth && !soc.restoringPowerState) soc.RefreshUsbHost();
        }, this);
        for (unsigned pin : {spitzUsbVbus, spitzUsbDeviceRole, spitzUsbHostPower}) {
            pxaGpioSetNotif(gpio, pin, [](void* context, uint32_t, bool, bool) {
                auto& soc = *static_cast<SocPXA*>(context);
                if (!soc.irReplacementDepth && !soc.restoringPowerState) {
                    pxa270UdcRefreshPort2(soc.udc2);
                    soc.RefreshUsbHost();
                }
            }, this);
        }
        // Sharp's reboot puts the loader's reboot mark in MSC0's upper half, 0x7ee0, then drives ON_RESET high.
        // The PROM boots again on that mark. Without it (power off) the PROM waits for Power, which a direct
        // boot doesn't model, so only the reboot resets here.
        pxaGpioSetNotif(gpio, spitzOnReset, [](void* context, uint32_t, bool, bool high) {
            auto& soc = *static_cast<SocPXA*>(context);
            if (high && !soc.restoringPowerState && soc.spitzDirectBoot &&
                pxaGpioGetState(soc.gpio, spitzOnReset) == PxaGpioStateHigh &&
                (pxaMemCtrlrMsc(soc.memCtrl, 0) >> 16) == 0x7ee0)
                soc.guestResetRequested = true;
        }, this);
        pxaPwrClkSetClockObserver(pwrClk, this, [](void* context) {
            auto& soc = *static_cast<SocPXA*>(context);
            RefreshIrConfiguration(context);
            if (!soc.restoringPowerState) {
                pxa270UdcRefreshPort2(soc.udc2);
                soc.RefreshUsbHost();
            }
        });
    }
    // The default battery, full on the charger, on the board's pins before the power-on state is taken.
    if (!tosaBoard) deviceSetBattery(dev, battery);
    if (pxaI2sHasCodec(i2s)) scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 20_usec, !I2sTaskFollowsClock() || pxaI2sClocking(i2s) ? 1 : 0);

    nand = sp.nand;

    ApplyHeadphones();
    ApplySdWriteProtect(false);
    pxaPwrClkConnectWakeSources(pwrClk, gpio, rtc, socRev == 2 ? kpc : nullptr);

    if (treo) deviceSetSdCardInserted(dev, false);
    if (spitz) {
        deviceSetSdCardInserted(dev, false);
        if (corgi || poodle) {
            pxaGpioSetNotif(gpio, poodle ? zaurus::poodle::sdPower : corgiSdPower, [](void* context, uint32_t, bool, bool) {
                static_cast<SocPXA*>(context)->OnSpitzSdPowerChanged();
            }, this);
        } else {
            deviceObserveSpitzSdPower(dev, [](void* context) {
                static_cast<SocPXA*>(context)->OnSpitzSdPowerChanged();
            }, this);
        }
        spitzDirectBoot = deviceType != deviceTypeSpitz ||
                          *static_cast<const uint32_t*>(romData) == UINT32_MAX;
        if (deviceTypeIsSpitz5(deviceType)) {
            pxaGpioSetPolledInput(gpio, 22, [](void* context) {
                auto* self = static_cast<SocPXA*>(context);
                const uint64_t now = self->GetTime() + self->scheduler->ElapsedNsec(
                    cpuCyclesInProgress(self->cpu), self->runningCyclesPerSecond);
                return pxaLcdSpitzHsync(self->lcd, now, pxaPwrClkLcdHz(self->pwrClk));
            }, this);
            cpuSetVsyncWait(cpu, SpitzVsyncWaitCB, this);
        }
        if (deviceTypeIsSpitz5(deviceType) || poodle) {
            pxaGpioSetDrivenPin(gpio, 74, [](void* context) {
                auto* self = static_cast<SocPXA*>(context);
                const uint64_t now = self->GetTime() + self->scheduler->ElapsedNsec(
                    cpuCyclesInProgress(self->cpu), self->runningCyclesPerSecond);
                return pxaLcdSpitzVsync(self->lcd, now, pxaPwrClkLcdHz(self->pwrClk));
            }, this);
        }
        // Linux drops user code at every process switch; compiling only blocks reached 16 times
        // cut sync Fast time 17% on the busy replay.
        cpuSetJitHot(cpu, 16);
        // Every process's code sits at the same VAs; keep each one's by TTB across switches.
        cpuSetJitTtbTags(cpu, true);
        pxaUartSetFuncs(ffUart, nullptr, [](uint_fast16_t value, void*) {
            std::fputc(value & 0xff, stderr);
        }, nullptr, nullptr, nullptr);
    }

    if (deviceTypeIsPalmTxBoard5(deviceType))
        scheduler->ScheduleTask(SCHEDULER_TASK_AUX_3, 1_msec, 1);

    if (!powerOnState->Save(*this)) ERR("failed to capture power-on state");
    SdEject();
    if (h4350DirectBoot && !resumeSession) BootH4350Kernel();
    if (x51vBoard && !resumeSession) BootX51vKernel();
    if (tosaBoard && !resumeSession && !tosaBoard->Boot(cpu, mem, pwrClk, bufferMemory, RAM_BASE, true, spitzFactoryReset))
        ERR("Tosa NAND does not contain a stock zImage");
    if (spitz && !resumeSession) {
        spitzUpdateModePending = spitzUpdateMode && SpitzUpdateModeAvailable();
        const bool updateMode = TakeSpitzUpdateMode();
        if (spitzDirectBoot && !(updateMode && BootSpitzLoader())) BootSpitzKernel(true, spitzFactoryReset, true);
    }
}

bool SocPXA::MountMicrodrive(const char* path, bool writable, const char* mediaId) {
    if (lifeDriveBoard) return lifeDriveBoard->MountDrive(path, writable, mediaId);
    return deviceMountMicrodrive(dev, path, writable, mediaId);
}

const MicrodriveDisk* SocPXA::Microdrive() const {
    return lifeDriveBoard ? &lifeDriveBoard->Drive() : deviceMicrodrive(dev);
}

bool SocPXA::FlushMicrodrive() const {
    const auto* drive = Microdrive();
    return !drive || drive->FlushImage();
}

bool SocPXA::ForEachMicrodriveChange(const CardBacking::OverlayFn& fn) const {
    const auto* drive = Microdrive();
    return !drive || drive->ForEachChange(fn);
}

bool SocPXA::WriteMicrodriveBase(uint64_t offset, const void* data, size_t count) {
    const auto* drive = Microdrive();
    return drive && drive->WriteBase(offset, data, count);
}

bool SocPXA::RebaseMicrodrive(uint64_t offset, const void* data, size_t count) {
    const auto* drive = Microdrive();
    return drive && drive->Rebase(offset, data, count);
}

bool SocPXA::ResetMicrodriveOverlay() {
    const auto* drive = Microdrive();
    return !drive || drive->ResetOverlay();
}

void SocPXA::AttachA300Backpack() {
    if (a300Board) a300Board->SetBackpackAttached();
}

bool SocPXA::InsertCompactFlash(bool writeProtected) {
    if (tosaBoard) return tosaBoard->Slots().Insert(0, writeProtected);
    if (a300Board) return a300Board->InsertCompactFlash(writeProtected);
    return x51vBoard ? x51vBoard->InsertCompactFlash(writeProtected) : deviceInsertCompactFlash(dev, writeProtected);
}

void SocPXA::EjectCompactFlash() {
    if (tosaBoard) tosaBoard->Slots().Eject(0);
    else if (a300Board) a300Board->EjectCompactFlash();
    else if (x51vBoard) x51vBoard->EjectCompactFlash();
    else deviceEjectCompactFlash(dev);
}

bool SocPXA::CompactFlashInserted() const {
    if (tosaBoard) return tosaBoard->Slots().Inserted(0);
    if (a300Board) return a300Board->CompactFlashInserted();
    return x51vBoard ? x51vBoard->CompactFlashInserted() : deviceCompactFlashInserted(dev);
}

bool SocPXA::SetSpitzCfNetwork(SpitzCfNetwork mode) {
    auto* socket = deviceSpitzPcmcia(dev);
    if (!socket) return false;
    const auto attached = GetSpitzCfNetwork();
    if (mode == SpitzCfNetwork::off) {
        spitzPcmciaEthernetTransmit(socket, nullptr, nullptr);
        spitzPcmciaWifiTransmit(socket, nullptr, nullptr);
        spitzPcmciaWifiNetworkAvailable(socket, false);
        spitzPcmciaEjectEthernet(socket);
        spitzPcmciaEjectWifi(socket);
        spitzCfRouter.reset();
        return true;
    }
    if (attached != SpitzCfNetwork::off && attached != mode) return false;
    if (spitzCfRouter) return true;

    auto router = std::make_unique<frondNet::WifiRouter>();
    if (!router->Valid()) return false;
    const bool wifi = mode == SpitzCfNetwork::wifi;
    if (wifi) router->Wireless();
    if (attached == SpitzCfNetwork::off) {
        auto insert = wifi ? spitzPcmciaInsertWifi : spitzPcmciaInsertEthernet;
        if (!insert(socket)) return false;
    }

    spitzCfRouter = std::move(router);
    spitzCfPollAt = spitzCfTx = spitzCfRx = 0;
    auto setTransmit = wifi ? spitzPcmciaWifiTransmit : spitzPcmciaEthernetTransmit;
    setTransmit(socket, [](void* context, const uint8_t* frame, size_t size) {
        auto& soc = *static_cast<SocPXA*>(context);
        if (!soc.spitzCfRouter || soc.UsbHostIoPaused()) return;
        ++soc.spitzCfTx;
        soc.spitzCfRouter->Input(frame, size, soc.GetTime());
    }, this);
    if (wifi) spitzPcmciaWifiNetworkAvailable(socket, true);
    return true;
}

SpitzCfNetwork SocPXA::GetSpitzCfNetwork() const {
    auto* socket = deviceSpitzPcmcia(dev);
    if (!socket) return SpitzCfNetwork::off;
    if (spitzPcmciaEthernetInserted(socket)) return SpitzCfNetwork::ethernet;
    if (spitzPcmciaWifiInserted(socket)) return SpitzCfNetwork::wifi;
    return SpitzCfNetwork::off;
}

std::string SocPXA::SpitzCfNetworkState() const {
    const auto mode = GetSpitzCfNetwork();
    if (mode == SpitzCfNetwork::off) return "off";
    std::string state = mode == SpitzCfNetwork::wifi ? "wifi" : "ethernet";
    if (!spitzCfRouter) return state + " offline";
    if (mode == SpitzCfNetwork::wifi)
        state += spitzPcmciaWifiAssociated(deviceSpitzPcmcia(dev)) ? " associated" : " unassociated";
    return state + " tx=" + std::to_string(spitzCfTx) + " rx=" + std::to_string(spitzCfRx);
}

void SocPXA::SetCompactFlashWriteProtect(bool locked) {
    if (tosaBoard) tosaBoard->Slots().SetWriteProtect(0, locked);
    else if (a300Board) a300Board->SetCompactFlashWriteProtect(locked);
    else if (x51vBoard) x51vBoard->SetCompactFlashWriteProtect(locked);
    else deviceSetCompactFlashWriteProtect(dev, locked);
}

void SocPXA::SetCompactFlashSwapOnLoad(bool allow) {
    if (tosaBoard) tosaBoard->Slots().AllowMainSwapOnLoad(allow);
    else if (a300Board) a300Board->SetCompactFlashSwapOnLoad(allow);
    else if (x51vBoard) x51vBoard->SetCompactFlashSwapOnLoad(allow);
    else deviceSetCompactFlashSwapOnLoad(dev, allow);
}

bool SocPXA::SetSpitzMmcCard(bool legacyMmc) {
    if (!deviceTypeIsZaurus5(GetDeviceType()) || (cardInserted && SpitzMmcCard() != legacyMmc)) return false;
    vsdSetLegacyMmc(vSD, legacyMmc);
    return true;
}

bool SocPXA::SpitzMmcCard() const { return vsdLegacyMmc(vSD); }

void SocPXA::BootX51vKernel() {
    const auto kernel = X51vBoot::Kernel(x51vFirmware.data(), x51vFirmware.size());
    if (!X51vBoot::Start(kernel, bufferMemory, cpu, mem, pwrClk))
        ERR("cannot start the X51v kernel");
}

void SocPXA::BootH4350Kernel() {
    constexpr unsigned kernelOffset = 0x00100000;
    constexpr unsigned kernelBytes = H4350Doc::kernelBytes;
    constexpr unsigned docPageBytes = 2 * H4350Doc::sectorBytes;
    static_assert(kernelBytes % docPageBytes == 0);
    const unsigned firstPage = h4350Board->KernelFirstPage();

    auto* kernel = static_cast<uint8_t*>(bufferMemory.buffer) + kernelOffset;
    std::array<uint8_t, H4350Doc::pageBytes> page;
    for (unsigned offset = 0; offset < kernelBytes; offset += docPageBytes) {
        if (!nandReadRawPage(nand, firstPage + offset / docPageBytes, page.data()))
            ERR("cannot read the h4350 kernel from DiskOnChip");
        std::copy_n(page.begin(), docPageBytes, kernel + offset);
    }
    if (std::memcmp(kernel + 0x40, "ECEC", 4)) ERR("missing h4350 kernel XIP signature");

    // Register values left by the IPL before the kernel starts.
    std::pair<uint32_t, uint32_t> registers[] = {
        {0x40e00018, 0x01028000},  // GPSR0-2
        {0x40e0001c, 0x00f30312},
        {0x40e00020, 0x00018000},
        {0x40e00024, 0xf2f95000},  // GPCR0-2
        {0x40e00028, 0xfc0cbc81},
        {0x40e0002c, 0x00007fff},
        {0x40e00054, 0x00000000},  // GAFR0_L through GAFR2_U
        {0x40e00058, 0x001a8012},
        {0x40e0005c, 0x600a9458},
        {0x40e00060, 0xaaa58a0a},
        {0x40e00064, 0x8a8aaaaa},
        {0x40e00068, 0x00000002},
        {0x40e0000c, 0xf3fbd000},  // GPDR0-2
        {0x40e00010, 0xfcffbf93},
        {0x40e00014, 0x0001ffff},
        {0x40f00004, 0x00000030},  // PSSR
        {0x48000000, 0x000009c9},  // MDCNFG
        {0x48000004, 0x00018017},  // MDREFR
        {0x41300000, 0x00000161},  // CCCR
        {H4350Board::latchBase, 0x10},
    };
    for (auto [address, value] : registers)
        if (!memAccess(mem, address, sizeof(value), true, &value))
            ERR("cannot set h4350 boot register 0x%08x", address);
    pxaPwrClkSetClockConfig(pwrClk, 2);
    memoryBufferMarkRangeDirty(&bufferMemory, kernelOffset, kernelBytes);
    cpuInvalidateCodeCache(cpu);
    cpuSetReg(cpu, 15, RAM_BASE + kernelOffset);
}

bool SocPXA::ResumeH4350Kernel() {
    // The OAL saves its entry and CP15 state at VA 0x8c024000, then leaves a
    // checksum in PSPR. The public updater has no IPL to do this handover.
    constexpr uint32_t recordAddress = RAM_BASE + 0x24000;
    constexpr uint32_t resumeEntry = 0x80040e08;
    std::array<uint32_t, 0x31> record{};
    uint32_t scratch = 0;
    if (!memAccess(mem, 0x40f00008, 4, false, &scratch)) return false;
    uint32_t checksum = 0;
    for (unsigned i = 0; i < record.size(); ++i) {
        if (!memAccess(mem, recordAddress + i * 4, 4, false, &record[i])) return false;
        if (record[i] & 1) checksum += 0xc0000000;
    }
    const auto [entry, control, ttb, domains] = std::array{record[0], record[1], record[2], record[3]};
    if (entry != resumeEntry || ((checksum ^ scratch) & ~3u) ||
        !(control & 1) || (control & 0x8480u) ||
        (ttb & 0x3fff) || ttb < RAM_BASE || ttb - RAM_BASE > ramSize - 0x4000)
        return false;

    std::pair<uint32_t, uint32_t> registers[] = {
        {0x48000000, 0x000009c9},  // MDCNFG
        {0x48000004, 0x00018017},  // MDREFR
        {0x40f00004, 0x00000030},  // PSSR[PH | RDH]
    };
    for (auto [address, value] : registers)
        if (!memAccess(mem, address, 4, true, &value)) ERR("cannot set h4350 resume registers");
    cpuRestoreXscaleMmu(cpu, control, ttb, domains);
    cpuSetReg(cpu, 15, entry);
    return true;
}

void SocPXA::ConfigureSpitzMemoryAndClocks() {
    if (deviceTypeIsCorgi5(GetDeviceType()) || deviceTypeIsPoodle5(GetDeviceType())) {
        uint32_t cccr = 0x161, cken = (1u << 7) | (1u << 6);
        if (!memAccess(mem, 0x41300000, 4, true, &cccr) || !memAccess(mem, 0x41300004, 4, true, &cken))
            ERR("cannot set Corgi boot clocks");
        pxaPwrClkSetClockConfig(pwrClk, 3);
        return;
    }
    const std::pair<uint32_t, uint32_t> registers[] = {
        {0x48000000, 0x1ac81ac9},  // MDCNFG
        {0x48000004, 0x001bc030},  // MDREFR
        {0x48000008, 0x7ff02dd8},  // MSC0
        {0x4800000c, 0x249434d4},
        {0x48000010, 0x7ff034d4},
        {0x48000014, 0x00000003},  // MECR
        {0x48000028, 0x00018786},  // MCMEM0
        {0x4800002c, 0x00018786},
        {0x48000030, 0x00020e06},  // MCATT0
        {0x48000034, 0x00020e06},
        {0x48000038, 0x00018f8e},  // MCIO0
        {0x4800003c, 0x00018f94},
        {0x48000040, 0x00020002},  // MDMRS
        {0x41300000, 0x02000210},  // CCCR
        {0x41300004, 0x00400240},  // CKEN
    };
    for (auto [address, value] : registers)
        if (!memAccess(mem, address, sizeof(value), true, &value))
            ERR("cannot set Spitz boot register 0x%08x", address);
    pxaPwrClkSetClockConfig(pwrClk, 0x9);
}

void SocPXA::BootSpitzKernel(bool rtcReset, bool factoryReset, bool coldNand) {
    constexpr uint32_t paramsOffset = 0x100;
    constexpr uint32_t imageOffset = 0x800000;
    const bool corgi = deviceTypeIsCorgi5(GetDeviceType());
    const bool poodle = deviceTypeIsPoodle5(GetDeviceType());
    const uint32_t stockMachineId = poodle ? 0xc3 : corgi ? 0xc4 : 0x135;
    const auto image = nandGetData(nand);
    const auto* raw = static_cast<const uint8_t*>(image.data);
    SpitzNandInfo info;
    // Older SL-C3000 images can boot with the stock partition sizes.
    if (!spitzReadNandInfo(raw, image.size, info)) {
        if (GetDeviceType() != deviceTypeSpitz) ERR("invalid Zaurus NAND partition table");
        info.bootBytes = 7u << 20;
        info.rootBytes = 5u << 20;
    }
    const auto bootK = std::to_string(info.bootBytes / 1024);
    const auto rootK = std::to_string(info.rootBytes / 1024);
    std::string cmdline = "console=ttyS0 root=/dev/mtdblock2 mtdparts=sharpsl-nand:" +
                          bootK + "k@0k(smf)," + rootK + "k@" + bootK +
                          "k(root),-(home) jffs2_orphaned_inodes=delete RTC_RESET=";
    cmdline += rtcReset ? '1' : '0';
    cmdline += " EQUIPMENT=4 LOGOLANG=1 DEFYEAR=2005 LOGO=1 LAUNCH=q";
    if (factoryReset || (poodle && coldNand && spitzPoodleHomeIsBlank(raw, image.size, info)))
        cmdline += " ZAURUS_RESET=HARD";
    std::vector<uint8_t> kernel;
    if (!spitzExtractKernel(raw, image.size, kernel) ||
        kernel.size() > ramSize - imageOffset) {
        ERR("Spitz NAND does not contain a stock zImage");
    }

    ConfigureSpitzMemoryAndClocks();

    // The Sharp loader leaves the legacy ARM parameter block here. The kernel
    // supplies the full 64 MiB bank in its Spitz fixup.
    constexpr uint32_t paramsSize = 0x900;
    constexpr uint32_t commandOffset = 0x500;
    constexpr uint8_t params[] = {
        0, 0x10, 0, 0,  // Page size
        0, 0x20, 0, 0,  // Page count
        0, 0, 0, 0,     // Ramdisk size
        13, 0, 0, 0,    // Flags
        255, 0, 0, 0,   // Root device
    };
    auto* bytes = static_cast<uint8_t*>(bufferMemory.buffer);
    memcpy(bytes + imageOffset, kernel.data(), kernel.size());
    memset(bytes + paramsOffset, 0, paramsSize);
    memcpy(bytes + paramsOffset, params, sizeof(params));
    if (corgi || poodle) {
        const uint32_t pages = ramSize / 4096;
        memcpy(bytes + paramsOffset + sizeof(uint32_t), &pages, sizeof(pages));
    }
    memcpy(bytes + paramsOffset + commandOffset, cmdline.c_str(), cmdline.size() + 1);
    memoryBufferMarkRangeDirty(&bufferMemory, paramsOffset, paramsSize);
    memoryBufferMarkRangeDirty(&bufferMemory, imageOffset, kernel.size());
    cpuInvalidateCodeCache(cpu);
    cpuSetReg(cpu, 0, 0);
    cpuSetReg(cpu, 1, stockMachineId);
    cpuSetReg(cpu, 2, RAM_BASE + paramsOffset);
    cpuSetReg(cpu, 15, RAM_BASE + imageOffset);
}

bool SocPXA::SpitzUpdateModeAvailable() {
    if (!deviceTypeIsZaurus5(GetDeviceType()) || !nand) return false;
    const auto image = nandGetData(nand);
    return spitzHasUpdateMode(static_cast<const uint8_t*>(image.data), image.size);
}

bool SocPXA::RequestSpitzUpdateMode() {
    if (!SpitzUpdateModeAvailable()) return false;
    spitzUpdateModePending = true;
    return true;
}

bool SocPXA::TakeSpitzUpdateMode() {
    const bool pending = std::exchange(spitzUpdateModePending, false);
    if (!pending && !(selectHeld && (!spitzDirectBoot || SpitzUpdateModeAvailable()))) return false;
    // Corgi MAINTE starts scanning later than Spitz. Hold OK through the separate Power press.
    const auto type = GetDeviceType();
    const bool corgi = deviceTypeIsCorgi5(type);
    const unsigned holdOk = type == deviceTypeZaurusC700 ? 12000 : 9000;
    JamKey(keyIdSelect, corgi ? holdOk : spitzUpdateOkHoldMsec);
    spitzUpdatePowerAt = GetTime() + (corgi ? 5500 : spitzUpdatePowerDelayMsec) * 1_msec;
    keyEventQueue->Push(KeyEvent::KeyDown(keyIdPower));
    keyEventQueue->Push(KeyEvent::KeyUp(keyIdPower));
    return true;
}

void SocPXA::SetCorgiMainte(bool active) {
    if (!deviceTypeIsCorgi5(GetDeviceType()) || corgiMainte == active) return;
    corgiMainte = active;
    constexpr unsigned acPin = 1;
    // The stock loader polls AC active-high. Keep the battery input and its edges active-low for Linux.
    pxaGpioSetDrivenPin(gpio, acPin, active ? +[](void* context) {
        auto& soc = *static_cast<SocPXA*>(context);
        const bool high = pxaGpioInputLevel(soc.gpio, acPin);
        const uint32_t pc = cpuGetCurInstrPC(soc.cpu);
        return pc >= 0x210000 && pc < 0x210000 + spitzLoaderSize ? !high : high;
    } : nullptr, this);
}

bool SocPXA::BootSpitzLoader() {
    // The state Sharp's PROM leaves when it jumps to the NAND loader at VA 0x210000, read from an
    // SL-C3000 PROM: section table at PA 0xa1ff0000, vectors at VA 0, SVC mode with IRQs masked,
    // MMU, caches and alignment checks on, domain 0 client, PSPR 0 (no PROM key combination).
    constexpr uint32_t tableOffset = 0x1ff0000, loaderOffset = 0x210000;
    constexpr uint32_t trampolineOffset = 0x100000, handlerOffset = 0x10c1f0;
    const auto image = nandGetData(nand);
    std::vector<uint8_t> loader;
    if (!spitzReadLoader(static_cast<const uint8_t*>(image.data), image.size, loader)) return false;

    ConfigureSpitzMemoryAndClocks();
    // PSPR 0, and the FFUART on at 115200 8N1 with its FIFOs: the loader's console output waits
    // on the transmitter without a timeout.
    const std::pair<uint32_t, uint32_t> registers[] = {
        {0x40f00008, 0},     // PSPR
        {0x4010000c, 0x83},  // LCR with DLAB
        {0x40100000, 8},     // DLL
        {0x40100004, 0},     // DLH
        {0x4010000c, 0x03},  // LCR 8N1
        {0x40100008, 0x07},  // FCR
        {0x40100010, 0x03},  // MCR DTR and RTS
        {0x40100004, 0x40},  // IER unit enable
    };
    for (auto [address, value] : registers)
        if (!memAccess(mem, address, sizeof(value), true, &value))
            ERR("cannot set Spitz loader register 0x%08x", address);

    auto* bytes = static_cast<uint8_t*>(bufferMemory.buffer);
    auto store = [&](uint32_t offset, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = value >> (8 * i);
    };

    // 1 MiB sections, AP 3, domain 0. 0xc0e is cacheable and bufferable, 0xc0a cacheable.
    std::vector<uint32_t> table(4096, 0);
    auto map = [&](uint32_t va, uint32_t pa, uint32_t megabytes, uint32_t flags) {
        for (uint32_t i = 0; i < megabytes; ++i) table[(va >> 20) + i] = (pa + (i << 20)) | flags;
    };
    map(0x00000000, 0xa0000000, ramSize >> 20, 0xc0e);  // RAM at VA 0
    map(0x04000000, 0x00000000, 8, 0xc0a);   // CS0
    map(0x08000000, 0x08000000, 16, 0xc02);
    map(0x40000000, 0x40000000, 0x81, 0xc02);  // peripherals, LCD and memory controller
    map(0x4c000000, 0x4c000000, 1, 0xc02);
    map(0x5c000000, 0x5c000000, 1, 0xc02);    // SRAM
    map(0xa0000000, 0xa0000000, ramSize >> 20, 0xc0a);
    map(0xb0000000, 0x20000000, 512, 0xc02);  // PCMCIA
    map(0xd0000000, 0x00000000, 32, 0xc02);
    map(0xd2000000, 0x10800000, 1, 0xc02);
    map(0xd4000000, 0x0c000000, 1, 0xc02);
    map(0xd6000000, 0x10000000, 1, 0xc02);
    map(0xd8000000, 0x08800000, 1, 0xc02);
    for (uint32_t i = 0; i < table.size(); ++i) store(tableOffset + 4 * i, table[i]);

    // Vectors at VA 0 jump to the PROM's handlers in RAM: each loops on itself except SWI, which
    // returns to the caller in SVC mode on the caller's stack.
    constexpr uint32_t handlers[] = {
        0xeafffffe,  // reset
        0xeafffffe,  // undefined
        0xe92d0003,  // SWI: push {r0, r1}
        0xe8cd2000,  // stm sp, {sp}^
        0xe8bd0003,  // pop {r0, r1}
        0xe1a0d000,  // mov sp, r0
        0xe14f0000,  // mrs r0, spsr
        0xe1a0f00e,  // mov pc, lr
        0xeafffffe,  // prefetch abort
        0xeafffffe,  // data abort
        0xeafffffe,  // IRQ
        0xeafffffe,  // FIQ
    };
    constexpr uint8_t vectorHandler[] = {0, 1, 2, 8, 9, 0xff, 10, 11};
    for (unsigned i = 0; i < 8; ++i) {
        store(4 * i, 0xe59ff018);  // ldr pc, [pc, #0x18]
        store(0x20 + 4 * i, vectorHandler[i] == 0xff ? 0 : handlerOffset + 4 * vectorHandler[i]);
    }
    for (unsigned i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i)
        store(handlerOffset + 4 * i, handlers[i]);

    // The CP15 setup runs as guest code, so every engine sees the MMU switch the same way. It runs
    // with the MMU off from the PA the PROM's own code uses, which the table maps to itself.
    constexpr uint32_t trampoline[] = {
        0xe3a00001,  // mov r0, #1
        0xee030f10,  // mcr p15, 0, r0, c3, c0, 0   domain 0 client
        0xe3a004a1,  // mov r0, #0xa1000000
        0xe38008ff,  // orr r0, r0, #0xff0000
        0xee020f10,  // mcr p15, 0, r0, c2, c0, 0   TTB
        0xee080f17,  // mcr p15, 0, r0, c8, c7, 0   invalidate TLBs
        0xee070f17,  // mcr p15, 0, r0, c7, c7, 0   invalidate caches
        0xe3a00077,  // mov r0, #0x77
        0xe3800c58,  // orr r0, r0, #0x5800
        0xee010f10,  // mcr p15, 0, r0, c1, c0, 0   control 0x5877
        0xee120f10,  // mrc p15, 0, r0, c2, c0, 0   CPWAIT
        0xe1a00000,  // mov r0, r0
        0xe24ff004,  // sub pc, pc, #4
        0xe321f093,  // msr cpsr_c, #0x93           SVC, IRQ masked
        0xe3a0d61f,  // mov sp, #0x01f00000
        0xe24ddf95,  // sub sp, sp, #0x254          the PROM's SP, 0x01effdac
        0xe3a0f821,  // mov pc, #0x210000
    };
    for (unsigned i = 0; i < sizeof(trampoline) / sizeof(trampoline[0]); ++i)
        store(trampolineOffset + 4 * i, trampoline[i]);

    memcpy(bytes + loaderOffset, loader.data(), loader.size());
    memoryBufferMarkRangeDirty(&bufferMemory, 0, 0x40);
    memoryBufferMarkRangeDirty(&bufferMemory, trampolineOffset, sizeof(trampoline));
    memoryBufferMarkRangeDirty(&bufferMemory, handlerOffset, sizeof(handlers));
    memoryBufferMarkRangeDirty(&bufferMemory, loaderOffset, loader.size());
    memoryBufferMarkRangeDirty(&bufferMemory, tableOffset, 4 * table.size());
    cpuInvalidateCodeCache(cpu);
    cpuSetReg(cpu, 15, RAM_BASE + trampolineOffset);
    SetCorgiMainte(true);
    return true;
}

uint32_t *SocPXA::GetPendingFrame(uint32_t &firstDirtyLine, uint32_t &lastDirtyLine) {
    firstDirtyLine = 0;
    lastDirtyLine = displayConfiguration.height - 1;

    if (w100Display) return w100Display->GetPendingFrame(firstDirtyLine, lastDirtyLine);

    if (tosaBoard) return tosaBoard->Display().GetPendingFrame(firstDirtyLine, lastDirtyLine);
    auto* frame = x51vBoard ? x51vBoard->Graphics().GetPendingFrame() : pxaLcdGetPendingFrame(lcd);
    if (!frame) return frame;
    if (deviceTypeIsPoodle5(GetDeviceType())) {
        // The LCD scans 320 pixels across the physical height of the portrait panel.
        const unsigned width = displayConfiguration.width, height = displayConfiguration.height;
        turnedFrame.resize(size_t(width) * height);
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                turnedFrame[y * width + x] = frame[x * height + (height - 1 - y)];
        return turnedFrame.data();
    }
    if (!devicePanelUpsideDown(dev)) return frame;
    const size_t pixels = size_t(displayConfiguration.width) * displayConfiguration.height;
    turnedFrame.resize(pixels);
    std::reverse_copy(frame, frame + pixels, turnedFrame.begin());
    return turnedFrame.data();
}

void SocPXA::ResetPendingFrame() {
    if (w100Display) w100Display->ResetPendingFrame();
    if (tosaBoard) tosaBoard->Display().ResetPendingFrame();
    else if (x51vBoard) x51vBoard->Graphics().ResetPendingFrame();
    else pxaLcdResetPendingFrame(lcd);
}

ClieNxCf* SocPXA::ClieCf() const { return deviceClieNxCf(dev); }

bool SocPXA::HasCompactFlashSlot() const { return deviceTypeHasCompactFlash5(deviceGetType(dev)); }

DeviceType5 SocPXA::GetDeviceType() { return deviceGetType(dev); }

DisplayMode SocPXA::GetDisplayMode() {
    return deviceConfigurationDefaultDisplayMode(deviceGetType(dev));
}

void SocPXA::SuspendTimerInterrupts(bool suspendInterrupts) {
    pxaTimrSuspendInterrupts(tmr, suspendInterrupts);
}

bool SocPXA::LcdEnabled() {
    if (w100Display) return !PowerSleeping() && w100Display->PanelEnabled();
    if (tosaBoard) return !PowerSleeping();
    if (x51vBoard) return !PowerSleeping() && x51vBoard->Graphics().PanelEnabled();
    if ((h4350Board || a300Board) && PowerSleeping()) return false;
    if (deviceTypeIsZaurus5(GetDeviceType()) &&
        (PowerSleeping() || !pxaPwrClkLcdHz(pwrClk) || !deviceSpitzPanelBrightness(dev))) return false;
    return pxaLcdIsEnabled(lcd) && devicePanelEnabled(dev);
}
bool SocPXA::HoldSwitchSupported() const {
    return deviceProfile5(deviceGetType(dev))->frontend.holdSupported;
}
bool SocPXA::PressHotSync() {
    if (!deviceProfileHasHotSyncButton5(GetDeviceType())) return false;
    if (jammedKey != keyInvalid) return false;
    // Long enough for the E2 ROM to see it (150 ms is missed, 300 ms works) and short of the 5 s the E2 FIQ watchdog allows.
    JamKey(keyIdHotSync, 500);
    return true;
}
bool SocPXA::HoldSwitchOn() const { return x51vBoard ? x51vBoard->Hold() : deviceHoldSwitchOn(dev); }
void SocPXA::SetRtcHostTimed(bool hostTimed) {
    if (treoBoard || LatePalmBoard()) pxaRtcSetHostTimed(rtc, hostTimed);
}

void SocPXA::ForwardClock(uint64_t seconds) {
    if (treoBoard || LatePalmBoard()) pxaRtcForward(rtc, seconds);
}

SoC::Attention SocPXA::GuestAttention() {
    if (x51vBoard) return x51vBoard->Attention();
    if (h4350Board) return h4350Board->Attention(GetTime());
    if (deviceTypeIsPxaTungsten5(GetDeviceType())) return deviceAttention(dev);
    return treoBoard ? treoBoard->Attention() : Attention{};
}

bool SocPXA::TreoKeyboardLight() {
    // Palm lights the keys whenever the screen is on. The DAL blanks PWM0 before entering sleep.
    if (!treoBoard || PowerSleeping() || !pxaLcdIsEnabled(lcd)) return false;
    return deviceTypeIsTreo6805(GetDeviceType()) ? TreoBacklightLevel() : pxaPwmRegisters(pwm[0]).duty;
}

uint8_t SocPXA::TreoBacklightLevel() {
    const auto pwm0 = pxaPwmRegisters(pwm[0]);
    const auto duty = pwm0.duty & 0x3ff, period = (pwm0.period & 0x3ff) + 1;
    const auto level = pwm0.duty & 0x400 ? 255u : std::min(255u, 255u * duty / period);
    // The 680's and Centro's backlight drivers take the low part of the cycle.
    return deviceTypeIsTreo6805(GetDeviceType()) ? 255u - level : level;
}

bool SocPXA::BatterySupported() const { return x51vBoard || h4350Board || a300Board || deviceBatterySupported(dev); }
bool SocPXA::SetBattery(const BatteryPower& value) {
    if (x51vBoard) x51vBoard->SetBattery(value);
    else if (h4350Board) h4350Board->SetBattery(value);
    else if (tosaBoard) tosaBoard->SetBattery(value);
    else if (a300Board) a300Board->SetBattery(value);
    else if (!deviceSetBattery(dev, value)) return false;
    battery = value;
    if (treoBoard) treoBoard->SetBattery(value);
    return true;
}

uint8_t SocPXA::X51vBacklightLevel() const {
    if (PowerSleeping()) return 0;
    const auto normal = pxaPwmRegisters(pwm[0]), boot = pxaPwmRegisters(pwm[2]);
    const bool normalSelected = normal.period || x51vBoard->Pwm0BacklightSelected();
    const auto regs = normalSelected ? normal : boot;
    if (!regs.period) return 255;
    const bool enabled = normalSelected ? x51vBoard->Pwm0BacklightSelected() : x51vBoard->Pwm2BacklightEnabled();
    if (!enabled || !(pxaPwrClkClockMask(pwrClk) & 1)) return 0;
    // Dell's panel-2 slider tops out at 137 of 216 PWM counts.
    const unsigned maximum = normalSelected && regs.period == 0xd7 ? 137 : (regs.period & 0x3ff) + 1;
    return regs.duty & 0x400 ? 255 : std::min(255u, 255u * (regs.duty & 0x3ff) / maximum);
}

uint8_t SocPXA::H4350BacklightLevel() const {
    if (!h4350Board || PowerSleeping() || !h4350Board->BacklightEnabled() ||
        !(pxaPwrClkClockMask(pwrClk) & 1) || pxaGpioAlternateFunction(gpio, 16) != 2) return 0;
    const auto regs = pxaPwmRegisters(pwm[0]);
    return regs.duty & 0x400 ? 255 :
           std::min(255u, 255u * (regs.duty & 0x3ff) / ((regs.period & 0x3ff) + 1));
}

bool SocPXA::SetH4350BatteryDoor(bool open) {
    if (!h4350Board) return false;
    h4350Board->SetBatteryDoorOpen(open);
    return true;
}

bool SocPXA::H4350BatteryDoorOpen() const { return h4350Board && h4350Board->BatteryDoorOpen(); }

bool SocPXA::SetSpitzPower(unsigned batteryPercent, bool acConnected, bool batteryDoorLocked) {
    const BatteryPower value{BatteryPower::Mode::level, batteryPercent, acConnected};
    if (!deviceSetSpitzPower(dev, value, batteryDoorLocked)) return false;
    battery = value;
    return true;
}

bool SocPXA::SetSpitzBatteryDoorLocked(bool locked) {
    return deviceSetSpitzBatteryDoorLocked(dev, locked);
}

bool SocPXA::GetSpitzPower(SpitzPowerState& state) const {
    return deviceGetSpitzPower(dev, state);
}

int SocPXA::HeadphoneDetectPin() const {
    const auto type = deviceGetType(dev);
    // The T|X DAL at 0x200960c8 and the E2 DAL at 0x200a3df6 read these pins.
    if (tosaBoard) return 20;
    if (deviceTypeIsZaurus5(type)) return 116;
    if (deviceTypeIsPxaTreo5(type)) return treoPins(type).headset;
    if (type == deviceTypePalmLifeDrive) return 13;
    if (deviceTypeIsPalmTxBoard5(type)) return 107;
    if (type == deviceTypeZire31 || deviceProfileIsE2Board5(type)) return 12;
    return -1;
}

bool SocPXA::HeadphonesSupported() const {
    const auto type = deviceGetType(dev);
    return h4350Board || x51vBoard || a300Board || tosaBoard || deviceTypeIsZaurus5(type) || deviceTypeIsClieNx5(type) || deviceProfileHasPalmBoardInputs5(type);
}

void SocPXA::ApplyHeadphones() {
    const int pin = HeadphoneDetectPin();
    if (h4350Board) {
        h4350Board->SetHeadphones(headphones);
    } else if (x51vBoard) {
        x51vBoard->SetHeadphones(headphones);
    } else if (tosaBoard) {
        pxaGpioSetState(gpio, pin, !headphones);
    } else if (a300Board) {
        a300Board->SetHeadphones(headphones);
    } else if (treoBoard) {
        // The jack switch pulls the pin low when the plug is inserted.
        pxaGpioSetState(gpio, pin, !headphones);
        deviceSetCodecHeadphones(dev, headphones);
    } else if (deviceTypeIsClieNx5(deviceGetType(dev))) {
        deviceSetNxHeadphones(dev, headphones);
    } else if (deviceTypeIsCorgi5(GetDeviceType())) {
        deviceSetCorgiHeadphones(dev, headphones);
    } else if (deviceTypeIsPoodle5(GetDeviceType())) {
        zaurus::poodle::setHeadphones(gpio, headphones);
    } else if (pin >= 0) pxaGpioSetState(gpio, pin, HeadphonesIn());
    else if (deviceGetType(dev) == deviceTypeZire72 || deviceTypeIsPxaTungsten5(deviceGetType(dev))) deviceSetCodecHeadphones(dev, headphones);
}

bool SocPXA::SetHeadphones(bool in) {
    if (!HeadphonesSupported()) return false;
    if (deviceTypeIsZaurus5(GetDeviceType())) deviceSetSpitzRemote(dev, false);
    headphones = in;
    ApplyHeadphones();
    return true;
}

bool SocPXA::SpitzRemoteInserted() const { return deviceSpitzRemoteInserted(dev); }

void SocPXA::SetSpitzRemote(bool inserted) {
    const auto type = GetDeviceType();
    if (!deviceTypeIsZaurus5(type) || deviceTypeIsPoodle5(type) || SpitzRemoteInserted() == inserted) return;
    deviceSetSpitzRemote(dev, inserted);
    headphones = false;
    ApplyHeadphones();
}

bool SocPXA::SetSpitzRemoteKey(SpitzRemoteKey key, bool down) {
    return deviceTypeIsZaurus5(GetDeviceType()) && deviceSetSpitzRemoteKey(dev, key, down);
}

bool SocPXA::SetHoldSwitch(bool on) {
    if (!HoldSwitchSupported()) return false;
    // Host commands run on the owning SoC thread; this is a persistent external switch.
    if (x51vBoard) x51vBoard->SetHold(on);
    else deviceKey(dev, keyIdHold, on);
    return true;
}

uint32_t SocPXA::DispatchTicks(uint32_t clientType, uint32_t batchedTicks) {
    // Sleep stops the peripheral clocks. RTC and external input delivery remain live.
    if (PowerSleeping() && clientType != SCHEDULER_TASK_RTC && clientType != SCHEDULER_TASK_AUX_2)
        return 0;
    switch (clientType) {
        case SCHEDULER_TASK_TIMER:
            pxaTimrTick(tmr, batchedTicks);

            return pxaTimrNextBatch(tmr, sleeping ? UINT32_MAX : timerBatch, timerPassPending);

        case SCHEDULER_TASK_RTC:
            pxaRtcTick(rtc);
            if (pxaPwrClkWakePending(pwrClk)) ResumePowerSleep();
            return 1;

        case SCHEDULER_TASK_LCD: {
            if (w100Display) {
                w100Display->Tick(GetTime(), PowerSleeping() ? 0 : deviceSpitzPanelBrightness(dev));
                return 1;
            }
            if (x51vBoard) {
                x51vBoard->Graphics().SetBacklight(X51vBacklightLevel());
                x51vBoard->TickGraphics(GetTime());
                return 1;
            }
            const auto type = GetDeviceType();
            if (deviceTypeIsZaurus5(type))
                pxaLcdTickSpitz(lcd, GetTime(), pxaPwrClkLcdHz(pwrClk),
                                deviceSpitzPanelBrightness(dev), deviceSpitzPanelQvga(dev));
            else {
                if (treoBoard) {
                    const auto level = TreoBacklightLevel();
                    pxaLcdSetBrightness(lcd, type == deviceTypeTreo650 ? level : TreoPanelLevel(level));
                } else if (h4350Board) {
                    // The transflective panel is still visible in ambient light with the backlight off.
                    pxaLcdSetBrightness(lcd, 64 + 191u * H4350BacklightLevel() / 255);
                } else if (a300Board) {
                    // Stock frontlight levels on PWM1 use duties from 0 through 0x332.
                    const auto duty = pxaPwmRegisters(pwm[1]).duty;
                    pxaLcdSetBrightness(lcd, 64 + 191 * std::min(0x332u, duty) / 0x332u);
                } else if (type == deviceTypeZire31) {
                    // The ROM programs PWM0 with duty 15 (Low) or 44 (High) of period 56; High is full. Full until the period is set.
                    const auto regs = pxaPwmRegisters(pwm[0]);
                    pxaLcdSetBrightness(lcd, regs.period ? std::min<uint32_t>(255, 255 * regs.duty / 44) : 255);
                } else if (type == deviceTypePalmTungstenC) {
                    // PWM1 dims the backlight and GPIO16 switches it. The panel still shows in ambient light with it off.
                    const auto regs = pxaPwmRegisters(pwm[1]);
                    const uint32_t level = !regs.period ? 255 : pxaGpioGetState(gpio, 16) != PxaGpioStateHigh ? 0
                                           : std::min<uint32_t>(255, 255 * regs.duty / regs.period);
                    pxaLcdSetBrightness(lcd, 64 + 191 * level / 255);
                } else if (type == deviceTypePalmTungstenT3) {
                    // PWM1 dims the backlight and GPIO80 switches it.
                    const auto regs = pxaPwmRegisters(pwm[1]);
                    const uint32_t level = !regs.period ? 255
                        : pxaGpioGetState(gpio, TungstenT3Board::backlightPin) != PxaGpioStateHigh ? 0
                        : std::min<uint32_t>(255, 255 * regs.duty / regs.period);
                    pxaLcdSetBrightness(lcd, 64 + 191 * level / 255);
                }
                pxaLcdTick(lcd);
            }
            return 1;
        }

        case SCHEDULER_TASK_I2S:
            if (pxaI2sHasCodec(i2s)) {
                for (uint32_t i = 0; i < batchedTicks; ++i) {
                    pxaI2sAdvance(i2s, 20000);
                    deviceAudioAdvance(dev, 20000);
                }
                if (i2sBatching) return pxaI2sNextBatch(i2s);
            }
            else pxaI2sPeriodic(i2s);
            return 1;

        case SCHEDULER_TASK_PCM:
            // The X51v codec runs entirely from I2S.
            if (i2sBatching) return 0;
            ++pcmBatches;
            if (!syscallDispatchInProgress(syscallDispatch))
                for (uint32_t i = 0; i < batchedTicks; ++i) devicePcmPeriodic(dev);
            return (pcmSuspended && pcmEnabled && !fastAudioRouted) ? 0 : PcmBatch();

        case SCHEDULER_TASK_AUX_1:
            if (pcmBatching || i2sBatching) dispatchTime = scheduler->NextUpdate(SCHEDULER_TASK_AUX_1);
            CycleBatch0();
            dispatchTime = 0;
            if (pcmBatching) {
                // DMA may have filled the codec's FIFO.
                const uint32_t batched = scheduler->BatchedTicks(SCHEDULER_TASK_PCM);
                if (const uint32_t batch = PcmBatch(); batched && batch > batched)
                    scheduler->RescheduleTask(SCHEDULER_TASK_PCM, batch);
            }
            return Batch0Ticks();

        case SCHEDULER_TASK_AUX_2:
            if (treoBoard && !HostIoPaused()) treoBoard->PollRadioPeer();
            // Complete controller fences even while the guest UART clock is off.
            deviceServiceBluetoothReset(dev);
            if (pcmBatching) dispatchTime = scheduler->NextUpdate(SCHEDULER_TASK_AUX_2);
            PumpEventQueues();
            dispatchTime = 0;
            if (PowerSleeping()) {
                if (pxaPwrClkWakePending(pwrClk)) ResumePowerSleep();
                return 1;
            }
            deviceNetworkPeriodic(dev);
            if (fastAudio) { fastAudio->Tick(GetTime()); UpdateFastAudioRoute(); }
            return 1;

        case SCHEDULER_TASK_AUX_3:
            // Install the bridge before the first guest PACE invocation. Once
            // active, a slower check catches OS reloads after guest resets.
            // The Treo's PACE is looked for only when a guest call asks (TreoPace::Prepare).
            if (treoPace) return 1;
            return PrepareM68kSupport() ? 1000 : 1;

        default:
            ERR("invalid client type\n");
    }
}

void SocPXA::OnSetFramebufferDirty() {
    if (w100Display) w100Display->SetFramebufferDirty();
    else if (tosaBoard) tosaBoard->Display().SetFramebufferDirty();
    else if (x51vBoard) x51vBoard->Graphics().SetFramebufferDirty();
    else pxaLcdSetFramebufferDirty(lcd);
}

bool SocPXA::OnSleep() {
    if (PowerSleeping()) {
        SyncPcmCB(this);
        if (i2sBatching) SyncI2sCB(this);
        if (x51vBoard) x51vBoard->Graphics().SetBacklight(0);
        if (tosaBoard) tosaBoard->SetUsbSuspended(true);
        if (usbHost) {
            pxa270UdcRefreshPort2(udc2);
            RefreshUsbHost();
        }
        deviceSuspendBluetooth(dev);
        if (!checkpointFenceDepth && !irReplacementDepth) DisarmInput();
        else microphoneInvalidatePending = true;
        if (irHostHooks.replaced && !usbHostPaused) irHostHooks.replaced(irHostHooks.context);
        if (serialHostHooks.replaced && !usbHostPaused) serialHostHooks.replaced(serialHostHooks.context);
        if (audioQueue) audioQueueClear(audioQueue);
        if (pxaI2sHasCodec(i2s)) pxaI2sOutputBoundary(i2s);
        if (fastAudio) { fastAudio->Sleep(); RestoreFastAudioRoute(); }
        pxaTimrSynchronize(tmr);
        cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
        return true;
    }
    if (cpuHasPendingInterrupt(cpu)) return false;

    scheduler->RescheduleTaskAtLeast(SCHEDULER_TASK_TIMER, pxaTimrTicksToNextInterrupt(tmr));
    cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);

    return true;
}

void SocPXA::OnWakeup() {
    if(fastAudio) {fastAudio->Wake(GetTime());RestoreFastAudioRoute();}
    scheduler->RescheduleTaskAtLeast(SCHEDULER_TASK_TIMER, 1);
    cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
}

bool SocPXA::PowerSleeping() const { return pxaPwrClkSleeping(pwrClk); }

void SocPXA::Wakeup(uint8_t wakeupSource) {
    // Interrupt-controller wake implements idle, not PWRMODE=3 sleep (3.6.9).
    if (PowerSleeping() || restoringPowerState) return;
    SoC::Wakeup(wakeupSource);
}

void SocPXA::LoadSleepReset(SavestateLoader<ChunkType>& loader) {
    // Use the same reset register values as cold boot, but only for reset domains
    // in PXA27x Table 3-2. Do not load RAM, flash, RTC, clocks, scheduler, VSD,
    // board peripherals, card identity or host configuration from this snapshot.
    cpuLoad(cpu, loader);
    pxaUartLoad(ffUart, loader, 0);
    pxaUartLoad(stUart, loader, 2);
    pxaUartLoad(btUart, loader, 3);
    for (unsigned i = 0; i < 3; ++i) pxaSspLoad(ssp[i], loader, i);
    pxaAC97Load(ac97, loader);
    pxaDmaLoad(dma, loader);
    pxaI2sLoad(i2s, loader);
    pxaI2cLoad(i2c, loader, 0);
    if (!pxaPwrClkRetainPowerI2c(pwrClk)) pxaI2cLoad(pwrI2c, loader, 1);
    pxaMemCtrlrLoad(memCtrl, loader);
    for (unsigned i = 0; i < 4; ++i) pxaPwmLoad(pwm[i], loader, i);
    if (!(pxaPwrClkSleepRetention(pwrClk) & 0x0c)) pxaTimrLoad(tmr, loader);
    pxaMmcLoad(mmc, loader);
    if (palmSdioWifi) palmSdioWifi->Card().AbortTransfer();
    pxaLcdLoad(lcd, loader);
    pxaImcLoad(imc, loader);
    pxa270UdcLoad(udc2, loader);
    pxa270wmmxLoad(wmmx, loader);
    pxaKpcSleepReset(kpc);
    deviceCameraSleepReset(dev);
    pxaGpioSleepReset(gpio);
    pxaIcLoad(ic, loader);
    for (auto* uart : {ffUart, stUart, btUart, hwUart})
        if (uart) pxaUartResync(uart);  // after deassertions from reset peripherals
    if (usbHost) usbHost->Load(loader);
    pxaRtcRefreshInterrupts(rtc);  // retained alarm lines survive the IC reset
}

void SocPXA::ResumePowerSleep() {
    ++powerWakes;
    if (socRev != 2) {
        ResumePowerSleep25x();
        return;
    }
    const uint32_t retention = pxaPwrClkSleepRetention(pwrClk);
    struct ResetDomains {
        SocPXA& soc;
        void Load(SavestateLoader<ChunkType>& loader) { soc.LoadSleepReset(loader); }
    } domains{*this};
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(powerOnState->GetBuffer(), powerOnState->GetSize(), domains))
        ERR("failed to restore sleep-reset domains");

    // Unretained SRAM has undefined contents on hardware; choose zero deterministically.
    for (unsigned bank = 0; bank < 4; ++bank) {
        if (retention & (0x100u << bank)) continue;
        memset(bufferSram.buffer + bank * 0x10000, 0, 0x10000);
        memoryBufferMarkRangeDirty(&bufferSram, bank * 0x10000, 0x10000);
    }
    pxaPwrClkFinishSleep(pwrClk);
    if (treoBoard) {
        // The boot block loads its next stage from the chip unless PSPR holds a resume address.
        uint32_t resumeAddress = 0;
        if (memAccess(mem, 0x40f00008, sizeof(resumeAddress), false, &resumeAddress) && !resumeAddress)
            treoBoard->SleepReset();
    }
    if (treoBoard || LatePalmBoard()) {
        // The IPL issues its SDRAM initialisation writes at the resume entry before DE0 is set.
        pxaMemCtrlrHoldSdram(memCtrl);
    }
    RefreshUsbHost();
    if (x51vBoard) {
        // The X51v boot entry validates the retained SDRAM checksum and restores the OAL context.
        cpuSetReg(cpu, 15, ramBase + X51vBoot::kernelOffset);
    }
    if (spitzDirectBoot) ResumeSpitzKernel();
    // The Zires and the Tungstens keep their NOR PACE patch. The TX finds it again in RAM.
    if (deviceTypeIsClieTg5(GetDeviceType())) {
        pacePatchInitTg50(pacePatch, ROM_BASE, romGetData(rom), romGetPeepholeBuffer(rom), romGetSize(rom));
    } else if (GetDeviceType() != deviceTypeZire31 && GetDeviceType() != deviceTypeZire72 &&
               !deviceTypeIsPxaTungsten5(GetDeviceType())) {
        *pacePatch = {};
    }
    if (audioQueue) audioQueueClear(audioQueue);
    if (fastAudio) { fastAudio->Wake(GetTime()); RestoreFastAudioRoute(); }
    pxaLcdResetPaletteBuffer(lcd);
    pxaTimrRestartClock(tmr);
    scheduler->ScheduleTask(SCHEDULER_TASK_TIMER, 1_sec / 3250000ULL, 1);
    scheduler->ScheduleTask(SCHEDULER_TASK_LCD, 1_sec / (64 * 3 * 60), 1);
    scheduler->ScheduleTask(SCHEDULER_TASK_AUX_1, 36_sec / 3686400ULL, 1);
    scheduler->ScheduleTask(SCHEDULER_TASK_AUX_3, 1_msec, 1);
    if (pxaI2sHasCodec(i2s)) {
        pxaI2sSetClockEnabled(i2s, pxaPwrClkI2sClock(pwrClk), false);
        pxaI2sRefresh(i2s);
        scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 20_usec, !I2sTaskFollowsClock() || pxaI2sClocking(i2s) ? 1 : 0);
    } else if (deviceI2sConnected()) scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 1_sec / 44100, 1);
    SchedulePcmTask();
    SoC::Wakeup(0);
}

bool SocPXA::ResumeSpitzKernel() {
    // CS0 initialises retained SDRAM and enters the physical PSPR address.
    uint32_t resumeAddress = 0;
    if (!memAccess(mem, 0x40f00008, sizeof(resumeAddress), false, &resumeAddress) ||
        (resumeAddress & 3) || resumeAddress < RAM_BASE || resumeAddress - RAM_BASE >= ramSize)
        return false;
    ConfigureSpitzMemoryAndClocks();
    uint32_t releaseHolds = 0x30;
    if (!memAccess(mem, 0x40f00004, sizeof(releaseHolds), true, &releaseHolds))
        ERR("cannot release Sharp sleep holds");
    cpuSetReg(cpu, 15, resumeAddress);
    return true;
}

void SocPXA::LoadSleepReset25x(SavestateLoader<ChunkType>& loader) {
    // PXA25x sleep exit (3.4.4) is a reset with RCSR[SMR] set. RTC, power manager,
    // clocks, SDRAM contents and board devices are kept; the units below take their
    // cold boot register values and the OS reprograms them on resume.
    cpuLoad(cpu, loader);
    pxaUartLoad(ffUart, loader, 0);
    pxaUartLoad(hwUart, loader, 1);
    pxaUartLoad(stUart, loader, 2);
    pxaUartLoad(btUart, loader, 3);
    pxaSspLoad(ssp[0], loader, 0);
    pxaSspLoad(ssp[1], loader, 1);
    if (socRev > 0) pxaSspLoad(ssp[2], loader, 2);
    pxaAC97Load(ac97, loader);
    pxaDmaLoad(dma, loader);
    pxaI2sLoad(i2s, loader);
    pxaI2cLoad(i2c, loader, 0);
    pxaMemCtrlrLoad(memCtrl, loader);
    pxaPwmLoad(pwm[0], loader, 0);
    pxaPwmLoad(pwm[1], loader, 1);
    deviceAudioSleepReset(dev);
    pxaTimrLoad(tmr, loader);
    pxaMmcLoad(mmc, loader);
    if (palmSdioWifi) palmSdioWifi->Card().AbortTransfer();
    pxaLcdLoad(lcd, loader);
    pxa255dspLoad(dsp, loader);
    pxa255UdcLoad(udc1, loader);
    pxaGpioSleepReset(gpio);
    pxaIcLoad(ic, loader);
    for (auto* uart : {ffUart, hwUart, stUart, btUart})
        if (uart) pxaUartResync(uart);
    pxaRtcRefreshInterrupts(rtc);
}

void SocPXA::ResumePowerSleep25x() {
    struct ResetDomains {
        SocPXA& soc;
        void Load(SavestateLoader<ChunkType>& loader) { soc.LoadSleepReset25x(loader); }
    } domains{*this};
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(powerOnState->GetBuffer(), powerOnState->GetSize(), domains))
        ERR("failed to restore sleep-reset domains");

    pxaPwrClkFinishSleep(pwrClk);
    if (deviceTypeIsClieTg5(GetDeviceType()))
        pacePatchInitTg50(pacePatch, ROM_BASE, romGetData(rom),
                         romGetPeepholeBuffer(rom), romGetSize(rom));
    if (tosaBoard) {
        if (!tosa::Resume(cpu, mem, RAM_BASE, ramSize) &&
            !tosaBoard->Boot(cpu, mem, pwrClk, bufferMemory, RAM_BASE, false, false))
            ERR("cannot resume the Tosa");
        tosaBoard->Display().SetFramebufferDirty();
        tosaBoard->SetUsbSuspended(false);
    } else if (h4350DirectBoot) {
        if (!ResumeH4350Kernel()) BootH4350Kernel();
    } else if (spitzDirectBoot) {
        if (!ResumeSpitzKernel()) BootSpitzKernel(true);
    } else {
        // The reset vector is in the DOC boot window. Bring it out of deep power-down before the IPL fetch.
        if (h4350Board) h4350Board->ResetDiskOnChip();
        // Writes before the boot code enables SDRAM are lost while it is still in self-refresh.
        pxaMemCtrlrHoldSdram(memCtrl);
    }
    if(fastAudio) {fastAudio->Wake(GetTime());RestoreFastAudioRoute();}
    if (audioQueue) audioQueueClear(audioQueue);
    pxaLcdResetPaletteBuffer(lcd);
    pxaTimrRestartClock(tmr);
    scheduler->ScheduleTask(SCHEDULER_TASK_TIMER, 1_sec / 3686400ULL, 1);
    scheduler->ScheduleTask(SCHEDULER_TASK_LCD, 1_sec / (64 * 3 * 60), 1);
    scheduler->ScheduleTask(SCHEDULER_TASK_AUX_1, 36_sec / 3686400ULL, 1);
    if (pxaI2sHasCodec(i2s)) {
        pxaI2sSetClockEnabled(i2s, pxaPwrClkI2sClock(pwrClk), false);
        pxaI2sRefresh(i2s);
        scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 20_usec, !I2sTaskFollowsClock() || pxaI2sClocking(i2s) ? 1 : 0);
    } else if (deviceI2sConnected()) scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 1_sec / 44100, 1);
    SchedulePcmTask();
    SoC::Wakeup(0);
}

void SocPXA::OnSetAudioQueue(struct AudioQueue *audioQueue) {
    if (fastAudio) fastAudio->SetQueue(audioQueue);
    const auto device = GetDeviceType();
    const bool pcmOff = !pcmEnabled && (h4350Board || x51vBoard || a300Board || tosaBoard || deviceTypeIsClieTg5(device) || deviceTypeIsZaurus5(device));
    const bool fenced = audioOutputFenced || checkpointFenceDepth || fastAudioRouted ||
                        (fastAudio && fastAudio->OutputFenced());
    if (h4350Board)
        h4350Board->SetAudioQueue(pcmOff || pcmSuspended || fenced ? nullptr : audioQueue);
    else if (x51vBoard)
        x51vBoard->SetAudioQueue(pcmOff || pcmSuspended || fenced ? nullptr : audioQueue);
    else if (a300Board)
        a300Board->SetAudioQueue(pcmOff || pcmSuspended || fenced ? nullptr : audioQueue);
    else deviceSetAudioQueue(dev, pcmOff || fenced ? nullptr : audioQueue);
}

void SocPXA::OnSetPcmOutputEnabled() {
    if (x51vBoard || a300Board || tosaBoard) OnSetAudioQueue(audioQueue);
    if (h4350Board || deviceTypeIsClieTg5(GetDeviceType()) || deviceTypeIsZaurus5(GetDeviceType())) RestoreFastAudioRoute();
    if (fastAudio) fastAudio->RestartOutput();
    SchedulePcmTask();
}

void SocPXA::OnSetPcmSuspended() {
    if (h4350Board || x51vBoard || a300Board) OnSetAudioQueue(audioQueue);
    if (!pcmEnabled || fastAudioRouted) return;

    scheduler->RescheduleTask(SCHEDULER_TASK_PCM, pcmSuspended ? 0 : 1);
    if (!pcmSuspended) cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
}

bool SocPXA::SupportsPalmWifi() {
    const auto type = GetDeviceType();
    return type == deviceTypeZire72 || type == deviceTypeE2 || e3WifiCompatible;
}

bool SocPXA::InsertPalmWifi() {
    if (SdInserted() || palmSdioWifi || !SupportsPalmWifi()) return false;
    palmSdioWifi = std::make_unique<PalmSdioWifi>(networkSimulation, e3WifiCompatible);
    pxaMmcInsertSdio(mmc, &palmSdioWifi->Card());
    deviceSetSdCardInserted(dev, true);
    return true;
}

void SocPXA::EjectPalmWifi() {
    if (!palmSdioWifi) return;
    pxaMmcInsertSdio(mmc, nullptr);
    palmSdioWifi.reset();
    deviceSetSdCardInserted(dev, false);
}

bool SocPXA::Save() {
    if (treoPace && syscallDispatchInProgress(syscallDispatch)) return false;
    // Ejection removes the chunk, and BAP records change its size.
    if (SupportsPalmWifi()) savestate->Reset();
    return SocGeneric<SocPXA>::Save();
}

bool SocPXA::LoadPalmWifi(SavestateLoader<ChunkType>& loader) {
    if (loader.HasChunk(ChunkType::palmSdioWifi)) {
        if (!SupportsPalmWifi() || SdInserted()) {
            loader.NotifyError();
            return false;
        }
        auto restored = std::make_unique<PalmSdioWifi>(networkSimulation, e3WifiCompatible);
        if (!restored->Load(loader)) return false;
        if (palmSdioWifi) restored->TakeHost(*palmSdioWifi);
        else if (displacedPalmSdioWifi) restored->TakeHost(*displacedPalmSdioWifi);
        palmSdioWifi = std::move(restored);
        displacedPalmSdioWifi.reset();
        pxaMmcRestoreSdio(mmc, &palmSdioWifi->Card());
    } else if (palmSdioWifi) {
        // A later load callback can still fail. Keep the router until the load commits.
        displacedPalmSdioWifi = std::move(palmSdioWifi);
        pxaMmcRestoreSdio(mmc, nullptr);
        if (SdInserted()) pxaMmcInsert(mmc, vSD);
    }
    return true;
}

void SocPXA::ApplySdWriteProtect(bool inserted) {
    const auto type = GetDeviceType();
    if (!tosaBoard && !deviceProfileSdWriteProtection5(type)) return;
    const bool locked = inserted && sdProtected;
    vsdSetWriteProtect(vSD, locked);
    if (tosaBoard) {
        tosaBoard->Slots().SetSd(inserted, locked);
        return;
    }
    if (x51vBoard) {
        x51vBoard->SetSdWriteProtected(locked);
        return;
    }
    if (h4350Board) {
        h4350Board->SetSdWriteProtected(locked);
        return;
    }
    if (a300Board) {
        a300Board->SetSdWriteProtected(locked);
        return;
    }
    if (type == deviceTypeZire31 || (treoBoard && treoPins(type).sdLock == TreoPins::none)) return;
    if (auto* board = deviceTungstenT3(dev)) {
        board->SetSdCard(inserted ? vSD : nullptr, locked);
        return;
    }
    if (deviceTypeIsPoodle5(type)) {
        pxaGpioSetState(gpio, zaurus::poodle::sdWriteProtect, locked);
        return;
    }
    // Sharp's stock pxa_sd_write_protected reads an active-high switch on GPIO81.
    // The Treo 650's bootloader checks write protect in GPLR0 bit 22.
    const unsigned pin = treoBoard ? treoPins(type).sdLock : deviceTypeIsCorgi5(type) ? 7 : deviceTypeIsSpitz5(type) ? 81 :
                         type == deviceTypePalmTungstenC ? 54 : (deviceProfileIsE2Board5(type) ? 51 : type == deviceTypePalmLifeDrive ? 116 : 115);
    pxaGpioSetState(gpio, pin, locked);
}

void SocPXA::SetSdWriteProtect(bool on) {
    sdProtected = on;
    ApplySdWriteProtect(cardInserted);
}

void SocPXA::OnSdInsert() {
    EjectPalmWifi();
    vsdReset(vSD, sdCardSectorCount());
    ApplySdWriteProtect(true);
    if (x51vBoard) {
        x51vBoard->SetSdCard(vSD, false);
        return;
    }
    if (h4350Board) {
        h4350Board->SetSdCard(vSD, true);
        return;
    }
    if (a300Board) {
        a300Board->SetSdCard(mmc, vSD, false);
        return;
    }
    if (deviceTungstenT3(dev)) return;
    if (tosaBoard) {
        if (tosaBoard->Slots().SdPowered()) pxaMmcInsert(mmc, vSD);
        return;
    }
    if (!deviceTypeIsZaurus5(GetDeviceType()) || ZaurusSdPowered()) pxaMmcInsert(mmc, vSD);
    deviceSetSdCardInserted(dev, true);
}

void SocPXA::OnSdRemount() {
    if (tosaBoard) {
        ApplySdWriteProtect(true);
        pxaMmcRestoreMemoryCard(mmc, tosaBoard->Slots().SdPowered() ? vSD : nullptr);
    } else if (a300Board) {
        a300Board->SetSdCard(mmc, cardInserted ? vSD : nullptr, true);
    } else if (x51vBoard) {
        x51vBoard->SetSdCard(vSD, true);
    } else if (h4350Board) {
        h4350Board->SetSdCard(vSD, false);
    } else if (deviceTungstenT3(dev)) {
        ApplySdWriteProtect(true);
    } else if (deviceTypeIsZaurus5(GetDeviceType())) {
        pxaMmcRestoreMemoryCard(mmc, ZaurusSdPowered() ? vSD : nullptr);
        deviceSetSdCardInserted(dev, true);
    } else {
        pxaMmcInsert(mmc, vSD);
    }
}

bool SocPXA::ZaurusSdPowered() const {
    const auto type = deviceGetType(dev);
    if (deviceTypeIsPoodle5(type)) return zaurus::poodle::sdPowered(gpio);
    if (deviceTypeIsCorgi5(type))
        return pxaGpioGetState(gpio, corgiSdPower) == PxaGpioStateHigh;
    return deviceSpitzSdPowered(dev);
}

void SocPXA::OnSpitzSdPowerChanged() {
    if (!cardInserted) return;
    const bool powered = ZaurusSdPowered();
    vsdReset(vSD, powered ? sdCardSectorCount() : 0);
    ApplySdWriteProtect(true);
    pxaMmcInsert(mmc, powered ? vSD : nullptr);
}

void SocPXA::OnTosaSdPowerChanged() {
    if (!cardInserted) return;
    const bool powered = tosaBoard->Slots().SdPowered();
    vsdReset(vSD, powered ? sdCardSectorCount() : 0);
    ApplySdWriteProtect(true);
    pxaMmcInsert(mmc, powered ? vSD : nullptr);
}

std::optional<bool> SocPXA::SdRemovalHandled() {
    if (h4350Board) return h4350Board->SdRemovalHandled();
    if (deviceTypeIsClieTg5(GetDeviceType()) || deviceTungstenT3(dev)) return std::nullopt;
    return !cardInserted && pxaMmcClockStoppedSinceRemoval(mmc);
}

void SocPXA::OnSdEject() {
    vsdReset(vSD, 0);
    if (a300Board) {
        a300Board->SetSdCard(mmc, nullptr, false);
        ApplySdWriteProtect(false);
        return;
    }
    if (x51vBoard) {
        x51vBoard->SetSdCard(nullptr, false);
        ApplySdWriteProtect(false);
        return;
    }
    if (h4350Board) {
        h4350Board->SetSdCard(nullptr, true);
        ApplySdWriteProtect(false);
        return;
    }
    pxaMmcInsert(mmc, nullptr);
    ApplySdWriteProtect(false);
    deviceSetSdCardInserted(dev, false);
}

// USB cable detect: Linux palmtx.h TX GPIO13 and palmte2.h E2 GPIO35 are active low; the Zire's
// GPIO15 is active high (palmz72.c palm27x_udc_init(15, 95, 0)). Sharp's pxa_bi uses active-high VBUS.
static int UsbDetectPin(DeviceType5 type) {
    return type==deviceTypeTX ? 13 : type==deviceTypePalmLifeDrive ? 3 : deviceProfileIsE2Board5(type) ? 35 :
        type==deviceTypeZire72 || type==deviceTypePalmTungstenT5 ? 15 : -1;
}

static bool UsbDetectActiveHigh(DeviceType5 type) {
    return type == deviceTypeZire72;
}

uint16_t SocPXA::Tg50ConnectorAux() { return deviceTg50AccessoryAuxCode(dev); }

void SocPXA::RefreshUsbHost() {
    if (!usbHost) return;
    const bool clock = !PowerSleeping() && (pxaPwrClkClockMask(pwrClk) & (1u << 10));
    if (treoUsbBluetooth) {
        if (usbHostPaused || irReplacementDepth) return;
        // The internal port follows the USB host clock.
        treoUsbBluetooth->Poll(clock, GetTime());
        usbHost->SetBus(clock, clock, GetTime());
        return;
    }
    if (treoBoard && treoBoard->UsbRadio()) {
        if (usbHostPaused || irReplacementDepth) return;
        const bool powered = treoBoard->PhonePowered();
        usbHost->SetBus(clock, powered, GetTime());
        return;
    }
    // Sharp selects port 2 in UP2OCR and sets the power latch even with GPIO37 left as an input.
    const bool power = deviceTypeIsZaurus5(GetDeviceType()) && usbHost->Attached() && !pxaGpioInputLevel(gpio, spitzUsbDeviceRole) &&
                       pxa270UdcPort2HostSelected(udc2) &&
                       pxaGpioGetState(gpio, spitzUsbHostPower) != PxaGpioStateLow;
    usbHost->SetBus(clock, power, GetTime());
}

bool SocPXA::SetSpitzUsbDrive(const std::string& path) {
    if (tosaBoard) {
        auto& host = tosaBoard->Usb().Host();
        if (!path.empty()) return host.OpenDrive(path);
        host.Eject();
        return true;
    }
    if (!usbHost || !deviceTypeIsZaurus5(GetDeviceType())) return false;
    if (path.empty()) {
        usbHost->Eject();
        pxaGpioSetState(gpio, spitzUsbDeviceRole, true);
    } else {
        if (UsbTestCableAttached() || !usbHost->OpenDrive(path)) return false;
        pxaGpioSetState(gpio, spitzUsbDeviceRole, false);
    }
    RefreshUsbHost();
    return true;
}

bool SocPXA::SpitzUsbDriveAttached() const {
    return usbHost && usbHost->Attached();
}

std::string SocPXA::SpitzUsbHostState() const {
    if (tosaBoard) return tosaBoard->Usb().Host().Diagnostics();
    return usbHost ? usbHost->Diagnostics() : "off";
}

bool SocPXA::SetUsbTestCable(bool connected) {
    if (tosaBoard) {
        if (tosaUsbCableAttached && !connected) pxa255UdcHostSuspend(udc1);
        tosaUsbCableAttached = connected;
        pxaGpioSetState(gpio, 5, !connected);
        return true;
    }
    if (x51vBoard) {
        x51vBoard->SetUsbCable(connected);
        return true;
    }
    if (h4350Board) {
        if (h4350UsbCableAttached && !connected) pxa255UdcHostSuspend(udc1);
        h4350UsbCableAttached = connected;
        return true;
    }
    if (a300Board) {
        if (a300UsbCableAttached && !connected) pxa255UdcHostSuspend(udc1);
        a300UsbCableAttached = connected;
        return true;
    }
    if (treoBoard) {
        treoBoard->SetUsbAttached(connected);
        return true;
    }
    if (deviceTypeIsCorgi5(GetDeviceType()) || deviceTypeIsPoodle5(GetDeviceType())) {
        if (spitzUsbCableAttached && !connected) pxa255UdcHostSuspend(udc1);
        spitzUsbCableAttached = connected;
        return true;
    }
    if (deviceTypeIsSpitz5(GetDeviceType())) {
        if (connected && SpitzUsbDriveAttached()) return false;
        spitzUsbCableAttached = connected;
        pxaGpioSetState(gpio, spitzUsbVbus, connected);
        return true;
    }
    if (deviceTypeIsClieTg5(GetDeviceType())) {
        // One accessory on the connector: the pad's ID resistor stays while it's in.
        if (gamepad.Attached()) return !connected;
        deviceTg50SetUsbCable(dev, connected);
        return true;
    }
    if (GetDeviceType() == deviceTypeZire31) {
        deviceSetZire31UsbCable(dev, connected);
        return true;
    }
    if (deviceTypeIsPxaTungsten5(GetDeviceType())) {
        deviceSetCradle(dev, connected);
        return true;
    }
    const int pin=UsbDetectPin(GetDeviceType());
    if(pin<0)return false;
    pxaGpioSetState(gpio, pin, UsbDetectActiveHigh(GetDeviceType()) ? connected : !connected);
    if (lifeDriveBoard && !connected) lifeDriveBoard->UsbUnplugged();
    return true;
}

bool SocPXA::UsbTestCableAttached() {
    if (tosaBoard) return tosaUsbCableAttached;
    if (x51vBoard) return x51vBoard->UsbCableAttached();
    if (h4350Board) return h4350UsbCableAttached;
    if (a300Board) return a300UsbCableAttached;
    if (treoBoard) return treoBoard->UsbAttached();
    if (deviceTypeIsZaurus5(GetDeviceType())) return spitzUsbCableAttached;
    if (deviceTypeIsClieTg5(GetDeviceType())) return deviceTg50UsbCableAttached(dev);
    if (GetDeviceType() == deviceTypeZire31) return deviceZire31UsbCableAttached(dev);
    if (deviceTypeIsPxaTungsten5(GetDeviceType())) return deviceCradleAttached(dev);
    const int pin=UsbDetectPin(GetDeviceType());
    return pin>=0 && pxaGpioInputLevel(gpio,pin)==UsbDetectActiveHigh(GetDeviceType());
}

void SocPXA::KickUsbHost() {
    scheduler->RescheduleTask(SCHEDULER_TASK_AUX_1, 1);
    cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
}

void SocPXA::OnTouch(int x, int y) {
    SyncPcmCB(this);
    if (x51vBoard) x51vBoard->Touch(x, y);
    else if (h4350Board) h4350Board->Touch(x, y);
    else if (a300Board) a300Board->Touch(x, y);
    else deviceTouch(dev, x, y);
}

bool SocPXA::SetTosaJacketAttached(bool attached) {
    if (!tosaBoard) return false;
    tosaBoard->SetJacketAttached(attached);
    return true;
}

bool SocPXA::TosaJacketAttached() const {
    return tosaBoard && tosaBoard->JacketAttached();
}

SdCardStore* SocPXA::TosaJacketCfStore() {
    return tosaBoard ? &tosaBoard->JacketStorage() : nullptr;
}

bool SocPXA::InsertTosaJacketCf(bool writeProtected) {
    return tosaBoard && tosaBoard->Slots().Insert(1, writeProtected);
}

void SocPXA::EjectTosaJacketCf() {
    if (tosaBoard) tosaBoard->Slots().Eject(1);
}

bool SocPXA::TosaJacketCfInserted() const {
    return tosaBoard && tosaBoard->Slots().Inserted(1);
}

bool SocPXA::HasSwivelLid() const {
    const auto type = deviceGetType(dev);
    return deviceTypeIsSpitz5(type) || deviceTypeIsCorgi5(type) || deviceTypeIsClieNx5(type);
}

bool SocPXA::SetSpitzLid(bool closed, bool swivelled) {
    if (!HasSwivelLid()) return false;
    deviceSetSpitzLid(dev, closed, swivelled);
    return true;
}

bool SocPXA::SpitzLidClosed() const {
    return HasSwivelLid() && deviceSpitzLidClosed(dev);
}

bool SocPXA::SliderOpen() const {
    const auto* board = deviceTungstenT3(dev);
    return board && board->SliderOpen();
}

void SocPXA::SetSliderOpen(bool open) {
    if (auto* board = deviceTungstenT3(dev)) board->SetSliderOpen(open);
}

bool SocPXA::I2sTaskFollowsClock() const { return x51vBoard || a300Board || deviceTungstenT3(dev); }

bool SocPXA::SpitzSwivelled() const {
    return HasSwivelLid() && deviceSpitzSwivelled(dev);
}

bool SocPXA::HoldKeyEvent(const KeyEvent& event) {
    const auto type = GetDeviceType();
    const bool zire = type == deviceTypeZire31 || type == deviceTypeZire72;
    const uint64_t now = GetTime();
    if (spitzUpdatePowerAt && event.key == keyIdPower) {
        if (event.keyDown) return now < spitzUpdatePowerAt;
        const auto hold = deviceTypeIsCorgi5(type) ? 1000_msec : 250_msec;
        if (now < powerKeyDownAt + hold) return true;
        spitzUpdatePowerAt = 0;
        return false;
    }
    if ((!zire && !deviceTypeIsPalmTxBoard5(type)) || event.key != keyIdPower) return false;
    // The Zire's and TX's DAL stay awake only if power is still held after the wake (about
    // 130 ms on the Zire, 80 ms isn't enough on the TX), so a short press is held for 250 ms.
    if (!event.keyDown) {
        if (powerKeyDownAt && now < powerKeyDownAt + 250_msec) return true;
        // After its own reset the T5's DAL takes the first wake for the reset's alarm and sleeps again, and a key
        // still held then wakes it for good.
        return type == deviceTypePalmTungstenT5 && powerDownAsleep && !LcdEnabled() && now < powerKeyDownAt + 2_sec;
    }
    if (!zire) return false;
    // A press while the DAL goes to sleep (LCD already off) puts it in a sleep that only a held
    // key wakes, so the press waits until the Zire is asleep, for 3 s at most.
    if (PowerSleeping() || LcdEnabled()) { powerPressHeldSince = 0; return false; }
    if (!powerPressHeldSince) powerPressHeldSince = now;
    if (now < powerPressHeldSince + 3_sec) return true;
    powerPressHeldSince = 0;
    return false;
}

void SocPXA::OnEngageKey(KeyId key, bool down) {
    if (key >= keyIdPadUp && key <= keyIdPadHold && !deviceTypeIsZaurus5(GetDeviceType())) {
        // The pad's buttons only reach the guest through the pad.
        if (gamepad.Key(key, down, GetTime())) RescheduleCB(this, RESCHEDULE_TASK_UART);
        SyncGamepadLine();
        return;
    }
    if (key == keyIdPower && down) {
        powerKeyDownAt = GetTime();
        powerDownAsleep = PowerSleeping();
    }
    if (x51vBoard) {
        x51vBoard->Key(key, down);
        return;
    }
    if (h4350Board) {
        h4350Board->Key(key, down);
        return;
    }
    if (a300Board) {
        a300Board->Key(key, down);
        return;
    }
    deviceKey(dev, key, down);
    keypadKeyEvt(kp, key, down);
}

AudioInputDemand SocPXA::MicrophoneDemand() {
    if (h4350Board) return h4350Board->MicrophoneDemand();
    if (a300Board) return PowerSleeping() ? AudioInputDemand{} : a300Board->MicrophoneDemand();
    if (x51vBoard) return PowerSleeping() ? AudioInputDemand{} : x51vBoard->MicrophoneDemand();
    return deviceInputDemand(dev);
}

void SocPXA::SetMicrophoneSource(const AudioInputSource *source) {
    if (h4350Board) h4350Board->SetMicrophoneSource(source);
    else if (x51vBoard) x51vBoard->SetMicrophoneSource(source);
    else if (a300Board) a300Board->SetMicrophoneSource(source);
    else deviceSetInputSource(dev, source);
    if (PowerSleeping()) DisarmInput();
}

void SocPXA::DisarmInput() {
    if (h4350Board) h4350Board->DisarmMicrophone();
    if (x51vBoard) x51vBoard->SetMicrophoneSource(nullptr);
    if (a300Board) a300Board->SetMicrophoneSource(nullptr);
    deviceDisarmInput(dev);
}

void SocPXA::FenceInput(bool on) {
    if (h4350Board) h4350Board->FenceMicrophone(on);
    if (x51vBoard) x51vBoard->FenceMicrophone(on);
    if (a300Board) a300Board->FenceMicrophone(on);
    deviceFenceInput(dev, on);
}

void SocPXA::SetCameraSource(const CameraSource *source) {
    deviceSetCameraSource(dev, source);
    if (PowerSleeping()) DisarmInput();
}

Buffer SocPXA::GetRomData() {
    if (x51vBoard) return {x51vFirmware.size(), x51vFirmware.data()};
    return SoC::GetRomData();
}

void SocPXA::HardReset() {
    if (deviceTypeIsCorgi5(GetDeviceType()) || deviceTypeIsPoodle5(GetDeviceType())) {
        corgiFactoryResetPending = true;
        RequestPowerOnReset();
        Reset();
        return;
    }
    // With Hold on the ROM shows its erase question, then drops the answer.
    if (deviceTypeIsClieNx5(GetDeviceType())) SetHoldSwitch(false);
    if (!h4350Board && !x51vBoard && !a300Board && !tosaBoard) return SoC::HardReset();
    if (x51vBoard && !x51vBoard->RestoreFactoryFlash(x51vFirmware.data(), x51vFirmware.size()))
        ERR("cannot restore the X51v factory flash");
    RequestPowerOnReset();
    Reset();
}

void SocPXA::OnBeforeReset() {
    SetCorgiMainte(false);
    if (treoBoard) treoBoard->BeforeReset();
    reinsertPalmWifi = PalmWifiInserted();
    EjectPalmWifi();
    if (!checkpointFenceDepth && !irReplacementDepth) DisarmInput();
    else microphoneInvalidatePending = true;
    resetRtc = pxaRtcRetained(rtc);
    // Guest time starts again from the power-on state; a guest-timed counter keeps its time.
    if ((treoBoard || LatePalmBoard() || h4350Board || ((x51vBoard || a300Board) && !powerOnReset)) && !pxaRtcHostTimed(rtc))
        resetRtc.counterOffset += uint32_t(GetTime() / 1_sec);
    resetHold = HoldSwitchOn();
    if (h4350Board) resetH4350BatteryDoorOpen = h4350Board->BatteryDoorOpen();
    resetSliderOpen = SliderOpen();
    resetTosaJacketAttached = TosaJacketAttached();
    resetSpitzLidClosed = SpitzLidClosed();
    resetSpitzSwivelled = SpitzSwivelled();
    if (deviceTypeIsZaurus5(GetDeviceType())) resetSpitzMmcCard = SpitzMmcCard();
    if (x51vBoard) x51vBoard->BeginReset();
    deviceBeginReset(dev);
}

void SocPXA::OnReset() {
    if (w100Display) w100Display->Reset();
    deviceEndReset(dev);
    if (a300Board && powerOnReset) {
        // Stock Qtopia keeps its writable home filesystem in RAM.
        std::memset(bufferMemory.buffer, 0, ramBackingSize);
        memoryBufferMarkRangeDirty(&bufferMemory, 0, ramBackingSize);
    }
    if (h4350Board) {
        h4350Board->Reset();
        h4350Board->SetBatteryDoorOpen(resetH4350BatteryDoorOpen);
        h4350Board->SetSdCard(cardInserted ? vSD : nullptr, false);
        if (cardInserted) vsdReset(vSD, sdCardSectorCount());
        ApplySdWriteProtect(cardInserted);
        if (powerOnReset) {
            std::memset(bufferMemory.buffer, 0, ramBackingSize);
            memoryBufferMarkRangeDirty(&bufferMemory, 0, ramBackingSize);
        }
    }
    if (treoBoard) {
        treoBoard->Reset();
        treoBoard->SetBattery(battery);
        ApplyHeadphones();
    }
    SetSliderOpen(resetSliderOpen);
    if (tosaBoard) tosaBoard->SetJacketAttached(resetTosaJacketAttached);
    if (palmDocBoard) palmDocBoard->Reset();
    if (lifeDriveBoard) lifeDriveBoard->Reset();
    if (treoPace) treoPace->Forget();
    resetSpitzMmcCard.reset();
    if (std::exchange(reinsertPalmWifi, false)) InsertPalmWifi();
    if (resetHold) deviceKey(dev, keyIdHold, true);
    if (HasSwivelLid()) SetSpitzLid(resetSpitzLidClosed, resetSpitzSwivelled);
    pxaLcdResetPaletteBuffer(lcd);
    if (nand) nandResetPageBuffer(nand);
    // RAM-backed stores retain their reset-pin cause and running RTC. A power-on
    // cause lets the small ROM invalidate the store on boards that request it.
    if (GetDeviceType() == deviceTypeZire31 || GetDeviceType() == deviceTypeZire72 ||
        deviceTypeIsPxaTungsten5(GetDeviceType()) || deviceTypeIsClieTg5(GetDeviceType()) || treoBoard || LatePalmBoard() || h4350Board || a300Board || deviceTypeIsZaurusNand5(GetDeviceType())) {
        pxaPwrClkSetResetCause(pwrClk, std::exchange(corgiWatchdogReset, false) ? 2 : powerOnReset ? 1 : 8);
        pxaRtcRestoreRetained(rtc, resetRtc);
    }
    if (deviceTypeIsClieTg5(GetDeviceType())) {
        pacePatchInitTg50(pacePatch, ROM_BASE, romGetData(rom), romGetPeepholeBuffer(rom), romGetSize(rom));
        cpuInvalidateCodeCache(cpu);
    }
    spitzUpdatePowerAt = 0;
    resetCount++;
    const bool updateMode = deviceTypeIsZaurus5(GetDeviceType()) && TakeSpitzUpdateMode();
    const bool factoryReset = std::exchange(corgiFactoryResetPending, false);
    if (spitzDirectBoot && !(updateMode && BootSpitzLoader())) BootSpitzKernel(powerOnReset, factoryReset);
    if (tosaBoard && !tosaBoard->Boot(cpu, mem, pwrClk, bufferMemory, RAM_BASE, false, powerOnReset))
        ERR("Tosa NAND does not contain a stock zImage");
    if (h4350DirectBoot) BootH4350Kernel();
    if (x51vBoard) {
        if (powerOnReset) {
            std::memset(bufferMemory.buffer, 0, ramBackingSize);
            memoryBufferMarkRangeDirty(&bufferMemory, 0, ramBackingSize);
        }
        if (!powerOnReset) pxaRtcRestoreRetained(rtc, resetRtc);
        x51vBoard->Reset();
        x51vBoard->SetHold(resetHold);
        ApplyHeadphones();
        BootX51vKernel();
    }
    powerOnReset = false;
    powerKeyDownAt = powerPressHeldSince = 0;
}

void SocPXA::OnLoad(SavestateLoader<ChunkType> &loader) {
    // Load callbacks rebuild host registrations and IRQ wiring. They must not
    // discard the restored XScale fetch buffers or add a spurious scheduler kick
    // when returning to the same checkpointed guest timeline.
    struct CheckpointCpuGuard {
        ArmCpu* cpu;
        bool checkpoint;
        uint32_t reasons;
        uint32_t fetch[ICACHE_FETCH_STATE_WORDS];
        CheckpointCpuGuard(ArmCpu* cpu,bool checkpoint):cpu(cpu),checkpoint(checkpoint),reasons(cpuGetSlowPathReason(cpu)) {
            if(checkpoint)cpuGetInstructionFetchState(cpu,fetch);
        }
        ~CheckpointCpuGuard() {
            if(!checkpoint)return;
            if(!cpuRestoreInstructionFetchState(cpu,fetch))std::abort();
            if(reasons&SLOW_PATH_REASON_RESCHEDULE)cpuSetSlowPath(cpu,SLOW_PATH_REASON_RESCHEDULE);
            else cpuClearSlowPath(cpu,SLOW_PATH_REASON_RESCHEDULE);
        }
    } checkpointCpuGuard{cpu,RestoringCheckpoint()};
    // Emulated time starts again from the loaded state; a checkpoint restores these with the input.
    if (!RestoringCheckpoint()) {
        if (treoPace) treoPace->Forget();
        powerKeyDownAt = powerPressHeldSince = 0;
        // The update-mode Power deadline and its queued press are not saved.
        if (spitzUpdatePowerAt) keyEventQueue->Clear();
        spitzUpdatePowerAt = 0;
    }
    restoringPowerState = true;
    pxaPwrClkRestoreInProgress(pwrClk, true);
    struct RestoreGuard {
        SocPXA& soc;
        ~RestoreGuard() {
            soc.restoringPowerState = false;
            pxaPwrClkRestoreInProgress(soc.pwrClk, false);
        }
    } restoreGuard{*this};
    vsdLoad(vSD, loader);
    if (resetSpitzMmcCard) vsdSetLegacyMmc(vSD, *resetSpitzMmcCard);

    pxaUartLoad(ffUart, loader, 0);
    if (socRev != 2) pxaUartLoad(hwUart, loader, 1);
    pxaUartLoad(stUart, loader, 2);
    irKeyboard.Load(loader);
    gamepad.Load(loader);
    pxaUartLoad(btUart, loader, 3);

    pxaSspLoad(ssp[0], loader, 0);
    pxaSspLoad(ssp[1], loader, 1);
    if (socRev > 0) pxaSspLoad(ssp[2], loader, 2);

    pxaGpioLoad(gpio, loader);
    if (deviceTypeIsCorgi5(GetDeviceType())) {
        bool active = false;
        if (loader.HasChunk(ChunkType::corgiMainte)) {
            auto chunk = loader.GetChunkOrFail(ChunkType::corgiMainte, 0, "Corgi loader state");
            if (chunk) {
                LoadChunkHelper helper(*chunk);
                helper.DoBool(active);
            }
        }
        SetCorgiMainte(active);
    }
    pxaAC97Load(ac97, loader);
    pxaDmaLoad(dma, loader);
    pxaI2sLoad(i2s, loader);
    pxaI2cLoad(i2c, loader, 0);
    pxaIcLoad(ic, loader);
    if (usbHost) {
        // The current cable drives VBUS even if the saved session had a different cable.
        pxaGpioSetState(gpio, spitzUsbVbus, spitzUsbCableAttached);
        pxaGpioSetState(gpio, spitzUsbDeviceRole, !usbHost->Attached());
    }
    if (usbHost) usbHost->Load(loader);
    for (auto* uart : {ffUart, stUart, btUart, hwUart})
        if (uart) pxaUartResync(uart);
    pxaMemCtrlrLoad(memCtrl, loader);
    pxaPwrClkLoad(pwrClk, loader);
    if (treoUsbBluetooth) {
        Bcm2045Usb saved;
        if (loader.HasChunk(ChunkType::treoUsbBluetooth)) {
            auto* chunk = loader.GetChunkOrFail(ChunkType::treoUsbBluetooth, 0, "Treo Bluetooth");
            if (!chunk) return;
            const auto size = chunk->Get32();
            if (size > 512) { loader.NotifyError(); return; }
            std::vector<uint8_t> bytes(size);
            chunk->GetBuffer(bytes.data(), size);
            StateReader reader(bytes.data(), size);
            saved.state(reader);
            if (chunk->HasError() || !reader.complete() || !saved.stateValid()) { loader.NotifyError(); return; }
        }
        treoUsbBluetooth->take(saved, !PowerSleeping() && (pxaPwrClkClockMask(pwrClk) & (1u << 10)));
    }
    if (socRev == 2) pxaI2cLoad(pwrI2c, loader, 1);
    if (deviceTypeIsSpitz5(GetDeviceType())) {
        auto chunk = loader.GetChunkOrFail(ChunkType::spitzRegulator, 0, "Spitz core regulator");
        if (!chunk) return;
        LoadChunkHelper helper(*chunk);
        helper.Do(decltype(helper)::Pack8() << spitzRegulatorPhase << spitzRegulatorVoltage);
        if (spitzRegulatorPhase > 2) loader.NotifyError();
    }

    pxaPwmLoad(pwm[0], loader, 0);
    pxaPwmLoad(pwm[1], loader, 1);
    if (socRev == 2) {
        pxaPwmLoad(pwm[2], loader, 2);
        pxaPwmLoad(pwm[3], loader, 3);
    }

    pxaTimrLoad(tmr, loader);
    if (!LoadPalmWifi(loader)) return;
    pxaMmcLoad(mmc, loader);
    pxaRtcLoad(rtc, loader);
    pxaLcdLoad(lcd, loader);

    if (socRev < 2) {
        pxa255dspLoad(dsp, loader);
        pxa255UdcLoad(udc1, loader);
    } else {
        pxaImcLoad(imc, loader);
        pxaKpcLoad(kpc, loader);
        pxa270UdcLoad(udc2, loader);
        pxa270wmmxLoad(wmmx, loader);
    }

    if (pxaI2sHasCodec(i2s))
        pxaI2sSetClockEnabled(i2s, pxaPwrClkI2sClock(pwrClk), false);
    deviceLoad(dev, loader, RestoringCheckpoint());
    if (w100Display) w100Display->Load(loader);
    if (tosaBoard) {
        tosaBoard->Load(loader, deviceResetting(dev));
        pxaGpioSetState(gpio, 5, !tosaUsbCableAttached);
        tosaWifi->Load(loader);
        tosaBoard->SetUsbSuspended(PowerSleeping());
    } else if (a300Board) {
        a300Board->Load(loader, deviceResetting(dev));
        if (!RestoringCheckpoint()) a300Board->SetBattery(battery);
    }
    if (x51vBoard) {
        x51vBoard->Load(loader);
        x51vBoard->SetSdCard(cardInserted ? vSD : nullptr, true);
        if (!RestoringCheckpoint()) x51vBoard->SetBattery(battery);
    }
    if (h4350Board) {
        nandLoad(nand, loader);
        h4350Board->Load(loader);
        h4350Board->SetSdCard(cardInserted ? vSD : nullptr, false);
    }
    if (treoBoard) {
        treoBoard->Load(loader);
        if (!RestoringCheckpoint()) treoBoard->SetBattery(battery);
    }
    if (palmDocBoard) palmDocBoard->Load(loader);
    if (lifeDriveBoard) lifeDriveBoard->Load(loader, deviceResetting(dev));
    if (tosaBoard) {
        pxaMmcRestoreMemoryCard(mmc, cardInserted && tosaBoard->Slots().SdPowered() ? vSD : nullptr);
    } else if (deviceTypeIsZaurus5(GetDeviceType())) {
        pxaMmcRestoreMemoryCard(mmc, cardInserted && ZaurusSdPowered() ? vSD : nullptr);
        deviceSetSdCardInserted(dev, cardInserted);
    }
    if (palmSdioWifi) {
        deviceSetSdCardInserted(dev, true);
        pxaMmcSdioIrqChanged(mmc);
    }
    ApplyHeadphones();
    ApplySdWriteProtect(cardInserted);
    // The loaded GPIO and AUX already match the loaded pad. The hooks are wiring: the pad takes them
    // unless a host endpoint holds the line, which leaves the connector empty instead.
    if (gamepad.Attached() && (!GamepadSupported() || (serialHostHooks.context && serialHostHooks.context != this) ||
                               irHostHooks.context || irKeyboard.Attached())) {
        fprintf(stderr, "game controller: the connector is in use, loaded without the pad\n");
        gamepad.Detach();
        if (GetDeviceType() == deviceTypeTG50) {
            deviceTg50SetConnectorEmpty(dev);
            pxaGpioSetState(gpio, 3, true);
        }
    }
    if (gamepad.Attached()) InstallGamepadHooks();
    else if (serialHostHooks.context == this) serialHostHooks = {};
    gamepadLineLow = gamepad.LineLow();
    if (pxaI2sHasCodec(i2s)) {
        if (!pxaI2sClockStateValid(i2s)) loader.NotifyError();
        pxaI2sRefresh(i2s);
        if (pxaI2sLegacyState(i2s) || (h4350Board && h4350Board->LegacyAudioState()) ||
            (a300Board && a300Board->LegacyAudioState()) || (x51vBoard && !loader.HasChunk(ChunkType::wm8750)))
            scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 20_usec,
                                    !PowerSleeping() && (!I2sTaskFollowsClock() || pxaI2sClocking(i2s)) ? 1 : 0);
        else if (!scheduler->TaskPeriodIs(SCHEDULER_TASK_I2S, 20_usec)) loader.NotifyError();
    }
    if (PowerSleeping() && !sleeping) { loader.NotifyError(); return; }
    if (deviceTypeIsClieTg5(GetDeviceType()) &&
        !pacePatchInitTg50(pacePatch, ROM_BASE, romGetData(rom), romGetPeepholeBuffer(rom), romGetSize(rom)) &&
        cpuIsModePace(cpu)) {
        loader.NotifyError();
        return;
    }
    if (deviceTypeIsPalmTxBoard5(GetDeviceType())) {
        if (!RestoringCheckpoint())
            scheduler->ScheduleTask(SCHEDULER_TASK_TIMER, 1_sec / 3250000ULL, PowerSleeping() ? 0 : 1);
        // The task starts a new batch, so the ticks already counted in the saved one don't belong to it.
        // The T|X keeps them: its batch is 32 ticks and the count recipes reopen its sessions.
        if (!RestoringCheckpoint() && LatePalmBoard()) pxaTimrRestartClock(tmr);
        *pacePatch = {};
        if (!PrepareM68kSupport() && cpuIsModePace(cpu)) {
            loader.NotifyError();
            return;
        }
    }
    if (!RestoringCheckpoint()) {
        // A Fast save can have DMA waiting for a request. Exact polls running channels each tick.
        if (x51vBoard && !cpuJitOn(cpu) && !PowerSleeping() && pxaDmaTaskRequired(dma) &&
            scheduler->BatchedTicks(SCHEDULER_TASK_AUX_1) != 1)
            scheduler->RescheduleTask(SCHEDULER_TASK_AUX_1, 1);
        // Full session replacement discards host inputs from the previous guest.
        // Checkpoint rollback instead restores these from its host-side snapshot.
        penEventQueue->Clear();
        keyEventQueue->Clear();
        penDown = false;
        if (tosaBoard) deviceTouch(dev, -1, -1);
        if (deviceTypeIsPalmTxBoard5(GetDeviceType()) || GetDeviceType() == DeviceType5::deviceTypeZire72) {
            for (unsigned key = keyIdHard1; key <= keyIdPower; ++key)
                deviceKey(dev, key, false);
            deviceKey(dev, keyIdVoice, false);
            if (lifeDriveBoard) deviceKey(dev, keyIdCameraRotate, false);
        }
        if (treoBoard) pxaKpcReleaseAll(kpc);
    }
    if (audioQueue) audioQueueClear(audioQueue);
    if (fastAudio) {
        fastAudio->GuestLoaded(RestoringCheckpoint());
        if(!RestoringCheckpoint() && PowerSleeping())fastAudio->Sleep();
        if(RestoringCheckpoint())RestoreFastAudioRoute();else UpdateFastAudioRoute();
    }

    if (!RestoringCheckpoint()) {
        SchedulePcmTask();
        keypadReset(kp);
        UpdateSchedulePcm();
    }
    SetFramebufferDirty();
}

template <typename T>
void SocPXA::OnSave(T &savestate) {
    if (palmSdioWifi) palmSdioWifi->Save(savestate);
    vsdSave(vSD, savestate);

    pxaUartSave(ffUart, savestate, 0);
    if (socRev != 2) pxaUartSave(hwUart, savestate, 1);
    pxaUartSave(stUart, savestate, 2);
    irKeyboard.Save(savestate);
    gamepad.Save(savestate);
    pxaUartSave(btUart, savestate, 3);

    pxaSspSave(ssp[0], savestate, 0);
    pxaSspSave(ssp[1], savestate, 1);
    if (socRev > 0) pxaSspSave(ssp[2], savestate, 2);

    pxaGpioSave(gpio, savestate);
    if (corgiMainte) {
        auto chunk = savestate.GetChunk(ChunkType::corgiMainte, 0);
        if (!chunk) ERR("cannot allocate Corgi loader state");
        SaveChunkHelper helper(*chunk);
        helper.DoBool(corgiMainte);
    }
    pxaAC97Save(ac97, savestate);
    pxaDmaSave(dma, savestate);
    pxaI2sSave(i2s, savestate);
    pxaI2cSave(i2c, savestate);
    pxaIcSave(ic, savestate);
    pxaMemCtrlrSave(memCtrl, savestate);
    pxaPwrClkSave(pwrClk, savestate);
    if (socRev == 2) pxaI2cSave(pwrI2c, savestate, 1);
    if (usbHost) usbHost->Save(savestate);
    if (treoUsbBluetooth) {
        std::vector<uint8_t> bytes;
        StateWriter writer(bytes);
        treoUsbBluetooth->state(writer);
        auto* chunk = savestate.GetChunk(ChunkType::treoUsbBluetooth, 0);
        if (!chunk) ERR("cannot allocate Treo Bluetooth state");
        chunk->Put32(bytes.size());
        chunk->PutBuffer(bytes.data(), bytes.size());
    }
    if (deviceTypeIsSpitz5(GetDeviceType())) {
        auto chunk = savestate.GetChunk(ChunkType::spitzRegulator, 0);
        if (!chunk) ERR("cannot allocate Spitz core regulator state");
        SaveChunkHelper helper(*chunk);
        helper.Do(typename decltype(helper)::Pack8() << spitzRegulatorPhase << spitzRegulatorVoltage);
    }

    pxaPwmSave(pwm[0], savestate, 0);
    pxaPwmSave(pwm[1], savestate, 1);
    if (socRev == 2) {
        pxaPwmSave(pwm[2], savestate, 2);
        pxaPwmSave(pwm[3], savestate, 3);
    }

    pxaTimrSave(tmr, savestate);
    pxaMmcSave(mmc, savestate);
    pxaRtcSave(rtc, savestate);
    pxaLcdSave(lcd, savestate, socRev == 2);

    if (socRev < 2) {
        pxa255dspSave(dsp, savestate);
        pxa255UdcSave(udc1, savestate);
    } else {
        pxaImcSave(imc, savestate);
        pxaKpcSave(kpc, savestate);
        pxa270UdcSave(udc2, savestate);
        pxa270wmmxSave(wmmx, savestate);
    }

    deviceSave(dev, savestate);
    if (tosaBoard) tosaBoard->Save(savestate);
    if (tosaWifi) tosaWifi->Save(savestate);
    if (a300Board) a300Board->Save(savestate);
    if (x51vBoard) x51vBoard->Save(savestate);
    if (w100Display) w100Display->Save(savestate);
    if (h4350Board) {
        nandSave(nand, savestate);
        h4350Board->Save(savestate);
    }
    if (treoBoard) treoBoard->Save(savestate);
    if (palmDocBoard) palmDocBoard->Save(savestate);
    if (lifeDriveBoard) lifeDriveBoard->Save(savestate);
}

void SocPXA::AllocateBuffers() {
    size_t memoryBufferSize = ramBackingSize + 2 * MEMORY_BUFFER_GRANULARITY;
    if (socRev == 2) memoryBufferSize += SRAM_SIZE;

    bool success = memoryBufferAllocate(&bufferMemory, memoryBufferSize);

    size_t offset = ramBackingSize;

    success = success && memoryBufferGetSubBuffer(&bufferMemory, &bufferNand, offset,
                                                  MEMORY_BUFFER_GRANULARITY);
    offset += MEMORY_BUFFER_GRANULARITY;

    success = success && memoryBufferGetSubBuffer(&bufferMemory, &bufferLcd, offset,
                                                  MEMORY_BUFFER_GRANULARITY);
    offset += MEMORY_BUFFER_GRANULARITY;

    if (socRev == 2)
        success =
            success && memoryBufferGetSubBuffer(&bufferMemory, &bufferSram, offset, SRAM_SIZE);

    if (!success) ERR("failed to allocate memory buffers");
}

void SocPXA::SetupScheduler() {
    // PXA27x OSCR0 runs at 3.25 MHz; PXA25x uses 3.6864 MHz.
    scheduler->ScheduleTask(SCHEDULER_TASK_TIMER,
                            1_sec / (socRev == 2 ? 3250000ULL : 3686400ULL), 1);

    // RTC: 1 Hz
    scheduler->ScheduleTask(SCHEDULER_TASK_RTC, 1_sec, 1);

    // LCD: one frame every 64 ticks, 3 ticks per frame, 60 FPS -> 11.52 kHz
    scheduler->ScheduleTask(SCHEDULER_TASK_LCD, 1_sec / (64 * 3 * 60), 1);

    // Periodic tasks 0: every 36 timer ticks -> 102.4 kHz
    scheduler->ScheduleTask(SCHEDULER_TASK_AUX_1, 36_sec / 3686400ULL, 1);

    // PCM -> run at 44.3 kHz (higher than 44.1 kHz to create backpressure and
    // avoid underruns)
    scheduler->ScheduleTask(SCHEDULER_TASK_PCM, 1_sec / PCM_HZ_DISABLED, 1);

    if (pxaI2sHasCodec(i2s)) scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 20_usec, !I2sTaskFollowsClock() || pxaI2sClocking(i2s) ? 1 : 0);
    else if (deviceI2sConnected()) {
        // I2S -> run at 44.1 kHz
        scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 1_sec / 44100, 1);
    }

    // Pump event queues: 30 Hz
    scheduler->ScheduleTask(SCHEDULER_TASK_AUX_2, 1_sec / 30, 1);
}

PxaSocketWifi* SocPXA::PcmciaWifi() {
    if (h4350Board) return &h4350Board->Wifi();
    if (x51vBoard) return &x51vBoard->Wifi();
    return deviceSocketWifi(dev);
}

void SocPXA::SchedulePcmTask() { UpdateSchedulePcm(); }

std::function<void()> SocPXA::CapturePeripheralInput() {
    auto keypad = keypadCaptureInput(kp);
    auto device = deviceCaptureInput(dev);
    auto* zUsbHost = tosaBoard ? &tosaBoard->Usb().Host() : usbHost.get();
    auto usbDrive = zUsbHost ? zUsbHost->CaptureDriveState() : std::function<void()>{};
    auto* card = PcmciaWifi();
    auto wifi = card ? card->CaptureHostState() : std::function<void()>{};
    auto onboardWifi = tosaWifi ? tosaWifi->CaptureHostState() : std::function<void()>{};
    // InputCheckpoint exists before checkpointed guest work and before a load.
    // Sharing the scope through the restoration closure fences output until the
    // checkpoint lifetime ends, including refused-load recovery.
    struct AudioScope {
        SocPXA& soc;
        FastAudio& audio;
        uint64_t token;
        AudioScope(SocPXA& soc,FastAudio& audio):soc(soc),audio(audio),token(audio.BeginAudioCheckpoint()) {
            soc.RestoreFastAudioRoute();
        }
        ~AudioScope() {audio.EndAudioCheckpoint(token);soc.RestoreFastAudioRoute();}
        void Restore() {audio.RestoreAudioCheckpoint(token);soc.RestoreFastAudioRoute();}
    };
    std::shared_ptr<AudioScope> audio;
    if(fastAudio)audio=std::make_shared<AudioScope>(*this,*fastAudio);
    // Fences the microphone and audio output while checkpointed guest work runs.
    struct FenceScope {
        SocPXA& soc;
        bool previousInvalidation;
        std::weak_ptr<int> lifetime;
        explicit FenceScope(SocPXA& soc) : soc(soc), previousInvalidation(soc.microphoneInvalidatePending), lifetime(soc.checkpointLifetime) {
            ++soc.checkpointFenceDepth;
            soc.FenceInput(true);
            soc.RestoreFastAudioRoute();
        }
        ~FenceScope() {
            if (lifetime.expired()) return;
            --soc.checkpointFenceDepth;
            if (!soc.checkpointFenceDepth && !soc.irReplacementDepth &&
                (soc.PowerSleeping() || soc.microphoneInvalidatePending)) {
                soc.DisarmInput();
                soc.microphoneInvalidatePending = false;
            }
            soc.FenceInput(false);
            soc.RestoreFastAudioRoute();
        }
    };
    std::shared_ptr<FenceScope> fence;
    if (checkpointFence) fence = std::make_shared<FenceScope>(*this);
    const uint64_t keyDownAt=powerKeyDownAt, heldSince=powerPressHeldSince;
    std::weak_ptr<int> lifetime = checkpointLifetime;
    return [this, keypad, device, usbDrive, wifi, onboardWifi, audio, fence, keyDownAt, heldSince, lifetime] {
        if (lifetime.expired()) return;
        if(audio)audio->Restore();
        if(fence) microphoneInvalidatePending = fence->previousInvalidation;
        keypad();device();
        if (usbDrive) usbDrive();
        if (wifi) wifi();
        if (onboardWifi) onboardWifi();
        powerKeyDownAt=keyDownAt;powerPressHeldSince=heldSince;
    };
}

// External UART clients are suspended while a load is tried. A refused load keeps
// them, since the guest carries on as it was.
void SocPXA::DiscardMemoryStickSaveImage() {
    msCtrlrDiscardSaveImage(GetMemoryStick());
}

void SocPXA::BeforeStateReplacement() {
    SyncPcm(GetTime());  // a guest reset can come in the middle of a run
    if (treoBoard) treoBoard->BeginRadioCheckpoint();
    FenceInput(true);
    ++irReplacementDepth;
    deviceBeginBluetoothCheckpoint(dev);
    if(fastAudio) {fastAudio->BeforeGuestReplacement();RestoreFastAudioRoute();}
    for (auto* uart : {ffUart, stUart, btUart, hwUart})
        if (uart) pxaUartSuspendExternal(uart);
}

void SocPXA::StateReplacementRefused(const std::function<void()>& restore) {
    // The UART checkpoint keeps the resumed clients through the reload. It ends without
    // a UART kick, so scheduler phases stay as saved.
    for (auto* uart : {ffUart, stUart, btUart, hwUart})
        if (uart) {
            pxaUartResumeExternal(uart, true);
            pxaUartBeginCheckpoint(uart);
        }
    restore();
    if (treoBoard) treoBoard->EndRadioCheckpoint();
    if(fastAudio) {fastAudio->GuestReplacementFinished();RestoreFastAudioRoute();}
    for (auto* uart : {ffUart, stUart, btUart, hwUart})
        if (uart) pxaUartEndCheckpoint(uart, false);
    if (irReplacementDepth) --irReplacementDepth;
    deviceEndBluetoothCheckpoint(dev,PowerSleeping());
    if (h4350Board) h4350Board->RefreshBluetoothPower();
    if (x51vBoard) x51vBoard->RefreshBluetoothPower();
    FenceInput(false);
    RefreshIrMode(this);
}

void SocPXA::StateReplaced(StateReplacement replacement) {
    if (treoBoard) {
        if (!RestoringCheckpoint() && replacement == StateReplacement::load) treoBoard->CommitRadioLoad();
        treoBoard->EndRadioCheckpoint();
    }
    displacedPalmSdioWifi.reset();
    if (!RestoringCheckpoint()) {
        if (h4350Board && replacement == StateReplacement::load) h4350Board->ReleaseInput();
        if (SpitzRemoteInserted()) headphones = false;
        // The Treos save their internal USB device along with the controller.
        if (usbHost && !treoUsbBluetooth && !(treoBoard && treoBoard->UsbRadio())) {
            if (replacement == StateReplacement::load) SetSpitzUsbDrive({});
            usbHost->MediaStateReplaced();
        }
        if (tosaBoard) {
            auto& host = tosaBoard->Usb().Host();
            if (replacement == StateReplacement::load) host.Eject();
            host.MediaStateReplaced();
        }
        if (palmSdioWifi) palmSdioWifi->DropHost();
        if (auto* wifi = PcmciaWifi()) wifi->DropHost();
        if (tosaWifi) tosaWifi->DropHost();
        if (x51vBoard) x51vBoard->ReleaseDockInputs();
        // Connecting the CF card to the host network is a live diagnostic choice.
        spitzCfRouter.reset();
        if (auto* socket = deviceSpitzPcmcia(dev)) spitzPcmciaWifiNetworkAvailable(socket, false);
        if (checkpointFenceDepth) microphoneInvalidatePending = true;
        else { DisarmInput(); microphoneInvalidatePending = false; }
    }
    FenceInput(false);
    if (irReplacementDepth) --irReplacementDepth;
    deviceEndBluetoothCheckpoint(dev,PowerSleeping());
    if (h4350Board) h4350Board->RefreshBluetoothPower();
    if (x51vBoard) x51vBoard->RefreshBluetoothPower();
    if (!RestoringCheckpoint()) deviceBluetoothStateReplaced(dev);
    if (treoUsbBluetooth || (treoBoard && treoBoard->UsbRadio())) RefreshUsbHost();
    if (treoUsbBluetooth && !RestoringCheckpoint()) treoUsbBluetooth->StateReplaced();
    if(fastAudio) {fastAudio->GuestReplacementFinished();RestoreFastAudioRoute();}
    for (auto* uart : {ffUart, stUart, btUart, hwUart})
        if (uart) pxaUartResumeExternal(uart, false);
    // A checkpoint restore for a read (database list, export) puts back the state from
    // just before; the USB host was paused meanwhile and carries on.
    if (usbHostHooks.replaced && !RestoringCheckpoint()) usbHostHooks.replaced(usbHostHooks.context);
    if (irHostHooks.replaced && !RestoringCheckpoint()) irHostHooks.replaced(irHostHooks.context);
    if (serialHostHooks.replaced && !RestoringCheckpoint()) serialHostHooks.replaced(serialHostHooks.context);
}

void SocPXA::BeginSerialCheckpoint() {
    if (treoBoard) treoBoard->BeginRadioCheckpoint();
    deviceBeginBluetoothCheckpoint(dev);
    for (auto* uart : {ffUart, stUart, btUart, hwUart})
        if (uart) pxaUartBeginCheckpoint(uart);
    ++usbHostPaused;
}
void SocPXA::EndSerialCheckpoint() {
    for (auto* uart : {ffUart, stUart, btUart, hwUart})
        if (uart) pxaUartEndCheckpoint(uart, false);
    if (usbHostPaused) --usbHostPaused;
    if (treoBoard) treoBoard->EndRadioCheckpoint();
    deviceEndBluetoothCheckpoint(dev,PowerSleeping());
    if (h4350Board) h4350Board->RefreshBluetoothPower();
    if (x51vBoard) x51vBoard->RefreshBluetoothPower();
    serialResumePending = true;
    if (!UsbHostIoPaused() && ((usbHost && usbHost->Wake() != UINT64_MAX) ||
                              (tosaBoard && tosaBoard->Usb().Wake() != UINT64_MAX)))
        KickUsbHost();
    if (!usbHostPaused && PowerSleeping() && irHostHooks.replaced)
        irHostHooks.replaced(irHostHooks.context);
    if (!usbHostPaused && PowerSleeping() && serialHostHooks.replaced)
        serialHostHooks.replaced(serialHostHooks.context);
    RefreshIrMode(this);
}

uint64_t SocPXA::CoreHz() const { return pxaPwrClkCoreHz(pwrClk); }
uint64_t SocPXA::MinimumHz() {
    // A T|X, T5 or LifeDrive hard reset looks at Power a fixed way into the boot. On a slow host the boot would
    // otherwise get fewer cycles a guest second and only look after the jammed key is let go. The LifeDrive looks
    // within a second at full rate, and a quarter of it keeps the wait for the key's release short.
    // The megapixel camera's DMA handler cleans and invalidates each preview buffer.
    // If the CPU falls behind the sensor the handler never gives the buttons a turn.
    if (deviceCameraNeedsFullRate(dev)) return CoreHz();
    if (x51vBoard && x51vBoard->NeedsFullRate()) return CoreHz();
    if (jammedKey != keyIdPower || !deviceTypeIsPalmTxBoard5(GetDeviceType())) return 0;
    return GetDeviceType() == deviceTypePalmLifeDrive ? CoreHz() / 4 : CoreHz();
}

uint64_t SocPXA::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (auto* wifi = PcmciaWifi()) wifi->SyncNetworkMode();
    if (tosaWifi) tosaWifi->SyncNetworkMode();
    // Releasing a host guard does not alter the restored guest's scheduler/CPU.
    // Deliver the host notification when execution resumes, including new peer data.
    if (serialResumePending && !usbHostPaused && !PowerSleeping()) {
        serialResumePending = false;
        for (auto* uart : {ffUart, stUart, btUart, hwUart})
            if (uart) pxaUartKick(uart);
    }
    if (treoUsbBluetooth && !UsbHostIoPaused()) {
        // The 680 suspends USB between transfers. The chip signals pending data on GPIO11 (HAL 0xad).
        const bool wake = usbHost->Wake() == UINT64_MAX && treoUsbBluetooth->HostWake(GetTime());
        if (pxaGpioInputLevel(gpio, 11) != wake) pxaGpioSetState(gpio, 11, wake);
    }
    if (palmSdioWifi) {
        palmSdioWifi->Poll(GetTime());
        pxaMmcSdioIrqChanged(mmc);
    }
    if (spitzCfRouter && !UsbHostIoPaused() && GetTime() >= spitzCfPollAt) {
        const uint64_t now = GetTime();
        spitzCfPollAt = now + 1_msec;
        spitzCfRouter->Poll(now);
        auto* socket = deviceSpitzPcmcia(dev);
        auto receive = spitzPcmciaWifiInserted(socket) ? spitzPcmciaWifiReceive : spitzPcmciaEthernetReceive;
        std::vector<uint8_t> frame;
        for (unsigned i = 0; i < 64 && spitzCfRouter->Receive(frame); ++i) {
            if (receive(socket, frame.data(), frame.size())) ++spitzCfRx;
        }
    }
    const uint64_t cycles = SocGeneric<SocPXA>::Run(maxCycles, cyclesPerSecond);
    if (corgiMainte && cpuGetCurInstrPC(cpu) >= 0xc0000000) SetCorgiMainte(false);
    return cycles;
}

void SocPXA::CycleBatch0() {
    const uint64_t written = spinSkip ? pxaDmaMemoryWrites(dma) : 0;
    pxaDmaPeriodic(dma);
    if (spinSkip && pxaDmaMemoryWrites(dma) != written) cpuSpinRecheck(cpu);
    pxaUartProcess(ffUart);
    if (hwUart) pxaUartProcess(hwUart);
    pxaUartProcess(stUart);
    pxaUartProcess(btUart);
    if (treoBoard && treoBoard->BluetoothPending()) treoBoard->TickBluetooth();
    for (int i = 0; i < 3; i++) {
        if (ssp[i]) pxaSspPeriodic(ssp[i]);
    }
    devicePeriodic(dev, DEVICE_PERIODIC_TIER0);
    if (tosaBoard) nandPeriodic(nand);
    if (auto* wifi = PcmciaWifi(); wifi && wifi->NextEvent() <= GetTime()) wifi->Service(GetTime());
    if (tosaWifi && !UsbHostIoPaused() && tosaWifi->Wake() <= GetTime())
        tosaWifi->Service(GetTime());
    if (usbHost && !UsbHostIoPaused() && usbHost->Wake() <= GetTime()) {
        if (treoUsbBluetooth && treoUsbBluetooth->Powered()) treoUsbBluetooth->Poll(true, GetTime());
        if (treoBoard) treoBoard->ServiceUsbRadio();
        usbHost->Tick(GetTime());
    }
    if (tosaBoard && !UsbHostIoPaused() && tosaBoard->Usb().Wake() <= GetTime())
        tosaBoard->Usb().Tick(GetTime());
    if (usbHostHooks.tick && !usbHostPaused &&
        (!usbHostHooks.wake || usbHostHooks.wake(usbHostHooks.context) <= GetTime()))
        usbHostHooks.tick(usbHostHooks.context, GetTime());
    if (gamepad.Attached() && !usbHostPaused) {
        gamepad.Tick(GetTime(), GamepadPortReady());
        SyncGamepadLine();
    }
}

bool SocPXA::Batch0Required() {
    if (!dev) return true;

    if (pxaDmaTaskRequired(dma)) return true;

    for (int i = 0; i < 3; i++) {
        if (ssp[i] && pxaSspTaskRequired(ssp[i])) return true;
    }

    if (deviceTaskRequired(dev, DEVICE_PERIODIC_TIER0) || (tosaBoard && nandTaskRequired(nand))) return true;
    if (treoBoard && treoBoard->BluetoothPending()) return true;

    if (pxaUartTaskRequired(ffUart) || pxaUartTaskRequired(stUart) || pxaUartTaskRequired(btUart))
        return true;

    if (hwUart && pxaUartTaskRequired(hwUart)) return true;

    return false;
}

// Batches until AUX_1 runs again: 1 while a peripheral needs it, else as many as the USB
// host can sleep, else 0.
uint32_t SocPXA::Batch0Ticks() {
    if (Batch0Required()) return 1;
    uint64_t wake = usbHostHooks.wake && !usbHostPaused ? usbHostHooks.wake(usbHostHooks.context) : UINT64_MAX;
    if (usbHost && !UsbHostIoPaused()) wake = std::min(wake, usbHost->Wake());
    if (tosaBoard && !UsbHostIoPaused()) wake = std::min(wake, tosaBoard->Usb().Wake());
    if (gamepad.Attached() && !usbHostPaused) wake = std::min(wake, gamepad.Wake(GetTime()));
    if (auto* wifi = PcmciaWifi()) wake = std::min(wake, wifi->NextEvent());
    if (tosaWifi && !UsbHostIoPaused()) wake = std::min(wake, tosaWifi->Wake());
    if (wake == UINT64_MAX) return 0;
    const uint64_t now = GetTime(), period = 36_sec / 3686400ULL;
    if (wake <= now + period) return 1;
    return uint32_t(std::min<uint64_t>((wake - now + period - 1) / period, UINT32_MAX));
}

void SocPXA::UpdateSchedulePcm() {
    // Preview backpressure pauses the whole guest; keep its codec and DMA clocks together.
    scheduler->ScheduleTask(SCHEDULER_TASK_PCM,
                            1_sec / (pcmEnabled || fastAudioRouted ? PCM_HZ_ENABLED : PCM_HZ_DISABLED),
                            (pcmSuspended && !fastAudioRouted) ? 0 : 1);
}

uint32_t SocPXA::PcmBatch() {
    if (!pcmBatching || pcmSuspended || syscallDispatchInProgress(syscallDispatch)) return 1;
    return devicePcmQuietPeriods(dev);
}

// Finish elapsed frames before a guest or codec access and leave single ticks at host boundaries.
void SocPXA::SyncI2s(uint64_t now) {
    if (scheduler->BatchedTicks(SCHEDULER_TASK_I2S) <= 1) return;
    const auto due = scheduler->TakeDueTicks(SCHEDULER_TASK_I2S, now);
    if (due) pxaI2sAdvance(i2s, 20000ull * due);
}

void SocPXA::SyncI2sCB(void* ctx) {
    auto* self = static_cast<SocPXA*>(ctx);
    if (self->scheduler->BatchedTicks(SCHEDULER_TASK_I2S) <= 1) return;
    if (self->dispatchTime) return self->SyncI2s(self->dispatchTime);
    const auto cycles = cpuCyclesInProgress(self->cpu);
    self->SyncI2s(self->GetTime() + self->scheduler->ElapsedNsec(cycles, self->runningCyclesPerSecond));
    cpuSetSlowPath(self->cpu, SLOW_PATH_REASON_RESCHEDULE);
}

void SocPXA::SyncPcm(uint64_t now) {
    if (!pcmBatching || scheduler->BatchedTicks(SCHEDULER_TASK_PCM) <= 1) return;
    for (uint32_t due = scheduler->TakeDueTicks(SCHEDULER_TASK_PCM, now); due; --due) devicePcmPeriodic(dev);
    cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
}

void SocPXA::SyncPcmCB(void* ctx) {
    auto* self = static_cast<SocPXA*>(ctx);
    if (self->scheduler->BatchedTicks(SCHEDULER_TASK_PCM) <= 1) return;
    self->SyncPcm(self->dispatchTime ? self->dispatchTime
                                     : self->GetTime() + self->scheduler->ElapsedNsec(cpuCyclesInProgress(self->cpu),
                                                                                       self->runningCyclesPerSecond));
}

void SocPXA::RescheduleCB(void *ctx, uint32_t task) {
    auto *self = reinterpret_cast<SocPXA *>(ctx);

    switch (task) {
        case RESCHEDULE_TASK_DEVICE_TIER0:
        case RESCHEDULE_TASK_SSP:
        case RESCHEDULE_TASK_UART:
        case RESCHEDULE_TASK_DMA:
            self->scheduler->RescheduleTask(SCHEDULER_TASK_AUX_1, 1);
            cpuSetSlowPath(self->cpu, SLOW_PATH_REASON_RESCHEDULE);
            break;
    }
}

// OS timer ticks elapsed in this batch with that many cycles in progress.
uint32_t SocPXA::TimerElapsedAt(uint32_t cycles) const {
    if (PowerSleeping() && sleeping) return 0;
    const uint64_t extra = scheduler->ElapsedNsec(cycles, runningCyclesPerSecond);
    return scheduler->ElapsedTicks(SCHEDULER_TASK_TIMER, extra);
}
uint32_t SocPXA::TimerElapsedCB(void* ctx) {
    auto* self = static_cast<SocPXA*>(ctx);
    return self->TimerElapsedAt(cpuCyclesInProgress(self->cpu));
}
// The Fast delay skip's look at OSCR (cpuSetDelayTimer).
bool SocPXA::OscrPeekCB(void* ctx, uint32_t cycles, uint32_t* oscr) {
    auto* self = static_cast<SocPXA*>(ctx);
    return pxaTimrPeek(self->tmr, self->TimerElapsedAt(cycles), oscr);
}
// The Fast poll skip's look at a GPIO level register or SASR0 (cpuSetPollPeek).
bool SocPXA::GpioPeekCB(void* ctx, uint32_t pa, uint32_t* value) {
    auto* self = static_cast<SocPXA*>(ctx);
    return pxaGpioPeekLevel(self->gpio, pa, value) ||
           (self->scheduler->BatchedTicks(SCHEDULER_TASK_I2S) <= 1 && pxaI2sPeekStatus(self->i2s, pa, value));
}
// The Fast skip's look at the SL-C3000 VSYNC wait (cpuSetVsyncWait). ICPR changes only at scheduler
// events; VSYNC, OSCR and the timer matches go by the time a read happens, each later read no likelier to
// stay, so the span is the first cycle count at which one of them would leave.
uint32_t SocPXA::SpitzVsyncWaitCB(void* ctx, uint32_t cycles, bool high, uint32_t mask, uint32_t limit) {
    auto* self = static_cast<SocPXA*>(ctx);
    if (pxaIcPeekPending(self->ic) & mask) return 0;
    const auto nsAt = [&](uint32_t c) {
        return self->GetTime() + self->scheduler->ElapsedNsec(c, self->runningCyclesPerSecond);
    };
    const uint64_t start = nsAt(cycles);
    uint64_t edge;
    if (!pxaLcdSpitzVsyncSpan(self->lcd, start, pxaPwrClkLcdHz(self->pwrClk), high, &edge)) return 0;
    const uint32_t match0 = pxaTimrPeekMatch0(self->tmr);
    uint32_t first;
    if (!pxaTimrPeek(self->tmr, self->TimerElapsedAt(cycles), &first) || first >= match0) return 0;
    const auto stays = [&](uint32_t c) {
        uint32_t oscr;
        return nsAt(cycles + c) < start + edge && pxaTimrPeek(self->tmr, self->TimerElapsedAt(cycles + c), &oscr) &&
               oscr >= first && oscr < match0;
    };
    if (stays(limit)) return limit;
    // Below lo stays, hi leaves.
    uint32_t lo = 1, hi = limit;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (stays(mid)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}
void SocPXA::TimerRescheduleCB(void* ctx) {
    auto* self = static_cast<SocPXA*>(ctx);
    self->scheduler->RescheduleTask(SCHEDULER_TASK_TIMER, pxaTimrNextBatch(self->tmr, self->timerBatch, self->timerPassPending));
    cpuSetSlowPath(self->cpu, SLOW_PATH_REASON_RESCHEDULE);
}

bool SocPXA::GuestToolsStopForGdb() const { return !ArmTools::supported(cpu); }

ArmTools* SocPXA::MakeArmTools() {
    if (!ArmTools::supported(cpu)) return nullptr;
    const auto type = GetDeviceType();
    const auto* profile = deviceProfile5(type);
    const bool windowsCe = h4350Board || x51vBoard;
    return new ArmTools(cpu, {this, profile ? profile->name : "pxa", socRev == 2 ? "pxa27x" : "pxa25x",
        [](void* context) { return static_cast<SocPXA*>(context)->scheduler->Clocks(); },
        [](void* context, uint32_t clocks) {
            const auto& soc = *static_cast<SocPXA*>(context);
            return soc.scheduler->GetTime() + soc.scheduler->ElapsedNsec(clocks, soc.runningCyclesPerSecond);
        },
        [](void* context) {
            const auto& soc = *static_cast<SocPXA*>(context);
            return soc.runningCyclesPerSecond ? soc.runningCyclesPerSecond : soc.CoreHz();
        },
        windowsCe, windowsCe ? 0x80000000 : deviceTypeIsZaurus5(type) ? 0xc0000000 : uint64_t{1} << 32});
}

uint64_t SocPXA::GetTimeCB(void *ctx) {
    return reinterpret_cast<SocPXA *>(ctx)->scheduler->GetTime();
}

template void SocGeneric<SocPXA>::Save<Savestate<ChunkType>>(Savestate<ChunkType> &savestate);
template void SocGeneric<SocPXA>::Save<SavestateProbe<ChunkType>>(
    SavestateProbe<ChunkType> &savestate);
// Out of line for tests that pump input directly; the core may inline its only call.
template void SocGeneric<SocPXA>::PumpEventQueues();

// The TX and T5 boot loaders copy the OS from flash into this RAM window. Enable the existing
// signature-based PACE bridge before the guest enters its 68K application loop.
// Never patch the IPL, NAND, or an image whose active mappings do not match.
bool SocPXA::PrepareM68kSupport() {
    if (deviceTypeIsClieTg5(GetDeviceType()))
        return pacePatchInitTg50(pacePatch, ROM_BASE, romGetData(rom), romGetPeepholeBuffer(rom), romGetSize(rom));
    if (treoPace) return treoPace->Prepare();
    if (!deviceTypeIsPalmTxBoard5(GetDeviceType())) return IsPacePatched();

    constexpr uint32_t virtualBase = 0x20000000;
    constexpr uint32_t physicalOffset = 0x00200000;
    constexpr uint32_t imageSize = 0x01000000;
    ArmMmu* mmu = cpuGetMMU(cpu);
    if (!mmuIsOn(mmu) || ramSize < physicalOffset + imageSize) return false;

    // A guest-initiated reset can reload the original interpreter over our patch.
    // Do not advertise a stale bridge after that reload.
    if (IsPacePatched()) {
        const uint32_t offset = pacePatch->enterPace - virtualBase;
        const auto mapping = mmuTranslate(mmu, pacePatch->enterPace, true, false);
        if (!MMU_TRANSLATE_RESULT_OK(mapping) ||
            MMU_TRANSLATE_RESULT_PA(mapping) != RAM_BASE + physicalOffset + offset)
            return false;
        if (offset <= imageSize - 12) {
            const auto* entry = reinterpret_cast<const uint32_t*>(
                bufferMemory.buffer + physicalOffset + offset);
            if (entry[0] == INSTR_PACE_ENTER && entry[1] == INSTR_PACE_RESUME &&
                entry[2] == INSTR_PACE_RETURN_FROM_CALLOUT)
                return true;
        }
        *pacePatch = {};
    }

    for (uint32_t offset = 0; offset < imageSize; offset += 1024) {
        const auto mapping = mmuTranslate(mmu, virtualBase + offset, true, false);
        if (!MMU_TRANSLATE_RESULT_OK(mapping) ||
            MMU_TRANSLATE_RESULT_PA(mapping) != RAM_BASE + physicalOffset + offset)
            return false;
    }

    pacePatchInit(pacePatch, virtualBase, bufferMemory.buffer + physicalOffset, imageSize);
    if (!IsPacePatched()) return false;

    memoryBufferMarkRangeDirty(&bufferMemory, physicalOffset, imageSize);
    cpuInvalidateCodeCache(cpu);
    return true;
}


bool SocPXA::RunToPaceSyscall(uint16_t syscall, uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (treoPace) return treoPace->RunToSyscall(syscall, maxCycles, cyclesPerSecond);
    return SocGeneric<SocPXA>::RunToPaceSyscall(syscall, maxCycles, cyclesPerSecond);
}

bool SocPXA::ExecuteInjected(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (treoPace) return treoPace->Execute(maxCycles, cyclesPerSecond);
    return SocGeneric<SocPXA>::ExecuteInjected(maxCycles, cyclesPerSecond);
}

// Read from the RAM window itself, since the patch record is cleared on load and on an OS reload
// while the hooks may still be there. One pass over 16 MiB, at save only.
bool SocPXA::PaceHooksInRam() {
    constexpr uint32_t physicalOffset = 0x00200000;
    constexpr uint32_t imageSize = 0x01000000;
    if (!deviceTypeIsPalmTxBoard5(GetDeviceType()) || ramSize < physicalOffset + imageSize) return false;
    const uint8_t* image = bufferMemory.buffer + physicalOffset;
    for (uint32_t offset = 0; offset < imageSize; offset += 4) {
        uint32_t word;
        memcpy(&word, image + offset, sizeof(word));
        if (word == INSTR_PACE_DISPATCH) return true;
    }
    return false;
}

bool SocPXA::EnableFastAudio() {
    const auto type=GetDeviceType();
    if ((type != DeviceType5::deviceTypeTX && type != DeviceType5::deviceTypeE2 &&
         type != DeviceType5::deviceTypeZire72 && type != DeviceType5::deviceTypeFrankenE2) || fastAudio) return false;
    auto start=type==deviceTypeFrankenE2?FastAudio::E3Start:
        type==deviceTypeZire72?FastAudio::Zire72Start:FastAudio::ArmStartSignature{};
    const auto rom=GetRomData();
    const auto* variant=RomInfo5(rom.data,rom.size).GetFirmwareVariant();
    if(variant && variant->deviceType==type && variant->fastAudioArmStartEntry)
        start={variant->fastAudioArmStartEntry,variant->fastAudioArmStartCall,variant->fastAudioArmStartBranch};
    fastAudio = std::make_unique<FastAudio>([this](uint32_t addr, void* data, unsigned size) {
        return cpuInspectRead(cpu,addr,data,size);
    }, deviceProfileIsE2Board5(type) ? FastAudio::Driver::e2 : type==deviceTypeZire72 ? FastAudio::Driver::zire72 : FastAudio::Driver::tx,start);
    fastAudio->SetQueue(audioQueue);
    // ARM Sound Managers preview at the HAL write only.
    const bool early=!start.entry;
    fastAudio->SetEarlyPlayback(early);
    if(PowerSleeping())fastAudio->Sleep();
    auto observer=[](ArmCpu* cpu,void* context,uint32_t pc,uint32_t from) {
        auto* self=static_cast<SocPXA*>(context);
        if(self->GetCpu()==cpu && self->fastAudio)
            {self->fastAudio->EarlyTransition(cpuGetRegisters(cpu),pc,from,self->GetTime(),self->pcmEnabled);
            self->fastAudio->ValidateEarly(self->GetTime());self->UpdateFastAudioRoute();}
    };
    const bool e2=type==deviceTypeE2;
    if(early)cpuSetEarlyAudioHook(cpu,observer,this,e2?0x20072c7c:0x20057cd4,e2?0x200665c0:0x2004b618);
    auto hook = [](void* ctx, uint32_t trap, uint32_t* regs) {
        auto soc = static_cast<SocPXA*>(ctx);
        if(trap==0x4324)soc->fastAudio->ControlHead(regs,soc->GetTime(),patchDispatchCanTrackTail(soc->patchDispatch));
        const bool suppress=soc->fastAudio->ObserveHal(trap,regs,soc->GetTime());
        soc->fastAudio->ValidateEarly(soc->GetTime());
        soc->fastAudio->Handle(trap,regs,soc->GetTime(),soc->pcmEnabled,suppress);
        soc->fastAudio->TryEarly(soc->GetTime(),soc->pcmEnabled);
        soc->UpdateFastAudioRoute();
        return true;
    };
    auto tail=[](void* ctx,uint32_t,const uint32_t* before,uint32_t* regs) {
        auto* soc=static_cast<SocPXA*>(ctx);
        soc->fastAudio->ControlTail(before,regs,soc->GetTime());
        soc->fastAudio->TryEarly(soc->GetTime(),soc->pcmEnabled);
        soc->UpdateFastAudioRoute();
    };
    for (auto trap : {0x4314u,0x4318u,0x4320u})
        patchDispatchAddPatch(patchDispatch,trap,hook,nullptr,this);
    patchDispatchAddPatch(patchDispatch,0x4324,hook,tail,this);
    return true;
}
void SocPXA::SetFastAudioPeriod(uint32_t frames) {
    if (fastAudio) fastAudio->SetPeriod(frames);
}

void SocPXA::NotifyFastAudioUnderrun() {
    if (!fastAudio) return;
    fastAudio->NotifyUnderrun(GetTime());
    UpdateFastAudioRoute();
}

void SocPXA::UpdateFastAudioRoute() {
    const bool bypass = fastAudio && fastAudio->Bypass();
    if (bypass == fastAudioRouted) return;
    fastAudioRouted = bypass;
    OnSetAudioQueue(audioQueue);
    UpdateSchedulePcm();
    cpuSetSlowPath(cpu,SLOW_PATH_REASON_RESCHEDULE);
}

void SocPXA::RefreshIrMode(void* context) {
    auto& soc=*static_cast<SocPXA*>(context);
    if (soc.dev) deviceBluetoothPinsChanged(soc.dev);
    if (!soc.usbHostPaused && !soc.irReplacementDepth && soc.irHostHooks.modeChanged)
        soc.irHostHooks.modeChanged(soc.irHostHooks.context);
    if (!soc.usbHostPaused && !soc.irReplacementDepth && soc.serialHostHooks.modeChanged)
        soc.serialHostHooks.modeChanged(soc.serialHostHooks.context);
}

void SocPXA::RefreshIrConfiguration(void* context) {
    RefreshIrMode(context);
    auto& soc=*static_cast<SocPXA*>(context);
    if (soc.restoringPowerState || soc.irReplacementDepth) return;
    if ((deviceTypeIsZaurusNand5(soc.GetDeviceType()) || soc.a300Board) && soc.irHostHooks.pending && soc.IrPowerEnabled())
        pxaUartKick(soc.irUart);
    if (deviceTypeIsClieTg5(soc.GetDeviceType()) && soc.irKeyboard.Pending() && soc.IrPowerEnabled())
        RescheduleCB(&soc,RESCHEDULE_TASK_UART);
}

bool SocPXA::IrPowerEnabled() {
    // Active-high transceiver shutdown: Linux palmte2.h, mach/palmtx.h, palmz72.h.
    // An input/alternate-function pin has not explicitly powered this link on.
    const auto type=GetDeviceType();
    if (tosaBoard)
        return !PowerSleeping() && (pxaPwrClkClockMask(pwrClk) & (1u << 5)) &&
               (tosaBoard->Slots().GpioOutputs(0) & (1u << 3));
    if (deviceTypeIsClieTg5(type)) return deviceTg50IrPowerEnabled(dev);
    if (a300Board) {
        constexpr uint32_t stUartClock = 1u << 5;
        return !PowerSleeping() && (pxaPwrClkClockMask(pwrClk) & stUartClock) &&
               pxaGpioAlternateFunction(gpio, 46) == 2 && pxaGpioAlternateFunction(gpio, 47) == 1;
    }
    // The T3's driver only moves GPIO46 and 47 to STUART.
    if (deviceTypeIsPxaTreo5(type) || type == deviceTypeH4350 || type == deviceTypeAximX51v ||
        type == deviceTypePalmTungstenT3) {
        constexpr uint32_t stUartClock = 1u << 5;
        return !PowerSleeping() && (pxaPwrClkClockMask(pwrClk) & stUartClock);
    }
    constexpr uint32_t stUartClock = 1u << 5;
    if (deviceTypeIsPoodle5(type)) {
        return !PowerSleeping() && (pxaPwrClkClockMask(pwrClk) & stUartClock) &&
               zaurus::poodle::irEnabled(gpio);
    }
    if (deviceTypeIsZaurus5(type)) {
        const bool powered = deviceTypeIsCorgi5(type)
            ? pxaGpioGetState(gpio, corgiIrShutdown) == PxaGpioStateLow : deviceSpitzIrPowerEnabled(dev);
        return !PowerSleeping() && (pxaPwrClkClockMask(pwrClk) & stUartClock) && powered;
    }
    // The Zire 31 Serial driver enables sir0 by clearing GPIO57.
    const unsigned shutdown = type == deviceTypeZire31 ? 57 : type == deviceTypeZire72 || type == deviceTypePalmTungstenT5 ? 49 :
                              type == deviceTypeTX ? 40 : type == deviceTypePalmTungstenC ? 45 :
                              type == deviceTypePalmLifeDrive ? 108 : 48;
    return pxaGpioGetState(gpio, shutdown) == PxaGpioStateLow;
}

bool SocPXA::SerialEnabled() {
    if (tosaBoard)
        return !HostIoPaused() && !irReplacementDepth && !PowerSleeping() &&
               pxaUartPlainEnabled(ffUart);
    // Stock Serial Manager uses STUART in plain mode for the Treo's RS232 connection.
    if (deviceTypeIsPxaTreo5(GetDeviceType()))
        return !HostIoPaused() && !irReplacementDepth && !PowerSleeping() && pxaUartPlainEnabled(stUart);
    // Original Sony wired driver selects ISR0 and drives the GPIO27 mux high.
    return deviceTypeIsClieTg5(GetDeviceType()) && !HostIoPaused() && !irReplacementDepth &&
        !PowerSleeping() && !irKeyboard.Attached() && !irKeyboard.Pending() && pxaUartPlainEnabled(ffUart) &&
        pxaGpioGetState(gpio,27)==PxaGpioStateHigh;
}

void SocPXA::SetH4350SerialCableAttached(bool attached) {
    // serial32.dll reads GPLR0 bit 13 before asking the shell to connect.
    constexpr unsigned cablePin = 13;
    if (pxaGpioInputLevel(gpio, cablePin) != attached) pxaGpioSetState(gpio, cablePin, attached);
}

SerialHostRoute SocPXA::GetSerialRoute() {
    if (tosaBoard) return {this,
        [](void* p, const SerialHostHooks* hooks) { return static_cast<SocPXA*>(p)->SetSerialHostHooks(hooks); },
        [](void* p) { return static_cast<SocPXA*>(p)->SerialEnabled(); },
        [](void* p) {
            auto& soc = *static_cast<SocPXA*>(p);
            return soc.HostIoPaused() || soc.irReplacementDepth || soc.PowerSleeping();
        },
        [](void* p) { return !static_cast<SocPXA*>(p)->serialHostHooks.context; }};
    if (!deviceTypeIsClieTg5(GetDeviceType()) && !deviceTypeIsPxaTreo5(GetDeviceType())) return {};
    return {this,[](void* p,const SerialHostHooks* h){return static_cast<SocPXA*>(p)->SetSerialHostHooks(h);},
        [](void* p){return static_cast<SocPXA*>(p)->SerialEnabled();},
        [](void* p){auto* s=static_cast<SocPXA*>(p);return s->HostIoPaused() || s->irReplacementDepth!=0 || s->PowerSleeping();},
        [](void* p){auto* s=static_cast<SocPXA*>(p);return !s->KeyboardAttached() && !s->irKeyboard.Pending() && !s->IrHostAttached() && !s->gamepad.Attached();}};
}
bool SocPXA::SetSerialHostHooks(const SerialHostHooks* hooks) {
    if (tosaBoard) {
        if (hooks && (!hooks->context || !hooks->read || !hooks->write || !hooks->pending ||
                      !hooks->replaced || !hooks->modeChanged || serialHostHooks.context)) return false;
        serialHostHooks = hooks ? *hooks : SerialHostHooks{};
        return true;
    }
    // The game controller holds the line until it's detached.
    if (serialHostHooks.context == this) return false;
    if (hooks && ((!deviceTypeIsClieTg5(GetDeviceType()) && !deviceTypeIsPxaTreo5(GetDeviceType())) ||
        !hooks->context || !hooks->read || !hooks->write ||
        !hooks->pending || !hooks->replaced || !hooks->modeChanged || serialHostHooks.context ||
        irHostHooks.context || irKeyboard.Attached() || irKeyboard.Pending() || !pxaUartIrState(irUart).idle)) return false;
    serialHostHooks=hooks?*hooks:SerialHostHooks{};
    return true;
}

bool SocPXA::GamepadSupported() const { return const_cast<SocPXA*>(this)->GetDeviceType() == deviceTypeTG50; }

bool SocPXA::GamepadPortReady() { return SerialEnabled() && pxaUartReceiverEnabled(ffUart); }

void SocPXA::SyncGamepadLine() {
    // GPIO3 is the connector's HotSync line, active low, held high with nothing on it.
    const bool low = gamepad.LineLow();
    if (low == gamepadLineLow) return;
    gamepadLineLow = low;
    pxaGpioSetState(gpio, 3, !low);
}

void SocPXA::InstallGamepadHooks() {
    serialHostHooks = {this,
        [](void* p) -> uint_fast16_t { auto* s = static_cast<SocPXA*>(p); return s->gamepad.Read(s->GetTime()); },
        // Runs inside the UART batch, which keeps going while Pending() holds.
        [](uint_fast16_t value, void* p) { auto* s = static_cast<SocPXA*>(p); s->gamepad.Write(uint8_t(value), s->GetTime()); },
        [](void* p) { return static_cast<SocPXA*>(p)->gamepad.Pending(); },
        [](void* p) {
            // Sleep: the ROM's driver drops the pad on 'slp!', so it identifies again on its next press.
            auto* s = static_cast<SocPXA*>(p);
            if (s->PowerSleeping()) { s->gamepad.Forget(); s->SyncGamepadLine(); }
        },
        // The pad polls the port while it waits on it (ClieGamepad::Wake), so a mode change needs nothing.
        [](void*) {}};
}

// Host serial, infrared, the infrared keyboard or the USB cable has the connector's line.
bool SocPXA::GamepadConnectorBusy() const {
    return serialHostHooks.context || irHostHooks.context || irKeyboard.Attached() || irKeyboard.Pending() ||
           deviceTg50UsbCableAttached(dev);
}

bool SocPXA::AttachGamepad(bool attach, bool identify) {
    if (!GamepadSupported()) return false;
    if (!attach) {
        if (!gamepad.Attached()) return true;
        // Unplugged: bytes on the way are lost and the driver keeps a held key until its 30 s drop.
        gamepad.Detach();
        SyncGamepadLine();
        serialHostHooks = {};
        deviceTg50SetConnectorEmpty(dev);
        return true;
    }
    if (gamepad.Attached()) return true;
    if (GamepadConnectorBusy()) return false;
    // AUX about 78 mV (code 0x7f, >> 4 = 7): SonySys's serial-ID accessory class 0x200. The real
    // resistor isn't known; this class gets no 'A' prompt, which the pad ignores anyway.
    deviceTg50SetAccessoryAux(dev, 78);
    InstallGamepadHooks();
    gamepad.Attach(GetTime(), identify);
    SyncGamepadLine();
    RescheduleCB(this, RESCHEDULE_TASK_UART);
    return true;
}

std::string SocPXA::GamepadState() const {
    if (!GamepadSupported()) return "unavailable";
    if (!gamepad.Attached()) return GamepadConnectorBusy() ? "detached busy" : "detached";
    static const char* phases[] = {"waiting", "plugging", "identifying", "identified"};
    return std::string("attached ") + phases[int(gamepad.GetPhase())] + (gamepad.HoldOn() ? " hold" : "") +
           " ids=" + std::to_string(gamepad.IdsSent()) + " replies=" + std::to_string(gamepad.Replies()) +
           " sent=" + std::to_string(gamepad.BytesSent());
}

// Not while a byte is still going out. A received byte the guest hasn't read yet stays the
// guest's, whoever owns the line next.
bool SocPXA::SetIrHostHooks(const IrHostHooks* hooks) {
    if (hooks) {
        const auto* profile = deviceProfile5(GetDeviceType());
        if (!hooks->context || !hooks->read || !hooks->write || !hooks->pending || !hooks->replaced ||
            !profile || !profile->capabilities.infrared ||
            irHostHooks.context || (!tosaBoard && serialHostHooks.context) || irKeyboard.Attached() || irKeyboard.Pending() ||
            pxaUartIrState(irUart).sending) return false;
    }
    irHostHooks = hooks ? *hooks : IrHostHooks{};
    return true;
}

void SocPXA::AttachKeyboard(bool value) {
    if (value && (IrHostAttached() || serialHostHooks.context)) return;
    if (!deviceTypeIsPalmTxBoard5(GetDeviceType()) && !deviceProfileIsE2Board5(GetDeviceType()) &&
        GetDeviceType()!=DeviceType5::deviceTypeZire72 && GetDeviceType()!=deviceTypeZire31 &&
        !deviceTypeIsClieTg5(GetDeviceType())) return;
    irKeyboard.Attach(value);
    RescheduleCB(this,RESCHEDULE_TASK_UART);
}
bool SocPXA::KeyboardKey(uint8_t code,bool down) {
    const bool accepted=(deviceTypeIsPalmTxBoard5(GetDeviceType()) || deviceProfileIsE2Board5(GetDeviceType()) ||
                         GetDeviceType()==DeviceType5::deviceTypeZire72 || GetDeviceType()==deviceTypeZire31 ||
                         deviceTypeIsClieTg5(GetDeviceType())) &&
        (!down || (pxaUartIrReceiveEnabled(irUart) &&
                   (!deviceTypeIsClieTg5(GetDeviceType()) || IrPowerEnabled()))) && irKeyboard.Key(code,down);
    if (accepted) RescheduleCB(this,RESCHEDULE_TASK_UART);
    return accepted;
}
void SocPXA::ReleaseKeyboard() {
    irKeyboard.ReleaseAll();
    if (irKeyboard.Pending()) RescheduleCB(this,RESCHEDULE_TASK_UART);
}

std::string SocPXA::PhoneState() const {
    if (!treoBoard) return "unavailable";
    return std::string(treoBoard->PhoneRadioOn() ? "on" : "off") + " " +
        (treoBoard->PhoneHasSim() ? (treoBoard->PhoneSimInserted() ? "in" : "out") : "-") +
        " " + std::to_string(treoBoard->PhoneSignal());
}

bool SocPXA::SetPhonePower(bool on) {
    if (!treoBoard) return false;
    if (treoBoard->PhoneRadioOn() != on) JamKey(keyIdPower, 2600);
    return true;
}

bool SocPXA::SetPhoneSim(bool in) { return treoBoard && treoBoard->PhoneSetSim(in); }

bool SocPXA::SetPhoneSignal(unsigned value) { return treoBoard && treoBoard->PhoneSetSignal(value); }

bool SocPXA::SetTreoMessaging(std::shared_ptr<frondRadio::MessagingRouter> router,
                              std::shared_ptr<frondRadio::MmsService> mms, std::string_view number,
                              frondRadio::MessagingCapabilities capabilities) {
    if (!treoBoard || !treoNetwork || (capabilities.mms && (!router || !mms))) return false;
    if (!treoBoard->SetMessagingRouter(std::move(router), number, capabilities)) return false;
    treoNetwork->SetMmsService(capabilities.mms ? std::move(mms) : nullptr,
        frondRadio::MessagingRouter::CanonicalNumber(number));
    return true;
}

bool SocPXA::SetBluetooth(const std::string& path, std::string& error) {
    if (treoUsbBluetooth) return treoUsbBluetooth->SetBackend(path, error);
    if (!deviceSetBluetooth(dev, path, error)) return false;
    if (treoBoard) RescheduleCB(this, RESCHEDULE_TASK_UART);
    return true;
}
std::string SocPXA::BluetoothState() {
    return treoUsbBluetooth ? treoUsbBluetooth->State() : deviceBluetoothState(dev);
}
SocPXA::~SocPXA() {
    cpuDropJit(cpu);
    EjectPalmWifi();
    checkpointLifetime.reset();
    deviceStopBluetooth(dev);
    cpuSetEarlyAudioHook(cpu,nullptr,nullptr,0,0);
    deviceDestroy(dev);
    if (treoBoard || palmDocBoard || h4350Board) nandDestroy(nand);
}

void SocPXA::RestoreFastAudioRoute() {
    fastAudioRouted=fastAudio && fastAudio->Bypass();
    OnSetAudioQueue(audioQueue);
}

UsbDevicePort SocPXA::LifeDriveUsbPort() { return lifeDriveBoard->UsbPort(); }

void SocPXA::ObserveTosaTransports() {
    pxaGpioSetState(gpio, 5, true);
    // The USB jack and the SIR transceiver use separate SCOOP output banks.
    tosaBoard->Slots().ObserveOutputs([](void* context, unsigned bank) {
        auto& soc = *static_cast<SocPXA*>(context);
        if (soc.restoringPowerState || soc.irReplacementDepth) return;
        if (bank == 0) {
            RefreshIrConfiguration(context);
        } else {
            if (soc.tosaUsbCableAttached && !soc.UsbBoardListening()) pxa255UdcHostSuspend(soc.udc1);
            RefreshTransportPins(context);
        }
    }, this);
    pxaPwrClkSetClockObserver(pwrClk, this, RefreshIrConfiguration);
    pxaUartSetPacing(ffUart, true);
    pxaUartSetModeObserver(ffUart, RefreshIrConfiguration, this);
    pxaUartSetFuncs(ffUart,
        [](void* context) -> uint_fast16_t {
            auto& soc = *static_cast<SocPXA*>(context);
            const auto& hooks = soc.serialHostHooks;
            return hooks.read && soc.SerialEnabled() ? hooks.read(hooks.context) : UART_CHAR_NONE;
        },
        [](uint_fast16_t value, void* context) {
            auto& soc = *static_cast<SocPXA*>(context);
            const auto& hooks = soc.serialHostHooks;
            if (hooks.write && soc.SerialEnabled()) hooks.write(value, hooks.context);
            else if (!hooks.context) std::fputc(value & 0xff, stderr);
        },
        [](void* context) {
            auto& soc = *static_cast<SocPXA*>(context);
            const auto& hooks = soc.serialHostHooks;
            return hooks.pending && soc.SerialEnabled() && hooks.pending(hooks.context);
        }, nullptr, this);
}

bool SocPXA::UsbBoardListening() {
    if (deviceTypeIsPoodle5(GetDeviceType()))
        return zaurus::poodle::usbConnected(gpio, spitzUsbCableAttached);
    if (deviceTypeIsCorgi5(GetDeviceType()))
        return spitzUsbCableAttached && pxaGpioGetState(gpio, corgiUsbPullup) == PxaGpioStateHigh;
    if (tosaBoard) return tosaUsbCableAttached && (tosaBoard->Slots().GpioOutputs(1) & (1u << 4));
    if (x51vBoard) return x51vBoard->UsbPullupEnabled();
    // The stock A300 USB board driver drives GPIO50 low to connect the D+ pull-up.
    if (a300Board) return a300UsbCableAttached && pxaGpioGetState(gpio, 50) == PxaGpioStateLow;
    // GPIO36 drives the D+ pull-up.
    if (deviceTypeIsPxaTungsten5(GetDeviceType())) return pxaGpioGetState(gpio, 36) == PxaGpioStateHigh;
    return !deviceTypeIsClieTg5(GetDeviceType()) || deviceTg50UsbListening(dev);
}

void SocPXA::RefreshTransportPins(void* context) {
    auto& soc = *static_cast<SocPXA*>(context);
    RefreshIrConfiguration(context);
    if (!soc.usbHostPaused && !soc.irReplacementDepth && soc.usbHostHooks.pinsChanged)
        soc.usbHostHooks.pinsChanged(soc.usbHostHooks.context);
}

MemoryStickController* SocPXA::GetMemoryStick(){return deviceMemoryStick(dev);}

void SocPXA::SetAudioOutputFenced(bool fenced) {
    if (!backgroundPanel || audioOutputFenced == fenced) return;
    audioOutputFenced = fenced;
    RestoreFastAudioRoute();
}
