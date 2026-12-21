#include "newton_machine.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "CPU.h"
#include "arm710_cost.h"
#include "arm920_state.h"
#include "machine_state_archive.h"
#include "CPEndian.h"
#include "RAM.h"
#include "ROM.h"
#include "xscale_cost.h"
#include "mem.h"
#include "newton_image.h"
#include "mem_open_bus.h"
#include "memory_buffer.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "system_state.h"

namespace {
constexpr uint32_t romSize = 4u << 20, romMirror = 8u << 20;
constexpr uint32_t firstRam = 0x01000000, secondRam = 0x01200000;
constexpr uint32_t firstSize = 512u << 10, secondSize = 128u << 10;
}

NewtonMachine::NewtonMachine(bool lindy, unsigned chips, bool dante)
    : runt(lindy, dante), internalFlash(chips), flashChips(chips) {}

std::unique_ptr<NewtonMachine> NewtonMachine::create(std::vector<uint8_t> image, DeviceType5 device, uint32_t memorySize) {
    const bool mp130 = device == deviceTypeNewtonMp130;
    const uint32_t imageSize = mp130 ? 2 * romSize : romSize;
    const uint32_t lowSize = mp130 ? 2 * firstSize : firstSize;
    if (image.size() != imageSize || !newtonImage::RunsRunt(device)) return {};
    const bool lindy = !newtonImage::IsFirstBoard(device);
    const bool compact = device == deviceTypeMotorolaMarco ||
                         (device == deviceTypeNewtonMp120 && memorySize == (1u << 20));
    const bool hasInternalFlash = device == deviceTypeNewtonMp120 || device == deviceTypeMotorolaMarco || mp130;
    const unsigned chips = hasInternalFlash ? (compact ? 1 : 3) : 0;
    auto m = std::unique_ptr<NewtonMachine>(new NewtonMachine(lindy, chips, mp130));
    // The core stores little-endian words. BE-32 subword lanes are set by the guest's CP15.
    for (size_t i = 0; i < image.size(); i += 4) std::reverse(image.begin() + i, image.begin() + i + 4);
    m->romCrc = crc::CRC32(image.data(), image.size());
    m->romBytes = std::move(image);
    constexpr uint32_t secondWindow = 4 * secondSize;
    if (!memoryBufferAllocate(&m->lowRam, lowSize) ||
        (!chips && !memoryBufferAllocate(&m->highRam, lindy ? secondWindow : secondSize))) return {};
    m->mem = memInit();
    m->runt.setDmaMemory(runtDmaByte, m.get());
    m->rom = romInit(m->mem, 0, m->romBytes.data(), imageSize);
    m->firstBank = ramInit(m->mem, nullptr, firstRam, lowSize, &m->lowRam, true);
    ramSetNoFramebuffer(m->firstBank);

    // The upper bank is byte-wide on the first board and word-wide on Lindy.
    if (chips) {
        if (!memRegionAdd(m->mem, secondRam, NewtonInternalFlash::windowSize, boardAccess, m.get())) return {};
    } else if (lindy) {
        m->secondBank = ramInit(m->mem, nullptr, secondRam, secondWindow, &m->highRam, false);
        ramSetNoFramebuffer(m->secondBank);
    } else if (!memRegionAdd(m->mem, secondRam, secondWindow, byteSram, m.get())) return {};

    // The lower SRAM repeats across its chip select.
    if ((!mp130 && !memRegionAddOpenBus(m->mem, romSize, romSize)) ||
        !memRegionAdd(m->mem, romMirror, imageSize, mirrorAccess, m->rom) ||
        (!mp130 && !memRegionAddOpenBus(m->mem, romMirror + romSize, romSize)) ||
        !memRegionAdd(m->mem, firstRam + lowSize, secondRam - firstRam - lowSize, sramMirror, m.get()) ||
        (!chips && !memRegionAddOpenBus(m->mem, secondRam + secondWindow, 0x01300000 - secondRam - secondWindow)) ||
        !memRegionAdd(m->mem, chips ? 0x01400000 : 0x01300000,
                      0xffffffffu - (chips ? 0x01400000 : 0x01300000), boardAccess, m.get())) return {};
    m->patches = initPatchDispatch();
    m->pace = std::make_unique<PacePatch>();
    m->state = createSystemState();
    m->cpu = cpuInit(0, m->mem, ARM_MEMORY_SYSTEM_MMU, false, false, -1, arm610CpuId, 0, m->patches,
                     m->pace.get(), m->state, ArmCpuModel::arm610, false, {}, false);
    patchDispatchSetCpu(m->patches, m->cpu);
    cpuSetCostModel(m->cpu, true, uint8_t(cost::Core::arm710t), true);
    return m;
}

NewtonMachine::~NewtonMachine() {
    cpuArm920Destroy(cpu);
    if (patches) destroyPatchDispatch(patches);
    if (rom) romRelease(rom);
    std::free(firstBank);
    std::free(secondBank);
    std::free(state);
    std::free(mem);
    if (lowRam.buffer) memoryBufferRelease(&lowRam);
    if (highRam.buffer) memoryBufferRelease(&highRam);
}

void NewtonMachine::setBusTrace(BusTrace callback, void* context) {
    trace = callback;
    traceContext = context;
}

void NewtonMachine::updateIrq() {
    if (irqRaised != runt.irq()) {
        irqRaised = runt.irq();
        cpuIrq(cpu, false, irqRaised);
    }
    if (fiqRaised != runt.fiq()) {
        fiqRaised = runt.fiq();
        cpuIrq(cpu, true, fiqRaised);
    }
}

uint32_t NewtonMachine::step() {
    if (busStopped) return 0;
    const auto ran = cpuCycleAnyKind(cpu, 1);
    runt.advance(clocks());
    updateIrq();
    return ran;
}

bool NewtonMachine::runTo(uint64_t deadline) {
    static const bool singleStep = [] {
        const char* value = std::getenv("FROND_NEWTON_SINGLE_STEP");
        return value && std::strcmp(value, "1") == 0;
    }();
    auto now = clocks();
    while (now < deadline && !busStopped) {
        const auto boundary = std::min(deadline, runt.nextEventClock());
        if (singleStep || trace || irqRaised || fiqRaised || boundary <= now + 1) {
            if (!step()) return false;
        } else {
            const auto budget = uint32_t(std::min<uint64_t>(boundary - now, UINT32_MAX));
            runningBatch = true;
            const auto ran = cpuCycleAnyKind(cpu, budget);
            runningBatch = false;
            if (!ran) return false;
            runt.advance(clocks());
            updateIrq();
        }
        now = clocks();
    }
    return !busStopped;
}

uint32_t NewtonMachine::pc() const { return cpuGetRegisters(cpu)[15]; }
uint32_t NewtonMachine::cpsr() const { return cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR); }
uint64_t NewtonMachine::clocks() const { return cpuCoreCycles(cpu); }

bool NewtonMachine::readRamWord(uint32_t pa, uint32_t& value) const {
    if (pa & 3) return false;
    if (pa >= firstRam && pa < secondRam) {
        const auto* data = ramResolveAddress(firstBank, firstRam + (pa - firstRam) % lowRam.size, sizeof(value));
        if (!data) return false;
        std::memcpy(&value, data, sizeof(value));
        value = le32toh(value);
        return true;
    }
    if (highRam.buffer && pa >= secondRam && pa < secondRam + 4 * secondSize) {
        if (secondBank) {
            std::memcpy(&value, highRam.buffer + (pa - secondRam), sizeof(value));
            value = le32toh(value);
        } else value = highRam.buffer[(pa - secondRam) / 4];
        return true;
    }
    return false;
}

bool NewtonMachine::sramMirror(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
    auto& m = *static_cast<NewtonMachine*>(context);
    return ramAccessF(m.firstBank, firstRam + (pa - firstRam) % m.lowRam.size, size, write, data);
}

bool NewtonMachine::byteSram(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
    auto& m = *static_cast<NewtonMachine*>(context);
    auto* buffer = static_cast<uint8_t*>(data);
    if (!write) std::memset(buffer, 0, size);
    for (unsigned lane = (0u - pa) & 3u; lane < size; lane += 4) {
        auto& byte = m.highRam.buffer[(pa - secondRam + lane) / 4];
        if (write) byte = buffer[lane];
        else buffer[lane] = byte;
    }
    return true;
}

bool NewtonMachine::mirrorAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
    return romAccessF(context, pa - romMirror, size, write, data);
}

bool NewtonMachine::runtDmaByte(void* context, uint32_t pa, bool write, uint8_t& value) {
    auto& m = *static_cast<NewtonMachine*>(context);
    if (pa >= firstRam && pa < firstRam + m.lowRam.size)
        return ramAccessF(m.firstBank, pa ^ 3u, 1, write, &value);
    if (m.secondBank && pa >= secondRam && pa < secondRam + 4 * secondSize)
        return ramAccessF(m.secondBank, pa ^ 3u, 1, write, &value);
    return false;
}

bool NewtonMachine::boardAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
    auto& m = *static_cast<NewtonMachine*>(context);
    const auto clocks = m.clocks();
    const bool handled = m.internalFlash.contains(pa)
        ? m.internalFlash.access(pa, size, write, static_cast<uint8_t*>(data))
        : m.runt.access(pa, size, write, data, clocks);
    if (handled) m.updateIrq();
    // MMIO stores and SCC data reads can move a peripheral deadline.
    const bool sccAccess = pa >= NewtonRunt::base + 0x8004 && pa <= NewtonRunt::base + 0x8108 && size == 1;
    const auto card = m.runt.pcCard().media();
    const bool cardIo = (card == NewtonPcCard::Type::modem || card == NewtonPcCard::Type::ethernet) &&
                        pa >= NewtonPcCard::attributeBase && pa < NewtonPcCard::commonBase + 2 * NewtonPcCard::windowSize;
    if (m.runningBatch && (write || sccAccess || cardIo || !handled || m.irqRaised || m.fiqRaised))
        cpuSetSlowPath(m.cpu, SLOW_PATH_REASON_RESCHEDULE);
    if (m.trace || !handled) {
        BusAccess access{clocks, cpuGetCurInstrPC(m.cpu), pa, 0, size, write};
        if ((write || handled) && size <= sizeof(access.value)) std::memcpy(&access.value, data, size);
        if (m.trace) m.trace(m.traceContext, access);
        if (!handled && !m.busStopped) {
            m.fault = access;
            m.busStopped = true;
        }
    }
    return handled;
}

std::vector<uint8_t> NewtonMachine::firmware() const {
    auto image = romBytes;
    for (size_t i = 0; i < image.size(); i += 4) std::reverse(image.begin() + i, image.begin() + i + 4);
    return image;
}

void NewtonMachine::reset(bool erase) {
    if (erase) {
        std::memset(lowRam.buffer, 0, lowRam.size);
        if (highRam.buffer) std::memset(highRam.buffer, 0, highRam.size);
        internalFlash.erase();
    }
    internalFlash.reset();
    runt.reset(clocks());
    updateIrq();
    cpuReset(cpu, 0);
    busStopped = false;
    fault = {};
}

namespace {
constexpr uint32_t newtonStateVersion = 1;
constexpr uint32_t boardState = stateFourcc("NOMP");
constexpr uint32_t serialState = stateFourcc("NSCC");
constexpr uint32_t audioState = stateFourcc("NAUD");
constexpr uint32_t pcCardState = stateFourcc("NPCC");
constexpr uint32_t flashState = stateFourcc("NFLA");
constexpr uint64_t layout = stateLayoutMix(0xcbf29ce484222325ull, boardState);

template <class A>
void cpuState(A& a, Arm920SavedState& cpu, Arm710CostState& cost) {
    cpu.stateCpuForModel(a, true);
    cpu.stateIcache(a);
    cpu.stateTlb(a);
    cost.state(a, true);
}
}

bool NewtonMachine::saveState(std::vector<uint8_t>& out, std::string& why) {
    auto cpuStateData = std::make_unique<Arm920SavedState>();
    Arm710CostState cost;
    if (busStopped || !cpuArm920CaptureState(cpu, *cpuStateData) || !cpuArm710CostCapture(cpu, cost)) {
        why = "the MessagePad cannot save at this instruction";
        return false;
    }
    StateContainerWriter file(out, newtonStateVersion, layout, 0);
    auto a = file.begin(boardState, newtonStateVersion);
    a.Fixed32(romCrc);
    cpuState(a, *cpuStateData, cost);
    runt.state(a, cost.clock);
    a.DoBuffer(lowRam.buffer, lowRam.size);
    if (highRam.buffer) a.DoBuffer(highRam.buffer, highRam.size);
    file.end();
    auto serial = file.begin(serialState, 3);
    runt.serialState(serial);
    runt.localTalkState(serial);
    runt.infraredState(serial);
    file.end();
    auto audio = file.begin(audioState, 1);
    runt.audioState(audio, cost.clock);
    file.end();
    if (runt.pcCard().media() != NewtonPcCard::Type::none) {
        auto card = file.begin(pcCardState, 1);
        runt.pcCardState(card);
        file.end();
    }
    if (internalFlash.fitted()) {
        auto flash = file.begin(flashState, 1);
        internalFlash.state(flash);
        file.end();
    }
    file.finish();
    return true;
}

bool NewtonMachine::loadState(const uint8_t* data, size_t size, std::string& why) {
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok ||
        file.coreRevision != newtonStateVersion || file.layoutFingerprint != layout) {
        why = "invalid MessagePad state";
        return false;
    }
    const auto* section = file.find(boardState);
    if (!section || section->version != newtonStateVersion) {
        why = "missing MessagePad board state";
        return false;
    }
    auto cpuStateData = std::make_unique<Arm920SavedState>();
    Arm710CostState cost;
    NewtonRunt board(runt.display().isSquirt(), runt.isDante());
    std::vector<uint8_t> ram(lowRam.size + highRam.size);
    if (!cpuArm920CaptureState(cpu, *cpuStateData)) {
        why = "the MessagePad cannot load at this instruction";
        return false;
    }
    auto a = file.reader(*section);
    a.Fixed32(romCrc);
    cpuState(a, *cpuStateData, cost);
    board.state(a, cost.clock);
    a.DoBuffer(ram.data(), ram.size());
    if (const auto* serial = file.find(serialState)) {
        auto reader = file.reader(*serial);
        board.serialState(reader);
        if (serial->version >= 2) board.localTalkState(reader);
        if (serial->version == 3) board.infraredState(reader);
        if (serial->version < 1 || serial->version > 3 || !reader.complete()) {
            why = "invalid MessagePad serial state";
            return false;
        }
    }
    if (const auto* audio = file.find(audioState)) {
        auto reader = file.reader(*audio);
        board.audioState(reader, cost.clock);
        if (audio->version != 1 || !reader.complete()) {
            why = "invalid MessagePad audio state";
            return false;
        }
    } else {
        board.restoreLegacySound(cost.clock);
    }
    if (const auto* card = file.find(pcCardState)) {
        auto reader = file.reader(*card);
        board.pcCardState(reader);
        if (card->version != 1 || !reader.complete()) {
            why = "invalid MessagePad PC Card state";
            return false;
        }
    }
    NewtonInternalFlash flash(flashChips);
    const auto* flashSection = file.find(flashState);
    if (flash.fitted() != bool(flashSection)) {
        why = "missing or unexpected MessagePad flash state";
        return false;
    }
    if (flashSection) {
        auto reader = file.reader(*flashSection);
        flash.state(reader);
        if (flashSection->version != 1 || !reader.complete()) {
            why = "invalid MessagePad flash state";
            return false;
        }
    }
    if (!a.complete() || !cpuArm920StateFits(cpu, *cpuStateData) || cpuStateData->icacheEnabled ||
        bool(cpuStateData->waitingFiqs) != board.fiq() || bool(cpuStateData->waitingIrqs) != board.irq()) {
        why = a.fixedMismatch() ? "the state belongs to another MessagePad ROM" : "invalid MessagePad board state";
        return false;
    }
    std::memcpy(lowRam.buffer, ram.data(), lowRam.size);
    if (highRam.buffer) std::memcpy(highRam.buffer, ram.data() + lowRam.size, highRam.size);
    internalFlash = std::move(flash);
    board.setBattery(runt.batterySetting());
    board.setBackupBattery(runt.backupBatteryLevel());
    runt.detachSerial();
    runt = std::move(board);
    runt.setDmaMemory(runtDmaByte, this);
    runt.setPcmOutput(pcmOutput, pcmContext);
    irqRaised = runt.irq();
    fiqRaised = runt.fiq();
    cpuArm920ApplyState(cpu, *cpuStateData);
    cpuArm710CostApply(cpu, cost);
    busStopped = false;
    fault = {};
    return true;
}
