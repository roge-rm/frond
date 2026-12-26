#include "device_emulator_board.h"

#include <algorithm>
#include <iostream>
#include <string_view>

#include "CPU.h"
#include "HostInfrared.h"
#include "modem/PppServer.h"
#include "net/SlirpIp.h"
#include "net/WifiRouter.h"
#include "radio/GsmModem.h"
#include "spitz_cf_ethernet.h"
#include "sync/ActiveSync.h"
#include "zip/miniz.h"
#include "machine_state_archive.h"

namespace deviceEmulator {
namespace {
constexpr uint32_t mib = 1u << 20;
constexpr uint32_t ramBase = 0x30000000;
constexpr uint32_t norLimit = 128 * mib;
constexpr uint32_t resetFlag = 0x3002004e;
constexpr uint32_t boardSection = stateFourcc("DEBD"), norSection = stateFourcc("DNOR"),
                   nandSection = stateFourcc("DNAN"), radioSection = stateFourcc("DEGS");
constexpr uint32_t boardStateVersion = 5, storageStateVersion = 1, radioStateVersion = 1;
constexpr auto radioProtocol = frondRadio::GsmModem::Protocol::deviceEmulator;
constexpr uint32_t audioRouteChanged = 1, folderChanged = 1u << 30;
constexpr uint32_t syncChannel = 6, syncBank = syncChannel - 4;
constexpr unsigned syncStatus = 0x2000 + 4 * syncBank;
constexpr unsigned syncControl = 0x2080 + 0x20 * syncBank;
constexpr uint64_t syncReattachNs = 2000000000;
constexpr uint16_t dmaLineStatus = 0xffff;
constexpr uint8_t dmaCradled = 1, dmaUncradled = 2;
constexpr unsigned activeSyncUart = 0, infraredUart = 2;
constexpr uint64_t syncPollNs = 1000000, uartPollNs = 80000;
constexpr uint64_t networkPollNs = 1000000;
constexpr uint32_t csMemory = 0x18000000, csPorts = 0x19000300;
// PC Card identity and configuration tuples used by the stock NE2000 driver.
constexpr uint8_t ne2000Cis[] = {
    0x01, 0x03, 0xdc, 0x00, 0xff, 0x17, 0x03, 0x49, 0x00, 0xff, 0x21, 0x02,
    0x06, 0x03, 0x15, 0x1b, 0x04, 0x01, 0x50, 0x43, 0x4d, 0x43, 0x49, 0x41,
    0x00, 0x45, 0x74, 0x68, 0x65, 0x72, 0x6e, 0x65, 0x74, 0x20, 0x43, 0x61,
    0x72, 0x64, 0x00, 0x00, 0x00, 0x00, 0xff, 0x13, 0x03, 0x43, 0x49, 0x53,
    0x1a, 0x05, 0x01, 0x24, 0xf8, 0x03, 0x03, 0x1b, 0x11, 0xe0, 0x81, 0x1d,
    0x3f, 0x55, 0x4d, 0x5d, 0x06, 0x86, 0x46, 0x26, 0xfc, 0x24, 0x65, 0x30,
    0xff, 0xff, 0x1b, 0x07, 0x20, 0x08, 0xca, 0x60, 0x00, 0x03, 0x1f, 0x1b,
    0x07, 0x21, 0x08, 0xca, 0x60, 0x20, 0x03, 0x1f, 0x1b, 0x07, 0x22, 0x08,
    0xca, 0x60, 0x40, 0x03, 0x1f, 0x1b, 0x07, 0x23, 0x08, 0xca, 0x60, 0x60,
    0x03, 0x1f, 0x20, 0x04, 0x01, 0x8a, 0x00, 0x01, 0x14, 0x00, 0xff,
};
constexpr uint64_t ledUnitNs = 100000000;
constexpr uint64_t cardReinsertDelayNs = 250000000;
constexpr size_t legacyNandBytes = size_t(S3cNand::pages / 2) * S3cNand::pageSize;
constexpr uint8_t fnScan2003 = 0x63, fnScan = 0x21, windowsScan = 0x60;
// Windows with these give VK_APP1-4, the guest's Button 1-4 (Settings > Buttons).
constexpr uint8_t appScans[] = {0x64, 0x65, 0x66, 0x67};
constexpr uint8_t phoneScans[] = {
    0x31, 0x39, 0x2f, 0x37,  // F1–F4, through Fn.
    0x31, 0x39, 0x2f, 0x37, 0x3f, 0x47, 0x4f, 0x57, 0x41,  // 1–9.
    0x57, 0x49, 0x41,  // F8, 0, F9.
};

uint8_t scanEvent(uint8_t scan, bool down) { return down ? scan : uint8_t(scan | 0x80); }

struct Point {
    unsigned x, y;
};

Point panelPoint(unsigned x, unsigned y, unsigned width, unsigned height, unsigned rotation) {
    switch (rotation) {
        case 1: return {y, height - 1 - x};
        case 2: return {width - 1 - x, height - 1 - y};
        case 3: return {width - 1 - y, x};
        default: return {x, y};
    }
}

void putLittle(uint8_t* bytes, unsigned size, uint32_t value) {
    for (unsigned i = 0; i < size; ++i) bytes[i] = uint8_t(value >> (i * 8));
}

uint32_t getLittle(const uint8_t* bytes, unsigned size) {
    uint32_t value = 0;
    for (unsigned i = 0; i < size; ++i) value |= uint32_t(bytes[i]) << (i * 8);
    return value;
}

std::unique_ptr<frondRadio::GsmModem> makeRadio(std::string_view peer, bool trace, std::string& why) {
    auto network = std::make_unique<frondNet::SlirpIp>();
    if (!network->Valid()) {
        why = "Could not start the cellular packet network";
        return {};
    }
    std::unique_ptr<frondRadio::CellularLink> link;
    if (peer != "local") {
        link = frondRadio::CellularLink::Local(peer);
        if (!link) {
            why = "Cellular peer must be a pair of available loopback ports";
            return {};
        }
    }
    auto radio = std::make_unique<frondRadio::GsmModem>(std::move(network), std::move(link), radioProtocol);
    radio->SetTrace(trace);
    return radio;
}

S3cAccess openBus(unsigned size, bool write, uint32_t& value) {
    if (!write) value = size == 4 ? UINT32_MAX : (1u << (8 * size)) - 1;
    return S3cAccess::ok;
}
}

struct Board::SerialSync {
    SerialSync(SyncPort port, const std::shared_ptr<frondSync::RapiAccess>& access)
        : session(std::make_shared<frondSync::ActiveSyncSession>(
              port == SyncPort::dma ? Transport::dma : Transport::serial)) { session->SetRapiAccess(access); }

    void write(const uint8_t* bytes, size_t size, uint64_t now) {
        while (size && matched != request.size()) {
            const auto byte = *bytes++;
            --size;
            if (byte == request[matched]) {
                if (++matched == request.size()) ppp.Answer(now);
            } else {
                matched = byte == request.front() ? 1 : 0;
            }
        }
        if (size) ppp.FromModem(bytes, size, now);
        if (!started && ppp.LcpOpen()) {
            session->Start();
            started = true;
        }
    }

    size_t read(uint8_t* bytes, size_t size, uint64_t now) {
        if (matched != request.size()) return 0;
        if (replied == reply.size()) return ppp.ToModem(bytes, size, now);
        const size_t length = std::min(size, reply.size() - replied);
        std::copy_n(reply.data() + replied, length, bytes);
        replied += length;
        return length;
    }

    static constexpr std::string_view request = "CLIENT", reply = "CLIENTSERVER";
    using Transport = frondSync::ActiveSyncSession::Transport;
    std::shared_ptr<frondSync::ActiveSyncSession> session;
    frondNet::SlirpIp network{session};
    frondModem::PppServer ppp{network, {false, false}};
    size_t matched = 0, replied = 0;
    bool started = false;
};

struct Board::Ethernet {
    explicit Ethernet(NetworkAdapter adapter) : adapter(adapter) {}

    NetworkAdapter adapter;
    frondNet::WifiRouter router;
    SpitzCfEthernet ne{true};
    uint8_t cardConfig = 0;
    uint16_t packetPage = 0;
    uint16_t txSize = 0, txOffset = 0, rxSize = 0, rxOffset = 0;
    std::array<uint16_t, 8> csIo{};
    std::array<uint16_t, 0x160 / 2> csPage{};
    std::array<uint8_t, 1518> tx{};
    std::array<uint8_t, 1522> rx{};

    void reset() {
        ne.Reset();
        cardConfig = 0;
        packetPage = txSize = txOffset = rxSize = rxOffset = 0;
        csIo = {};
        csPage = {};
        // Programmed by the guest if it supplies its own address.
        csPage[0x158 / 2] = 0x4602;
        csPage[0x15a / 2] = 0x4f52;
        csPage[0x15c / 2] = 0x024e;
    }

    template <class A> void state(A& a) {
        if (adapter == NetworkAdapter::ne2000) {
            a.Do8(cardConfig);
            ne.SaveLoad(a);
            return;
        }
        a.Do16(packetPage).Do16(txSize).Do16(txOffset).Do16(rxSize).Do16(rxOffset)
            .DoBuffer(tx.data(), tx.size()).DoBuffer(rx.data(), rx.size());
        for (auto& word : csIo) a.Do16(word);
        for (auto& word : csPage) a.Do16(word);
        a.Require(txSize <= tx.size() && txOffset <= txSize && rxSize <= rx.size() &&
                      rxOffset <= rxSize, "Ethernet buffer");
    }

    bool csIrq() const { return rxSize && (csPage[0x116 / 2] & 0x8000); }

    uint16_t csPacketPage(unsigned offset, bool write, uint16_t value) {
        offset &= 0xffe;
        if (offset >= csPage.size() * 2) return 0;
        switch (offset) {
            case 0x000: return 0x630e;
            case 0x002: return 0;
            case 0x120:
            case 0x124: return rxSize ? 0x0304 : 0x0004;
            case 0x128: return csPage[offset / 2] | 0x08;
            case 0x134: return 0x0080;  // Ethernet link up.
            case 0x136: return 0x0080;  // Reset complete.
            case 0x138: return 0x0100;  // Ready for the next transmit frame.
        }
        auto& reg = csPage[offset / 2];
        if (write) {
            if (offset == 0x114 && (value & 0x40)) reset();
            else reg = value;
        }
        return reg;
    }

    uint16_t csAccess(unsigned offset, bool write, uint16_t value, uint64_t now) {
        if (!write) {
            switch (offset) {
                case 0: {
                    const unsigned count = std::min(2u, unsigned(rxSize - rxOffset));
                    const auto word = getLittle(rx.data() + rxOffset, count);
                    rxOffset += count;
                    if (rxOffset == rxSize) rxOffset = rxSize = 0;
                    return uint16_t(word);
                }
                case 6: return txSize - txOffset;
                case 8: return rxSize ? 0x0304 : 0;
                case 10: return packetPage;
                case 12: return csPacketPage(packetPage, false, 0);
                default: return csIo[offset / 2];
            }
        }
        switch (offset) {
            case 0: {
                const unsigned count = std::min(2u, unsigned(txSize - txOffset));
                if (!count) break;
                putLittle(tx.data() + txOffset, count, value);
                txOffset += count;
                if (txOffset == txSize && txSize >= 14) {
                    router.Input(tx.data(), txSize, now);
                    csPage[0x128 / 2] = 0x0100;
                }
                break;
            }
            case 6:
                txSize = value <= tx.size() ? value : 0;
                txOffset = 0;
                break;
            case 10: packetPage = value; break;
            case 12: csPacketPage(packetPage, true, value); break;
            default: csIo[offset / 2] = value; break;
        }
        return 0;
    }

    void csReceive(const std::vector<uint8_t>& frame) {
        if (frame.size() < 14 || frame.size() > rx.size() - 4) return;
        const auto* address = frame.data();
        if ((address[0] & 1) && !std::all_of(address, address + 6, [](uint8_t byte) { return byte == 0xff; })) {
            const unsigned hash = ~uint32_t(mz_crc32(0, address, 6)) & 0x3f;
            if (!(csPage[0x150 / 2 + hash / 16] & (1u << (hash % 16)))) return;
        }
        putLittle(rx.data(), 2, 0x0304);
        putLittle(rx.data() + 2, 2, uint32_t(frame.size()));
        std::copy(frame.begin(), frame.end(), rx.begin() + 4);
        rxOffset = 0;
        rxSize = uint16_t(frame.size() + 4);
    }
};

struct Board::InfraredPort final : HostInfraredPort {
    explicit InfraredPort(S3c2442Machine& machine) : machine(machine) {}

    uint64_t Time() override { return machine.nanoseconds(); }
    bool SetHooks(const SerialHostHooks* next) override {
        hooks = next ? *next : SerialHostHooks{};
        return true;
    }
    bool PowerEnabled() override { return !Sleeping() && uart().infrared(); }
    bool ReceiveEnabled() override { return PowerEnabled() && uart().receiverOn(); }
    HostUartMode Mode() override {
        return {machine.uartBaud(infraredUart), uart().ulcon & 0x7f, ReceiveEnabled(),
                PowerEnabled() && uart().transmitterOn()};
    }
    // Board::serviceUarts reads the peer at its next guest-time poll.
    void Kick() override {}
    bool HostIoPaused() override { return false; }
    bool Sleeping() override { return machine.asleep(); }
    bool KeyboardAttached() override { return false; }

    void configured() {
        if (hooks.modeChanged) hooks.modeChanged(hooks.context);
    }
    void replaced() {
        if (hooks.replaced) hooks.replaced(hooks.context);
    }
    void write(uint8_t byte) {
        if (hooks.write && PowerEnabled() && uart().transmitterOn()) hooks.write(byte, hooks.context);
    }
    size_t read(uint8_t& byte) {
        if (!hooks.read || !ReceiveEnabled()) return 0;
        const auto value = hooks.read(hooks.context);
        if (value == hostUartNone) return 0;
        byte = uint8_t(value);
        return 1;
    }

    S3c2442Machine& machine;
    S3cUart& uart() const { return machine.uarts[infraredUart]; }
    SerialHostHooks hooks{};
    HostInfrared peer;
};

Board::~Board() { infrared.reset(); }

Board::Board(const Options& options, uint32_t norSize, const BootImage& boot)
    : options(options), entry(boot.entry), recordImage(boot.record), videoArgs(!boot.record || boot.videoArgs), nor(norSize) {}

std::unique_ptr<Board> Board::create(const BootImage& boot, const Options& options, std::string& error) {
    if (options.ramMib < 64 || options.ramMib > 256 || !options.width || !options.height ||
        uint64_t(options.width) * options.height * 2 > mib) {
        error = "Invalid Device Emulator RAM size or video mode";
        return nullptr;
    }
    const uint32_t ramEnd = ramBase + options.ramMib * mib;
    uint32_t norSize = 32 * mib;
    bool foundEntry = false;
    for (const auto& span : boot.spans) {
        if (!span.data || !span.size || span.size > 256 * mib) {
            error = "Empty or oversized Device Emulator image segment";
            return nullptr;
        }
        const uint64_t end = uint64_t(span.physical) + span.size;
        if (end <= norLimit) {
            norSize = std::max(norSize, uint32_t((end + mib - 1) & ~(uint64_t(mib) - 1)));
        } else if (span.physical < ramBase || end > ramEnd) {
            error = "Device Emulator image segment falls outside NOR and SDRAM";
            return nullptr;
        }
        foundEntry |= boot.entry >= span.physical && uint64_t(boot.entry) + 4 <= end;
    }
    if (!foundEntry || (boot.entry & 3)) {
        error = "Device Emulator entry is outside the image or unaligned";
        return nullptr;
    }
    auto board = std::unique_ptr<Board>(new Board(options, norSize, boot));
    board->storeMib = options.storageMib;
    board->firmwareId = 14695981039346656037ull;
    for (const auto& span : boot.spans) {
        board->firmwareId = stateLayoutMix(board->firmwareId, span.physical);
        board->firmwareId = stateLayoutMix(board->firmwareId, span.size);
        board->firmwareId = stateLayoutMix(board->firmwareId, crc::CRC32(span.data, span.size));
        if (span.physical < norLimit) {
            if (!board->nor.load(span.physical, span.data, span.size)) {
                error = "Could not load Device Emulator NOR";
                return nullptr;
            }
        } else {
            board->records.push_back({span.physical, {span.data, span.data + span.size}});
        }
    }
    // WM5 loads into SDRAM with VA 0x80000000 at 0x30000000 and keeps its store size in the records, which
    // every reset reloads; the board remembers where so a reopened session can patch them again.
    const bool flat = !boot.record && boot.spans.size() == 1 && !boot.spans[0].physical;
    if (!flat && !boot.record) {
        std::vector<StorageSegment> segments;
        for (const auto& record : board->records)
            segments.push_back({record.address + 0x50000000u, record.bytes.data(), record.bytes.size()});
        size_t index = 0, offset = 0;
        if (!segments.empty() && FindStorageVariable(segments, index, offset)) board->recordStore = {index, offset};
    }
    if (options.storageMib != defaultStorageMib) {
        if (!StorageFits(options.storageMib, options.ramMib, options.storageReserveMib)) {
            error = "Storage of " + std::to_string(options.storageMib) + " MiB needs at least " +
                    std::to_string(options.storageMib + options.storageReserveMib) + " MiB of RAM";
            return nullptr;
        }
        // WM 6.x runs from NOR, and the saved NOR keeps the patch.
        const size_t offset = flat ? FindStorageSize(boot.spans[0].data, boot.spans[0].size) : 0;
        if (!offset && !board->recordStore) {
            error = "This image has a fixed Storage size";
            return nullptr;
        }
        if (offset) putLittle(board->nor.arrayData() + offset, 4, options.storageMib * mib);
        else board->patchRecordStore(options.storageMib);
    }
    auto socOptions = S3c2442Options::forDeviceEmulator();
    socOptions.ramBytes = options.ramMib * mib;
    socOptions.deviceEmulatorRecord = boot.record;
    board->soc = S3c2442Machine::create(socOptions, error);
    if (!board->soc) return nullptr;
    board->soc->boardBus = board.get();
    board->soc->resetLoader = [self = board.get()] { self->resetDevices(); };
    board->soc->boardUartSink = [self = board.get()](unsigned channel, uint8_t byte) {
        self->serialWrite(channel, byte);
    };
    board->soc->boardUartConfigured = [self = board.get()](unsigned channel) { self->uartConfigured(channel); };
    board->soc->hostService = [self = board.get()] { self->serviceHost(); };
    board->soc->saveOwnerSections = [self = board.get()](StateContainerWriter& file) { self->saveBoardSections(file); };
    board->soc->powerOnReset();
    if (options.engine != Engine::exact && !board->soc->setFastEngine(true) && options.engine == Engine::fast) {
        error = "No Fast engine in this build";
        return nullptr;
    }
    return board;
}

void Board::resetDevices() {
    nor.reset();
    soc->boardVoiceAudio = false;
    voiceAt = voiceOutputPhase = 0;
    resetSync();
    if (radio && soc->gpio.gstatus[2] != 2) {
        const auto now = soc->nanoseconds();
        radio->SetPower(false, now);
        radio->SetPower(true, now);
    }
    if (soc->gpio.gstatus[2] == 2) {  // OFFRST from the SoC's wake path.
        // The host power devices stay live while the SoC sleeps, including a route event that woke it.
        registers.transportBuffers = {};
        registers.transportRegs = {};
        registers.displayRotation = 0;
        registers.pcCardIndex = 0;
        registers.pcCardRegs = {};
    } else {
        const auto selectedAudioRoute = registers.selectedAudioRoute;
        registers = {};
        registers.speakerphone = registers.selectedAudioRoute = selectedAudioRoute;
        card.reset();
        cardDetachPending = false;
        cardReinsertAt = UINT64_MAX;
        scheduleHost();
        if (card.available()) signalEmulServ(folderChanged);
    }
    registers.pcCardRegs[0x1f] = 0xc0;
    if (ethernet) {
        ethernet->reset();
        networkIrqLevels = 0;
        networkPollAt = soc->nanoseconds();
        if (networkAdapter() == NetworkAdapter::ne2000) {
            registers.pcCardRegs[4] = 8;
            soc->deviceEmulatorCardChanged();
        }
        scheduleHost();
    }
    const auto* previousFlag = soc->sdramSpan(resetFlag, 2);
    const uint32_t warmBoot = getLittle(previousFlag, 2);
    setStylus(false, 0, 0);
    setPowerButton(false);
    for (const auto& record : records) soc->loadRam(record.address, record.bytes.data(), record.bytes.size());

    if (!videoArgs) {
        constexpr uint8_t bootMagic[] = {'B', 'O', 'O', 'T'};
        uint8_t video[8]{};
        putLittle(video, 2, options.width);
        putLittle(video + 2, 2, options.height);
        putLittle(video + 6, 2, 16);
        soc->loadRam(0x301ff004, bootMagic, sizeof bootMagic);
        soc->loadRam(0x301ff072, video, sizeof video);
        // A power-on reset clears the object store. Other resets keep it in SDRAM.
        const uint8_t keepObjectStore = !(soc->gpio.gstatus[2] & 1);
        soc->loadRam(0x301ff080, &keepObjectStore, sizeof keepObjectStore);
    } else {
        uint8_t video[13]{};
        putLittle(video, 4, 0xde12de34);
        putLittle(video + 4, 2, options.width);
        putLittle(video + 6, 2, options.height);
        putLittle(video + 8, 2, 16);
        // The guest sets the soft-reset flag once it has booted.
        putLittle(video + 10, 2, warmBoot);
        soc->loadRam(0x30020044, video, sizeof video);
    }
    soc->start(entry);
    // The RAM-loaded OAL pushes registers before setting its own stack.
    if (recordImage) cpuSetReg(soc->cpu(), 13, 0x30010000);
}

void Board::softReset() { soc->reset(); }

void Board::hardReset() {
    if (recordImage) {
        soc->powerOnReset();
        return;
    }

    // A clear bit 0 tells the WM 6.x OAL to force a clean boot.
    const auto* previous = soc->sdramSpan(resetFlag, 2);
    uint8_t clean[2];
    putLittle(clean, sizeof clean, getLittle(previous, 2) & ~1u);
    soc->loadRam(resetFlag, clean, sizeof clean);
    soc->reset();
}

template <class A> void Board::identityFields(A& a) const {
    uint32_t savedEntry = entry;
    uint16_t width = options.width, height = options.height;
    bool recorded = recordImage;
    uint64_t savedFirmware = firmwareId;
    a.Fixed32(savedEntry).Fixed16(width).Fixed16(height).FixedBool(recorded).Do64(savedFirmware)
        .Require(savedFirmware == firmwareId, "firmware");
}

void Board::saveBoardSections(StateContainerWriter& file) {
    {
        auto a = file.begin(boardSection, boardStateVersion);
        identityFields(a);
        registers.state(a, true);
        bool cardAttached = card.available();
        uint64_t cardHandles = card.liveHandles();
        a.DoBool(cardAttached).Do64(cardHandles);
        uint8_t adapter = uint8_t(networkAdapter());
        a.Do8(adapter);
        if (ethernet) ethernet->state(a);
        uint32_t store = storeMib;
        a.Do32(store);
        file.end();
    }
    {
        auto a = file.begin(norSection, storageStateVersion);
        nor.stateFields(a);
        file.end();
    }
    {
        auto a = file.begin(nandSection, storageStateVersion);
        a.DoVector(soc->nand.flash, soc->nand.imageSize());
        file.end();
    }
    if (radio) {
        auto a = file.begin(radioSection, radioStateVersion);
        a.Require(radio->State(a), "cellular modem");
        file.end();
    }
}

bool Board::saveState(std::vector<uint8_t>& out, std::string& why) {
    if (!soc->nand.flash.empty() && soc->nand.flash.size() != soc->nand.imageSize()) {
        why = "the Device Emulator NAND image has the wrong size";
        return false;
    }
    return soc->saveState(out, why);
}

bool Board::loadState(const uint8_t* data, size_t size, std::string& why) {
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok) {
        why = "not a Device Emulator state or a damaged one";
        return false;
    }
    const auto* board = file.find(boardSection);
    const auto* flash = file.find(norSection);
    const auto* nand = file.find(nandSection);
    if (!board || !flash || !nand || board->version < 1 || board->version > boardStateVersion ||
        flash->version != storageStateVersion || nand->version != storageStateVersion) {
        why = "the Device Emulator state has missing or unsupported board sections";
        return false;
    }

    Registers savedRegisters;
    auto a = file.reader(*board);
    identityFields(a);
    savedRegisters.state(a, board->version >= 2);
    bool cardAttached = false;
    uint64_t cardHandles = 0;
    if (board->version >= 3) a.DoBool(cardAttached).Do64(cardHandles).Require(!(cardHandles >> 40), "card handles");
    std::unique_ptr<Ethernet> savedNetwork;
    if (board->version >= 4) {
        uint8_t adapter = 0;
        a.Do8(adapter).Require(adapter <= uint8_t(NetworkAdapter::ne2000), "network adapter");
        if (adapter > 0 && adapter <= uint8_t(NetworkAdapter::ne2000)) {
            savedNetwork = std::make_unique<Ethernet>(NetworkAdapter(adapter));
            if (!savedNetwork->router.Valid()) {
                why = "Could not reopen the Device Emulator network";
                return false;
            }
            savedNetwork->state(a);
        }
    }
    // Sessions before version 5 kept the default store.
    uint32_t savedStore = defaultStorageMib;
    if (board->version >= 5)
        a.Do32(savedStore).Require(savedStore == defaultStorageMib || savedStore == 64 || savedStore == 128, "storage size");
    if (!a.complete()) {
        why = std::string("the Device Emulator board state doesn't fit: ") + (a.detail() ? a.detail() : "extra data");
        return false;
    }

    DeviceEmulatorNor savedNor(nor.size());
    a = file.reader(*flash);
    savedNor.stateFields(a);
    if (!a.complete()) {
        why = "the Device Emulator NOR state doesn't fit";
        return false;
    }

    std::vector<uint8_t> savedNand;
    a = file.reader(*nand);
    const auto nandBytes = soc->nand.imageSize();
    a.DoVector(savedNand, nandBytes);
    const bool legacyRecordNand = recordImage && savedNand.size() == legacyNandBytes;
    if (!a.complete() || (!savedNand.empty() && savedNand.size() != nandBytes && !legacyRecordNand)) {
        why = "the Device Emulator NAND state doesn't fit";
        return false;
    }

    if (legacyRecordNand) savedNand.resize(nandBytes, 0xff);

    const auto* cellular = file.find(radioSection);
    std::unique_ptr<frondRadio::GsmModem> reopenedRadio;
    if (cellular) {
        if (cellular->version != radioStateVersion || serialLinks[activeSyncUart].IsOpen() ||
            syncPort == SyncPort::serial) {
            why = "The cellular modem state cannot be reopened on COM1";
            return false;
        }
        frondRadio::GsmModem parsed({}, {}, radioProtocol);
        auto input = file.reader(*cellular);
        if (!parsed.State(input) || !input.complete()) {
            why = "The Device Emulator cellular modem state is damaged";
            return false;
        }
        if (!radio) {
            reopenedRadio = makeRadio("local", false, why);
            if (!reopenedRadio) return false;
        }
    }

    if (!soc->loadState(data, size, why)) return false;
    soc->boardVoiceAudio = false;
    voiceAt = voiceOutputPhase = 0;
    if (cellular) {
        if (reopenedRadio) radio = std::move(reopenedRadio);
        auto input = file.reader(*cellular);
        radio->State(input);
        radio->RestoreLinks();
    }
    if (options.edition == Edition::standard && soc->adc.stylusDown()) soc->setStylus(false, 0, 0);
    if (board->version == 1) {
        savedRegisters.ledStarted = soc->nanoseconds();
        savedRegisters.ledDurations = {savedRegisters.leds[1], savedRegisters.leds[2]};
    }
    registers = savedRegisters;
    ethernet = std::move(savedNetwork);
    networkIrqLevels = networkLevels();
    networkPollAt = ethernet ? soc->nanoseconds() : UINT64_MAX;
    restoredSync = true;
    card.restoreHandles(cardHandles);
    cardDetachPending = cardAttached;
    cardReinsertAt = UINT64_MAX;
    resetSync();
    if (cardAttached || card.available()) signalEmulServ(folderChanged);
    if (radio) {
        syncPollAt = soc->nanoseconds();
        updateSerialLines();
        scheduleHost();
    }
    nor = std::move(savedNor);
    soc->nand.setImage(std::move(savedNand));
    // The SDRAM came back from the state; the records have to match it before a reset reloads them.
    if (recordStore) patchRecordStore(savedStore);
    else storeMib = savedStore;
    return true;
}

void Board::patchRecordStore(unsigned mibs) {
    storeMib = mibs;
    putLittle(records[recordStore->first].bytes.data() + recordStore->second, 4, mibs * mib);
}

bool Board::screen(std::vector<uint32_t>& pixels, unsigned& width, unsigned& height, std::string& why, bool abgr) const {
    S3cLcd::Layout layout;
    if (!soc->lcd.layout(layout, why)) return false;
    if (layout.packedStn || layout.bpp24) {
        why = "Device Emulator video is configured for RGB565";
        return false;
    }
    // Device Emulator displays the RGB565 framebuffer in memory order.
    layout.frm565 = layout.hwswp = true;
    layout.bswp = false;
    layout.stride = layout.lineBytes;
    const auto* source = soc->sdramSpan(layout.start, size_t(layout.stride) * layout.height);
    if (!source) {
        why = "Device Emulator framebuffer is outside SDRAM";
        return false;
    }
    const bool sideways = registers.displayRotation & 1;
    width = sideways ? layout.height : layout.width;
    height = sideways ? layout.width : layout.height;
    auto scan = [&](std::vector<uint32_t>& frame) {
        frame.resize(size_t(layout.width) * layout.height);
        for (unsigned y = 0; y < layout.height; ++y)
            S3cLcd::convertLine(layout, source + size_t(y) * layout.stride,
                                frame.data() + size_t(y) * layout.width, abgr);
    };
    if (!registers.displayRotation) {
        scan(pixels);
        return true;
    }

    std::vector<uint32_t> panel;
    scan(panel);
    pixels.resize(panel.size());
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            const auto point = panelPoint(x, y, layout.width, layout.height, registers.displayRotation);
            pixels[size_t(y) * width + x] = panel[size_t(point.y) * layout.width + point.x];
        }
    return true;
}

void Board::setStylus(bool down, unsigned x, unsigned y) {
    if (options.edition == Edition::standard) return;
    S3cLcd::Layout layout;
    std::string why;
    const bool scanning = soc->lcd.layout(layout, why);
    const unsigned width = scanning ? layout.width : options.width;
    const unsigned height = scanning ? layout.height : options.height;
    const bool sideways = registers.displayRotation & 1;
    const auto point = panelPoint(std::min(x, (sideways ? height : width) - 1),
                                  std::min(y, (sideways ? width : height) - 1),
                                  width, height, registers.displayRotation);
    // The guest takes a reversed vertical sample from ADCDAT0 and a horizontal sample from ADCDAT1.
    const unsigned adcX = 920 - point.y * 870 / height;
    const unsigned adcY = 90 + point.x * 875 / width;
    soc->setStylus(down, uint16_t(adcX), uint16_t(adcY));
}

void Board::setPowerButton(bool down) {
    if (down) soc->pressPowerButton();
}

bool Board::setScanCode(uint8_t scan, bool down) {
    return scan && scan < 0x80 && soc->queueSpiKey(scanEvent(scan, down));
}

// Button n (0-3) holds the Windows key for its scan. Buttons held together share one Windows press.
bool Board::appButton(unsigned n, bool down) {
    const uint8_t bit = uint8_t(1u << n);
    if (down == bool(heldAppButtons & bit)) return true;
    uint8_t bytes[2];
    size_t size = 0;
    if (down && !heldAppButtons) bytes[size++] = windowsScan;
    bytes[size++] = scanEvent(appScans[n], down);
    if (!down && heldAppButtons == bit) bytes[size++] = scanEvent(windowsScan, false);
    if (!soc->queueSpiKeys(bytes, size)) return false;
    heldAppButtons = uint8_t(down ? heldAppButtons | bit : heldAppButtons & ~bit);
    return true;
}

bool Board::setKey(KeyId key, bool down) {
    const uint8_t fn = options.os == Os::pocketPc2003Se ? fnScan2003 : fnScan;
    const auto functionKey = [&](uint8_t scan) {
        const uint8_t bytes[] = {fn, scanEvent(scan, down), scanEvent(fn, false)};
        return soc->queueSpiKeys(bytes, sizeof bytes);
    };
    switch (key) {
        case keyIdPower: setPowerButton(down); return true;
        case keyIdUp: return setScanCode(0x6c, down);
        case keyIdDown: return setScanCode(0x6a, down);
        case keyIdLeft: return setScanCode(0x6d, down);
        case keyIdRight: return setScanCode(0x6f, down);
        case keyIdSelect: return setScanCode(0x5a, down);
        case keyIdHome: return setScanCode(windowsScan, down);
        case keyIdBack: return setScanCode(0x29, down);
        // The Smartphone volume buttons are F6 and F7.
        case keyIdVolumeUp: return functionKey(0x47);
        case keyIdVolumeDown: return functionKey(0x4f);
        case keyIdHard3: return functionKey(phoneScans[0]);
        case keyIdHard4: return functionKey(phoneScans[1]);
        case keyIdHard1:
        case keyIdHard2:
            return appButton(key == keyIdHard1 ? 0 : 1, down);
        default: break;
    }
    const unsigned phone = unsigned(key) - deviceEmulatorKey(0);
    if (key == deviceEmulatorButton3 || key == deviceEmulatorButton4)
        return appButton(key == deviceEmulatorButton3 ? 2 : 3, down);
    if (phone >= std::size(phoneScans)) {
        const unsigned scan = unsigned(key) - deviceEmulatorScanKey(0);
        return scan < 128 && setScanCode(uint8_t(scan), down);
    }
    if (phone < 4 || phone == 13 || phone == 15) return functionKey(phoneScans[phone]);
    return setScanCode(phoneScans[phone], down);
}

bool Board::flashAccess(uint32_t address, unsigned size, bool write, void* data) {
    if (address >= nor.size() || size > nor.size() - address) {
        if (!write) std::fill_n(static_cast<uint8_t*>(data), size, 0xff);
        return true;
    }
    if (!write) return nor.read(address, size, data);
    if (!nor.write(address, size, data)) return false;
    if (soc->fastEngine()) {
        // A command can replace array reads with status or change executable bytes.
        cpuArm920LeanFlush(soc->cpu());
        cpuInvalidateCodeCache(soc->cpu());
        cpuSpinForget(soc->cpu());
    }
    return true;
}

uint8_t* Board::flashReadPage(uint32_t address) {
    return nor.arrayMode() && address < nor.size() && 0x1000 <= nor.size() - address
        ? nor.arrayData() + address : nullptr;
}

bool Board::setCellularRadio(std::string_view peer, bool trace, std::string& why) {
    why.clear();
    if (peer == "off") {
        radio.reset();
        soc->boardVoiceAudio = false;
        voiceAt = voiceOutputPhase = 0;
    } else {
        if (syncPort == SyncPort::serial || serialLinks[activeSyncUart].IsOpen()) {
            why = "COM1 is already in use";
            return false;
        }
        auto next = makeRadio(peer, trace, why);
        if (!next) return false;
        radio = std::move(next);
        radio->SetPower(true, soc->nanoseconds());
    }
    serialReceiveAt[activeSyncUart] = 0;
    syncPollAt = sync || serialLinkOpen() || infrared || radio ? soc->nanoseconds() : UINT64_MAX;
    updateSerialLines();
    scheduleHost();
    return true;
}

bool Board::setCellularMessaging(std::shared_ptr<frondRadio::MessagingRouter> router, std::string_view number) {
    return radio && radio->SetMessagingRouter(std::move(router), number, {true, false});
}

AudioInputDemand Board::microphoneDemand() const {
    if (soc->boardVoiceAudio)
        return {true, soc->microphoneFences != 0, AudioInputRoute::internalMic, frondRadio::GsmModem::voiceRate, 1};
    return soc->microphoneDemand();
}

void Board::setRapiAccess(std::shared_ptr<frondSync::RapiAccess> access) {
    rapiAccess = std::move(access);
    // The restored link can exist before the command-line listener is configured.
    if (sync && !sync->started) sync->session->SetRapiAccess(rapiAccess);
}

bool Board::setActiveSync(SyncPort port, std::string& why) {
    why.clear();
    if (port == SyncPort::serial && (radio || serialLinks[activeSyncUart].IsOpen())) {
        why = "COM1 is already in use";
        return false;
    }
    std::unique_ptr<SerialSync> link;
    if (port != SyncPort::off) {
        link = std::make_unique<SerialSync>(port, rapiAccess);
        if (!link->network.Valid()) {
            why = "Could not start the ActiveSync network";
            return false;
        }
    }
    const auto now = soc->nanoseconds();
    const bool wasDma = syncPort == SyncPort::dma;
    const bool reattach = link && (syncPort != SyncPort::off || restoredSync);
    restoredSync = false;
    sync = std::move(link);
    syncPort = port;
    syncAttachAt = reattach ? now + syncReattachNs : UINT64_MAX;
    dmaIncoming = 0;
    soc->setDeviceEmulatorDmaInterrupt(false);
    if (port == SyncPort::dma || wasDma)
        queueDmaLineStatus(port == SyncPort::dma && !reattach ? dmaCradled : dmaUncradled);
    updateSerialLines();
    syncPollAt = sync || serialLinkOpen() || infrared || radio ? now : UINT64_MAX;
    scheduleHost();
    return true;
}

bool Board::reconnectActiveSync(std::string& why) {
    if (syncPort == SyncPort::off) {
        why = "Choose DMA or COM1 for ActiveSync in machine settings.";
        return false;
    }
    return setActiveSync(syncPort, why);
}

bool Board::serialLinkOpen() const {
    return std::any_of(serialLinks.begin(), serialLinks.end(), [](const auto& link) { return link.IsOpen(); });
}

bool Board::setSerialLink(unsigned channel, const HostSerial::Config& config, std::string& why) {
    if (channel >= serialLinks.size() || config.kind == HostSerial::Kind::syncManager) {
        why = "Invalid Device Emulator serial endpoint";
        return false;
    }
    if (config.kind != HostSerial::Kind::off && channel == activeSyncUart && (radio || syncPort == SyncPort::serial)) {
        why = "COM1 is already in use";
        return false;
    }
    if (config.kind != HostSerial::Kind::off && channel == infraredUart && infrared) {
        why = "UART2 is already in use by infrared";
        return false;
    }
    auto& link = serialLinks[channel];
    const bool opened = link.Open(config, why, true);
    serialReceiveAt[channel] = 0;
    soc->uarts[channel].setCts(!link.IsOpen());
    uartConfigured(channel);
    syncPollAt = sync || serialLinkOpen() || infrared || radio ? soc->nanoseconds() : UINT64_MAX;
    updateSerialLines();
    scheduleHost();
    return opened;
}

std::string Board::serialEndpoint(unsigned channel) const {
    return channel < serialLinks.size() ? serialLinks[channel].Endpoint() : std::string{};
}

bool Board::setInfraredLink(const HostSerial::Config& config, std::string& why) {
    if (config.kind == HostSerial::Kind::syncManager) {
        why = "Invalid Device Emulator infrared endpoint";
        return false;
    }
    if (config.kind != HostSerial::Kind::off && serialLinks[infraredUart].IsOpen()) {
        why = "UART2 is already in use by a serial endpoint";
        return false;
    }
    const bool enabled = config.kind != HostSerial::Kind::off;
    bool opened = true;
    if (enabled) {
        if (!infrared) infrared = std::make_unique<InfraredPort>(*soc);
        opened = infrared->peer.Start(static_cast<HostInfraredPort*>(infrared.get()), config, why);
    } else why.clear();
    if (!enabled || !opened) infrared.reset();
    serialReceiveAt[infraredUart] = 0;
    syncPollAt = sync || serialLinkOpen() || infrared || radio ? soc->nanoseconds() : UINT64_MAX;
    scheduleHost();
    return opened;
}

std::string Board::infraredEndpoint() const { return infrared ? infrared->peer.Endpoint() : std::string{}; }

void Board::uartConfigured(unsigned channel) {
    const auto& uart = soc->uarts[channel];
    if (auto& link = serialLinks[channel]; link.IsOpen()) {
        const uint64_t mode = (uint64_t(soc->uartBaud(channel)) << 16) | uart.ulcon;
        link.SetReceiveWindow(!soc->asleep() && uart.receiverOn(), mode);
    }
    if (channel == infraredUart && infrared) infrared->configured();
}

void Board::resetSync() {
    dmaGuestOpen = false;
    serialReceiveAt.fill(0);
    for (auto& link : serialLinks) {
        link.SetReceiveWindow(false, 0);
        link.Clear();
    }
    if (infrared) infrared->replaced();
    std::string why;
    if (syncPort != SyncPort::off) {
        if (!setActiveSync(syncPort, why)) setActiveSync(SyncPort::off, why);
    } else {
        dmaIncoming = 0;
        soc->setDeviceEmulatorDmaInterrupt(false);
        updateSerialLines();
        syncPollAt = serialLinkOpen() || infrared || radio ? soc->nanoseconds() : UINT64_MAX;
        scheduleHost();
    }
}

bool Board::setNetworkAdapter(NetworkAdapter adapter, std::string& why) {
    if (networkAdapter() == adapter) return true;
    std::unique_ptr<Ethernet> next;
    if (adapter != NetworkAdapter::off) {
        next = std::make_unique<Ethernet>(adapter);
        if (!next->router.Valid()) {
            why = "Could not start the Device Emulator network";
            return false;
        }
        next->reset();
    }
    const bool cardChanged = networkAdapter() == NetworkAdapter::ne2000 || adapter == NetworkAdapter::ne2000;
    ethernet = std::move(next);
    networkPollAt = ethernet ? soc->nanoseconds() : UINT64_MAX;
    if (cardChanged) {
        registers.pcCardRegs[2] &= ~0x90;
        registers.pcCardRegs[4] |= 8;
        soc->deviceEmulatorCardChanged();
    }
    updateNetworkIrqs();
    scheduleHost();
    return true;
}

Board::NetworkAdapter Board::networkAdapter() const {
    return ethernet ? ethernet->adapter : NetworkAdapter::off;
}

bool Board::pcCardPowered() const {
    return networkAdapter() == NetworkAdapter::ne2000 && (registers.pcCardRegs[2] & 0x90) == 0x90;
}

uint32_t Board::networkLevels() const {
    uint32_t levels = 0;
    if (pcCardPowered() && (registers.pcCardRegs[3] & 0xf) && ethernet->ne.Irq()) levels |= 1u << 8;
    if (networkAdapter() == NetworkAdapter::cs8900 && ethernet->csIrq()) levels |= 1u << 9;
    return levels;
}

void Board::updateNetworkIrqs(bool sfrWrite) {
    const auto levels = networkLevels();
    soc->setDeviceEmulatorNetworkInterrupts(levels, networkIrqLevels, sfrWrite);
    networkIrqLevels = levels;
}

void Board::serviceNetwork(uint64_t now) {
    ethernet->router.Poll(now);
    std::vector<uint8_t> frame;
    if (ethernet->adapter == NetworkAdapter::cs8900) {
        if (!ethernet->rxSize && ethernet->router.Receive(frame)) ethernet->csReceive(frame);
    } else {
        while (ethernet->router.Receive(frame)) {
            if (pcCardPowered()) ethernet->ne.Receive(frame.data(), frame.size());
        }
    }
    networkPollAt = now + networkPollNs;
    updateNetworkIrqs();
}

S3cAccess Board::pcCardAccess(uint32_t address, unsigned size, bool write, uint32_t& value) {
    constexpr uint32_t memory = 0x10000000, io = 0x11000000, index = io + 0x3e0;
    auto& regs = registers.pcCardRegs;
    const auto present = networkAdapter() == NetworkAdapter::ne2000;
    if (address == index && size == 1) {
        if (write) registers.pcCardIndex = uint8_t(value);
        else value = registers.pcCardIndex;
        return S3cAccess::ok;
    }
    if (address == index + 1 && size == 1) {
        const auto selected = registers.pcCardIndex;
        if (selected >= regs.size()) return openBus(size, write, value);
        auto& reg = regs[selected];
        if (write) {
            if (selected == 0x1f) reg = 0xc0;
            else if (selected == 2 || selected == 3 || selected > 4) {
                const bool wasPowered = pcCardPowered();
                reg = uint8_t(value);
                if (wasPowered != pcCardPowered()) {
                    ethernet->ne.Reset();
                    ethernet->cardConfig = 0;
                }
                if (present) updateNetworkIrqs(true);
            }
        } else {
            switch (selected) {
                case 0: value = 0x83; break;
                case 1: value = (present ? 0x0c : 0) | (pcCardPowered() ? 0x20 : 0); break;
                case 4: value = reg; reg = 0; break;
                case 0x16: value = 1; break;
                case 0x1f: value = reg; reg &= 0x3f; break;
                default: value = reg; break;
            }
        }
        return S3cAccess::ok;
    }
    if (!pcCardPowered() || size > 2) return openBus(size, write, value);

    if (address < memory + 0x10000) {
        const unsigned offset = address - memory;
        uint8_t bytes[2]{};
        putLittle(bytes, size, value);
        if (ethernet->ne.MemoryAccess(offset, write, bytes, size)) {
            if (!write) value = getLittle(bytes, size);
            return S3cAccess::ok;
        }
        if (offset == 0x3fa) {
            if (write) {
                ethernet->cardConfig = uint8_t(value);
                if (value & 0x80) ethernet->ne.Reset();
                updateNetworkIrqs(true);
            } else value = ethernet->cardConfig;
            return S3cAccess::ok;
        }
        if (!write && offset / 2 < sizeof ne2000Cis) {
            const uint8_t byte = ne2000Cis[offset / 2];
            value = size == 1 ? byte : byte * 0x101u;
            return S3cAccess::ok;
        }
    }
    if (address >= io && address < io + 0x10000) {
        const unsigned port = address - io;
        for (unsigned window : {1u, 0u}) {
            const unsigned start = getLittle(regs.data() + 8 + 4 * window, 2);
            const unsigned end = getLittle(regs.data() + 10 + 4 * window, 2);
            if (!(regs[6] & (0x40u << window)) || port < start || port > end || port - start >= 0x20)
                continue;
            uint8_t bytes[2]{};
            putLittle(bytes, size, value);
            ethernet->ne.Access(port - start, write, bytes, size, [](void* context, const uint8_t* data, size_t count) {
                auto& board = *static_cast<Board*>(context);
                board.ethernet->router.Input(data, count, board.soc->nanoseconds());
            }, this);
            if (!write) value = getLittle(bytes, size);
            updateNetworkIrqs(true);
            return S3cAccess::ok;
        }
    }
    return openBus(size, write, value);
}

void Board::scheduleHost() {
    soc->hostNextNs = std::min({cardReinsertAt, syncPollAt, syncAttachAt, networkPollAt});
}

void Board::serviceHost() {
    const auto now = soc->nanoseconds();
    if (now >= networkPollAt && ethernet) serviceNetwork(now);
    if (now >= cardReinsertAt) {
        cardReinsertAt = UINT64_MAX;
        cardDetachPending = false;
        if (card.available()) signalEmulServ(folderChanged);
    }
    if (now >= syncAttachAt) {
        syncAttachAt = UINT64_MAX;
        if (syncPort == SyncPort::dma) queueDmaLineStatus(dmaCradled);
        updateSerialLines();
        syncPollAt = now;
    }
    if (now >= syncPollAt) {
        syncPollAt = UINT64_MAX;
        const bool syncAttached = sync && syncAttachAt == UINT64_MAX;
        if (syncAttached) {
            sync->ppp.Service(now);
            if (sync->matched == sync->request.size() && !sync->ppp.Carrier(now)) {
                auto replacement = std::make_unique<SerialSync>(syncPort, rapiAccess);
                if (replacement->network.Valid()) sync = std::move(replacement);
            }
            syncPollAt = now + syncPollNs;
        }
        if (syncAttached && syncPort == SyncPort::dma && !dmaIncoming) {
            const auto count = sync->read(dmaPacket.data() + 2, dmaPacket.size() - 2, now);
            if (count) {
                putLittle(dmaPacket.data(), 2, uint32_t(count));
                std::fill(dmaPacket.begin() + 2 + count, dmaPacket.end(), 0);
                dmaIncoming = dmaPacket.size();
                updateDmaInterrupt(false);
            }
        }
        serviceUarts(now);
    }
    scheduleHost();
}

void Board::serviceUarts(uint64_t now) {
    if (infrared) infrared->peer.Service();
    if (serialLinks[activeSyncUart].IsOpen()) updateSerialLines();
    for (unsigned channel = 0; channel < serialLinks.size(); ++channel) {
        const bool syncSerial = channel == activeSyncUart && syncPort == SyncPort::serial &&
                                syncAttachAt == UINT64_MAX;
        const bool irSerial = channel == infraredUart && infrared;
        const bool cellularSerial = channel == activeSyncUart && radio;
        auto& link = serialLinks[channel];
        if (!syncSerial && !irSerial && !cellularSerial && !link.IsOpen()) continue;
        if (cellularSerial) serviceCellular(now);

        auto& uart = soc->uarts[channel];
        auto& nextReceive = serialReceiveAt[channel];
        if (link.IsOpen()) {
            uartConfigured(channel);
            uart.setCts(link.SendSpace() > HostSerial::queueBytes / 4);
        }
        const auto baud = soc->uartBaud(channel);
        if (!soc->asleep() && now >= nextReceive && uart.receiverOn() && uart.rxRoom() && baud) {
            uint8_t byte{};
            size_t count = 0;
            if (cellularSerial) {
                const int value = radio->Read();
                if (value >= 0) {
                    byte = uint8_t(value);
                    count = 1;
                }
            } else if (syncSerial) count = sync->read(&byte, 1, now);
            else if (irSerial) count = infrared->read(byte);
            else count = link.Receive(&byte, 1);
            if (count) {
                soc->uartReceive(channel, byte);
                const unsigned bits = 7 + (uart.ulcon & 3) + bool(uart.ulcon & 4) + bool(uart.ulcon & 0x20);
                nextReceive = now + (1000000000ull * bits + baud - 1) / baud;
            }
        }
        const auto poll = cellularSerial && !radio->Pending() ? syncPollNs : uartPollNs;
        syncPollAt = std::min(syncPollAt, nextReceive > now ? nextReceive : now + poll);
    }
}

void Board::serviceCellular(uint64_t now) {
    radio->Service(now);
    radio->PollPeer(now);
    soc->boardVoiceAudio = !soc->asleep() && radio->VoiceActive();
    if (!soc->boardVoiceAudio) {
        voiceAt = voiceOutputPhase = 0;
        return;
    }

    // The SDK radio only supplies call signalling. Route Frond's local voice
    // link through the host microphone and speaker while a call is active.
    constexpr auto rate = frondRadio::GsmModem::voiceRate;
    if (now >= voiceAt) {
        const auto* input = soc->microphone;
        const auto mic = input && input->pull && !soc->microphoneFences
            ? input->pull(input->context, AudioInputRoute::internalMic, rate, 1) : 0;
        radio->SendVoice(mic);
        const auto sample = radio->ReceiveVoice();
        voiceOutputPhase += S3c2442Machine::deviceEmulatorAudioRate;
        while (voiceOutputPhase >= rate) {
            if (soc->pcmSink) soc->pcmSink(sample, sample, 65536);
            voiceOutputPhase -= rate;
        }
        voiceAt = now + 1000000000 / rate;
    }
    syncPollAt = std::min(syncPollAt, voiceAt);
}

void Board::updateSerialLines() {
    const auto& link = serialLinks[activeSyncUart];
    const bool connected = radio || (syncPort == SyncPort::serial && syncAttachAt == UINT64_MAX) || link.Connected();
    const bool dsrHigh = !connected;
    if (bool(soc->gpio.input[S3cGpio::h] & (1u << 7)) != dsrHigh)
        soc->setPin(S3cGpio::h, 7, dsrHigh);
    soc->uarts[activeSyncUart].setCts(!link.IsOpen() || link.SendSpace() > HostSerial::queueBytes / 4);
}

void Board::serialWrite(unsigned channel, uint8_t byte) {
    if (channel == activeSyncUart && radio) {
        const auto now = soc->nanoseconds();
        radio->Receive(byte, now);
        if (radio->Pending() && now < syncPollAt) {
            syncPollAt = now;
            scheduleHost();
        }
    } else if (channel == activeSyncUart && syncPort == SyncPort::serial && syncAttachAt == UINT64_MAX)
        sync->write(&byte, 1, soc->nanoseconds());
    else if (channel == infraredUart && infrared)
        infrared->write(byte);
    else if (auto& link = serialLinks[channel]; link.IsOpen())
        link.SendForPeer(&byte, 1, link.PeerGeneration());
}

void Board::queueDmaLineStatus(uint8_t status) {
    dmaPacket.fill(0);
    putLittle(dmaPacket.data(), 2, dmaLineStatus);
    dmaPacket[2] = status;
    dmaIncoming = dmaPacket.size();
    updateDmaInterrupt(false);
}

void Board::updateDmaInterrupt(bool sfrWrite) {
    const auto& regs = registers.transportRegs;
    if (dmaIncoming && (regs[(syncControl - 0x2000) / 4] & 0x100))
        soc->setDeviceEmulatorDmaInterrupt(true, sfrWrite);
}

S3cAccess Board::transportAccess(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    if (offset < registers.transportBuffers.size()) {
        if (size > registers.transportBuffers.size() - offset) return S3cAccess::unsupported;
        auto* bytes = registers.transportBuffers.data() + offset;
        if (write) putLittle(bytes, size, value);
        else value = getLittle(bytes, size);
        return S3cAccess::ok;
    }
    if (size != 4 || (offset & 3) || offset >= 0x2120) return S3cAccess::unsupported;
    const auto reg = [&](unsigned address) -> uint32_t& { return registers.transportRegs[(address - 0x2000) / 4]; };
    const bool attached = syncPort == SyncPort::dma && syncAttachAt == UINT64_MAX;
    if (!write) {
        value = reg(offset);
        if (offset == syncStatus && (syncPort == SyncPort::dma || dmaIncoming))
            value = (value & ~1u) | (dmaIncoming != 0);
        if (offset >= 0x210c && offset <= 0x2114) value = value == syncChannel && dmaIncoming;
        return S3cAccess::ok;
    }
    if (offset == 0x2108) return S3cAccess::ok;
    reg(offset) = value;
    if (offset == 0x2104) {
        const auto channel = reg(0x2100);
        switch (value) {
            case 1:
                reg(0x2108) = channel != syncChannel || dmaGuestOpen;
                if (channel == syncChannel) dmaGuestOpen = true;
                break;
            case 2:
                reg(0x2108) = channel != syncChannel || !dmaGuestOpen;
                if (channel == syncChannel) dmaGuestOpen = false;
                break;
            case 4: reg(0x2108) = channel == syncChannel && attached; break;
            default: reg(0x2108) = UINT32_MAX; break;
        }
    } else if (offset >= 0x2080 && offset < 0x2100) {
        const unsigned bank = (offset - 0x2080) / 0x20;
        const auto selected = [&](unsigned select) {
            const auto channel = reg(select);
            return channel ? channel == syncChannel : bank == syncBank;
        };
        switch ((offset - 0x2080) % 0x20) {
            case 0:
                if (value == 1) dmaGuestOpen = false;
                updateDmaInterrupt(true);
                break;
            case 8:
                reg(0x2010) = 0;
                reg(0x2018) = UINT32_MAX;
                if (selected(0x2110) && dmaIncoming) {
                    std::copy_n(dmaPacket.data(), dmaIncoming, registers.transportBuffers.data());
                    reg(0x2010) = uint32_t(dmaIncoming);
                    reg(0x2018) = 0;
                    dmaIncoming = 0;
                    // The receive completion can wake the guest as well as packet arrival.
                    if (reg(offset - 8) & 0x100) soc->setDeviceEmulatorDmaInterrupt(true, true);
                }
                break;
            case 0xc: {
                const auto length = uint16_t(reg(0x201c));
                reg(0x2024) = UINT32_MAX;
                if (!selected(0x2114) || !attached ||
                    length < 2 || length > dmaPacket.size()) break;
                const auto* bytes = registers.transportBuffers.data() + 0x1000;
                const auto count = getLittle(bytes, 2);
                if (count <= unsigned(length - 2)) sync->write(bytes + 2, count, soc->nanoseconds());
                else if (count != dmaLineStatus || length < 3) break;
                reg(0x2024) = 0;
                break;
            }
            case 0x14: soc->setDeviceEmulatorDmaInterrupt(false, true); break;
        }
    }
    return S3cAccess::ok;
}

void Board::setAudioRoute(uint8_t bits) {
    registers.selectedAudioRoute = bits & 7;
    if (registers.speakerphone == registers.selectedAudioRoute) return;
    registers.speakerphone = registers.selectedAudioRoute;
    signalEmulServ(audioRouteChanged);
}

bool Board::setCardFolder(const std::filesystem::path& path, std::string& why) {
    const bool wasAttached = card.available();
    if (!card.setRoot(path, why)) return false;
    cardChanged(wasAttached);
    return true;
}

void Board::setCardStore(std::unique_ptr<FolderFs> store) {
    const bool wasAttached = card.available();
    card.setStore(std::move(store));
    cardChanged(wasAttached);
}

void Board::reinsertCard() {
    const bool wasAttached = card.available();
    card.reopen();
    cardChanged(wasAttached);
}

void Board::cardChanged(bool wasAttached) {
    cardDetachPending = card.available() && (cardDetachPending || wasAttached);
    cardReinsertAt = UINT64_MAX;
    scheduleHost();
    registers.folder = {};
    if (wasAttached || card.available()) signalEmulServ(folderChanged);
}

void Board::signalEmulServ(uint32_t event) {
    registers.emulServPending |= event;
    if (registers.emulServMask & event) soc->setEmulServInterrupt(true);
}

std::array<bool, 2> Board::notificationLeds() const {
    bool lit = registers.leds[0] == 1;
    if (registers.leds[0] == 2) {
        const uint64_t on = std::max(1u, unsigned(registers.ledDurations[0])) * ledUnitNs;
        const uint64_t off = std::max(1u, unsigned(registers.ledDurations[1])) * ledUnitNs;
        const auto now = soc->nanoseconds();
        const auto elapsed = now - std::min(now, registers.ledStarted);
        lit = elapsed % (on + off) >= off;
    }
    return {lit, vibrating()};
}

S3cAccess Board::ioAccess(uint32_t address, unsigned size, bool write, uint32_t& value) {
    if (address == 0x4d00002c) {
        // The display driver requests clockwise quarter turns without changing the physical framebuffer.
        if (!write || size != 4 || value > 3) return S3cAccess::unsupported;
        registers.displayRotation = value;
        return S3cAccess::ok;
    }
    if (address >= 0x500f0000 && address < 0x500f2120)
        return transportAccess(address - 0x500f0000, size, write, value);
    if (address >= 0x500f4000 && address < 0x500f4010) {
        if (size != 4) return S3cAccess::unsupported;
        auto& reg = registers.folder[(address - 0x500f4000) / 4];
        if (!write) {
            value = reg;
            bool sawEject = address == 0x500f400c && registers.folder[1] == 0 && value == 1 && cardDetachPending;
            if (sawEject && !card.available()) cardDetachPending = false;
            // Let the guest finish its removal notification before raising the insert interrupt. The status
            // read above normally starts the timer already.
            if (sawEject && card.available() && cardReinsertAt == UINT64_MAX) {
                cardReinsertAt = soc->nanoseconds() + cardReinsertDelayNs;
                scheduleHost();
            }
        } else if (address != 0x500f4008) {
            reg = value;
            if (address == 0x500f4004)
                registers.folder[3] = cardDetachPending && value != 10 ? 1 :
                    card.execute(*soc, registers.folder[0], value);
            if (address == 0x500f4004 && card.store() && card.store()->lost()) {
                // The guest still reads this command's result; the eject clears the other registers.
                const auto result = registers.folder[3];
                std::cerr << "Folder share: access lost, Storage Card removed" << std::endl;
                setCardStore(nullptr);
                registers.folder[3] = result;
            }
        }
        return S3cAccess::ok;
    }
    if (address == 0x500f5000 || address == 0x500f5004) {
        if (size != 4) return S3cAccess::unsupported;
        if (address == 0x500f5000) {
            if (write) {
                registers.emulServMask = value;
                if (registers.emulServPending & value) soc->setEmulServInterrupt(true, true);
            } else value = registers.emulServMask;
        } else if (!write) {
            value = registers.emulServPending;
            registers.emulServPending = 0;
            soc->setEmulServInterrupt(false);
            // The guest has taken the detach event. WM 6.x probes with command 0 next; Pocket PC 2003 SE
            // toggles the card on every event without probing, so the reinsert timer starts here.
            if ((value & folderChanged) && cardDetachPending) {
                if (!card.available()) cardDetachPending = false;
                else if (cardReinsertAt == UINT64_MAX) {
                    cardReinsertAt = soc->nanoseconds() + cardReinsertDelayNs;
                    scheduleHost();
                }
            }
        }
        return S3cAccess::ok;
    }
    if (address == 0x500fffc0 && size == 1) {
        if (write) registers.speakerphone = (registers.speakerphone & 3) | (value & 4);
        else value = registers.speakerphone;
        return S3cAccess::ok;
    }
    if (address >= 0x500fffd0 && address < 0x500fffd6 && size == 1) {
        const auto index = address - 0x500fffd0;
        auto& led = registers.leds[index];
        if (write) {
            led = uint8_t(value);
            if (index == 0) {
                registers.ledStarted = soc->nanoseconds();
                registers.ledDurations = {registers.leds[1], registers.leds[2]};
            }
        } else value = led;
        return S3cAccess::ok;
    }
    if (address >= 0x500ffff0 && address < 0x500ffff4 && !write && size <= 0x500ffff4 - address) {
        const uint8_t bytes[] = {uint8_t(!batteryPower.ExternalPower()), uint8_t(100 - batteryPower.Percent()),
                                 0x18, 1};  // Temperature in tenths of a degree C.
        value = getLittle(bytes + (address - 0x500ffff0), size);
        return S3cAccess::ok;
    }
    if (address >= 0x10000000 && address < 0x12000000)
        return pcCardAccess(address, size, write, value);
    const bool csMemoryAccess = address >= csMemory && address <= csMemory + 0x15c;
    const bool csPortAccess = address >= csPorts && address <= csPorts + 0x0e;
    if (csMemoryAccess || csPortAccess) {
        if (networkAdapter() != NetworkAdapter::cs8900 || size != 2 || (address & 1))
            return openBus(size, write, value);
        const uint16_t result = csMemoryAccess ?
            ethernet->csPacketPage(address - csMemory, write, uint16_t(value)) :
            ethernet->csAccess(address - csPorts, write, uint16_t(value), soc->nanoseconds());
        if (!write) value = result;
        updateNetworkIrqs(true);
        return S3cAccess::ok;
    }
    if ((address >= 0x20000000 && address < 0x30000000) ||
        (recordImage && address >= 0x08000000 && address < 0x10000000))
        return openBus(size, write, value);
    return S3cAccess::unknown;
}

}  // namespace deviceEmulator
