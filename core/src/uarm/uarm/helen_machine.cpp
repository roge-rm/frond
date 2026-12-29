#include "helen_machine.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "CPCrc.h"
#include "helen_cover.h"
#include "helen_doc_image.h"
#include "helen_mmc.h"
#include "machine_state_archive.h"
#include "memory_buffer.h"
#include "nokia_dsp.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint32_t sessionRevision = 1;
constexpr uint32_t machineSection = stateFourcc("HELN"), socSection = stateFourcc("OMAP"), ramSection = stateFourcc("RAM0"),
                   diskSection = stateFourcc("DISK"), coverSection = stateFourcc("COVR"),
                   cardSection = stateFourcc("CARD"), soundSection = stateFourcc("SOND"), radioSection = stateFourcc("RADO"),
                   packetSection = stateFourcc("HPDP"), circuitSection = stateFourcc("HCSD"),
                   wifiSection = stateFourcc("HWIF"), cameraSection = stateFourcc("HCAM");
constexpr uint32_t sdramBase = 0x10000000;

const HelenOmap1510Board* boardFor(HelenMachine::Model model) {
    switch (model) {
        case HelenMachine::Model::nokia9300: return &helenBoard;
        case HelenMachine::Model::nokia9500: return &helen9500Board;
        case HelenMachine::Model::nokia9300i: return &helen9300iBoard;
    }
    return nullptr;
}
}  // namespace

HelenMachine::HelenMachine(const HelenOmap1510Board& board, std::vector<uint8_t> image, Engine engine)
    : board(board), core(std::move(image)), engine(engine), coreCheck(crc::CRC32(core.data(), core.size())),
      cmt(board.cpuHz) {}

HelenMachine::~HelenMachine() {
    soc.reset();
    if (nand) nandDestroy(nand);
}

bool HelenMachine::insertDisk(std::vector<uint8_t> image) {
    if (image.size() != HelenDoc::imageSize) return false;
    diskCheck = crc::CRC32(image.data(), image.size());
    constexpr NandSpecs specs{DiskOnChip::rowSize,
                              HelenDoc::floorCount * DiskOnChip::rowCount / DiskOnChip::rowsPerBlockPair,
                              7, 0, 0, {}};
    const MemoryBuffer page{diskPage.size(), sizeof(diskPageDirty), diskPage.data(), &diskPageDirty, true};
    nand = nandInit(nullptr, &page, {[](void*, uint32_t) {}, nullptr}, image.size(), &specs, nullptr, nullptr);
    if (!nand || !nandReplaceData(nand, std::move(image))) return false;
    // A saved machine keeps the pages written from here on.
    nandTrackWrites(nand, true);
    disk = std::make_unique<DiskOnChip>(nand, HelenDoc::floorCount);
    return true;
}

std::vector<uint8_t> HelenMachine::diskImage() const {
    if (!nand) return {};
    const auto data = nandGetData(nand);
    const auto* bytes = static_cast<const uint8_t*>(data.data);
    return {bytes, bytes + data.size};
}

bool HelenMachine::start() {
    auto next = std::make_unique<HelenOmap1510>(board);
    std::copy(core.begin(), core.end(), next->sdram() + (coreAddress - sdramBase));
    if (engine == Engine::fast && !next->enableFast()) return false;
    next->setTrace(observe, this);
    next->setPhone(&cmt);
    if (disk) next->setDiskOnChip(disk.get());
    if (soc) {
        next->preserveRtcFrom(*soc);
        next->preserveBluetoothFrom(*soc, false);
        if (infraredHooks.replaced) infraredHooks.replaced(infraredHooks.context);
        if (infraredHooks.read) next->setSerialHooks(true, &infraredHooks);
        next->setHelenLid(soc->helenLidOpen());
        if (cardPresent()) next->insertHelenCard(cardLocked);
    }
    soc = std::move(next);
    return true;
}

std::unique_ptr<HelenMachine> HelenMachine::create(Model model, std::vector<uint8_t> core, Engine engine,
                                                   std::vector<uint8_t> disk) {
    const auto* board = boardFor(model);
    if (!board || core.empty() || core.size() > loaderRecord - coreAddress) return nullptr;
    std::unique_ptr<HelenMachine> machine(new HelenMachine(*board, std::move(core), engine));
    if (!disk.empty() && !machine->insertDisk(std::move(disk))) return nullptr;
    return machine->start() ? std::move(machine) : nullptr;
}

void HelenMachine::setInfraredHooks(const SerialHostHooks* hooks) {
    infraredHooks = hooks ? *hooks : SerialHostHooks{};
    soc->setSerialHooks(true, hooks);
}

void HelenMachine::restart() {
    const uint64_t clocks = soc->restarting() ? soc->restartClock() : soc->cycles();
    cmt.restart(clocks);
    if (disk) disk->Reset();
    // The engine has already started once, so this doesn't fail.
    if (!start()) return;
    past += clocks;
    setAudioQueue(audioQueue);
    setMicrophoneSource(microphone);
    setMicrophoneFenced(microphoneFenced);
    ++restartCount;
    coverAt = UINT64_MAX;
}

bool HelenMachine::insertCard(bool locked) {
    cardLocked = locked;
    openCover();
    return soc->insertHelenCard(locked);
}

void HelenMachine::ejectCard() {
    openCover();
    soc->ejectHelenCard();
}

// The ROM looks at the slot again half a second after the cover's switch changes. Card detect tells it
// nothing, as it never lets that interrupt through.
void HelenMachine::openCover() {
    if (!soc->cycles()) return;
    soc->setHelenBatteryCover(true);
    coverAt = elapsed() + board.cpuHz;
}

void HelenMachine::closeCover() {
    coverAt = UINT64_MAX;
    soc->setHelenBatteryCover(false);
}

void HelenMachine::protectCard(bool locked) {
    cardLocked = locked;
    soc->helenCard().slot.setWriteProtect(locked);
}

void HelenMachine::setAudioQueue(AudioQueue* queue) {
    audioQueue = queue;
    soc->setAudioQueue(queue, past);
}

void HelenMachine::setMicrophoneSource(const AudioInputSource* source) {
    microphone = source;
    soc->setMicrophoneSource(source);
}

void HelenMachine::setMicrophoneFenced(bool fenced) {
    microphoneFenced = fenced;
    soc->setMicrophoneFenced(fenced);
}

bool HelenMachine::cardPresent() const { return soc->helenCard().slot.present(); }

void HelenMachine::setTrace(HelenOmap1510::Trace callback, void* context) {
    trace = callback;
    traceContext = context;
}

void HelenMachine::observe(void* context, const HelenOmap1510::Access& access) {
    auto& self = *static_cast<HelenMachine*>(context);
    if (!access.mapped && !self.lastFault.size) self.lastFault = access;
    if (self.trace) self.trace(self.traceContext, access);
}

bool HelenMachine::step(uint64_t until) {
    if (elapsed() >= coverAt) closeCover();
    until = std::min(until, coverAt);
    if (!soc->passWait(until - past)) soc->step();
    if (soc->restarting()) restart();
    return !soc->stopped();
}

bool HelenMachine::run(uint64_t until) {
    while (elapsed() < until && !soc->stopped()) {
        if (elapsed() >= coverAt) closeCover();
        soc->runUntil(std::min(until, coverAt) - past);
        if (soc->restarting()) restart();
    }
    return !soc->stopped();
}

template <class A> void HelenMachine::archive(A& a) {
    a.Fixed32(coreCheck).Fixed32(diskCheck).Do64(past).Do32(restartCount);
    cmt.archive(a);
}

template <class A> void HelenMachine::archiveSound(A& a) {
    cmt.services().archiveTone(a);
    soc->helenSound().archive(a);
}

bool HelenMachine::saveState(std::vector<uint8_t>& out, std::string& why) const {
    auto& self = const_cast<HelenMachine&>(*this);
    if (soc->stopped()) {
        why = "The Nokia has stopped and can't be saved.";
        return false;
    }
    Savestate<ChunkType> hardware;
    NandPages pages;
    if (!hardware.Save(*soc) || (nand && !nandTakeTracked(nand, pages))) {
        why = "Couldn't save the Nokia's hardware.";
        return false;
    }
    StateContainerWriter file(out, sessionRevision, machineSection, 0);
    auto machine = file.begin(machineSection, sessionRevision);
    self.archive(machine);
    file.end();
    file.begin(socSection, sessionRevision).DoBuffer(hardware.GetBuffer(), hardware.GetSize());
    file.end();
    file.begin(ramSection, sessionRevision).DoBuffer(soc->sdram(), board.dramSize);
    file.end();
    auto rows = file.begin(diskSection, sessionRevision);
    for (auto& [page, bytes] : pages) rows.Do32(page).DoBuffer(bytes.data(), bytes.size());
    file.end();
    auto cover = file.begin(coverSection, HelenCover::version);
    soc->helenCover().archive(cover);
    bool powered = self.cmt.services().isPowered();
    cover.DoBool(powered);
    file.end();
    auto card = file.begin(cardSection, sessionRevision);
    card.DoString(cardPresent() ? sdCardGetId() : "", SD_CARD_ID_MAX_LEN).DoBool(self.cardLocked).Do64(self.coverAt);
    soc->helenCard().archive(card);
    file.end();
    auto sound = file.begin(soundSection, sessionRevision);
    self.archiveSound(sound);
    file.end();
    auto radio = file.begin(radioSection, sessionRevision);
    self.cmt.services().archiveRadio(radio, soc->cycles());
    file.end();
    if (self.cmt.services().hasPacketPipe()) {
        auto packet = file.begin(packetSection, sessionRevision);
        self.cmt.services().archivePacket(packet);
        file.end();
    }
    if (self.cmt.services().hasCircuitPipe()) {
        auto circuit = file.begin(circuitSection, sessionRevision);
        self.cmt.services().archiveCircuit(circuit);
        file.end();
    }
    if (board.helen9500 || board.helen9300i) {
        auto wifi = file.begin(wifiSection, sessionRevision);
        soc->saveHelenWifi(wifi);
        file.end();
    }
    if (board.helen9500) {
        auto camera = file.begin(cameraSection, sessionRevision);
        soc->saveHelenCamera(camera);
        file.end();
    }
    file.finish();
    why.clear();
    return true;
}

std::unique_ptr<HelenMachine> HelenMachine::reopen(Model model, std::vector<uint8_t> core, Engine engine,
                                                   std::vector<uint8_t> disk, const uint8_t* data, size_t size,
                                                   std::string& why) {
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok || file.coreRevision != sessionRevision ||
        file.layoutFingerprint != machineSection) {
        why = "Not a Nokia Series 80 session, or a damaged one.";
        return {};
    }
    const auto *machineAt = file.find(machineSection), *socAt = file.find(socSection), *ramAt = file.find(ramSection),
               *diskAt = file.find(diskSection);
    auto machine = create(model, std::move(core), engine, std::move(disk));
    constexpr size_t rowBytes = sizeof(uint32_t) + DiskOnChip::rowSize;
    if (!machine || !machineAt || !socAt || !ramAt || !diskAt || ramAt->size != machine->board.dramSize ||
        diskAt->size % rowBytes || (diskAt->size && !machine->nand)) {
        why = "The Nokia Series 80 session is incomplete.";
        return {};
    }
    auto a = file.reader(*machineAt);
    machine->archive(a);
    if (!a.complete()) {
        why = a.fixedMismatch() ? "The session belongs to different Nokia firmware." : "The Nokia Series 80 session is damaged.";
        return {};
    }
    auto rows = file.reader(*diskAt);
    std::array<uint8_t, DiskOnChip::rowSize> row;
    for (size_t left = diskAt->size / rowBytes; left; --left) {
        uint32_t page = 0;
        rows.Do32(page).DoBuffer(row.data(), row.size());
        if (!nandWriteRawPage(machine->nand, page, row.data())) {
            why = "The Nokia Series 80 session's disk is damaged.";
            return {};
        }
    }
    std::memcpy(machine->soc->sdram(), data + ramAt->offset, ramAt->size);
    std::vector<uint8_t> hardware(data + socAt->offset, data + socAt->offset + socAt->size);
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(hardware.data(), hardware.size(), *machine->soc)) {
        why = "Couldn't restore the Nokia's hardware.";
        return {};
    }
    // Saves from before the cover screen worked don't have it. The guest draws it again when the lid closes.
    if (const auto* coverAt = file.find(coverSection)) {
        auto cover = file.reader(*coverAt);
        machine->soc->helenCover().archive(cover, coverAt->version);
        bool powered = true;
        cover.DoBool(powered);
        machine->cmt.services().setPowered(powered);
        if (!cover.complete() || !machine->soc->helenCover().valid()) {
            why = "The Nokia Series 80 session's cover screen is damaged.";
            return {};
        }
    }
    // Older saves have an empty slot.
    if (const auto* cardAt = file.find(cardSection)) {
        auto card = file.reader(*cardAt);
        std::string id;
        card.DoString(id, SD_CARD_ID_MAX_LEN).DoBool(machine->cardLocked).Do64(machine->coverAt);
        if (id.empty() || (sdCardInitialized() && id == sdCardGetId())) {
            machine->soc->helenCard().archive(card);
            if (!card.complete() || id.empty() == machine->cardPresent()) {
                why = "The Nokia Series 80 session's MMC card is damaged.";
                return {};
            }
        } else {
            // The card has gone since, so it comes out here.
            machine->ejectCard();
        }
    }
    // Older saves are silent until the guest plays something again.
    if (const auto* soundAt = file.find(soundSection)) {
        auto sound = file.reader(*soundAt);
        machine->archiveSound(sound);
        if (!sound.complete()) {
            why = "The Nokia Series 80 session's sound is damaged.";
            return {};
        }
        machine->soc->helenSound().restored();
    }
    if (const auto* radioAt = file.find(radioSection)) {
        auto radio = file.reader(*radioAt);
        machine->cmt.services().archiveRadio(radio, machine->soc->cycles());
        if (radioAt->version != sessionRevision || !radio.complete()) {
            why = "The Nokia Series 80 session's phone state is damaged.";
            return {};
        }
    }
    if (const auto* packetAt = file.find(packetSection)) {
        auto packet = file.reader(*packetAt);
        machine->cmt.services().archivePacket(packet);
        if (packetAt->version != sessionRevision || !packet.complete()) {
            why = "The Nokia Series 80 session's packet data state is damaged.";
            return {};
        }
    }
    if (const auto* circuitAt = file.find(circuitSection)) {
        auto circuit = file.reader(*circuitAt);
        machine->cmt.services().archiveCircuit(circuit);
        if (circuitAt->version != sessionRevision || !circuit.complete()) {
            why = "The Nokia Series 80 session's circuit data state is damaged.";
            return {};
        }
    }
    if (const auto* cameraAt = file.find(cameraSection)) {
        auto camera = file.reader(*cameraAt);
        machine->soc->loadHelenCamera(camera);
        if (!machine->board.helen9500 || cameraAt->version != sessionRevision || !camera.complete()) {
            why = "The Nokia 9500 session's camera state is damaged.";
            return {};
        }
    }
    if (const auto* wifiAt = file.find(wifiSection)) {
        auto wifi = file.reader(*wifiAt);
        machine->soc->loadHelenWifi(wifi);
        if ((!machine->board.helen9500 && !machine->board.helen9300i) ||
            wifiAt->version != sessionRevision || !wifi.complete()) {
            why = "The session's Nokia Wi-Fi state is damaged.";
            return {};
        }
    }
    why.clear();
    return machine;
}
