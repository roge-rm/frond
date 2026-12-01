#include "windermere_machine.h"

#include "psion_5mx_board.h"
#include "revo_sound.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "CPCrc.h"
#include "CPU.h"
#include "MMU.h"
#include "arm710_cost.h"
#include "arm920_state.h"
#include "machine_state_archive.h"
#include "RAM.h"
#include "ROM.h"
#include "mem.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "xscale_cost.h"

namespace {
    constexpr uint32_t cs1Base = 0x10000000, csSize = 0x10000000;
    // Most clocks one interpreter call runs, so timers and interrupts are seen this often.
    constexpr uint32_t batch = 256;
    // Most clocks one Fast span runs between looks at the clocks; events end spans before this.
    constexpr uint32_t fastSpan = 1u << 22;
    // Fast charges every instruction fastClocksNum / fastClocksDen clocks, Exact's average on EPOC's boot
    // (509M busy clocks for 143.9M instructions), so Original runs about as many instructions a second as a
    // real Revo. The cost model is off in Fast; one charge for translated blocks, the lean path and the
    // interpreter keeps Fast's results the same whichever of them ran an instruction.
    constexpr uint64_t fastClocksNum = 7, fastClocksDen = 2;
    constexpr uint32_t hz512k = 512000, hz2k = 2000, hz32k = 32768;

    // EPOC 1.06's register polls the poll skip takes, each found by its read's pc and the return address
    // into the loop, and only where the ROM holds the code (CRC-32 of each range, ROM at virtual 0x50000000):
    // - 0x5000434c and 0x500043dc: EKern's wait for the BQ2018's HDQ reply (0x50004320), which polls PD7
    //   (0x5000dd4c) and INTSR's raw bits (0x5000e100) until PD7 goes low (or high), a raw bit in 0x321e
    //   changes, or r5 passes 0xf9f. With no gauge on PD7 it runs to 0xf9f passes, 45 times a minute.
    // - 0x5000c998: a wait for TC2's raw interrupt bit (0x5000e10c with r0 0x200).
    // The same TC2 wait in the Series 5mx family's EPOC 1.05: 0x50009ac8 (0x5000b41c) in the Series 5mx UK 260
    // and MC218 259 ROMs, 0x5000bac8 (0x5000d41c) in both Pro 1.05 (319) images. The Pro's OS runs from DRAM, so
    // its code is checked through the MMU each time the loop is seen (dram) rather than in the ROM at start.
    // Between events INTSR and the port pins don't change, and these passes don't store, so a pass that
    // leaves the registers (bar the counter), CPSR and the cost model's tags as it found them repeats exactly.
    struct CodeRange { uint32_t from, to, crc; };
    struct PollLoop {
        uint32_t readPc, lr;
        int counter;     // the register counting passes, -1 for none
        uint32_t limit;  // the loop leaves once the counter passes this
        CodeRange code[4];
        bool dram;       // the code is in DRAM: checked at the loop, on a machine with boot flash
    };
    constexpr PollLoop pollLoops[] = {
        {0x5000e104, 0x5000436c, 5, 0xf9f,
         {{0x5000434c, 0x5000438c, 0x0e37578d}, {0x50004454, 0x50004458, 0xcf3b69d3},
          {0x5000e100, 0x5000e10c, 0xf2570207}, {0x5000dd4c, 0x5000dd80, 0x9dae7856}}, false},
        {0x5000e104, 0x500043fc, 5, 0xf9f,
         {{0x500043dc, 0x5000441c, 0xa8384086}, {0x50004454, 0x50004458, 0xcf3b69d3},
          {0x5000e100, 0x5000e10c, 0xf2570207}, {0x5000dd4c, 0x5000dd80, 0x9dae7856}}, false},
        {0x5000e110, 0x5000c9a0, -1, 0,
         {{0x5000c998, 0x5000c9a8, 0x39c10ba7}, {0x5000e10c, 0x5000e11c, 0x029bd56c}}, false},
        {0x5000b420, 0x50009ad0, -1, 0,
         {{0x50009ac8, 0x50009ad8, 0xc6e874b8}, {0x5000b41c, 0x5000b42c, 0x029bd56c}}, false},
        {0x5000d420, 0x5000bad0, -1, 0,
         {{0x5000bac8, 0x5000bad8, 0xc6e874b8}, {0x5000d41c, 0x5000d42c, 0x029bd56c}}, true},
    };
    constexpr uint32_t epocRomVa = 0x50000000;
    // Fewest passes worth a skip.
    constexpr uint64_t pollMinPasses = 4;
    // Passes that didn't repeat before a loop is left alone until the next event.
    constexpr unsigned pollRetries = 4;

    // The Pro's v1.09 bootloader reading a CompactFlash sector into DRAM, lr the ATA data port:
    // 0x8280 LDRH r0,[lr]; STRH r0,[r2],#2; LDRH r0,[lr]; STRH r0,[r2],#2; SUBS r3,r3,#1; BHI 0x8280. A pass
    // from just after the read at 0x8280 to just after the next is 6 instructions: two stores, two reads.
    constexpr uint32_t copyReadPc = 0x8280;
    constexpr CodeRange copyCode{0x826c, 0x8298, 0x0d04feea};
    constexpr uint64_t copyPassInstructions = 6;

    // n / d, with a 64-bit division when n fits (the 128-bit one is a library call).
    inline __uint128_t div128(__uint128_t n, uint64_t d) {
        return (n >> 64) ? n / d : __uint128_t(uint64_t(n) / d);
    }

    uint64_t mulDiv(uint64_t a, uint64_t b, uint64_t c, uint64_t& rest) {
        const __uint128_t total = __uint128_t(a) * b + rest;
        if (!(total >> 64)) {
            const uint64_t t = uint64_t(total);
            rest = t % c;
            return t / c;
        }
        rest = uint64_t(total % c);
        return uint64_t(total / c);
    }
}

std::unique_ptr<WindermereMachine> WindermereMachine::create(const WindermereOptions& options, std::vector<uint8_t> rom,
                                                             bool fast, std::string& error) {
    const uint32_t chip = options.romChipBytes, chip1 = options.cs1Bytes();
    const auto validChip = [](uint32_t bytes) { return bytes && !(bytes & (bytes - 1)) && bytes <= csSize; };
    const size_t romBytes = size_t(chip) + chip1;
    if (!validChip(chip) || (!options.bootFlash && !validChip(chip1)) || rom.size() > romBytes ||
        rom.size() % 4 || rom.empty()) {
        error = "the firmware does not fit the mapped chips";
        return nullptr;
    }
    if (!options.ramBytes || (options.ramBytes & (options.ramBytes - 1)) || options.ramBytes > bankSize ||
        options.ramBytes % MEMORY_BUFFER_GRANULARITY) {
        error = "DRAM must be a power of two up to 256 MiB";
        return nullptr;
    }
    // Fast is the machine's own (setFastEngine): the CPU is made without the PXA's per-instruction JIT.
    if (!cpuSetFastEngine(false)) {
        error = "the engine could not be picked";
        return nullptr;
    }
    std::unique_ptr<WindermereMachine> m(new WindermereMachine(options));
    // A short image reads as 0xff past its end.
    m->romImage.assign(romBytes, 0xff);
    std::memcpy(m->romImage.data(), rom.data(), rom.size());
    m->romCrc = crc::CRC32(m->romImage.data(), m->romImage.size());
    m->mem = memInit();
    // uARM has no teardown for the bus or CPU, which live as long as the process, as with the other machines.
    // The bus has one ROM slot, so CS0 (the bootstrap and EKern) gets it and CS1 goes through access().
    // A write to the first copy stops the run like one to the others.
    romSetWriteHook(romInit(m->mem, 0, m->romImage.data(), chip),
                    [](void* context, uint32_t pa, uint_fast8_t size, const void* data) {
                        uint32_t value = 0;
                        if (size <= 4) std::memcpy(&value, data, size);
                        return static_cast<WindermereMachine*>(context)->refuse(pa, size, true, value, "write to ROM");
                    },
                    m.get());
    if (!memoryBufferAllocate(&m->ramMemory, options.ramBytes)) {
        error = "DRAM could not be allocated";
        return nullptr;
    }
    m->ramBuffer = m->ramMemory.buffer;
    ramSetNoFramebuffer(ramInit(m->mem, nullptr, dramBase, options.ramBytes, &m->ramMemory, true));
    // CS1, the copies past the first in CS0 and the DRAM bank, everything between and the empty banks go
    // through access(), which folds the copies and refuses the rest.
    bool mapped = true;
    if (chip < csSize) {
        mapped &= memRegionAdd(m->mem, chip, csSize - chip, access, m.get());
    }
    mapped &= memRegionAdd(m->mem, cs1Base, csSize, access, m.get());
    mapped &= memRegionAdd(m->mem, 2 * csSize, dramBase - 2 * csSize, access, m.get());
    if (options.ramBytes < bankSize)
        mapped &= memRegionAdd(m->mem, dramBase + options.ramBytes, bankSize - options.ramBytes, access, m.get());
    // The bus's regions end below 4 GiB, so the last byte stays unmapped.
    mapped &= memRegionAdd(m->mem, dramBase + bankSize, 0xffffffffu - (dramBase + bankSize), access, m.get());
    if (!mapped) {
        error = "the bus could not be mapped";
        return nullptr;
    }
    auto* patches = initPatchDispatch();
    m->cpuCore = cpuInit(0, m->mem, ARM_MEMORY_SYSTEM_MMU, false, false, -1, cpuid, 0, patches, new PacePatch{},
                         createSystemState(), ArmCpuModel::arm710t);
    if (!m->cpuCore) {
        error = "the ARM710T could not be made";
        return nullptr;
    }
    patchDispatchSetCpu(patches, m->cpuCore);
    // Fast keys code by the first copy of DRAM (leanPage folds the copies onto one buffer).
    cpuArm920SetRamMirror(m->cpuCore, dramBase, options.ramBytes, dramBase + bankSize);
    cpuSetCostModel(m->cpuCore, true, uint8_t(cost::Core::arm710t), true);
    cpuSetUndefinedHook(m->cpuCore, undefinedTaken, m.get());
    for (unsigned n = 0; n < sizeof pollLoops / sizeof pollLoops[0]; ++n) {
        bool found = !pollLoops[n].dram || options.bootFlash;
        for (const CodeRange& r : pollLoops[n].code) {
            if (!r.to || pollLoops[n].dram) continue;
            const uint32_t at = r.from - epocRomVa;
            found &= r.to - epocRomVa <= chip && crc::CRC32(m->romImage.data() + at, r.to - r.from) == r.crc;
        }
        if (found) m->pollLoopsFound |= 1u << n;
    }
    m->copyLoopFound = options.bootFlash && copyCode.to <= chip &&
                       crc::CRC32(m->romImage.data() + copyCode.from, copyCode.to - copyCode.from) == copyCode.crc;
    if (const char* skip = std::getenv("FROND_POLL_SKIP"); skip && !std::strcmp(skip, "0")) m->pollSkip = false;
    if (const char* skip = std::getenv("FROND_COPY_SKIP"); skip && !std::strcmp(skip, "0")) m->copyLoopFound = false;
    m->start();
    if (fast) m->setFastEngine(true);
    return m;
}

// The pass start a poll skip compares the next pass with.
struct WindermereMachine::PollMark {
    unsigned loop = 0;
    uint64_t serial = 0, cycles = 0, idle = 0, eventAt = 0, retired = 0;
    uint32_t regs[16]{}, cpsr = 0;
    unsigned misses = 0;
    Arm710CostState cost;
};

void WindermereMachine::setClockMultiplier(uint64_t num, uint64_t den) {
    if (!num || !den) num = den = 1;
    multiplierNum = num;
    multiplierDen = den;
    fixedHz = 0;
}

void WindermereMachine::setClockRate(uint64_t hz) {
    multiplierNum = multiplierDen = 1;
    fixedHz = hz;
}

uint64_t WindermereMachine::runHz() const {
    const uint64_t hz = soc.cpuHz();
    if (fixedHz) return std::max(fixedHz, hz);
    if (multiplierNum == multiplierDen) return hz;
    return std::max<uint64_t>(1, uint64_t(__uint128_t(hz) * multiplierNum / multiplierDen));
}

WindermereMachine::WindermereMachine(const WindermereOptions& options) : options(options) {
    if (options.series5mx)
        soc.codec.capture = [this] {
            return microphoneSample ? microphoneSample() : WinCodec::silence;
        };
    for (unsigned n = 0; n < 2; ++n)
        soc.uarts[n].sink = [this, n](uint8_t byte, uint64_t at) {
            PeerTime t(*this, at);
            if (n == 0) infraredSend(byte);
            if (n == 1) serialSend(byte);
            if (uartSink) uartSink(n, byte);
        };
    for (unsigned c = 0; c < 8; ++c) soc.ssp.channel[c] = options.adc[c];
    soc.pinsChanged = [this] { pins(); };
    soc.uarts[0].changed = [this] {
        irWasOn = !infraredOn();
        infraredChanged();
    };
    soc.keyboardRows = [this](uint8_t kscan) { return keyboardRows(kscan); };
    eeprom.load(options.eeprom);
    powerIn.battery = options.adc[revoPower::batteryChannel];
    powerIn.reference = options.adc[revoPower::referenceChannel];
}

void WindermereMachine::setPower(const revoPower::Inputs& in) {
    const bool wasLow = powerIn.batteryLow;
    powerIn = in;
    applyPower(!wasLow);
    if (!options.series5mx) gauge.setCharge(in.gaugeCounts, revoPower::chargeEfficiency);
}

// The inputs on the blocks; with rise, a battery low line that is up raises its FIQ. The line is a level: it
// stays up while the setting is 0 off mains, so a reset (rise set) latches it again.
void WindermereMachine::applyPower(bool rise) {
    soc.ssp.channel[revoPower::batteryChannel] = powerIn.battery;
    soc.ssp.channel[revoPower::referenceChannel] = powerIn.reference;
    soc.power.mains = powerIn.mains;
    uint8_t& b = soc.gpio.input[WinGpio::b];
    if (!options.series5mx) b = uint8_t(powerIn.charger ? b | 0x80 : b & ~0x80);
    if (rise && powerIn.batteryLow) soc.intc.raise(winIrq::batteryLow);
    updateLines();
}

// UART1's peer through HostInfrared. The UART polls it each byte time while enabled; bytes only pass while
// the transceiver is on.
struct WindermereMachine::InfraredPort final : HostInfraredPort {
    explicit InfraredPort(WindermereMachine& m) : m(m) {}
    WindermereMachine& m;
    SerialHostHooks hooks{};

    // A byte slot's own time while the UART is at one, else the machine's.
    uint64_t Time() override { return m.peerTimeSet ? m.peerTimeNs : m.elapsedNs; }
    bool SetHooks(const SerialHostHooks* next) override {
        WinUart& u = m.soc.uarts[0];
        if (!next) {
            hooks = {};
            u.live = nullptr;
            u.pending = nullptr;
            u.take = nullptr;
            return true;
        }
        hooks = *next;
        u.live = [this] { return m.infraredOn() && hooks.pending && hooks.read; };
        u.pending = [this](uint64_t at) {
            PeerTime t(m, at);
            return hooks.pending(hooks.context);
        };
        u.take = [this](uint8_t& byte, uint64_t at) {
            PeerTime t(m, at);
            const auto value = hooks.read(hooks.context);
            if (value & ~0xffu) return false;
            byte = uint8_t(value);
            return true;
        };
        return true;
    }
    // The transceiver's power is PC5; EPOC turns the UART off and on around a speed change.
    bool PowerEnabled() override { return m.infraredPowered(); }
    bool ReceiveEnabled() override { return m.infraredOn(); }
    HostUartMode Mode() override {
        const WinUart& u = m.soc.uarts[0];
        return {u.baud(), u.fcr & 0x6e, m.infraredOn(), m.infraredOn()};
    }
    void Kick() override {}
    bool HostIoPaused() override { return false; }
    bool Sleeping() override { return m.standby; }
    bool KeyboardAttached() override { return false; }
};

// UART2 on the dock's RS-232 for HostSerial. Euart2 (0x50083c08, 0x50083c60): RTS out is PC0 low, DTR out
// PC1 low, PC3 high powers the RS-232 driver; CTS, DSR and DCD come in on FLG bits 0-2 (WinUart). Bytes come
// in on UART2's receive slots while the host has some waiting and the guest has RTS up.
struct WindermereMachine::SerialPort final : HostUartPort {
    explicit SerialPort(WindermereMachine& m) : m(m) {}
    WindermereMachine& m;
    Read read{};
    Write write{};
    Active active{};
    Detached detached{};
    void* context{};
    uint32_t disables = 0;
    bool wasOn = false;

    WinUart& uart() const { return m.soc.uarts[1]; }
    bool Attach(Read r, Write w, Active a, Detached d, void* c) override {
        read = r;
        write = w;
        active = a;
        detached = d;
        context = c;
        wasOn = ReceiverEnabled();
        WinUart& u = uart();
        u.live = [this] { return read && ReceiverEnabled() && (!active || active(context)); };
        u.pending = [this](uint64_t at) {
            PeerTime t(m, at);
            return WantsInput() && (!active || active(context));
        };
        u.take = [this](uint8_t& byte, uint64_t at) {
            PeerTime t(m, at);
            const auto value = read(context);
            if (value & ~0xffu) return false;
            byte = uint8_t(value);
            return true;
        };
        return true;
    }
    // The host lets go: the cable is out, so the lines drop.
    void Detach() override {
        Release();
        m.setSerialInputs(0);
    }
    // A reset or a load made a new machine: the host attaches again. Its lines stay as they were, so the guest
    // sees no change it didn't save.
    void Replaced() {
        if (!context) return;
        const auto notify = detached;
        void* const host = context;
        Release();
        if (notify) notify(host);
    }
    void Release() {
        read = nullptr;
        write = nullptr;
        active = nullptr;
        detached = nullptr;
        context = nullptr;
        WinUart& u = uart();
        u.live = nullptr;
        u.pending = nullptr;
        u.take = nullptr;
    }
    bool SetInputs(uint8_t asserted) override {
        m.setSerialInputs(asserted);
        return true;
    }
    bool WantsInput() const override { return ReceiverEnabled() && m.serialRts() && uart().rxCount < uart().fifoDepth(); }
    bool ReceiverEnabled() const override { return uart().enabled() && m.serialPowered(); }
    uint32_t DisableCount() const override {
        auto& self = const_cast<SerialPort&>(*this);
        const bool on = ReceiverEnabled();
        if (self.wasOn && !on) ++self.disables;
        self.wasOn = on;
        return disables;
    }
    void Kick() override {}
    HostUartMode Mode() const override {
        const WinUart& u = uart();
        return {u.baud(), u.fcr & 0x6e, ReceiverEnabled(), ReceiverEnabled()};
    }
    // DTR reaches the cable only with the RS-232 driver on.
    bool ModemSide(uint64_t& nowNs, bool& dtr) const override {
        nowNs = m.uartTimeNs();
        dtr = m.serialPowered() && m.serialDtr();
        return true;
    }
    bool DtrEdges(uint32_t& drops, uint32_t& rises) const override {
        drops = m.dtrDrops;
        rises = m.dtrRises;
        return true;
    }
};

HostUartPort* WindermereMachine::serialPort() {
    if (!dockPort) dockPort = std::make_unique<SerialPort>(*this);
    return dockPort.get();
}

bool WindermereMachine::serialPowered() const {
    return soc.gpio.output(WinGpio::c, 3) && (soc.gpio.data[WinGpio::c] & 0x08);
}

bool WindermereMachine::serialRts() const {
    return soc.gpio.output(WinGpio::c, 0) && !(soc.gpio.data[WinGpio::c] & 0x01);
}

bool WindermereMachine::serialDtr() const {
    return soc.gpio.output(WinGpio::c, 1) && !(soc.gpio.data[WinGpio::c] & 0x02);
}

void WindermereMachine::setSerialInputs(uint8_t asserted) {
    serialInputs = asserted;
    soc.uarts[1].setModemInputs((asserted & hostUartCts ? 0 : 1) | (asserted & hostUartDsr ? 2 : 0) |
                                (asserted & hostUartDcd ? 0 : 4));
    soc.uartLines();
    updateLines();
}

void WindermereMachine::serialSend(uint8_t byte) {
    if (dockPort && dockPort->write && serialPowered()) dockPort->write(byte, dockPort->context);
}

void WindermereMachine::serialReplaced() {
    if (dockPort) dockPort->Replaced();
}

uint64_t WindermereMachine::uartTimeNs() const { return peerTimeSet ? peerTimeNs : elapsedNs; }

HostInfraredPort* WindermereMachine::infraredPort() {
    if (!irPort) irPort = std::make_unique<InfraredPort>(*this);
    return irPort.get();
}

bool WindermereMachine::infraredPowered() const {
    return soc.gpio.output(WinGpio::c, 5) && (soc.gpio.data[WinGpio::c] & 0x20);
}

bool WindermereMachine::infraredOn() const {
    const WinUart& u = soc.uarts[0];
    return u.enabled() && u.sir() && infraredPowered();
}

void WindermereMachine::infraredSend(uint8_t byte) {
    if (irPort && irPort->hooks.write && infraredOn()) irPort->hooks.write(byte, irPort->hooks.context);
}

// The transceiver went on or off, or UART1's mode changed: the peer looks again.
void WindermereMachine::infraredChanged() {
    const bool on = infraredOn();
    if (on == irWasOn) return;
    irWasOn = on;
    if (irPort && irPort->hooks.modeChanged) irPort->hooks.modeChanged(irPort->hooks.context);
}

void WindermereMachine::infraredReplaced() {
    irWasOn = infraredOn();
    if (irPort && irPort->hooks.replaced) irPort->hooks.replaced(irPort->hooks.context);
}

WindermereMachine::~WindermereMachine() {
    cpuDropJit(cpuCore);
    if (ramMemory.buffer) memoryBufferRelease(&ramMemory);
}

// Guest time and the clock counts carry on through a reset; they start at 0 with the machine.
void WindermereMachine::boot(bool cold) {
    soc.reset(options.rtcStart);
    etna.reset();
    if (cold) {
        soc.power.flags |= WinPower::coldStart;
        soc.rtc.keepNextSet = options.keepClockOnColdStart;
    } else if (options.bootFlash) {
        soc.power.flags |= WinPower::warmStart;
    }
    for (unsigned p = 0; p < WinGpio::count; ++p) soc.gpio.input[p] = options.pinLevels[p];
    applyCase();
    for (unsigned c = 0; c < 8; ++c) soc.ssp.channel[c] = options.adc[c];
    applyPower(true);
    eeprom.resetPins();
    pins();
    cpuReset(cpuCore, 0);
    // Translated and decoded code goes: a hard reset has cleared DRAM behind the CPU's back.
    if (fastOn) {
        cpuDropTranslatedCode(cpuCore);
        cpuArm920LeanReset(cpuCore);
    }
    if (irqLine) cpuIrq(cpuCore, false, false);
    if (fiqLine) cpuIrq(cpuCore, true, false);
    irqLine = fiqLine = halt = standby = false;
    // Keys held and the pen stay where they are across a reset. On held through it is only the pin's level:
    // no press was seen, so WUON and EINT2 stay clear.
    soc.power.wakeLevel = wakeKeyDown();
    if (pen) {
        soc.ssp.channel[revoBoard::touchXChannel] = touchRaw[0];
        soc.ssp.channel[revoBoard::touchYChannel] = touchRaw[1];
        soc.intc.raise(winIrq::eint3);
    }
    stopped = {};
    undefinedPending = false;
    pollHit = 0;
    pollQuietUntil = 0;
    pollMark.reset();
    copyHit = false;
    copyQuietUntil = 0;
    copyMark.reset();
    soc.timeNs = elapsedNs;
    infraredReplaced();
    serialReplaced();
    // The lines are as the host left them; a reset has no change to latch.
    setSerialInputs(serialInputs);
    soc.uarts[1].modemChanged = false;
    if (options.series5mx) updateEtnaLines();
    soc.uartLines();
    updateLines();
}

void WindermereMachine::softReset() {
    const uint32_t seconds = soc.rtc.seconds, sub = soc.rtc.sub;
    boot(false);
    soc.rtc.seconds = seconds;
    soc.rtc.sub = sub;
}

void WindermereMachine::hardReset(uint32_t rtcSeconds) {
    std::memset(ramBuffer, 0, options.ramBytes);
    options.rtcStart = rtcSeconds;
    start();
}

void WindermereMachine::forwardClock(uint64_t seconds) {
    const uint32_t untilMatch = soc.rtc.match - soc.rtc.seconds;
    // A saved machine's RTC can pass its match while the session is closed.
    soc.rtc.seconds = uint32_t(soc.rtc.seconds + seconds);
    if (soc.rtc.halvesSet) soc.rtc.keptSeconds = uint32_t(soc.rtc.keptSeconds + seconds);
    if (seconds >= (untilMatch ? uint64_t(untilMatch) : (uint64_t(1) << 32))) {
        soc.intc.raise(winIrq::rtcMatch);
        updateLines();
    }
}

uint32_t WindermereMachine::pc() const { return cpuGetRegisters(cpuCore)[15]; }

std::vector<uint32_t> WindermereMachine::recentPcs() const {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < history.size(); ++i) out.push_back(history[(historyNext + i) % history.size()]);
    return out;
}

bool WindermereMachine::readDram(uint32_t address, void* data, size_t n) const {
    if (address < dramBase || address - dramBase >= bankSize || n > options.ramBytes) return false;
    auto* out = static_cast<uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) out[i] = ramBuffer[(address - dramBase + i) & (options.ramBytes - 1)];
    return true;
}

bool WindermereMachine::writeDram(uint32_t address, const void* data, size_t n) {
    if (address < dramBase || address - dramBase >= bankSize || n > options.ramBytes) return false;
    auto* in = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) ramBuffer[(address - dramBase + i) & (options.ramBytes - 1)] = in[i];
    // Fast: drops translated code the write lands on, as a CPU store does.
    if (fastOn && n) {
        const uint32_t at = (address - dramBase) & (options.ramBytes - 1);
        const size_t first = std::min<size_t>(n, options.ramBytes - at);
        cpuArm920LeanStoredBytes(cpuCore, dramBase + at, uint32_t(first));
        if (first < n) cpuArm920LeanStoredBytes(cpuCore, dramBase, uint32_t(n - first));
    }
    return true;
}

bool WindermereMachine::englishProKeyboard() const {
    if (!options.bootFlash) return false;
    const auto word = [this](uint32_t offset) {
        uint32_t value = 0;
        readDram(dramBase + offset, &value, sizeof(value));
        return value;
    };
    // The stock loader writes the handoff word at +8 after either CF or serial recovery.
    // Build 319's English patch has an 11 MiB logical ROM, where the German image has 16 MiB.
    return word(0x08) == 0xabbadaba && word(0x80) == 0x013f0501 && word(0x84) == 0x4fcbb000 &&
           word(0x90) == 0x00b00000;
}

bool WindermereMachine::screenGrey(std::vector<uint8_t>& grey, unsigned& width, unsigned& height) const {
    WinFrame frame;
    if (!screen(frame)) return false;
    const unsigned c = contrast();
    width = frame.width;
    height = frame.height;
    grey.resize(frame.level.size());
    for (size_t i = 0; i < grey.size(); ++i) grey[i] = revoBoard::shade(frame.level[i], c);
    return true;
}

unsigned WindermereMachine::contrast() const {
    const int c = int(revoBoard::contrast(soc.gpio.data[WinGpio::b], soc.gpio.data[WinGpio::d])) + userContrast;
    return unsigned(c < 0 ? 0 : c > 31 ? 31 : c);
}

bool WindermereMachine::backlightOn() const {
    return options.series5mx && !standby && soc.lcd.on() && soc.gpio.output(WinGpio::c, 4) &&
           soc.gpio.pin(WinGpio::c, 4);
}

bool WindermereMachine::recorderLightOn() const {
    return options.series5mx && soc.gpio.output(WinGpio::d, 4) && soc.gpio.pin(WinGpio::d, 4);
}

uint32_t WindermereMachine::codecGain() const {
    const auto& gpio = soc.gpio;
    if (!options.series5mx) return revoSound::codecGain(gpio);
    if ((gpio.driven(WinGpio::d) & gpio.data[WinGpio::d] & 3) != 3) return 0;
    // VOLO and VOL1 are in the ETNA port rather than Windermere port E.
    return (4u - (etna.port & 3u)) * 16384;
}

void WindermereMachine::setKey(unsigned column, unsigned row, bool down) {
    if (column >= 8 || row >= 7) return;
    if (down) matrix[column] |= uint8_t(1u << row);
    else matrix[column] &= uint8_t(~(1u << row));
    const bool wake = wakeKeyDown();
    if (wake != soc.power.wakeLevel) {
        soc.wakePin(wake);
        // The 5mx standby path masks EINT2. The wake pin still starts the core.
        if (options.series5mx && wake) standby = false;
        updateLines();
    }
}

bool WindermereMachine::wakeKeyDown() const {
    return keyDown(revoBoard::onColumn, revoBoard::onRow) ||
           (options.series5mx && (keyDown(0, 6) || keyDown(1, 6) || keyDown(7, 5)));
}

void WindermereMachine::applyCase() {
    auto& pins = soc.gpio.input[WinGpio::b];
    // ECust reads PB6 high for a closed case. EPOC polls it for automatic switch-off.
    pins = uint8_t(lidOpen ? pins & ~0x40 : pins | 0x40);
}

void WindermereMachine::setCaseOpen(bool open) {
    if (open == lidOpen) return;
    lidOpen = open;
    applyCase();
    // ECust drives PB6 high before standby when opening the case should wake the machine.
    if (open && standby && soc.gpio.output(WinGpio::b, 6) && soc.gpio.pin(WinGpio::b, 6)) {
        soc.wakePin(true);
        soc.wakePin(wakeKeyDown());
        standby = false;
        updateLines();
    }
}

// Port A while KSCAN drives the columns: 0 all high, 8 + n column n alone; 1 (all low) and 2 (none) give
// no rows.
uint8_t WindermereMachine::keyboardRows(uint8_t kscan) const {
    uint8_t rows = 0;
    if (kscan == 0)
        for (uint8_t m : matrix) rows |= m;
    else if (kscan >= 8)
        rows = matrix[kscan - 8];
    return rows & 0x7f;
}

void WindermereMachine::setPen(bool down, int x, int y) {
    const bool pressed = down && !pen;
    pen = down;
    if (down) {
        if (options.series5mx) psion5mxBoard::touchReading(x, y, touchRaw[0], touchRaw[1]);
        else revoBoard::touchReading(x, y, touchRaw[0], touchRaw[1]);
        soc.ssp.channel[revoBoard::touchXChannel] = touchRaw[0];
        soc.ssp.channel[revoBoard::touchYChannel] = touchRaw[1];
        // The 5mx ADC's power-down mode enables PENIRQ only with PD1 and PD0 clear.
        const bool penWake = (soc.ssp.lastCommand & 3) == 0;
        if (!options.series5mx || !standby || penWake) soc.intc.raise(winIrq::eint3);
        if (options.series5mx && pressed && penWake) standby = false;
    } else {
        soc.intc.clear(winIrq::eint3);
    }
    updateLines();
}

bool WindermereMachine::insertCompactFlash(bool writeProtected) {
    if (!options.series5mx || !etna.attach(writeProtected)) return false;
    soc.intc.raise(winIrq::mediaChange);
    updateEtnaLines();
    return true;
}

void WindermereMachine::ejectCompactFlash() {
    if (!compactFlashInserted()) return;
    etna.detach();
    soc.intc.raise(winIrq::mediaChange);
    updateEtnaLines();
}

void WindermereMachine::setCompactFlashWriteProtect(bool locked) {
    if (!compactFlashInserted()) return;
    etna.setWriteProtected(locked);
    updateEtnaLines();
}

void WindermereMachine::updateEtnaLines() {
    auto& input = soc.gpio.input[WinGpio::d];
    input = uint8_t((input & ~0x80u) | (etna.present() ? 0x80u : 0));
    // Stock 5mx binds ETNA's child interrupts under IrqExt1. MCEOI acknowledges the separate door edge.
    if (etna.interrupt()) soc.intc.raise(winIrq::eint1);
    else soc.intc.clear(winIrq::eint1);
    updateLines();
}

bool WindermereMachine::screen(WinFrame& out) const {
    return winLcdDecode(soc.lcd, [this](uint32_t pa, void* d, size_t n) { return readDram(pa, d, n); }, out);
}

// An undefined instruction stops the run: EPOC's boot isn't known to use any on purpose.
void WindermereMachine::undefinedTaken(void* context, uint32_t pc, uint32_t instr) {
    auto& m = *static_cast<WindermereMachine*>(context);
    if (m.undefinedPending) return;
    m.undefinedPending = true;
    m.undefinedPc = pc;
    m.undefinedInstr = instr;
}

bool WindermereMachine::refuse(uint32_t address, unsigned size, bool write, uint32_t value, const std::string& text) {
    if (stopped.stop == WinStop::running || stopped.stop == WinStop::budget) {
        stopped.stop = WinStop::refused;
        stopped.pc = cpuGetCurInstrPC(cpuCore);
        stopped.address = address;
        stopped.size = uint8_t(size);
        stopped.write = write;
        stopped.value = value;
        stopped.text = text;
    }
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    return false;
}

std::string WindermereMachine::stopText() const {
    char line[256];
    switch (stopped.stop) {
        case WinStop::running: return "running";
        case WinStop::budget: return "clock budget reached";
        case WinStop::refused:
            if (stopped.write)
                std::snprintf(line, sizeof line, "refused %u-byte write of %08x at %08x, pc %08x: ", stopped.size,
                              stopped.value, stopped.address, stopped.pc);
            else
                std::snprintf(line, sizeof line, "refused %u-byte read at %08x, pc %08x: ", stopped.size,
                              stopped.address, stopped.pc);
            return line + stopped.text;
        case WinStop::idleNoWake: return "halted with no interrupt that can come";
        case WinStop::undefined:
            std::snprintf(line, sizeof line, "undefined instruction %08x at %08x (or a form the CPU doesn't model)",
                          stopped.value, stopped.pc);
            return line;
    }
    return "?";
}

bool WindermereMachine::access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& m = *static_cast<WindermereMachine*>(context);
    // ROM copies: each chip select repeats its chip.
    if (address < 2 * csSize) {
        if (m.options.bootFlash) {
            if (!write) std::memset(data, 0xff, size);
            return true;
        }
        const bool second = address >= cs1Base;
        const uint32_t chip = second ? m.options.cs1Bytes() : m.options.romChipBytes;
        const uint32_t offset = address & (chip - 1);
        if (write) return m.refuse(address, size, write, 0, "write to ROM");
        if (offset + size > chip) return m.refuse(address, size, write, 0, "ROM access across a copy");
        const uint32_t at = (second ? m.options.romChipBytes : 0) + offset;
        std::memcpy(data, m.romImage.data() + at, size);
        return true;
    }
    // DRAM copies through the first bank.
    if (address >= dramBase && address < dramBase + bankSize) {
        const uint32_t at = address & (m.options.ramBytes - 1);
        if (at + size > m.options.ramBytes) return m.refuse(address, size, write, 0, "DRAM access across a copy");
        if (write) std::memcpy(m.ramBuffer + at, data, size);
        else std::memcpy(data, m.ramBuffer + at, size);
        return true;
    }
    // The empty banks: writes go nowhere, reads give 0. ASSUMPTION "Windermere empty DRAM bank": an empty
    // bank reads 0, which fails the bootstrap's pattern test as any value but the written one would.
    if (address >= dramBase + bankSize) {
        ++m.emptyBankAccesses;
        if (!write) std::memset(data, 0, size);
        return true;
    }
    if (address >= Windermere::base && address < Windermere::base + Windermere::size) {
        if (size != 1 && size != 2 && size != 4) return m.refuse(address, size, write, 0, "register access wider than a word");
        if (address & (size - 1)) return m.refuse(address, size, write, 0, "unaligned register access");
        uint32_t value = 0;
        if (write) std::memcpy(&value, data, size);
        if (!m.mmio(address - Windermere::base, size, write, value)) return false;
        if (!write) std::memcpy(data, &value, size);
        return true;
    }
    if (m.options.series5mx && address >= psion5mxBoard::etnaBase &&
        address < psion5mxBoard::etnaBase + psion5mxBoard::etnaSize && size <= 4) {
        uint32_t value = 0;
        if (write) std::memcpy(&value, data, size);
        if (!m.etnaAccess(address - psion5mxBoard::etnaBase, size, write, value)) return false;
        if (!write) std::memcpy(data, &value, size);
        return true;
    }
    if (m.options.series5mx && address >= PsionEtna::cardBase &&
        address < PsionEtna::cardBase + 4 * PsionEtna::windowSize && (size == 1 || size == 2 || size == 4)) {
        m.catchUp();
        cpuSetSlowPath(m.cpuCore, SLOW_PATH_REASON_RESCHEDULE);
        m.mmioSeen = true;
        // The bootloader's sector copy read: the batch ends after it, so run() can look at the pass.
        if (m.copyLoopFound && m.pollSkip && m.history.empty() && !m.mmioTrace && !write && size == 2 &&
            cpuGetCurInstrPC(m.cpuCore) == copyReadPc)
            m.copyHit = true;
        m.etna.accessCard(address - PsionEtna::cardBase, size, write, static_cast<uint8_t*>(data));
        m.updateEtnaLines();
        if (m.mmioTrace) {
            uint32_t value = 0;
            std::memcpy(&value, data, size);
            m.mmioTrace(cpuGetCurInstrPC(m.cpuCore), address, size, write, value);
        }
        return true;
    }
    uint32_t value = 0;
    if (write && size <= 4) std::memcpy(&value, data, size);
    return m.refuse(address, size, write, value, "nothing is mapped here");
}

bool WindermereMachine::etnaAccess(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    if ((size != 1 && size != 2 && size != 4) || offset >= 0x10 || (offset & (size - 1)))
        return refuse(psion5mxBoard::etnaBase + offset, size, write, value, "unmapped ETNA register");
    catchUp();
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    mmioSeen = true;
    if (write) {
        for (unsigned i = 0; i < size; ++i) etna.writeReg(offset + i, uint8_t(value >> (8 * i)));
        if (offset <= PsionEtna::portA && offset + size > PsionEtna::portA) pins();
    } else {
        value = 0;
        for (unsigned i = 0; i < size; ++i)
            value |= uint32_t(etna.readReg(offset + i, eeprom.dataOut(), options.bootFlash)) << (8 * i);
    }
    updateEtnaLines();
    if (mmioTrace) mmioTrace(cpuGetCurInstrPC(cpuCore), psion5mxBoard::etnaBase + offset, size, write, value);
    return true;
}

bool WindermereMachine::mmio(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    // The registers see the time at the instruction doing the access, and the batch ends after it, as the
    // access may have moved the next event.
    catchUp();
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    mmioSeen = true;
    soc.timeNs = elapsedNs;
    // PD7 reads the line: the gauge's level where the host lets go.
    if (!options.series5mx && offset == 0xe0c && !write) {
        uint8_t& d = soc.gpio.input[WinGpio::d];
        d = uint8_t(gauge.released(elapsedNs) ? d | 0x80 : d & ~0x80);
    }
    const uint32_t written = value;
    if (soc.access(offset, size, write, value) != WinAccess::ok) {
        char text[64];
        std::snprintf(text, sizeof text, "Windermere register %03x isn't modelled", offset);
        return refuse(Windermere::base + offset, size, write, written, text);
    }
    if (mmioTrace) mmioTrace(cpuGetCurInstrPC(cpuCore), Windermere::base + offset, size, write, value);
    // INTSR's raw bits read by a poll loop: the batch ends after it, so run() can look at the pass.
    if (offset == 0x504 && !write && pollLoopsFound && pollSkip && history.empty()) {
        const uint32_t pc = cpuGetCurInstrPC(cpuCore), lr = cpuGetRegisters(cpuCore)[14];
        for (unsigned n = 0; n < sizeof pollLoops / sizeof pollLoops[0]; ++n)
            if ((pollLoopsFound >> n & 1) && pollLoops[n].readPc == pc && pollLoops[n].lr == lr) pollHit = n + 1;
    }
    if (options.series5mx && write && (offset == 0xe04 || offset == 0xe14)) updateEtnaLines();
    else updateLines();
    return true;
}

// The board's pins after a GPIO change: the EEPROM on PB0 (CS), PB1 (clock), PE2 (data in), PE3 (data out),
// and the gauge on PD7, which the host pulls low where it drives the pin with a 0.
void WindermereMachine::pins() {
    if (options.series5mx) {
        const auto& g = soc.gpio;
        eeprom.pins(g.pin(WinGpio::b, 0), g.pin(WinGpio::b, 1), true, (etna.port & 4) != 0);
        etna.setPowerDisabled(g.output(WinGpio::b, 7) && (g.data[WinGpio::b] & 0x80));
    } else {
        revoEepromPins(soc, eeprom);
        gauge.setRate(soc.cpuHz(), runHz());
        gauge.host(soc.gpio.output(WinGpio::d, 7) && !(soc.gpio.data[WinGpio::d] & 0x80), elapsedNs);
    }
    infraredChanged();
    const bool dtr = serialPowered() && serialDtr();
    if (dtr != cableDtr) {
        cableDtr = dtr;
        ++(dtr ? dtrRises : dtrDrops);
    }
}

void WindermereMachine::updateLines() {
    const bool irq = soc.intc.irq(), fiq = soc.intc.fiq();
    if (irq != irqLine) { cpuIrq(cpuCore, false, irq); irqLine = irq; }
    if (fiq != fiqLine) { cpuIrq(cpuCore, true, fiq); fiqLine = fiq; }
}

void WindermereMachine::catchUp() {
    const uint64_t done = cpuCyclesInProgress(cpuCore);
    if (done > batchAdvanced) {
        settle(done - batchAdvanced);
        batchAdvanced = done;
    }
}

// The interpreter's count: clocks in Exact, instructions in Fast (its cost model is off there).
void WindermereMachine::settle(uint64_t ran) {
    if (fastOn) chargeFast(ran);
    else advance(ran);
}

// Moves every clock domain on by clocks at the CPU clock as it is now.
void WindermereMachine::advance(uint64_t clocks) {
    const uint64_t hz = runHz();
    if (!clocks) return;
    cycleCount += clocks;
    const uint64_t ns = mulDiv(clocks, 1000000000, hz, nsRest);
    elapsedNs += ns;
    const uint64_t t512k = mulDiv(clocks, hz512k, hz, rest512k);
    const uint64_t t2k = mulDiv(clocks, hz2k, hz, rest2k);
    const uint64_t t32k = mulDiv(clocks, hz32k, hz, rest32k);
    soc.timeNs = elapsedNs;
    soc.advance(t512k, t2k, t32k);
    eeprom.advance(ns);
    revoEepromSample(soc, eeprom);
    soc.advanceUarts(elapsedNs);
    updateLines();
}

// CPU clocks to the next timer underflow, tick or second, UINT64_MAX with none due.
uint64_t WindermereMachine::cyclesToEvent() const {
    const uint64_t hz = runHz();
    uint64_t best = UINT64_MAX;
    auto consider = [&](uint64_t ticks, uint64_t domainHz, uint64_t rest) {
        if (ticks == UINT64_MAX) return;
        // Clocks c with (c * domainHz + rest) / hz >= ticks.
        const __uint128_t need = __uint128_t(ticks) * hz;
        const uint64_t c = need <= rest ? 1 : uint64_t(div128(need - rest + domainHz - 1, domainHz));
        best = std::min(best, std::max<uint64_t>(c, 1));
    };
    for (const WinTimer& t : soc.timers) {
        if (!t.enabled()) continue;
        if (t.fastClock()) consider(t.ticksToEvent(), hz512k, rest512k);
        else consider(t.ticksToEvent(), hz2k, rest2k);
    }
    consider(soc.rtc.ticksToEvent(), hz32k, rest32k);
    // The codec's next sample, which may raise its interrupt.
    consider(soc.codec.ticksToEvent(), hz512k, rest512k);
    // Host work, on the first clock that reaches hostNextNs (advance's nanoseconds and their remainder).
    if (hostNextNs != UINT64_MAX && hostService) consider(hostNextNs > elapsedNs ? hostNextNs - elapsedNs : 0, 1000000000, nsRest);
    // The gauge's next level change on PD7, so a poll on the pin sees it at its time.
    const uint64_t gaugeAt = gauge.nextChange(elapsedNs);
    if (gaugeAt != UINT64_MAX) consider(gaugeAt - elapsedNs, 1000000000, nsRest);
    // A byte finishing on a UART, or the next one due in from the infrared peer.
    for (const WinUart& u : soc.uarts) {
        const uint64_t at = u.nextEvent();
        if (at != UINT64_MAX) consider(at > elapsedNs ? at - elapsedNs : 0, 1000000000, nsRest);
    }
    return best;
}

void WindermereMachine::step(uint64_t clocks) {
    batchAdvanced = 0;
    const uint32_t ran = cpuCycleAnyKind(cpuCore, uint32_t(std::max<uint64_t>(clocks, 1)));
    const uint64_t total = ran ? ran : 1;
    settle(total - std::min(total, batchAdvanced));
    batchAdvanced = 0;
    if (undefinedPending && stopped.stop == WinStop::running) {
        stopped.stop = WinStop::undefined;
        stopped.pc = undefinedPc;
        stopped.value = undefinedInstr;
    }
    undefinedPending = false;
    if (soc.haltRequested) {
        soc.haltRequested = false;
        halt = true;
    }
    if (soc.standbyRequested) {
        soc.standbyRequested = false;
        standby = true;
    }
}

WinStop WindermereMachine::run(uint64_t clocks) {
    ++runSerial;
    if (stopped.stop == WinStop::budget) stopped.stop = WinStop::running;
    if (stopped.stop != WinStop::running) return stopped.stop;
    const uint64_t target = cycleCount + clocks;
    while (stopped.stop == WinStop::running) {
        // Host work due: before the budget check, so work due at a slice end comes before the next slice. It
        // goes on in HALT and standby too; only an interrupt it raises ends them.
        if (elapsedNs >= hostNextNs && hostService) {
            hostNextNs = UINT64_MAX;
            hostService();
            continue;
        }
        if (cycleCount >= target) {
            stopped.stop = WinStop::budget;
            break;
        }
        // HALT and standby: time goes on to the next event; any interrupt INTENS lets through ends them.
        // ASSUMPTION "Windermere standby": every clock domain runs on in standby as in HALT (EKern stops
        // TC1 and TC2 first), and the same interrupts end it.
        if (halt || standby) {
            if (soc.intc.status()) {
                halt = standby = false;
                continue;
            }
            uint64_t skip = cyclesToEvent();
            if (skip == UINT64_MAX) {
                stopped.stop = WinStop::idleNoWake;
                stopped.pc = pc();
                break;
            }
            skip = std::min(skip, target - cycleCount);
            idleCount += skip;
            advance(skip);
            continue;
        }
        const bool fast = fastOn && history.empty();
        const uint64_t n =
            history.empty() ? std::min<uint64_t>({fast ? fastSpan : batch, cyclesToEvent(), target - cycleCount}) : 1;
        if (fast) {
            runFast(n);
        } else {
            const uint32_t stepPc = pc();
            if (!history.empty()) {
                history[historyNext] = stepPc;
                historyNext = (historyNext + 1) % history.size();
            }
            step(n);
            if (!history.empty() && stepHook) stepHook(stepPc);
        }
        if (pollHit) {
            const unsigned loop = pollHit - 1;
            pollHit = 0;
            if (stopped.stop == WinStop::running && !halt && !standby) pollPass(loop, target);
        }
        if (copyHit) {
            copyHit = false;
            if (stopped.stop == WinStop::running && !halt && !standby) copyPass(target);
        }
    }
    return stopped.stop;
}

// Fast: about clocks clocks with no event due. Translated blocks run first, then the lean path, then the
// interpreter for one instruction where both refuse (register accesses, CP15 writes, aborts, interrupts, code
// not compiled yet). Neither touches the registers and no event falls inside the span, so their time is owed
// and applied in one go before an interpreter step and at the span's end (chargeFast). The span ends after a
// register access (it may have moved the next event or hit a poll loop), HALT or standby.
void WindermereMachine::runFast(uint64_t clocks) {
    const uint64_t end = cycleCount + clocks;
    const uint32_t slack = cpuArm920JitMaxUnchecked(cpuCore);
    uint32_t leanCount = UINT32_MAX;
    bool blPending = false;
    mmioSeen = false;
    // Instructions until the span's end, with nothing owed: the fewest whose charge reaches it.
    auto instructionsLeft = [&]() -> uint64_t {
        if (cycleCount >= end) return 0;
        const __uint128_t need = __uint128_t(end - cycleCount) * fastClocksDen;
        return need <= fastRest ? 1 : uint64_t(div128(need - fastRest + fastClocksNum - 1, fastClocksNum));
    };
    uint64_t left = instructionsLeft(), owed = 0;
    while (left && stopped.stop == WinStop::running && !halt && !standby) {
        // A translated run passes its budget by a block at most (slack instructions) and charges each instruction
        // at least one, so with two blocks less it ends before the span does; the lean path runs the rest exactly.
        if (leanCount == UINT32_MAX && !blPending && left > 2 * uint64_t(slack) && cpuArm920JitCanRun(cpuCore)) {
            int stop = arm920JitExit;
            uint32_t instructions = 0;
            const uint32_t budget = uint32_t(std::min<uint64_t>(left - 2 * uint64_t(slack), UINT32_MAX / 2));
            cpuArm920RunJit(cpuCore, budget, &stop, budget, &instructions);
            if (instructions) {
                jitRetiredCount += instructions;
                owed += instructions;
                left -= std::min<uint64_t>(left, instructions);
                if (stop == arm920JitBudget || stop == arm920JitHalt) continue;
            }
            // An exit is at an instruction the lean path can't run either (a register access, a fault, a CP15
            // write), so it goes straight to the step. Code not compiled yet or a run that keeps stopping straight
            // away goes to the lean path a while.
            leanCount = stop == arm920JitExit ? 0 : stop == arm920JitCold || instructions < 4 ? 512 : 1;
            continue;
        }
        if (!blPending && leanCount) {
            uint32_t blNext = ~0u, leanClocks = 0;
            uint64_t bus = 0;
            const uint32_t count = uint32_t(std::min<uint64_t>(left, leanCount));
            leanCount = UINT32_MAX;
            const uint32_t ran = cpuArm920RunLeanFor(cpuCore, UINT32_MAX / 2, count, &blNext, &bus, &leanClocks);
            if (ran) {
                leanRetiredCount += ran;
                owed += ran;
                left -= std::min<uint64_t>(left, ran);
                blPending = blNext != ~0u;
                if (ran == count) continue;
            }
            if (!left || blPending) continue;
        }
        // A BL suffix after a lean prefix, or an instruction neither the JIT nor the lean path runs: the
        // interpreter, with the same charge, at the time it runs at.
        blPending = false;
        leanCount = UINT32_MAX;
        if (owed) chargeFast(std::exchange(owed, 0));
        step(1);
        ++stepRetiredCount;
        if (mmioSeen || pollHit || copyHit) break;
        left = instructionsLeft();
    }
    if (owed) chargeFast(owed);
}

void WindermereMachine::chargeFast(uint64_t instructions) {
    uint64_t rest = fastRest;
    const uint64_t clocks = mulDiv(instructions, fastClocksNum, fastClocksDen, rest);
    fastRest = rest;
    advance(clocks);
}

bool WindermereMachine::setFastEngine(bool fast) {
    if (fast == fastOn) return true;
    cpuArm920SetLean(cpuCore, fast ? leanPage : nullptr, fast ? leanGuard : nullptr, this);
    if (fast && !cpuArm920SetJit(cpuCore, true)) {
        cpuArm920SetLean(cpuCore, nullptr, nullptr, this);
        return false;
    }
    if (!fast) cpuArm920SetJit(cpuCore, false);
    cpuArm920LeanReset(cpuCore);
    // Fast counts instructions (chargeFast); Exact has the ARM710T cost model, started afresh.
    cpuSetCostModel(cpuCore, !fast, uint8_t(cost::Core::arm710t), !fast);
    fastOn = fast;
    return true;
}

// DRAM (repeating through its bank) and both ROM chip selects (each repeating its chip, read only): plain
// memory with no time and no side effect, which Fast reads and writes from host memory. counted marks DRAM,
// whose pages can hold code that stores drop.
uint8_t* WindermereMachine::leanPage(void* context, uint32_t pa, bool write, bool* counted) {
    auto& m = *static_cast<WindermereMachine*>(context);
    *counted = false;
    if (pa >= dramBase && pa - dramBase < bankSize) {
        *counted = true;
        return m.ramBuffer + ((pa - dramBase) & (m.options.ramBytes - 1) & ~0xfffu);
    }
    if (write || pa >= 2 * csSize) return nullptr;
    if (m.options.bootFlash) return pa < m.options.romChipBytes ? m.romImage.data() + (pa & ~0xfffu) : nullptr;
    const bool second = pa >= cs1Base;
    const uint32_t chip = second ? m.options.cs1Bytes() : m.options.romChipBytes;
    return m.romImage.data() + (second ? m.options.romChipBytes : 0) + (pa & (chip - 1) & ~0xfffu);
}

// Every instruction class the lean path asks about runs there as in the interpreter.
bool WindermereMachine::leanGuard(uint32_t, const uint32_t*, uint32_t, uint32_t) { return true; }

// A poll loop's read has just run (the batch ended after it). The first time, the registers, CPSR, cost model
// and time are kept; at the next read of the same loop in the same run call, with no event between, a pass
// that took only busy clocks and left all of it as it was (the counter one on) repeats exactly up to the next
// event: those passes go at once, as their clocks, with the counter where they would leave it. The passes
// before the next event, the run's end or the counter's last two are left to the interpreter. After a skip,
// or pollRetries passes that didn't repeat, the loop runs as it is until the next event. No mark is kept or
// compared while an unmasked interrupt is due.
void WindermereMachine::pollPass(unsigned loop, uint64_t target) {
    const PollLoop& l = pollLoops[loop];
    uint32_t* r = cpuGetRegisters(cpuCore);
    if (cycleCount < pollQuietUntil || r[15] != l.readPc + 4 || !pollCodeHere(loop)) return;
    const uint32_t cpsr = cpuGetRegExternal(cpuCore, ARM_REG_NUM_CPSR);
    // An interrupt the CPU will take next, as in copyPass: a cached handler that leaves the loop's registers
    // as they were (one that masks its source leaves INTSR's raw bits as they were too) would run inside the
    // next pass and make it look like a long pass that repeats. No mark until it has been taken.
    if ((soc.intc.irq() && !(cpsr & ARM_SR_I)) || (soc.intc.fiq() && !(cpsr & ARM_SR_F))) {
        if (pollMark) pollMark->serial = 0;
        return;
    }
    const uint64_t toEvent = cyclesToEvent();
    PollMark* mark = pollMark.get();
    auto keep = [&] {
        if (!pollMark) pollMark = std::make_unique<PollMark>();
        mark = pollMark.get();
        if (!cpuArm710CostCapture(cpuCore, mark->cost)) return;
        mark->loop = loop;
        mark->serial = runSerial;
        mark->cycles = cycleCount;
        mark->retired = jitRetiredCount + leanRetiredCount + stepRetiredCount;
        mark->idle = idleCount;
        mark->eventAt = toEvent == UINT64_MAX ? UINT64_MAX : cycleCount + toEvent;
        mark->misses = 0;
        std::memcpy(mark->regs, r, sizeof mark->regs);
        mark->cpsr = cpsr;
    };
    if (!mark || mark->loop != loop || mark->serial != runSerial || mark->cycles >= cycleCount) {
        keep();
        return;
    }
    // A pass that didn't repeat (the first pass often fills cache lines) is tried again from here, a few
    // times before the loop is left to run as it is until the next event.
    auto retry = [&] {
        if (++mark->misses >= pollRetries) pollQuietUntil = toEvent == UINT64_MAX ? UINT64_MAX : cycleCount + toEvent;
        const unsigned misses = mark->misses;
        keep();
        mark->misses = misses;
    };
    const uint64_t pass = cycleCount - mark->cycles;
    if (cycleCount >= mark->eventAt || idleCount != mark->idle || cpsr != mark->cpsr || pass > 4096) return retry();
    for (unsigned i = 0; i < 15; ++i) {
        const uint32_t want = mark->regs[i] + (int(i) == l.counter ? 1u : 0u);
        if (r[i] != want) return retry();
    }
    Arm710CostState cost;
    if (!cpuArm710CostCapture(cpuCore, cost)) return retry();
    // Fast has no cost model; a pass is its instructions there.
    const uint64_t passInstructions = jitRetiredCount + leanRetiredCount + stepRetiredCount - mark->retired;
    if (fastOn ? !passInstructions || passInstructions > 4096 : false) return retry();
    const cost::Arm710Cache &a = mark->cost.cache, &b = cost.cache;
    bool drained = true;
    for (uint64_t d : a.drain) drained &= d <= mark->cost.clock;
    if (!fastOn &&
        (!drained || a.random != b.random || a.next != b.next || std::memcmp(a.tag, b.tag, sizeof a.tag)))
        return retry();
    // From here on the loop runs as it is until the next event.
    pollQuietUntil = toEvent == UINT64_MAX ? UINT64_MAX : cycleCount + toEvent;
    mark->serial = 0;
    // Passes that end before the next event and the run's end. In Fast k passes charge at most
    // (k * passInstructions * fastClocksNum + fastClocksDen - 1) / fastClocksDen clocks.
    auto fit = [&](uint64_t clocks) -> uint64_t {
        if (!fastOn) return clocks / pass;
        const __uint128_t room = __uint128_t(clocks) * fastClocksDen;
        return room < fastClocksDen ? 0 : uint64_t((room - fastClocksDen) / (__uint128_t(passInstructions) * fastClocksNum));
    };
    uint64_t passes = std::min(toEvent == UINT64_MAX ? UINT64_MAX : fit(toEvent - 1),
                               fit(target - std::min(target, cycleCount)));
    if (l.counter >= 0) {
        const uint32_t n = r[l.counter];
        if (n + 2 > l.limit) return;
        passes = std::min<uint64_t>(passes, l.limit - n - 2);
    }
    if (passes < pollMinPasses) return;
    const uint64_t before = cycleCount;
    if (fastOn) {
        chargeFast(passes * passInstructions);
    } else {
        advance(passes * pass);
        cost.clock += passes * pass;
        cpuArm710CostApply(cpuCore, cost);
    }
    const uint64_t clocks = cycleCount - before;
    if (l.counter >= 0) r[l.counter] += uint32_t(passes);
    ++pollSkipCount;
    pollSkipClockCount += clocks;
}

// A loop whose code is in DRAM (the Pro's OS) is taken only while its code is there at the virtual addresses
// it runs from; the rest were checked in the ROM at start.
bool WindermereMachine::pollCodeHere(unsigned loop) const {
    if (!pollLoops[loop].dram) return true;
    for (const CodeRange& r : pollLoops[loop].code) {
        if (!r.to) continue;
        uint8_t code[64];
        if (r.to - r.from > sizeof code || !cpuInspectRead(cpuCore, r.from, code, r.to - r.from) ||
            crc::CRC32(code, r.to - r.from) != r.crc)
            return false;
    }
    return true;
}

// The Pro bootloader's sector copy (copyReadPc): its read at 0x8280 has just run. As in pollPass, the first time the
// registers, CPSR, cost model and time are kept, and at the next read in the same run call, with no event between, a
// pass that took only busy clocks, moved r2 on 4 and r3 back 1, left the other registers (bar r0, the data) and CPSR
// as they were and the cost model's tags, random state and drained write buffer as they were repeats exactly, data
// apart. The passes up to the next event, the run's end, the loop's last two passes or the
// sector's last read then go at once: the reads take their bytes from the sector buffer as the data port gives them,
// the stores put them in DRAM, and the time is the passes' clocks. The loop's code is checked where it runs, as the MMU
// sees it.
void WindermereMachine::copyPass(uint64_t target) {
    uint32_t* r = cpuGetRegisters(cpuCore);
    if (cycleCount < copyQuietUntil || r[15] != copyReadPc + 4) return;
    const uint32_t cpsr = cpuGetRegExternal(cpuCore, ARM_REG_NUM_CPSR);
    // An interrupt the CPU will take next: its handler would run inside the next pass and, being cached and
    // leaving the registers as they were, make it look like a long pass that repeats. The event that raised it
    // can end just as the read does, so eventAt doesn't see it. No mark until it has been taken.
    if ((soc.intc.irq() && !(cpsr & ARM_SR_I)) || (soc.intc.fiq() && !(cpsr & ARM_SR_F))) {
        if (copyMark) copyMark->serial = 0;
        return;
    }
    const uint64_t toEvent = cyclesToEvent();
    PollMark* mark = copyMark.get();
    auto keep = [&] {
        if (!copyMark) copyMark = std::make_unique<PollMark>();
        mark = copyMark.get();
        if (!cpuArm710CostCapture(cpuCore, mark->cost)) return;
        mark->serial = runSerial;
        mark->cycles = cycleCount;
        mark->retired = jitRetiredCount + leanRetiredCount + stepRetiredCount;
        mark->idle = idleCount;
        mark->eventAt = toEvent == UINT64_MAX ? UINT64_MAX : cycleCount + toEvent;
        mark->misses = 0;
        std::memcpy(mark->regs, r, sizeof mark->regs);
        mark->cpsr = cpsr;
    };
    if (!mark || mark->serial != runSerial || mark->cycles >= cycleCount) {
        keep();
        return;
    }
    auto retry = [&] {
        if (++mark->misses >= pollRetries) copyQuietUntil = toEvent == UINT64_MAX ? UINT64_MAX : cycleCount + toEvent;
        const unsigned misses = mark->misses;
        keep();
        mark->misses = misses;
    };
    const uint64_t pass = cycleCount - mark->cycles;
    if (cycleCount >= mark->eventAt || idleCount != mark->idle || cpsr != mark->cpsr || pass > 4096) return retry();
    for (unsigned i = 1; i < 15; ++i) {
        const uint32_t want = mark->regs[i] + (i == 2 ? 4u : i == 3 ? ~0u : 0u);
        if (r[i] != want) return retry();
    }
    Arm710CostState cost;
    if (!cpuArm710CostCapture(cpuCore, cost)) return retry();
    const uint64_t passInstructions = jitRetiredCount + leanRetiredCount + stepRetiredCount - mark->retired;
    if (fastOn && passInstructions != copyPassInstructions) return retry();
    const cost::Arm710Cache &a = mark->cost.cache, &b = cost.cache;
    bool drained = true;
    for (uint64_t d : a.drain) drained &= d <= mark->cost.clock;
    for (uint64_t d : b.drain) drained &= d <= cost.clock;
    if (!fastOn &&
        (!drained || a.random != b.random || a.next != b.next || std::memcmp(a.tag, b.tag, sizeof a.tag)))
        return retry();
    uint8_t code[copyCode.to - copyCode.from];
    if (!cpuInspectRead(cpuCore, copyCode.from, code, sizeof code) || crc::CRC32(code, sizeof code) != copyCode.crc)
        return retry();
    mark->serial = 0;
    // Passes that end before the next event and the run's end, as in pollPass.
    auto fit = [&](uint64_t clocks) -> uint64_t {
        if (!fastOn) return clocks / pass;
        const __uint128_t room = __uint128_t(clocks) * fastClocksDen;
        return room < fastClocksDen ? 0 : uint64_t((room - fastClocksDen) / (__uint128_t(copyPassInstructions) * fastClocksNum));
    };
    uint64_t passes = std::min(toEvent == UINT64_MAX ? UINT64_MAX : fit(toEvent - 1),
                               fit(target - std::min(target, cycleCount)));
    // r3 counts the passes left with this one; the last two stay with the interpreter (BHI falls through).
    passes = std::min<uint64_t>(passes, r[3] < 2 ? 0 : r[3] - 2);
    // Each pass reads 4 bytes; the read that ends the sector (the next sector, the interrupt) stays too.
    // lr is a virtual address (the bootloader runs with the MMU on, mapped flat); the data port is where it maps.
    const MMUTranslateResult lr = mmuTranslateInspect(cpuGetMMU(cpuCore), r[14], false);
    const uint32_t port = MMU_TRANSLATE_RESULT_PA(lr) - PsionEtna::cardBase;
    const unsigned readable =
        MMU_TRANSLATE_RESULT_OK(lr) && port < 4 * PsionEtna::windowSize ? etna.cardDataReadable(port) : 0;
    passes = std::min<uint64_t>(passes, readable < 2 ? 0 : (readable - 2) / 4);
    uint32_t pa = 0;
    if (passes < pollMinPasses || !cpuInspectMapping(cpuCore, r[2], uint32_t(4 * passes), pa) || pa < dramBase ||
        pa - dramBase >= options.ramBytes || options.ramBytes - (pa - dramBase) < 4 * passes)
        return;
    // DRAM gets r0's halfword, then each byte read but the last read's, which is left in r0.
    uint8_t bytes[CfAta::sectorBytes];
    const unsigned n = unsigned(4 * passes);
    bytes[0] = uint8_t(r[0]);
    bytes[1] = uint8_t(r[0] >> 8);
    etna.accessCard(port, n, false, bytes + 2);
    updateEtnaLines();
    writeDram(pa, bytes, n);
    r[0] = uint32_t(bytes[n]) | uint32_t(bytes[n + 1]) << 8;
    r[2] += n;
    r[3] -= uint32_t(passes);
    const uint64_t before = cycleCount;
    if (fastOn) {
        chargeFast(passes * copyPassInstructions);
    } else {
        advance(passes * pass);
        cost.clock += passes * pass;
        cpuArm710CostApply(cpuCore, cost);
    }
    ++copySkipCount;
    copySkipClockCount += cycleCount - before;
}

// Machine state in machine_state_archive.h's container. Sections: identity, the CPU as cpuArm920CaptureState
// keeps it (registers, CP15 and TLB, the instruction continuation after an MMU switch), the ARM710T cost
// model, DRAM, the Windermere blocks, the EEPROM, the gauge, the machine's own inputs, counts and clock
// remainders, and the codec's FIFO. A version 7 state (before the codec section) loads with the FIFO empty.
namespace {
    constexpr uint32_t winStateRevision = 1;
    constexpr uint32_t secIdentity = stateFourcc("WINI"), secCpu = stateFourcc("CPU "), secIcache = stateFourcc("ICAC"),
                       secTlb = stateFourcc("TLB "), secCost = stateFourcc("C710"), secDram = stateFourcc("DRAM"),
                       secBlocks = stateFourcc("BLKS"), secEeprom = stateFourcc("EEPR"), secMachine = stateFourcc("MACH"),
                       secGauge = stateFourcc("BQ18"), secCodec = stateFourcc("CODC"), secEtna = stateFourcc("ETNA"),
                       secPsion5mx = stateFourcc("5MXP"), secRevoBoard = stateFourcc("REVB");
    constexpr uint64_t layoutFor(uint32_t version) {
        return stateLayoutMix(stateLayoutMix(0xcbf29ce484222325ull, 0x57494e44), version);
    }
    constexpr uint32_t oldestVersion = 7;
    constexpr uint64_t winLayout = layoutFor(WindermereMachine::stateVersion);
    // The CPU, fetch continuation and TLB sections' version, pinned for the Revo's saved sessions. When the
    // ARM920T state changes for another machine, add a reader here for the Revo's old sections first.
    constexpr uint32_t winCpuVersion = 1;
    static_assert(Arm920SavedState::stateVersion == winCpuVersion,
                  "the ARM920T saved state changed: decide how Windermere states made with version 1 still load");

    struct MachineFields {
        uint64_t counts[10]{};
        bool flags[6]{};
        uint8_t matrix[8]{};
        uint16_t touch[2]{};
        uint32_t contrast = 0;
        template <class A> void state(A& a) {
            for (auto& c : counts) a.Do64(c);
            for (auto& f : flags) a.DoBool(f);
            a.DoBuffer(matrix, sizeof matrix).DoBuffer16(touch, 2).Do32(contrast);
            bool rows = true;
            for (uint8_t m : matrix) rows &= m < 0x80;
            a.Require(rows && touch[0] < 4096 && touch[1] < 4096, "inputs");
        }
    };
}

bool WindermereMachine::saveState(std::vector<uint8_t>& out, std::string& why) {
    if (stopped.stop != WinStop::running && stopped.stop != WinStop::budget) {
        why = "the machine has stopped";
        return false;
    }
    auto cpu = std::make_unique<Arm920SavedState>();
    Arm710CostState costState;
    if (!cpuArm920CaptureState(cpuCore, *cpu) || !cpuArm710CostCapture(cpuCore, costState)) {
        why = "the CPU isn't between instructions";
        return false;
    }
    cpuDropTranslatedCode(cpuCore);
    StateContainerWriter file(out, winStateRevision, winLayout, 0);
    {
        auto a = file.begin(secIdentity, stateVersion);
        uint32_t ram = options.ramBytes, chip = options.romChipBytes, rom = romCrc;
        a.Fixed32(ram).Fixed32(chip).Fixed32(rom);
        if (options.romChip1Bytes) {
            uint32_t chip1 = options.cs1Bytes();
            a.Fixed32(chip1);
        }
        file.end();
    }
    { auto a = file.begin(secCpu, winCpuVersion); cpu->stateCpu(a); file.end(); }
    { auto a = file.begin(secIcache, winCpuVersion); cpu->stateIcache(a); file.end(); }
    { auto a = file.begin(secTlb, winCpuVersion); cpu->stateTlb(a); file.end(); }
    { auto a = file.begin(secCost, Arm710CostState::stateVersion); costState.state(a); file.end(); }
    { auto a = file.begin(secDram, stateVersion); a.DoBuffer(ramBuffer, options.ramBytes); file.end(); }
    { auto a = file.begin(secBlocks, stateVersion); soc.state(a); file.end(); }
    {
        auto a = file.begin(secEeprom, stateVersion);
        Microwire64x16::State e = eeprom.saved();
        RevoEeprom::state(a, e);
        file.end();
    }
    { auto a = file.begin(secGauge, stateVersion); gauge.state(a); file.end(); }
    { auto a = file.begin(secCodec, stateVersion); soc.codec.stateFifo(a); file.end(); }
    {
        auto a = file.begin(secMachine, stateVersion);
        MachineFields f{{cycleCount, idleCount, elapsedNs, batchAdvanced, nsRest, rest512k, rest2k, rest32k,
                         emptyBankAccesses, fastRest},
                        {irqLine, fiqLine, halt, standby, pen, powerIn.batteryLow}};
        std::memcpy(f.matrix, matrix, sizeof matrix);
        f.touch[0] = touchRaw[0];
        f.touch[1] = touchRaw[1];
        f.contrast = uint32_t(userContrast);
        f.state(a);
        file.end();
    }
    if (options.series5mx) {
        auto a = file.begin(secEtna, 2);
        etna.state(a);
        file.end();
        auto board = file.begin(secPsion5mx, 2);
        soc.codec.stateRecord(board);
        board.DoBool(lidOpen);
        board.Do8(soc.ssp.lastCommand);
        file.end();
    } else {
        auto board = file.begin(secRevoBoard, 1);
        board.DoBool(lidOpen);
        file.end();
    }
    file.finish();
    return true;
}

bool WindermereMachine::loadState(const uint8_t* data, size_t size, std::string& why) {
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok) {
        why = "not a saved Windermere machine, or a damaged one";
        return false;
    }
    uint32_t version = 0;
    for (uint32_t v = oldestVersion; v <= stateVersion; ++v)
        if (file.layoutFingerprint == layoutFor(v)) version = v;
    if (file.coreRevision != winStateRevision || !version) {
        why = "saved by another version of Frond's Windermere machine";
        return false;
    }
    auto open = [&](uint32_t fourcc, uint32_t version, StateReader& reader) {
        const auto* section = file.find(fourcc);
        if (!section || section->version != version) return false;
        reader = file.reader(*section);
        return true;
    };
    auto done = [&](StateReader& a, const char* what) {
        if (a.complete()) return true;
        why = std::string("the saved ") + what + (a.fixedMismatch() ? " was made for another machine" : " doesn't fit");
        return false;
    };
    StateReader a(nullptr, 0);
    if (!open(secIdentity, version, a)) { why = "not a saved Windermere machine"; return false; }
    uint32_t ram = options.ramBytes, chip = options.romChipBytes, rom = romCrc;
    a.Fixed32(ram).Fixed32(chip).Fixed32(rom);
    if (options.romChip1Bytes) {
        uint32_t chip1 = options.cs1Bytes();
        a.Fixed32(chip1);
    }
    if (!done(a, "machine")) return false;

    auto cpu = std::make_unique<Arm920SavedState>();
    Arm710CostState costState;
    if (!cpuArm920CaptureState(cpuCore, *cpu) || !cpuArm710CostCapture(cpuCore, costState)) {
        why = "the CPU isn't between instructions";
        return false;
    }
    struct Part { uint32_t fourcc; void (Arm920SavedState::*list)(StateReader&); const char* name; };
    const Part parts[] = {{secCpu, &Arm920SavedState::stateCpu<StateReader>, "CPU"},
                          {secIcache, &Arm920SavedState::stateIcache<StateReader>, "fetch continuation"},
                          {secTlb, &Arm920SavedState::stateTlb<StateReader>, "TLB"}};
    for (const auto& part : parts) {
        if (!open(part.fourcc, winCpuVersion, a)) { why = std::string("no saved ") + part.name; return false; }
        ((*cpu).*part.list)(a);
        if (!done(a, part.name)) return false;
    }
    // The ARM710T has no I-cache or data cache of its own; a state with either on isn't this CPU's.
    if (cpu->icacheEnabled || cpu->waiting || !cpuArm920StateFits(cpuCore, *cpu)) {
        why = "the saved CPU doesn't fit this one";
        return false;
    }
    if (!open(secCost, Arm710CostState::stateVersion, a)) { why = "no saved cost model"; return false; }
    costState.state(a);
    if (!done(a, "cost model")) return false;

    if (!open(secDram, version, a)) { why = "no saved DRAM"; return false; }
    std::vector<uint8_t> dram(options.ramBytes);
    a.DoBuffer(dram.data(), dram.size());
    if (!done(a, "DRAM")) return false;

    Windermere blocks;
    if (!open(secBlocks, version, a)) { why = "no saved blocks"; return false; }
    blocks.state(a);
    if (!done(a, "blocks")) return false;

    Microwire64x16::State chipState{};
    if (!open(secEeprom, version, a)) { why = "no saved EEPROM"; return false; }
    RevoEeprom::state(a, chipState);
    if (!done(a, "EEPROM")) return false;

    RevoGauge gaugeState;
    if (!open(secGauge, version, a)) { why = "no saved gauge"; return false; }
    gaugeState.state(a);
    if (!done(a, "gauge")) return false;

    WinCodec codecState;
    if (version >= 8) {
        if (!open(secCodec, version, a)) { why = "no saved codec"; return false; }
        codecState.stateFifo(a);
        if (!done(a, "codec")) return false;
    }
    bool savedLidOpen = true;
    uint8_t adcCommand = 0xff;
    if (options.series5mx && file.find(secPsion5mx)) {
        const bool current = open(secPsion5mx, 2, a);
        if (!current && !open(secPsion5mx, 1, a)) { why = "unsupported saved 5mx board version"; return false; }
        codecState.stateRecord(a);
        a.DoBool(savedLidOpen);
        if (current) a.Do8(adcCommand);
        if (!done(a, "5mx board")) return false;
    }
    // The Revo family's case switch; older Revo states have no section and load open.
    if (!options.series5mx && file.find(secRevoBoard)) {
        if (!open(secRevoBoard, 1, a)) { why = "unsupported saved Revo board version"; return false; }
        a.DoBool(savedLidOpen);
        if (!done(a, "Revo board")) return false;
    }

    MachineFields f;
    if (!open(secMachine, version, a)) { why = "no saved machine counts"; return false; }
    f.state(a);
    if (!done(a, "machine counts")) return false;
    if (f.counts[9] >= fastClocksDen) { why = "the saved machine counts don't fit"; return false; }
    const int contrastOffset = int32_t(f.contrast);
    if (contrastOffset < -31 || contrastOffset > 31) { why = "the saved contrast doesn't fit"; return false; }

    PsionEtna savedEtna;
    bool swapped = false;
    if (options.series5mx) {
        if (open(secEtna, 2, a)) {
            if (!savedEtna.restore(a, etna, cfSwapOnLoad, swapped)) {
                why = "the saved CompactFlash state doesn't match the card";
                return false;
            }
            if (!done(a, "ETNA registers")) return false;
        } else {
            if (!open(secEtna, 1, a)) { why = "no saved ETNA registers"; return false; }
            if (etna.present() && !cfSwapOnLoad) { why = "the saved machine has no CompactFlash card"; return false; }
            if (etna.present()) {
                savedEtna = etna;
                savedEtna.reset();
                swapped = true;
            }
            a.Do8(savedEtna.port).Do8(savedEtna.wake);
            if (!done(a, "ETNA registers")) return false;
        }
    }

    // Nothing from here on can fail. The CPU's saved lines match irqLine and fiqLine.
    etna = savedEtna;
    cpuArm920ApplyState(cpuCore, *cpu);
    cpuArm710CostApply(cpuCore, costState);
    std::memcpy(ramBuffer, dram.data(), dram.size());
    {
        // The registers only; the callbacks stay this machine's.
        std::vector<uint8_t> bytes;
        StateWriter w(bytes);
        blocks.state(w);
        StateReader r(bytes.data(), bytes.size());
        soc.state(r);
    }
    {
        // A version 7 state has none: an empty FIFO with the sample clock from the start.
        std::vector<uint8_t> bytes;
        StateWriter w(bytes);
        codecState.stateFifo(w);
        codecState.stateRecord(w);
        StateReader r(bytes.data(), bytes.size());
        soc.codec.stateFifo(r);
        soc.codec.stateRecord(r);
    }
    eeprom.restore(chipState);
    gauge = gaugeState;
    uint64_t* targets[] = {&cycleCount, &idleCount, &elapsedNs, &batchAdvanced, &nsRest, &rest512k, &rest2k,
                           &rest32k, &emptyBankAccesses, &fastRest};
    for (size_t i = 0; i < std::size(targets); ++i) *targets[i] = f.counts[i];
    irqLine = f.flags[0];
    fiqLine = f.flags[1];
    halt = f.flags[2];
    standby = f.flags[3];
    pen = f.flags[4];
    // The battery low latch is in INTSR as saved; the line takes its saved level, so only a setting that
    // differs from it (setPower after the load) or a reset raises it again.
    powerIn.batteryLow = f.flags[5];
    applyPower(false);
    lidOpen = savedLidOpen;
    if (options.series5mx) soc.ssp.lastCommand = adcCommand;
    applyCase();
    std::memcpy(matrix, f.matrix, sizeof matrix);
    touchRaw[0] = f.touch[0];
    touchRaw[1] = f.touch[1];
    userContrast = contrastOffset;
    stopped = {};
    undefinedPending = false;
    pollHit = 0;
    pollQuietUntil = 0;
    pollMark.reset();
    copyHit = false;
    copyQuietUntil = 0;
    copyMark.reset();
    cpuDropTranslatedCode(cpuCore);
    if (fastOn) cpuArm920LeanReset(cpuCore);
    soc.timeNs = elapsedNs;
    infraredReplaced();
    serialReplaced();
    setSerialInputs(serialInputs);
    if (options.series5mx) {
        if (swapped) soc.intc.raise(winIrq::mediaChange);
        updateEtnaLines();
    }
    return true;
}
