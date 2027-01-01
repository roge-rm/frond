#include "sa1110_wince_machine.h"

#include "jornada_link.h"
#include "sa1110_usb_port.h"
#include "sa1110_fast.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "CPCrc.h"
#include "CPU.h"
#include "ROM.h"
#include "rom_read_hook.h"
#include "arm920_state.h"
#include "machine_state_archive.h"
#include "mem_internal.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "xscale_cost.h"

namespace {
constexpr uint32_t staticSpan = 0x08000000;
constexpr uint32_t zeroBase = 0xe0000000, zeroEnd = 0xe8000000;
constexpr uint64_t billion = 1'000'000'000, stateLayout = 0x5341313131304345;
constexpr uint32_t identitySection = 0x4e454449, cpuSection = 0x20555043, ramSection = 0x204d4152;
constexpr uint32_t socSection = 0x20434f53, boardSection = 0x44524142;
constexpr uint32_t mcpAudioSection = 0x4150434d, serialHostSection = 0x4c524553;
constexpr uint32_t stateVersion = 1;

constexpr uint32_t ostCounter = 0x90000010;
struct OstLoop {
    uint32_t board, pc, physical;
    unsigned addressReg, startReg, offset;
    std::array<uint32_t, 4> code;
};
constexpr OstLoop ostLoops[] = {
    {720, 0x0004f088, 0x0004f088, 1, 2, 0, {0xe5913000, 0xe0433002, 0xe1530000, 0x3afffffb}},
    {0x3032384a, 0x00039014, 0x00039014, 4, 5, 0, {0xe5943000, 0xe0433005, 0xe1530000, 0xbafffffb}},
    {0x3032384a, 0x012b11bc, 0x00aab1bc, 4, 5, 16, {0xe5943010, 0xe0433005, 0xe1530000, 0xbafffffb}},
};
constexpr uint32_t key720Wait = 0x4fc00;
constexpr OstLoop key720Loop{720, key720Wait, key720Wait, 4, 6, 0, {}};
constexpr uint32_t jornada820Board = 0x3032384a;
constexpr uint32_t collieBoard = 0x4c4c4f43;
constexpr uint32_t bootKeyWait = 0x00039980;
constexpr OstLoop bootKeyLoop{jornada820Board, bootKeyWait, bootKeyWait, 5, 8, 0, {}};
constexpr uint32_t bootKeyOuter[] = {0xe1530007, 0x2a000019, 0xe59f304c, 0xe5933000, 0xe2133002, 0x0a000003};
constexpr uint32_t bootKeyCall[] = {0xe28d0000, 0xebfffecd, 0xe1b03000, 0x0a000004};
constexpr uint32_t bootKeyTimer[] = {0xe5953000, 0xe0433008, 0xeaffffe9};
constexpr uint32_t bootKeyGpio[] = {0xe92d4070, 0xe1a06000, 0xe3a00209, 0xe3800701, 0xe5903000, 0xe2133001, 0x1a000016};
constexpr uint32_t bootKeyReturn[] = {0xe3a00000, 0xe8bd8070};

template <size_t N>
uint32_t checkBootKeyCode(ArmCpu* cpu, uint32_t pc, const uint32_t (&code)[N]) {
    uint32_t issue = 0;
    for (size_t i = 0; i < N; ++i, pc += 4) {
        uint32_t word, pa;
        if (!cpuArm920ExactPeekFetch(cpu, pc, &word, &pa) || code[i] != word || pa != pc) return 0;
        issue += cost::armCost(word, cost::Core::sa1100);
    }
    return issue;
}

const OstLoop* ostLoop(uint32_t board, uint32_t pc) {
    if (pc == key720Wait && board == 720) return &key720Loop;
    if (pc == bootKeyWait && board == jornada820Board) return &bootKeyLoop;
    for (const auto& loop : ostLoops)
        if (loop.board == board && loop.pc == pc) return &loop;
    return nullptr;
}

bool ostFoldEnabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("FROND_POLL_SKIP");
        return !value || std::strcmp(value, "0");
    }();
    return enabled;
}

constexpr uint32_t modemPollHeads[] = {0x00f19970, 0x00f199a4};
constexpr uint32_t modemPollFirst[] = {0xe5940000, 0xeb002808, 0xe21030ff, 0x0afffffb};
constexpr uint32_t modemPollSecond[] = {0xe5940000, 0xeb0027fb, 0xe21030ff, 0x0afffffb};
constexpr uint32_t modemPollType[] = {0xe3a00003, 0xe1a0f00e};
constexpr uint32_t modemPollTest[] = {0xe92d4070, 0xe59f408c, 0xe1a06000, 0xe5940004, 0xe5903000, 0xe5933024, 0xe1a0e00f, 0xe1a0f003, 0xe1a03800, 0xe59f5068, 0xe1a03823, 0xe3530001, 0x1a00000b};
constexpr uint32_t modemPollStatusCall[] = {0xe59f0020, 0xe5900000, 0xeb0034a0, 0xe1b03000, 0xe3a00001, 0x0a000002, 0xe5953000, 0xe1560003, 0x83a00000, 0xe8bd8070};
constexpr uint32_t modemPollStatus[] = {0xe5d03004, 0xe3a00001, 0xe3530001, 0x13a00000, 0xe1a0f00e};

template <size_t count>
bool matchesModemCode(ArmCpu* cpu, uint32_t pc, const uint32_t (&words)[count]) {
    for (size_t i = 0; i < count; ++i, pc += 4) {
        uint32_t word, pa;
        if (!cpuArm920ExactPeekFetch(cpu, pc, &word, &pa) ||
            word != words[i] || pa != 0x00e36000 + pc - 0x00f11000) return false;
    }
    return true;
}

bool stableModemPoll(ArmCpu* cpu, uint32_t pc) {
    const bool first = pc == modemPollHeads[0];
    if (!(first ? matchesModemCode(cpu, pc, modemPollFirst) : matchesModemCode(cpu, pc, modemPollSecond)) ||
        !matchesModemCode(cpu, 0x00f174dc, modemPollType) || !matchesModemCode(cpu, 0x00f2399c, modemPollTest) ||
        !matchesModemCode(cpu, 0x00f23a00, modemPollStatusCall) ||
        !matchesModemCode(cpu, 0x00f30c90, modemPollStatus)) return false;

    const uint32_t* regs = cpuGetRegisters(cpu);
    const auto read = [cpu](uint32_t va, uint32_t& value) {
        return cpuSa1100PeekStableWord(cpu, va, value, false);
    };
    uint32_t literal, object, vtable, target, status, tick, deadline;
    if (!read(0x00f23a34, literal) || literal != 0x00f61ff8 || !read(literal + 4, object) ||
        !read(object, vtable) || vtable != 0x00f12908 || !read(vtable + 0x24, target) ||
        target != 0x00f174dc || !read(0x00f23a28, literal) || literal != 0x00f65368 ||
        !read(literal, object) || object > UINT32_MAX - 4 || !read(object + 4, status) ||
        (status & 0xff) != 1 || !read(0x00f23a30, literal) || literal != 0x00f64a0c ||
        !read(literal, tick) || !read(regs[4], deadline) || deadline <= tick || deadline - tick > 17)
        return false;

    if (regs[13] < 16) return false;
    const uint32_t pushed[] = {regs[4], regs[5], regs[6], pc + 8};
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t value;
        if (!cpuSa1100PeekStableWord(cpu, regs[13] - 16 + 4 * i, value, true) || value != pushed[i]) return false;
    }
    return true;
}

bool powerOfTwo(uint32_t value) { return value && !(value & (value - 1)); }
}

int16_t Sa1110WinCeMachine::Board::microphoneSample() const {
    const auto demand = audioInputDemand();
    if (!demand.active || demand.fenced || !audioSource || !audioSource->pull) return 0;
    return audioSource->pull(audioSource->context, demand.route, demand.rateNumerator, demand.rateDenominator);
}

bool Sa1110WinCeMachine::Board::load(StateReader& a) { return a.complete(); }

Sa1110WinCeMachine::Sa1110WinCeMachine(const Config& config, std::vector<uint8_t> flash,
                                       std::unique_ptr<Board> board)
    : config(config), flash(std::move(flash)), hardware(std::move(board)), soc(config.sa1110, true) {}

Sa1110WinCeMachine::~Sa1110WinCeMachine() {
    cpuArm920Destroy(cpuCore);
    destroyPatchDispatch(patches);
    delete pace;
    std::free(systemState);
    romRelease(rom);
    std::free(bus);
}

std::unique_ptr<Sa1110WinCeMachine> Sa1110WinCeMachine::create(const Config& config, std::vector<uint8_t> flash,
                                                              std::unique_ptr<Board> board, std::string& error) {
    if (!board || flash.empty() || flash.size() > staticSpan || !powerOfTwo(flash.size()) || flash.size() < 4) {
        error = "the board needs a power-of-two flash image at CS0";
        return nullptr;
    }
    for (const auto& bank : config.banks) {
        if (bank.bytes && (!powerOfTwo(bank.bytes) || bank.bytes > bankSpan || bank.columns < 8 || bank.columns > 12)) {
            error = "invalid SA-1110 RAM bank geometry";
            return nullptr;
        }
    }
    auto m = std::unique_ptr<Sa1110WinCeMachine>(new Sa1110WinCeMachine(config, std::move(flash), std::move(board)));
    for (unsigned bank = 0; bank < m->ram.size(); ++bank) m->ram[bank].resize(config.banks[bank].bytes);
    m->flashCrc = crc::CRC32(m->flash.data(), m->flash.size());
    m->bus = memInit();
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    // Aligned 16 and 32 byte transfers stay inside a single DRAM bank and its mirrors.
    if (std::all_of(config.banks.begin(), config.banks.end(), [](Bank b) { return !b.bytes || b.bytes >= 32; })) {
        m->bus->burstBase = dramBase;
        m->bus->burstEnd = zeroBase;
    }
#endif
    m->rom = romInit(m->bus, 0, m->flash.data(), m->flash.size());
    romSetWriteHook(m->rom, flashWrite, m.get());
    if (!memRegionAdd(m->bus, m->flash.size(), UINT32_MAX - m->flash.size(), busAccess, m.get())) {
        error = "could not map the SA-1110 bus";
        return nullptr;
    }
    m->patches = initPatchDispatch();
    m->pace = new PacePatch{};
    m->systemState = createSystemState();
    m->cpuCore = cpuInit(0, m->bus, ARM_MEMORY_SYSTEM_MMU, false, false, -1, config.cpuid, 0, m->patches,
                         m->pace, m->systemState, ArmCpuModel::sa1100, false, CpuDelayProfile::common, false);
    cpuSa1100EnableExactBlocks(m->cpuCore);
    if (config.fast) {
        cpuArm920SetLean(m->cpuCore, fastPage, [](uint32_t, const uint32_t*, uint32_t, uint32_t) { return true; },
                         m.get());
        if (!cpuArm920SetJit(m->cpuCore, true)) {
            error = "the Fast engine is unavailable";
            return nullptr;
        }
    }
    patchDispatchSetCpu(m->patches, m->cpuCore);
    cpuSetUndefinedHook(m->cpuCore, undefined, m.get());
    cpuArm920SetMemoryCheck(m->cpuCore, [](void* context, uint32_t address, unsigned width, bool write) {
        auto& machine = *static_cast<Sa1110WinCeMachine*>(context);
        return machine.ramOffset(address, width) != UINT32_MAX ||
               (!write && !machine.flashOverride && uint64_t(address) + width <= machine.flash.size());
    }, m.get());
    auto* machine = m.get();
    if (config.jornadaUsb) {
        m->usbDevice = std::make_unique<Sa1110UsbPort>(m->soc.usbDevice(), [machine] {
            machine->soc.serviceDma();
            machine->updateInterrupts();
        });
    }

    if (config.jornadaSerial || config.collieSerial) {
        m->link = std::make_unique<JornadaLink>(*m, !config.sa1110, config.collieSerial);
        m->soc.enableJornadaSerial();
    }
    m->soc.card = [machine](unsigned slot, Sa11x0::CardSpace space, uint32_t address, unsigned width,
                            bool write, uint32_t& value) {
        return machine->hardware->cardAccess(slot, space, address, width, write, value);
    };
    m->soc.sspTransfer = [machine](uint16_t data, uint64_t left) { return machine->hardware->sspTransfer(data, left); };
    m->soc.serialTx = [machine](unsigned port, uint8_t data, uint64_t left) {
        machine->hardware->serialTx(port, data, left);
        if (machine->link) machine->link->transmit(port, data, left);
    };
    m->soc.dmaMemory = [machine](uint32_t address, unsigned width, bool write, uint32_t& value) {
        return machine->dmaAccess(address, width, write, value);
    };
    m->hardware->bindMachine(*m);
    m->reset(Sa11x0::Reset::hardware, config.rtcStart);
    return m;
}

HostUartPort* Sa1110WinCeMachine::serialPort() { return link ? link->serialPort() : nullptr; }

HostInfraredPort* Sa1110WinCeMachine::infraredPort() { return link ? link->infraredPort() : nullptr; }

void Sa1110WinCeMachine::serialPinsChanged() {
    if (link) link->linesChanged();
}

UsbDevicePort Sa1110WinCeMachine::usbDevicePort() { return usbDevice ? usbDevice->port() : UsbDevicePort{}; }

void Sa1110WinCeMachine::setUsbCable(bool attached) {
    if (usbDevice) usbDevice->setCable(attached);
}

bool Sa1110WinCeMachine::usbCableAttached() const { return usbDevice && usbDevice->cableAttached(); }

void Sa1110WinCeMachine::setUsbHostHooks(const UsbHostHooks* hooks) {
    usbHost = hooks ? *hooks : UsbHostHooks{};
    finishInstruction();
}

uint32_t Sa1110WinCeMachine::pc() const { return cpuGetRegisters(cpuCore)[15]; }

uint32_t Sa1110WinCeMachine::accessPc() const { return cpuStepping ? cpuGetCurInstrPC(cpuCore) : pc(); }

void Sa1110WinCeMachine::reset(Sa11x0::Reset cause, uint32_t seconds) {
    const uint32_t oldHz = clockHz();
    soc.reset(cause, seconds);
    nsRest = nsRest * clockHz() / oldHz;
    hardware->reset(soc, cause);
    refreshFlashDecode();
    if (link) link->replaced();
    if (usbDevice) usbDevice->replaced();
    if (usbHost.replaced) usbHost.replaced(usbHost.context);
    ostSample = ostPrevious = {};
    ostPeriod = 0;
    bootKeyPollPhase = 0;
    clearModemPollWatch();
    cpuReset(cpuCore, 0);
    if (config.fast) cpuDropTranslatedCode(cpuCore);
    cpuSa1100EnableZeroBankBurst(cpuCore);
    if (interruptPins & 1) cpuIrq(cpuCore, false, false);
    if (interruptPins & 2) cpuIrq(cpuCore, true, false);
    interruptPins = 0;
    stopped = {};
    updateInterrupts();
}

void Sa1110WinCeMachine::hardReset(uint32_t seconds) {
    for (auto& bank : ram) std::fill(bank.begin(), bank.end(), 0);
    reset(Sa11x0::Reset::hardware, seconds);
}

void Sa1110WinCeMachine::softReset() { reset(Sa11x0::Reset::software, 0); }

void Sa1110WinCeMachine::updateInterrupts() {
    const unsigned pins = soc.interruptPins();
    const unsigned changed = pins ^ interruptPins;
    if (changed & 1) cpuIrq(cpuCore, false, pins & 1);
    if (changed & 2) cpuIrq(cpuCore, true, pins & 2);
    interruptPins = pins;
}

void Sa1110WinCeMachine::advance(uint64_t clocks) {
    if (!clocks) return;
    const uint32_t hz = clockHz();
    uint64_t ns;
    if (clocks <= UINT32_MAX) {
        const uint64_t total = clocks * billion + nsRest;
        ns = total / hz;
        nsRest = total % hz;
    } else {
        const __uint128_t total = __uint128_t(clocks) * billion + nsRest;
        ns = total / hz;
        nsRest = uint64_t(total % hz);
    }
    cycleCount += clocks;
    elapsedNs += ns;
    soc.advance(ns);
    hardware->advance(ns, soc);
    if (!soc.sleeping() && usbHost.tick && usbHost.wake && usbHost.wake(usbHost.context) <= elapsedNs)
        usbHost.tick(usbHost.context, elapsedNs);
    updateInterrupts();
}

void Sa1110WinCeMachine::catchUp() {
    if (!cpuStepping) return;
    const uint32_t done = cpuCyclesInProgress(cpuCore);
    if (done <= batchAdvanced) return;
    const unsigned clocks = done - batchAdvanced;
    batchAdvanced = done;
    advance(clocks);
}

void Sa1110WinCeMachine::finishInstruction() {
    if (cpuStepping) cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
}

uint64_t Sa1110WinCeMachine::clocksToEvent() const {
    uint64_t ns = std::min(soc.nsToEvent(), hardware->nsToEvent());
    if (!soc.sleeping() && usbHost.wake) {
        const uint64_t wake = usbHost.wake(usbHost.context);
        if (wake != UINT64_MAX) ns = std::min(ns, wake > elapsedNs ? wake - elapsedNs : 0);
    }
    if (ns == UINT64_MAX) return UINT64_MAX;
    const __uint128_t target = __uint128_t(ns) * clockHz();
    if (target <= nsRest) return 1;
    const __uint128_t clocks = (target - nsRest + billion - 1) / billion;
    return clocks >= UINT64_MAX ? UINT64_MAX : uint64_t(clocks);
}

unsigned Sa1110WinCeMachine::stepCpu(uint32_t budget) {
    unsigned translatedClocks = 0;
    if (config.fast && cpuArm920JitCanRun(cpuCore)) {
        // Leave room for the last unchecked block before the next peripheral event.
        const uint32_t reserve = cpuArm920JitMaxUnchecked(cpuCore) * (2 + Sa1100WriteBuffer::firstWord);
        if (budget > reserve) {
            const uint32_t startPc = pc();
            uint32_t instructions = 0;
            int stop;
            const uint32_t ran = cpuSa1100RunCachedRamJit(cpuCore, budget - reserve, &stop, &instructions);
            if (instructions) {
                jitRetired += instructions;
                advance(ran);
                const uint32_t nextPc = pc();
                if (ran >= budget || nextPc > startPc || (nextPc ^ startPc) >= 32) return ran;
                // Keep a short backwards loop in the current batch instead of advancing devices every pass.
                translatedClocks = ran;
                budget -= ran;
            }
        }
    }
    batchAdvanced = 0;
    cpuStepping = true;
    const unsigned ran = std::max(cpuCycleAnyKind(cpuCore, budget), 1u);
    cpuStepping = false;
    advance(ran - std::min(ran, batchAdvanced));
    return translatedClocks + ran;
}

void Sa1110WinCeMachine::observeOstRead(uint32_t address, unsigned width, bool write, uint32_t value) {
    const uint32_t pc = accessPc();
    const bool bootKey = config.boardId == jornada820Board;
    const bool previousBootKeyReads = bootKeyPollPhase == 2;
    if (bootKey && width == 4 && !write) {
        if (!bootKeyPollPhase && pc == 0x00039940 && address == 0x80050020 && !(value & 2)) {
            bootKeyPollPhase = 1;
            return;
        }
        if (bootKeyPollPhase == 1 && pc == 0x000394ac && address == 0x90040000 && (value & 1)) {
            bootKeyPollPhase = 2;
            return;
        }
    }
    if (config.boardId == 720 && width == 4 && !write) {
        if (pc == 0x4fb20 && address == 0x80050020 && !(value & 2)) {
            bootKeyPollPhase = 1;
            return;
        }
        if (bootKeyPollPhase == 1 && pc == 0x4fb58 && address == 0x90040018 && !(value & 1)) {
            bootKeyPollPhase = 2;
            return;
        }
    }
    bootKeyPollPhase = 0;
    const auto* loop = address == ostCounter && width == 4 && !write &&
                       ((pc != bootKeyWait && pc != key720Wait) || previousBootKeyReads) ? ostLoop(config.boardId, pc) : nullptr;
    if (!loop) {
        ostSample = ostPrevious = {};
        ostPeriod = 0;
        return;
    }
    const uint32_t* regs = cpuGetRegisters(cpuCore);
    ostSample = {cycleCount, 0, loop->pc, regs[loop->startReg], regs[pc == bootKeyWait ? 7 : pc == key720Wait ? 5 : 0], value,
                 regs[loop->addressReg] + loop->offset, clockHz()};
}

uint32_t Sa1110WinCeMachine::bootKeyPollIssue() {
    const auto view = cpuStepView(cpuCore);
    const uint32_t* regs = view.regs;
    if (config.boardId == 720) {
        if ((*view.controlWord & 0xd) || regs[0] || regs[4] != ostCounter || regs[5] != 0x1c2000 ||
            regs[13] < 20 || (regs[13] & 3) || regs[14] != 0x4fc68 || flash.size() < 0x4fbd8) return 0;
        uint32_t value;
        if (!soc.access(0x80050020, 4, false, value) || (value & 2) ||
            !soc.access(0x90040018, 4, false, value) || (value & 1)) return 0;
        for (uint32_t addr : {0x4fb44u, 0x4fbd4u}) {
            if (!cpuSa1100PeekUncachedWord(cpuCore, addr, addr)) return 0;
            std::memcpy(&value, flash.data() + addr, 4);
            if (value != (addr == 0x4fb44 ? 0x80050020u : 0x90040018u)) return 0;
        }
        // The UART call clears a byte and the keyboard call saves five registers.
        const uint32_t pushed[] = {regs[4], regs[5], regs[6], regs[7], regs[14]};
        for (unsigned i = 0; i <= 5; ++i) {
            const uint32_t addr = regs[13] - 20 + 4 * i;
            const auto* bytes = ramAddress(addr, 4);
            if (!bytes || !cpuSa1100PeekUncachedWord(cpuCore, addr, addr)) return 0;
            std::memcpy(&value, bytes, 4);
            if (i == 5 ? (value & 255) : value != pushed[i]) return 0;
        }
        constexpr uint32_t outer[] = {0xe3e03000, 0xe1550003, 0x0a000003, 0xe5943000, 0xe0433006,
                                      0xe1530005, 0x2a000017, 0xe3a03000, 0xe28d0000, 0xe5cd3000,
                                      0xebffffbe, 0xe1b03000, 0x0a00000d};
        constexpr uint32_t call[] = {0xe28d0000, 0xebffffb7, 0xe1b03000, 0x0affffe0};
        constexpr uint32_t uart[] = {0xe59f3020, 0xe5933000, 0xe2133002, 0x159f3010, 0x15d33000,
                                     0x15c03000, 0x13a00001, 0x03a00000, 0xe1a0f00e};
        constexpr uint32_t keys[] = {0xe92d40f0, 0xe24dd010, 0xe59f607c, 0xe1a07000, 0xe5963000,
                                     0xe2133001, 0x03a00000, 0x0a000018};
        constexpr uint32_t ret[] = {0xe28dd010, 0xe8bd80f0};
        uint32_t issue = 0;
        for (auto part : {checkBootKeyCode(cpuCore, 0x4fbf4, outer), checkBootKeyCode(cpuCore, 0x4fc60, call),
                          checkBootKeyCode(cpuCore, 0x4fb1c, uart), checkBootKeyCode(cpuCore, 0x4fb48, keys),
                          checkBootKeyCode(cpuCore, 0x4fbcc, ret)}) {
            if (!part) return 0;
            issue += part;
        }
        // With the UART empty both conditional loads take one clock each.
        return issue - cost::armCost(uart[3], cost::Core::sa1100) - cost::armCost(uart[4], cost::Core::sa1100) +
               2 * cost::kSa1100.conditionFailed;
    }
    if ((*view.controlWord & 0xd) || regs[0] || regs[5] != ostCounter ||
        regs[7] != 0x384000 || regs[13] < 16 || regs[14] != 0x39964 ||
        !soc.gpioLevel(0)) return 0;

    uint32_t status;
    if (!soc.access(0x80050020, 4, false, status) || (status & 2)) return 0;

    uint32_t value;
    if (!cpuSa1100PeekUncachedWord(cpuCore, 0x39990, 0x39990) || flash.size() < 0x39994) return 0;
    std::memcpy(&value, flash.data() + 0x39990, 4);
    if (value != 0x80050020) return 0;
    const uint32_t pushed[] = {regs[4], regs[5], regs[6], regs[14]};
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t word = regs[13] - 16 + 4 * i;
        if (!cpuSa1100PeekUncachedWord(cpuCore, word, word)) return 0;
        const auto* bytes = ramAddress(word, 4);
        if (!bytes) return 0;
        std::memcpy(&value, bytes, 4);
        if (value != pushed[i]) return 0;
    }

    const uint32_t parts[] = {
        checkBootKeyCode(cpuCore, 0x39934, bootKeyOuter), checkBootKeyCode(cpuCore, 0x3995c, bootKeyCall),
        checkBootKeyCode(cpuCore, 0x39980, bootKeyTimer), checkBootKeyCode(cpuCore, 0x3949c, bootKeyGpio),
        checkBootKeyCode(cpuCore, 0x39514, bootKeyReturn),
    };
    uint32_t issue = 0;
    for (uint32_t part : parts) {
        if (!part) return 0;
        issue += part;
    }
    return issue;
}

void Sa1110WinCeMachine::foldOstPoll(uint64_t clocks) {
    if (!ostSample.pc) return;
    OstSample sample = ostSample;
    ostSample = {};
    sample.end = cycleCount;
    const auto old = ostPrevious;
    ostPrevious = sample;
    const uint64_t previousPeriod = ostPeriod;
    const uint64_t lag = sample.end - sample.at;
    const bool same = old.pc == sample.pc && old.va == sample.va && old.start == sample.start &&
                      old.limit == sample.limit && old.hz == sample.hz && old.end - old.at == lag;
    ostPeriod = same && sample.end > old.end ? sample.end - old.end : 0;
    if (!ostPeriod || ostPeriod != previousPeriod || lag >= ostPeriod ||
        stopped.stop != WinStop::running || soc.dmaArmed() || soc.sleeping()) return;
    const auto* loop = ostLoop(config.boardId, sample.pc);
    const bool bootKey = sample.pc == bootKeyWait || sample.pc == key720Wait;
    uint32_t* regs = cpuGetRegisters(cpuCore);
    if (!loop || regs[15] != sample.pc + 4 || regs[3] != sample.value || sample.hz != clockHz() ||
        !sample.limit || sample.limit > INT32_MAX || sample.value < sample.start ||
        sample.value - sample.start >= sample.limit ||
        cpuGetRegExternal(cpuCore, ARM_REG_NUM_CPSR) >> 28 != (sample.pc == key720Wait ? 0u : sample.pc == bootKeyWait ? 4u : 8u) ||
        !cpuSa1100ChargeReadOnlyPoll(cpuCore, 0)) return;

    const uint64_t event = clocksToEvent();
    if (!event) return;
    const uint64_t room = std::min(clocks, event - 1);
    const uint64_t maxPasses = room / ostPeriod;
    if (maxPasses < 16 || !cpuSa1100PeekUncachedWord(cpuCore, sample.va, ostCounter)) return;
    uint32_t issue = 0;
    if (bootKey) {
        issue = bootKeyPollIssue();
        if (!issue) return;
    }
    for (unsigned i = 0; !bootKey && i < loop->code.size(); ++i) {
        uint32_t word, physical;
        if (!cpuArm920ExactPeekFetch(cpuCore, loop->pc + 4 * i, &word, &physical) ||
            word != loop->code[i] || physical != loop->physical + 4 * i) return;
        issue += cost::armCost(word, cost::Core::sa1100);
    }
    // Both key polls read three registers. The 720 reads two literals and touches
    // the stack eleven times, the 820 reads one literal and touches it eight times.
    const uint32_t dataClocks = cpuSa1100FetchClocks(cpuCore) * (sample.pc == key720Wait ? 16 : bootKey ? 12 : 1);
    if (ostPeriod != issue * cpuSa1100JitIssueScale(cpuCore) + dataClocks) return;

    // Resume immediately after a taken iteration's OSCR read. Its sample
    // phase can precede the instruction boundary by bus clocks.
    const auto readAfter = [&](uint64_t passes) {
        const uint64_t cycles = passes * ostPeriod - lag;
        const uint64_t ns = (__uint128_t(cycles) * billion + nsRest) / sample.hz;
        return soc.osCounterAfter(ns);
    };
    const uint64_t limit = std::min<uint64_t>(UINT32_MAX + uint64_t(1), uint64_t(sample.start) + sample.limit);
    uint64_t best = 0, upper = maxPasses;
    while (best < upper) {
        const uint64_t middle = best + (upper - best + 1) / 2;
        if (readAfter(middle) < limit) best = middle;
        else upper = middle - 1;
    }
    if (best < 16 || !cpuSa1100ChargeReadOnlyPoll(cpuCore, best * ostPeriod)) return;
    regs[3] = uint32_t(readAfter(best));
    advance(best * ostPeriod);
    if (bootKey) bootKeyPollSkipped += best;
    else ostPollSkipped += best;
    ostPrevious = {};
    ostPeriod = 0;
}

void Sa1110WinCeMachine::clearModemPollWatch() {
    if (modemPollUntil) cpuArm920SetExactStops(cpuCore, nullptr, 0);
    modemPollUntil = modemPollPeriod = 0;
    modemPollHead = 0;
}

unsigned Sa1110WinCeMachine::stepWithModemPoll(uint32_t budget, uint64_t clocks) {
    if (trace || cycleCount >= modemPollUntil) clearModemPollWatch();
    if (!modemPollUntil) return stepCpu(budget);
    const uint32_t head = pc();
    if ((head != modemPollHeads[0] && head != modemPollHeads[1]) ||
        soc.dmaArmed() || !cpuSa1100ChargeReadOnlyPoll(cpuCore, 0)) {
        modemPollPeriod = 0;
        return stepCpu(budget);
    }

    const auto view = cpuStepView(cpuCore);
    std::array<uint32_t, 16> regs;
    std::copy_n(view.regs, regs.size(), regs.begin());
    const uint32_t cpsr = cpuStepCpsr(view), hz = clockHz();
    const uint64_t exception = *view.exceptionSequence;
    const uint64_t period = stepCpu(budget);
    const bool same = stopped.stop == WinStop::running && cycleCount < modemPollUntil && pc() == head &&
                      cpuGetCurInstrPC(cpuCore) == head + 12 && !regs[0] && !regs[3] && regs[14] == 0x00f23a0c &&
                      cpuStepCpsr(view) == cpsr && (cpsr >> 28) == 6 && clockHz() == hz &&
                      *view.exceptionSequence == exception && !batchAdvanced &&
                      std::equal(regs.begin(), regs.end(), view.regs);
    const bool stable = same && modemPollHead == head && modemPollPeriod == period;
    modemPollHead = head;
    modemPollPeriod = same ? period : 0;
    if (!stable || !period || clocks <= period || !cpuSa1100ChargeReadOnlyPoll(cpuCore, 0)) return period;

    const uint64_t event = clocksToEvent();
    if (!event) return period;
    const uint64_t room = std::min({clocks - period, event - 1, modemPollUntil - cycleCount});
    const uint64_t passes = room / period;
    if (passes < 16 || !stableModemPoll(cpuCore, head) || !cpuSa1100ChargeReadOnlyPoll(cpuCore, passes * period))
        return period;

    // The modem thread still consumes guest clocks. Leave interrupt service and
    // the exiting call to the ordinary interpreter.
    advance(passes * period);
    modemPollSkipped += passes;
    return period;
}

WinStop Sa1110WinCeMachine::run(uint64_t clocks) {
    ostSample = ostPrevious = {};
    ostPeriod = 0;
    bootKeyPollPhase = 0;
    if (stopped.stop == WinStop::budget || stopped.stop == WinStop::idleNoWake) stopped = {};
    soc.serviceDma();
    updateInterrupts();
    while (stopped.stop == WinStop::running) {
        if (auto cause = soc.takeReset(); cause != Sa11x0::Reset::none) reset(cause, 0);
        if (!clocks) return stopped.stop = WinStop::budget;

        uint64_t ran = 0;
        batchAdvanced = 0;
        if (soc.sleeping() || (cpuArm920Waiting(cpuCore) && !soc.idleWake())) {
            const uint64_t eventClocks = clocksToEvent();
            if (eventClocks == UINT64_MAX) return stopped.stop = WinStop::idleNoWake;
            ran = std::min(clocks, eventClocks);
            idleCount += ran;
        } else {
            if (cpuArm920Waiting(cpuCore)) cpuArm920EndWait(cpuCore);
            // MMIO ends the slice so register changes can set a nearer deadline.
            // Only a pending DMA request needs the next instruction boundary.
            const uint32_t budget = soc.dmaNeedsStep() ? 1 : std::min({clocks, clocksToEvent(), uint64_t(16384)});
            const uint64_t before = cycleCount;
            stepWithModemPoll(budget, clocks);
            foldOstPoll(clocks - std::min(clocks, cycleCount - before));
            ran = cycleCount - before;
            clocks -= std::min(clocks, ran);
            continue;
        }
        advance(ran);
        clocks -= std::min(clocks, ran);
    }
    return stopped.stop;
}

bool Sa1110WinCeMachine::busAccess(void* context, uint32_t address, uint_fast8_t width, bool write, void* data) {
    return static_cast<Sa1110WinCeMachine*>(context)->access(address, width, write, data);
}

void Sa1110WinCeMachine::flashRead(void* context, uint32_t address, uint_fast8_t width, uint8_t* data) {
    auto& m = *static_cast<Sa1110WinCeMachine*>(context);
    m.hardware->readFlash(m.flash.data(), address, width, data);
}

void Sa1110WinCeMachine::refreshFlashDecode() {
    const bool useOverride = hardware->flashReadOverride();
    if (useOverride == flashOverride) return;
    flashOverride = useOverride;
    romSetReadHook(rom, 0, flash.size(), useOverride ? flashRead : nullptr, this);
}

bool Sa1110WinCeMachine::flashWrite(void* context, uint32_t address, uint_fast8_t width, const void* data) {
    auto& m = *static_cast<Sa1110WinCeMachine*>(context);
    m.catchUp();
    m.finishInstruction();
    uint32_t value = 0;
    if (width <= sizeof(value)) {
        std::memcpy(&value, data, width);
        const bool flashCommand = m.hardware->writeFlash(m.flash.data(), address, width, value);
        if (flashCommand) {
            m.refreshFlashDecode();
            cpuArm920LeanFlush(m.cpuCore);
            cpuDropTranslatedCode(m.cpuCore);
            cpuSetSlowPath(m.cpuCore, SLOW_PATH_REASON_RESCHEDULE);
        }
        if (flashCommand || m.hardware->staticAccess(0, address, m.soc.staticConfig(0), width, true, value)) {
            if (m.trace) m.trace(m.accessPc(), address, width, true, value);
            return true;
        }
    }
    return m.refuse(address, width, true, data);
}

void Sa1110WinCeMachine::undefined(void* context, uint32_t pc, uint32_t instruction) {
    auto& m = *static_cast<Sa1110WinCeMachine*>(context);
    m.finishInstruction();
    if (m.config.boardId == collieBoard) {
        const uint32_t cpsr = cpuGetRegExternal(m.cpuCore, ARM_REG_NUM_CPSR);
        const unsigned coprocessor = (instruction >> 8) & 15;
        const unsigned operation = (instruction >> 24) & 15;
        // Stock Linux handles user FPA instructions in its undefined vector.
        if ((cpsr & (ARM_SR_M | ARM_SR_T)) == ARM_SR_MODE_USR &&
            (coprocessor == 1 || coprocessor == 2) && operation >= 12 && operation <= 14)
            return;
    }
    if (m.stopped.stop == WinStop::running)
        m.stopped = {WinStop::undefined, pc, 0, instruction, 0, false, "undefined instruction"};
}

bool Sa1110WinCeMachine::refuse(uint32_t address, unsigned width, bool write, const void* data) {
    finishInstruction();
    if (stopped.stop == WinStop::running || stopped.stop == WinStop::budget) {
        uint32_t value = 0;
        if (write && width <= sizeof(value)) std::memcpy(&value, data, width);
        stopped = {WinStop::refused, accessPc(), address, value, uint8_t(width), write, {}};
    }
    return false;
}

std::string Sa1110WinCeMachine::stopText() const {
    char text[120];
    switch (stopped.stop) {
        case WinStop::refused:
            std::snprintf(text, sizeof(text), "%s %u bytes at %08x (PC %08x, value %08x)",
                          stopped.write ? "write" : "read", unsigned(stopped.size),
                          stopped.address, stopped.pc, stopped.value);
            return text;
        case WinStop::undefined:
            std::snprintf(text, sizeof(text), "undefined instruction %08x at %08x", stopped.value, stopped.pc);
            return text;
        case WinStop::idleNoWake:
            return "idle with no scheduled wake";
        case WinStop::budget:
            return "clock budget reached";
        default:
            return "running";
    }
}

void Sa1110WinCeMachine::refreshRamDecode(uint32_t control) {
    for (unsigned bank = 0; bank < ramBytes.size(); ++bank)
        ramBytes[bank] = std::min(soc.dramDecodeBytes(bank, config.banks[bank].columns), config.banks[bank].bytes);
    ramControl = control;
    if (config.fast) cpuArm920SetRamMirror(cpuCore, dramBase, ramBytes[0], dramBase + bankSpan);
}

inline uint32_t Sa1110WinCeMachine::ramOffset(uint32_t address, size_t width) {
    if (address < dramBase || address >= zeroBase) return UINT32_MAX;
    const uint32_t control = soc.dramControl();
    if (control != ramControl) refreshRamDecode(control);
    const unsigned bank = (address - dramBase) / bankSpan;
    const uint32_t bytes = ramBytes[bank];
    if (!bytes) return UINT32_MAX;
    const uint32_t offset = address & (bytes - 1);
    return width <= bytes - offset ? offset : UINT32_MAX;
}

uint8_t* Sa1110WinCeMachine::ramAddress(uint32_t address, size_t width) {
    const uint32_t offset = ramOffset(address, width);
    return offset == UINT32_MAX ? nullptr : ram[(address - dramBase) / bankSpan].data() + offset;
}

uint8_t* Sa1110WinCeMachine::fastPage(void* context, uint32_t pa, bool write, bool* counted) {
    auto& m = *static_cast<Sa1110WinCeMachine*>(context);
    constexpr uint32_t pageSize = 4096;
    const uint32_t base = pa & ~(pageSize - 1);
    *counted = false;
    if (auto* page = m.ramAddress(base, pageSize)) {
        *counted = true;
        return page;
    }
    if (!write && !m.flashOverride && base < m.flash.size()) return m.flash.data() + base;
    return nullptr;
}

bool Sa1110WinCeMachine::access(uint32_t address, unsigned width, bool write, void* data) {
    if (address >= dramBase && address < zeroBase) {
        if (auto* bytes = ramAddress(address, width)) {
            if (write) {
                if (config.fast) cpuArm920PhysicalStore(cpuCore, address, width);
                std::memcpy(bytes, data, width);
            } else std::memcpy(data, bytes, width);
        } else if (!write) std::memset(data, 0, width);
        return true;
    }
    if (address >= zeroBase && uint64_t(address) + width <= zeroEnd) {
        if (!write) std::memset(data, 0, width);
        return true;
    }
    if (!write && address < staticSpan) {
        const uint32_t offset = address & (flash.size() - 1);
        if (width > flash.size() - offset) return refuse(address, width, false, data);
        if (flashOverride) flashRead(this, offset, width, static_cast<uint8_t*>(data));
        else std::memcpy(data, flash.data() + offset, width);
        return true;
    }
    if (width != 1 && width != 2 && width != 4) return refuse(address, width, write, data);
    if (!trace && address < Sa11x0::cardBase && hardware->staticZero(address / staticSpan, address % staticSpan, width)) {
        if (!write) std::memset(data, 0, width);
        return true;
    }
    catchUp();
    finishInstruction();
    const uint32_t beforeHz = clockHz();
    const uint32_t beforeDram = soc.dramControl();
    uint32_t value = 0;
    if (write) std::memcpy(&value, data, width);
    bool ok = false;
    if (address < Sa11x0::cardBase) {
        const unsigned chip = address / staticSpan;
        ok = hardware->staticAccess(chip, address % staticSpan, soc.staticConfig(chip), width, write, value);
    } else if (address < Sa11x0::cardEnd) {
        ok = soc.accessCard(address, width, write, value);
    } else if (config.sa1110 && address < 0x50000000) {
        const unsigned chip = 4 + (address - 0x40000000) / staticSpan;
        ok = hardware->staticAccess(chip, address % staticSpan, soc.staticConfig(chip), width, write, value);
    } else if (address >= Sa11x0::base && address < dramBase) {
        ok = soc.access(address, width, write, value) || hardware->socAccess(address, width, write, value);
        if (ok && write && address >= 0x90040000 && address < 0x90050000)
            hardware->gpioChanged(soc, address);
    }
    if (!ok) return refuse(address, width, write, data);
    if (write && link && ((address >= 0x80030000 && address <= 0x80030010) || address == 0x80040060 ||
                          (address >= 0x80050000 && address <= 0x8005000c) ||
                          (address >= 0x90040004 && address <= 0x9004000c) ||
                          address == 0x90060000 || address == 0x90060004 || address == 0x90020000 ||
                          (config.collieSerial && (address == 0x40000090 || address == 0x4000009c))))
        link->linesChanged();
    if (write && usbDevice && ((address >= 0x80000000 && address <= 0x80000030) ||
                               (address >= 0xb0000000 && address < 0xb00000c0)))
        usbDevice->guestChanged();
    if (beforeHz != clockHz()) nsRest = nsRest * clockHz() / beforeHz;
    if (config.fast && beforeDram != soc.dramControl()) {
        cpuArm920LeanFlush(cpuCore);
        cpuDropTranslatedCode(cpuCore);
    }
    updateInterrupts();
    if (!write) std::memcpy(data, &value, width);
    if (cpuStepping && !trace && ostFoldEnabled()) {
        observeOstRead(address, width, write, value);
        if (config.boardId == 720 && address == 0x08000048 && width == 1 && !write &&
            value == 0xff && accessPc() == 0x00f199c0) {
            if (!modemPollUntil) cpuArm920SetExactStops(cpuCore, modemPollHeads, 2);
            modemPollUntil = cycleCount + uint64_t(clockHz()) * 2 / 5;
            modemPollPeriod = 0;
        }
    }
    if (trace) trace(accessPc(), address, width, write, value);
    return true;
}

bool Sa1110WinCeMachine::physicalAccess(uint32_t address, unsigned width, bool write, void* data) {
    if (width != 1 && width != 2 && width != 4) return false;
    return memAccess(bus, address, width, write, data);
}

bool Sa1110WinCeMachine::dmaAccess(uint32_t address, unsigned width, bool write, uint32_t& value) {
    if (width != 1 && width != 2 && width != 4) return false;
    if (auto* bytes = ramAddress(address, width)) {
        if (write) {
            if (config.fast) cpuArm920PhysicalStore(cpuCore, address, width);
            std::memcpy(bytes, &value, width);
        } else {
            value = 0;
            std::memcpy(&value, bytes, width);
        }
        return true;
    }
    if (write || uint64_t(address) + width > flash.size()) return false;
    value = 0;
    if (flashOverride) flashRead(this, address, width, reinterpret_cast<uint8_t*>(&value));
    else std::memcpy(&value, flash.data() + address, width);
    return true;
}

bool Sa1110WinCeMachine::dmaRamRange(uint32_t address, unsigned size) {
    return ramAddress(address, size) != nullptr;
}

bool Sa1110WinCeMachine::dmaRamAccess(uint32_t address, void* data, unsigned size, bool write) {
    auto* ram = ramAddress(address, size);
    if (!ram) return false;
    if (write) {
        if (config.fast) cpuArm920PhysicalStore(cpuCore, address, size);
        std::memcpy(ram, data, size);
    } else std::memcpy(data, ram, size);
    return true;
}

bool Sa1110WinCeMachine::lcdFrame(Sa11x0::Frame& out) {
    if (!hardware->lcdPowered()) return false;
    return soc.frame([this](uint32_t address, void* destination, size_t length) {
        const auto* data = ramAddress(address, length);
        if (!data) return false;
        std::memcpy(destination, data, length);
        return true;
    }, out);
}

bool Sa1110WinCeMachine::saveState(std::vector<uint8_t>& out, std::string& error) {
    if (!hardware->supportsState()) {
        error = "sessions are not supported by this board yet";
        return false;
    }
    auto cpu = std::make_unique<Sa1100SavedState>();
    if (!cpuSa1100CaptureState(cpuCore, *cpu)) {
        error = "the StrongARM CPU is not between instructions";
        return false;
    }
    StateContainerWriter file(out, stateVersion, stateLayout, 0);
    const auto section = [&](uint32_t id, auto visit) {
        auto a = file.begin(id, stateVersion);
        visit(a);
        file.end();
    };
    section(identitySection, [&](auto& a) {
        a.Fixed32(config.boardId).Fixed32(config.cpuid).Fixed32(flashCrc);
        for (auto& bank : config.banks) a.Fixed32(bank.bytes).Fixed8(bank.columns);
        uint8_t edoram = 1;
        if (!config.sa1110) a.Fixed8(edoram);
    });
    section(cpuSection, [&](auto& a) {
        cpu->stateCpu(a);
        cpu->stateIcache(a);
        cpu->stateTlb(a);
        cpu->stateDcache(a);
        cpu->state(a);
    });
    section(socSection, [&](auto& a) {
        soc.state(a);
        a.Do64(cycleCount).Do64(elapsedNs).Do64(idleCount).Do64(nsRest);
    });
    section(ramSection, [&](auto& a) {
        for (auto& bank : ram) if (!bank.empty()) a.DoBuffer(bank.data(), bank.size());
    });
    section(boardSection, [&](auto& a) { hardware->save(a); });
    if (soc.mcpAudioTransfer) section(mcpAudioSection, [&](auto& a) { soc.stateMcpAudio(a); });
    if (soc.serialHostSeparate()) section(serialHostSection, [&](auto& a) { soc.stateSerialHost(a); });
    file.finish();
    return true;
}

bool Sa1110WinCeMachine::loadState(const uint8_t* data, size_t size, std::string& error) {
    if (!hardware->supportsState()) {
        error = "sessions are not supported by this board yet";
        return false;
    }
    StateContainerReader file;
    if (file.open(data, size) != StateContainerError::ok || file.coreRevision != stateVersion ||
        file.layoutFingerprint != stateLayout || file.flags) {
        error = "invalid SA-1110 machine state";
        return false;
    }
    const auto section = [&](uint32_t id, auto visit) {
        const auto* found = file.find(id);
        if (!found || found->version != stateVersion) return false;
        auto a = file.reader(*found);
        return visit(a) && a.complete();
    };
    if (!section(identitySection, [&](auto& a) {
        a.Fixed32(config.boardId).Fixed32(config.cpuid).Fixed32(flashCrc);
        for (auto& bank : config.banks) a.Fixed32(bank.bytes).Fixed8(bank.columns);
        uint8_t edoram = 1;
        if (!config.sa1110) a.Fixed8(edoram);
        return a.ok();
    })) {
        error = "the state needs the same board, RAM and firmware";
        return false;
    }
    auto cpu = std::make_unique<Sa1100SavedState>();
    if (!cpuSa1100CaptureState(cpuCore, *cpu) || !section(cpuSection, [&](auto& a) {
        cpu->stateCpu(a);
        cpu->stateIcache(a);
        cpu->stateTlb(a);
        cpu->stateDcache(a);
        cpu->state(a);
        return a.ok() && cpuArm920StateFits(cpuCore, *cpu);
    })) {
        error = "invalid StrongARM CPU state";
        return false;
    }
    Sa11x0 next = soc;
    uint64_t cycles = 0, ns = 0, idle = 0, rest = 0;
    if (!section(socSection, [&](auto& a) {
        next.state(a);
        a.Do64(cycles).Do64(ns).Do64(idle).Do64(rest);
        return a.ok() && idle <= cycles && rest < next.cpuHz();
    })) {
        error = "invalid SA-1110 peripheral state";
        return false;
    }
    const bool legacyMcpAudio = soc.mcpAudioTransfer && !file.find(mcpAudioSection);
    if (soc.mcpAudioTransfer && !legacyMcpAudio &&
        !section(mcpAudioSection, [&](auto& a) { next.stateMcpAudio(a); return a.ok(); })) {
        error = "invalid SA-1100 MCP audio state";
        return false;
    }
    if (soc.serialHostSeparate()) {
        // Sessions saved before the section existed start each serial host byte afresh.
        for (unsigned port = 1; port <= 3; ++port) next.clearSerialHostPhase(port);
        if (file.find(serialHostSection) &&
            !section(serialHostSection, [&](auto& a) { next.stateSerialHost(a); return a.ok(); })) {
            error = "invalid SA-1100 serial state";
            return false;
        }
    }
    const auto* savedRam = file.find(ramSection);
    size_t ramBytes = 0;
    for (auto& bank : ram) ramBytes += bank.size();
    if (!savedRam || savedRam->version != stateVersion || savedRam->size != ramBytes ||
        !section(boardSection, [&](auto& a) { return hardware->load(a); })) {
        error = "invalid SA-1110 RAM or board state";
        return false;
    }
    if (legacyMcpAudio) next.restoreLegacyMcpAudio();
    auto ramReader = file.reader(*savedRam);
    for (auto& bank : ram) if (!bank.empty()) ramReader.DoBuffer(bank.data(), bank.size());
    soc = std::move(next);
    cycleCount = cycles;
    elapsedNs = ns;
    refreshFlashDecode();
    hardware->stateReplaced();
    if (link) link->replaced();
    if (usbDevice) usbDevice->replaced();
    if (usbHost.replaced) usbHost.replaced(usbHost.context);
    idleCount = idle;
    nsRest = rest;
    ostSample = ostPrevious = {};
    ostPeriod = 0;
    bootKeyPollPhase = 0;
    clearModemPollWatch();
    cpuSa1100ApplyState(cpuCore, *cpu);
    if (config.fast) cpuDropTranslatedCode(cpuCore);
    interruptPins = (cpu->waitingIrqs ? 1 : 0) | (cpu->waitingFiqs ? 2 : 0);
    updateInterrupts();
    stopped = {};
    return true;
}
