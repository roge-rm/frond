#include "p900_machine.h"

#include "HostSerial.h"
#include "HostUartPort.h"
#include "modem/MRouterCable.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "CPU.h"
#include "h4350_doc.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/savestateAll.h"
#include "machine_state_archive.h"
#include "RAM.h"
#include "mem.h"
#include "pace_patch.h"
#include "p900_image.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "sync/Sha256.h"

namespace {
bool checkArmWord(void*, uint32_t word, uint8_t* note, uint8_t bit) {
    // Run coprocessor operations and instructions that can change status in the single-step path.
    if ((word & 0x0c000000) == 0x0c000000 || word >> 28 == 15 ||
        (word & 0x0fb000f0) == 0x01200000 || (word & 0x0fb00000) == 0x03200000 ||
        (word & 0x0e400000) == 0x08400000 ||
        ((word & 0x0c000000) == 0 && ((word >> 12) & 15) == 15 && (word & 0x00100000))) return false;
    note[2] |= bit;
    return true;
}
}

P900Machine::P900Machine(std::vector<uint8_t> nor, Core core, Engine requested, RamSize ram)
    : board(std::move(nor), &powerWaiting), model(core), engine(requested), ram(ram) {
    setOfflineSim(true);
    const auto& image = board.norImage();
    if (!image.empty()) originalNor = crc::CRC32(image.data(), image.size());
}

bool P900Machine::mountNorDrive(std::vector<uint8_t> image) {
    if (mem || image.empty()) return false;
    const auto identity = crc::CRC32(image.data(), image.size());
    if (!board.mountNorDrive(std::move(image))) return false;
    originalDisk = identity;
    return true;
}

bool P900Machine::mountDoc(std::vector<uint8_t> image) {
    const auto bytes = ram == RamSize::mib32 ? H4350Doc::clieRawBytes : H4350Doc::rawBytes;
    if (mem || image.size() != bytes) return false;
    const auto identity = crc::CRC32(image.data(), image.size());
    if (!board.mountDoc(std::move(image))) return false;
    originalDisk = identity;
    return true;
}

P900Machine::~P900Machine() {
    disconnectMRouter();
    disconnectSerial();
    if (processor) cpuArm920Destroy(processor);
    if (patches) destroyPatchDispatch(patches);
    delete pace;
    std::free(state);
    std::free(sramMap);
    std::free(dramMap);
    std::free(mem);
    memoryBufferRelease(&sram);
    memoryBufferRelease(&dram);
}

bool P900Machine::init() {
    if (!memoryBufferAllocate(&sram, 64 << 10) || !memoryBufferAllocate(&dram, (ram == RamSize::mib32 ? 32 : 16) << 20))
        return false;
    std::memset(sram.buffer, 0, sram.size);
    std::memset(dram.buffer, 0, dram.size);
    mem = memInit();
    sramMap = ramInit(mem, nullptr, 0x68000000, uint32_t(sram.size), &sram, false);
    dramMap = ramInit(mem, nullptr, 0xd0000000, uint32_t(dram.size), &dram, true);
    if (!sramMap || !dramMap || !board.map(mem, uint32_t(dram.size))) return false;
    ramSetNoFramebuffer(sramMap);
    ramSetNoFramebuffer(dramMap);
    board.setFrameRam(dramMap);
    patches = initPatchDispatch();
    pace = new PacePatch{};
    state = createSystemState();
    const bool arm926 = model == Core::arm926ejs;
    // The bootstrap validates its own address against the NOR span in the ROM table.
    processor = cpuInit(0x90000000, mem, ARM_MEMORY_SYSTEM_MMU, false, false, -1,
                        arm926 ? 0x41069265 : 0x41009200, 0, patches, pace, state,
                        arm926 ? ArmCpuModel::arm926ejs : ArmCpuModel::arm920t,
                        false, CpuDelayProfile::common, false);
    if (!processor || (engine == Engine::fast && !cpuArm926SetJit(processor, true))) return false;
    if (const char* skip = std::getenv("FROND_POLL_SKIP")) skipWait = std::strcmp(skip, "0") != 0;
    cpuArm920EnableWait(processor);
    cpuSetAbortLogLimit(processor, true);
    patchDispatchSetCpu(patches, processor);
    return true;
}

namespace {
constexpr uint64_t cablePollClocks = 156'000;
uint64_t ritaNanoseconds(uint64_t clocks) {
    // 156 MHz. Divide first so the multiplication also works for old sessions.
    return (clocks / 39) * 250 + (clocks % 39) * 250 / 39;
}
}

bool P900Machine::connectMRouter(frondNet::IpNetwork& network, bool pcConnect) {
    if (board.connectorAttached() || serial) return false;
    mRouter = std::make_unique<frondModem::MRouterCable>(network);
    nextCablePoll = clocks + cablePollClocks;
    board.setConnector(mRouterTransmit, this, hostUartCts | hostUartDsr | hostUartDcd, pcConnect);
    return true;
}

void P900Machine::disconnectMRouter() {
    if (!mRouter) return;
    board.setConnector(nullptr, nullptr, 0);
    mRouter->Close();
    mRouter.reset();
    nextCablePoll = 0;
}

bool P900Machine::restartAsked() {
    return hardware().phoneBaseband().restartAsked(mRouter != nullptr);
}

bool P900Machine::mRouterIpOpen() const {
    return mRouter && mRouter->IpOpen();
}

void P900Machine::mRouterTransmit(void* context, uint8_t value, uint64_t clocks) {
    auto& machine = *static_cast<P900Machine*>(context);
    machine.mRouter->Receive(value, ritaNanoseconds(clocks));
}

void P900Machine::pollMRouter() {
    uint8_t bytes[64];
    const auto capacity = std::min(sizeof(bytes), board.connectorReceiveSpace());
    const auto count = mRouter->Send(bytes, capacity, ritaNanoseconds(clocks));
    for (size_t i = 0; i < count; ++i) board.connectorReceive(bytes[i]);
    nextCablePoll = clocks + cablePollClocks;
}

bool P900Machine::connectSerial(const std::string& spec, std::string& endpoint, std::string& why) {
    if (board.connectorAttached() || serial) {
        why = "The P900 connector is already in use";
        return false;
    }
    HostSerial::Config config;
    if (!HostSerial::Parse(spec, config) || config.kind == HostSerial::Kind::off ||
        config.kind == HostSerial::Kind::syncManager) {
        why = "Choose pty, tcp:PORT or unix:PATH for the P900 connector";
        return false;
    }
    auto cable = std::make_unique<HostByteLink>();
    if (!cable->Open(config, why, true)) return false;
    cable->SetReceiveWindow(true, 0);
    endpoint = cable->Endpoint();
    serial = std::move(cable);
    pollSerial();
    return true;
}

void P900Machine::disconnectSerial() {
    if (!serial) return;
    board.setConnector(nullptr, nullptr, 0);
    serial.reset();
    serialPeer = 0;
    serialInputs = 0;
    nextCablePoll = 0;
}

void P900Machine::serialTransmit(void* context, uint8_t value, uint64_t) {
    auto& machine = *static_cast<P900Machine*>(context);
    machine.serial->SendForPeer(&value, 1, machine.serialPeer);
}

void P900Machine::pollSerial() {
    const auto generation = serial->PeerGeneration();
    const bool connected = serial->Connected();
    if (board.connectorAttached() && (!connected || generation != serialPeer)) {
        board.setConnector(nullptr, nullptr, 0);
        serialInputs = 0;
    }
    if (connected) {
        serialPeer = generation;
        const auto space = serial->SendSpace();
        uint8_t inputs = hostUartDsr | hostUartDcd;
        if (space >= HostSerial::queueBytes / 2 ||
            ((serialInputs & hostUartCts) && space >= HostSerial::queueBytes / 4)) inputs |= hostUartCts;
        if (inputs != serialInputs) {
            serialInputs = inputs;
            board.setConnector(serialTransmit, this, inputs);
        }
        uint8_t bytes[64];
        const auto count = serial->Receive(bytes, std::min(sizeof(bytes), board.connectorReceiveSpace()));
        if (serial->PeerGeneration() == serialPeer)
            for (size_t i = 0; i < count; ++i) board.connectorReceive(bytes[i]);
    }
    nextCablePoll = clocks + cablePollClocks;
}

uint32_t P900Machine::run(uint32_t limit, uint32_t stopPc) {
    if (!limit || board.fault() || cpuGetRegisters(processor)[15] == stopPc) return 0;
    if (irq != board.irq()) cpuIrq(processor, false, irq = board.irq());
    if (fiq != board.fiq()) cpuIrq(processor, true, fiq = board.fiq());
    if (irq || fiq) {
        if (cpuArm920Waiting(processor)) cpuArm920EndWait(processor);
        powerWaiting = false;
    }

    if (nextCablePoll) limit = std::min<uint64_t>(limit, nextCablePoll - clocks);
    const bool fast = engine == Engine::fast;
    const bool arm926 = model == Core::arm926ejs;
    // Timer reads stay constant before the next tick, which can also raise an interrupt.
    const uint32_t budget =
        arm926 ? std::min({limit, RitaTimer::clocksToTick(clocks), board.clocksToEvent()}) : 1;
    const bool clockWasSleeping = board.clockSleepRequested();
    uint32_t spent = 0;
    uint32_t steps = 0;
    if (cpuArm920Waiting(processor) || powerWaiting) {
        spent = steps = skipWait ? budget : 1;
    } else if (budget > 1 && !cpuStepInterruptDue(cpuStepView(processor))) {
        ArmExactRun slice{};
        board.observe(&slice);
        if (fast)
            spent = cpuArm926RunTimedFast(processor, budget, stopPc, checkArmWord, nullptr, &slice);
        else
            spent = cpuArm926RunExact(processor, budget, budget, &stopPc, 1, 0, 0, checkArmWord, nullptr, &slice);
        board.observe(nullptr);
        steps = slice.count;
    }

    if (!spent) {
        spent = cpuCycleAnyKind(processor, 1);
        steps = 1;
    }
    // EPower requests board sleep after scheduling its wake compare.
    if (!clockWasSleeping && board.clockSleepRequested()) powerWaiting = true;
    clocks += spent;
    board.advance(clocks);
    if (nextCablePoll && clocks >= nextCablePoll) {
        if (mRouter) pollMRouter();
        else if (serial) pollSerial();
    }
    return steps;
}

namespace {
constexpr uint32_t sessionRevision = 2;
constexpr uint32_t audioSection = stateFourcc("DAC0");
constexpr uint32_t cameraSection = stateFourcc("CAM0");
constexpr uint32_t memoryStickSection = stateFourcc("MSC0");
constexpr uint32_t bluetoothSection = stateFourcc("RBT0");
constexpr uint32_t phoneSection = stateFourcc("PHN0");
constexpr uint32_t linksSection = stateFourcc("LNK0");
constexpr uint32_t machineSection = stateFourcc("P900");
constexpr uint64_t sessionLayout = machineSection;
constexpr uint32_t clockSleepFlag = 1;
struct CpuSession {
    ArmCpu* cpu;
    template <typename Archive> void Save(Archive& out) { cpuSave(cpu, out); }
    template <typename Archive> void Load(Archive& in) { cpuLoad(cpu, in); }
};
}

bool P900Machine::saveState(std::vector<uint8_t>& out, std::string& why, bool externalStick) {
    if (model != Core::arm926ejs) {
        why = "P900 live sessions require ARM926EJ-S";
        return false;
    }
    if (!processor || board.fault()) {
        why = "P900 is not at a resumable instruction boundary";
        return false;
    }
    CpuSession target{processor};
    Savestate<ChunkType> cpuState;
    if (!cpuState.Save(target)) {
        why = "could not save P900 CPU state";
        return false;
    }
    why.clear();
    StateContainerWriter file(out, sessionRevision, sessionLayout, powerWaiting ? clockSleepFlag : 0);
    auto a = file.begin(machineSection, sessionRevision);
    auto core = uint8_t(model);
    auto norIdentity = originalNor, diskIdentity = originalDisk;
    auto now = clocks;
    auto irqLine = irq, fiqLine = fiq;
    a.Fixed8(core).Fixed32(norIdentity).Fixed32(diskIdentity).Do64(now)
        .DoBool(irqLine).DoBool(fiqLine);
    std::vector<uint8_t> cpuBytes(cpuState.GetSize());
    std::memcpy(cpuBytes.data(), cpuState.GetBuffer(), cpuBytes.size());
    a.DoVector(cpuBytes, 16u << 20);
    a.DoBuffer(sram.buffer, sram.size).DoBuffer(dram.buffer, dram.size);
    board.archive(a, clocks);
    auto offlineSim = offlineSimPresent();
    a.DoBool(offlineSim);
    file.end();
    // The Memory Stick controller registers XMSDriver programs at boot, for every model.
    auto stick = file.begin(memoryStickSection, board.memoryStickAttached() ? 2 : 1);
    if (board.memoryStickAttached()) board.archiveStick(stick, externalStick);
    else board.archiveEmptyStick(stick);
    file.end();
    auto audio = file.begin(audioSection, 4);
    board.archiveAudio(audio, clocks);
    file.end();
    auto camera = file.begin(cameraSection, 1);
    board.archiveCamera(camera);
    file.end();
    board.bluetoothAddress();
    auto bluetoothState = file.begin(bluetoothSection, 2);
    board.archiveBluetooth(bluetoothState, 2);
    file.end();
    auto phone = file.begin(phoneSection, 1);
    board.archivePhone(phone);
    file.end();
    bool pcCable = board.pcConnectorAttached(), pcBreak = board.pcConnectorBreakPending();
    bool cable = board.connectorAttached() && !pcCable, radio = board.bluetoothAttached();
    if (cable || radio || pcCable || pcBreak) {
        auto links = file.begin(linksSection, pcCable || pcBreak ? 2 : 1);
        links.DoBool(cable).DoBool(radio);
        if (pcCable || pcBreak) links.DoBool(pcCable).DoBool(pcBreak);
        file.end();
    }
    file.finish();
    return true;
}

std::unique_ptr<P900Machine> P900Machine::reopen(std::vector<uint8_t> nor, std::vector<uint8_t> disk,
                                                 Core core, Engine engine, const uint8_t* data,
                                                 size_t size, std::string& why, RamSize ram,
                                                 RitaBoard* mediaSource, bool swapStick) {
    if (core != Core::arm926ejs) {
        why = "P900 live sessions require ARM926EJ-S";
        return {};
    }
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok ||
        (file.coreRevision != 1 && file.coreRevision != sessionRevision) ||
        file.layoutFingerprint != sessionLayout || (file.flags & ~clockSleepFlag)) {
        why = "not a supported P900 session, or a damaged one";
        return {};
    }
    const auto* section = file.find(machineSection);
    if (!section || section->version != file.coreRevision) {
        why = "P900 session has no supported machine state";
        return {};
    }

    const bool p800 = nor.size() == p900Image::p800CoreNorBytes;
    auto machine = std::make_unique<P900Machine>(std::move(nor), core, engine, ram);
    const bool mounted = p800 ? machine->mountNorDrive(std::move(disk))
                              : (disk.empty() || machine->mountDoc(std::move(disk)));
    if (!mounted || !machine->init()) {
        why = "could not initialise P900 firmware for the session";
        return {};
    }
    auto a = file.reader(*section);
    auto coreId = uint8_t(core);
    a.Fixed8(coreId).Fixed32(machine->originalNor).Fixed32(machine->originalDisk)
        .Do64(machine->clocks).DoBool(machine->irq).DoBool(machine->fiq);
    std::vector<uint8_t> cpuBytes;
    a.DoVector(cpuBytes, 16u << 20);
    a.DoBuffer(machine->sram.buffer, machine->sram.size)
        .DoBuffer(machine->dram.buffer, machine->dram.size);
    machine->board.archive(a, machine->clocks);
    const auto* stickSection = file.find(memoryStickSection);
    if (stickSection && stickSection->version == 1) {
        auto stick = file.reader(*stickSection);
        machine->board.archiveEmptyStick(stick);
        a.Require(stick.complete(), "Rita Memory Stick state");
    } else if (!stickSection && ram == RamSize::mib32) {
        // Older P910 sessions keep these registers at the end of the machine section.
        machine->board.archiveEmptyStick(a);
    }
    // Revision 1 had no saved card and reopened with it absent.
    bool offlineSim = false;
    if (file.coreRevision >= 2) a.DoBool(offlineSim);
    machine->setOfflineSim(offlineSim);
    if (const auto* section = file.find(audioSection)) {
        auto audio = file.reader(*section);
        machine->board.archiveAudio(audio, machine->clocks, section->version);
        a.Require(section->version >= 1 && section->version <= 4 && audio.complete(), "Rita audio state");
    }
    if (const auto* section = file.find(cameraSection)) {
        auto camera = file.reader(*section);
        machine->board.archiveCamera(camera);
        a.Require(section->version == 1 && camera.complete(), "Rita camera state");
    }
    const auto* localController = file.find(bluetoothSection);
    const unsigned bluetoothVersion = localController ? localController->version : 0;
    if (localController) {
        auto bluetoothState = file.reader(*localController);
        machine->board.archiveBluetooth(bluetoothState, bluetoothVersion);
        a.Require((bluetoothVersion == 2 || (bluetoothVersion == 1 && ram == RamSize::mib32)) &&
                      bluetoothState.complete(), "Rita Bluetooth state");
    }
    if (const auto* section = file.find(phoneSection)) {
        auto phone = file.reader(*section);
        machine->board.archivePhone(phone);
        a.Require(section->version == 1 && phone.complete(), "P-series phone state");
    } else {
        machine->board.restorePhone();
    }
    bool cable = false, radio = false, pcCable = false, pcBreak = false;
    if (const auto* section = file.find(linksSection)) {
        auto links = file.reader(*section);
        links.DoBool(cable).DoBool(radio);
        if (section->version == 2) links.DoBool(pcCable).DoBool(pcBreak);
        a.Require((section->version == 1 || section->version == 2) &&
                      !(cable && pcCable) && links.complete(), "Rita host links");
    }
    if (a.ok()) machine->board.restoreDisconnectedLinks(cable, radio, bluetoothVersion, pcCable, pcBreak);
    machine->powerWaiting = file.flags & clockSleepFlag;
    a.Require(!machine->powerWaiting || machine->board.clockSleepRequested(), "P900 power state");
    CpuSession target{machine->processor};
    SavestateLoader<ChunkType> loader;
    if (!a.complete() || !loader.Load(cpuBytes.data(), cpuBytes.size(), target)) {
        why = a.fixedMismatch() ? "session has different P900 firmware or core"
                                : "invalid P900 session state";
        if (a.detail()) why += std::string(": ") + a.detail();
        return {};
    }
    if (stickSection && stickSection->version != 1) {
        auto stick = file.reader(*stickSection);
        if (stickSection->version != 2 || !machine->board.archiveStick(stick, mediaSource, swapStick)) {
            why = "Invalid Rita Memory Stick state or missing card image";
            return {};
        }
    } else if (mediaSource && mediaSource->memoryStickAttached()) {
        // A sidecar found beside an empty-slot state stays available for insertion.
        machine->board.moveMemoryStickFrom(*mediaSource);
    }
    why.clear();
    return machine;
}

std::unique_ptr<P900Machine> P900Machine::reset(const std::vector<uint8_t>* factoryDisk,
                                               std::string* error, bool moveStick) {
    if (error) error->clear();
    if (factoryDisk && (factoryDisk->empty() ||
                       crc::CRC32(factoryDisk->data(), factoryDisk->size()) != originalDisk)) {
        if (error) *error = "The factory C: drive image is missing or doesn't match.";
        return {};
    }
    auto machine = std::make_unique<P900Machine>(board.norImage(), model, engine, ram);
    const auto* driveNor = board.norDrive();
    auto disk = factoryDisk ? *factoryDisk : (driveNor ? driveNor->image() : board.docImage());
    const bool mounted = driveNor ? machine->mountNorDrive(std::move(disk))
                                  : (disk.empty() || machine->mountDoc(std::move(disk)));
    if (!mounted || !machine->init()) {
        if (error) *error = "Couldn't mount the C: drive or initialise the phone.";
        return {};
    }
    machine->originalNor = originalNor;
    machine->originalDisk = originalDisk;
    machine->board.setBattery(board.batterySetting());
    machine->board.setBluetoothAddress(board.bluetoothAddress());
    machine->setOfflineSim(offlineSimPresent());
    machine->board.phoneBaseband().keepPhone(board.phoneBaseband(), factoryDisk != nullptr);
    if (moveStick) {
        const bool inserted = board.memoryStickInserted();
        machine->board.moveMemoryStickFrom(board);
        if (inserted) machine->board.setMemoryStickInserted(true);
    } else if (board.memoryStickAttached()) {
        std::vector<uint8_t> card;
        bool writeProtected = false;
        if (!board.exportMemoryStick(card, writeProtected) ||
            !machine->board.attachMemoryStick(std::move(card), writeProtected)) {
            if (error) *error = "Couldn't carry the Memory Stick over to the reset phone.";
            return {};
        }
    }
    board.infraredReplaced();
    return machine;
}

std::string P900Machine::ramDigest() const {
    return frondSync::Sha256Hex(sram.buffer, sram.size) + frondSync::Sha256Hex(dram.buffer, dram.size);
}
