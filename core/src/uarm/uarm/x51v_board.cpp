#include "x51v_board.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "mem.h"
#include "mem_open_bus.h"
#include "nand.h"
#include "net/DesktopLink.h"
#include "net/SlirpIp.h"
#include "modem/PppServer.h"
#include "pxa_UART.h"
#include "sync/ActiveSync.h"
#include "h4350_bluetooth.h"
#include "pxa_GPIO.h"
#include "pxa_I2S.h"
#include "pxa_MMC.h"
#include "sdcard.h"
#include "vSD.h"
#include "pxa270_KPC.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"
#include "sspdev_AD7873.h"
#include "x51v_doc_image.h"

namespace {
constexpr uint32_t controlBase = 0x10000000;
constexpr uint32_t socketStatus = controlBase + 0x04, panelId = controlBase + 0x1e;
constexpr uint32_t latchBase = 0x14000000;
constexpr unsigned graphicsIrqPin = 85, penPin = 94, powerKeyPin = 0, holdPin = 52;
constexpr unsigned usbCablePin = 14;
constexpr unsigned sdDetectPin = 12, sdWriteProtectPin = 27;
constexpr unsigned cfChangePin = 13, cfReadyPin = 84;
constexpr uint32_t cardPower = controlBase + 0x16, cardReset = controlBase + 0x18;
constexpr uint16_t sdPowerBit = 1, cfPowerBit = 2, cfResetBit = 2, wifiPowerBit = 4;
constexpr uint16_t bluetoothSupplyBit = 8, bluetoothRunBit = 1;
constexpr unsigned wifiResetPin = 89;
constexpr uint16_t cfDetectBit = 2, cfChangeBit = 2;
constexpr uint32_t cfBase = 0x30000000, cardSpaceSize = 0x04000000;
constexpr unsigned headsetDetectPin = 83, headsetPttPin = 96;
constexpr unsigned microphoneChannel = 0;
constexpr unsigned acSensePin = 11, chargeDonePin = 93;
constexpr unsigned pwm0Pin = 16, pwm2Pin = 11;
constexpr uint32_t batteryMux = panelId;
constexpr uint32_t ledControl = controlBase + 0x10, ledEnable = controlBase + 0x1a;
constexpr unsigned cradleId0Pin = 86, cradleId1Pin = 87;
constexpr uint32_t usbControl = controlBase + 0x1c;
// Let the stock USB function process a disconnect before reasserting cable detect.
constexpr uint64_t usbDisconnectNs = 3000000000;
constexpr uint32_t superIoBase = 0x16000de0;
constexpr uint32_t superIoBytes = 0x88;

bool Contains(uint32_t address, uint_fast8_t size, uint32_t base, size_t bytes) {
    return size <= bytes && address - base <= bytes - size;
}
constexpr NandSpecs specs{DiskOnChip::rowSize,
    X51vDoc::floorCount * DiskOnChip::rowCount / DiskOnChip::rowsPerBlockPair, 7, 0, 0, {}};
}

struct X51vBoard::SerialSync {
    explicit SerialSync(X51vBoard& board) : board(board) {}

    static uint_fast16_t Read(void* context) {
        auto& self = *static_cast<SerialSync*>(context);
        if (self.matched != sizeof(request) - 1) return UART_CHAR_NONE;
        if (self.replied < sizeof(response) - 1) return response[self.replied++];
        uint8_t byte;
        return self.ppp.ToModem(&byte, 1, self.Now()) ? byte : UART_CHAR_NONE;
    }

    static void Write(uint_fast16_t value, void* context) {
        auto& self = *static_cast<SerialSync*>(context);
        const uint8_t byte = uint8_t(value);
        if (self.matched == sizeof(request) - 1) {
            self.ppp.FromModem(&byte, 1, self.Now());
        } else if (byte == request[self.matched]) {
            if (++self.matched == sizeof(request) - 1) self.ppp.Answer(self.Now());
        } else {
            self.matched = byte == request[0] ? 1 : 0;
        }
    }

    static bool Active(void* context) {
        auto& self = *static_cast<SerialSync*>(context);
        return self.session->Running() && self.matched == sizeof(request) - 1;
    }

    static void Tick(void* context) {
        auto& self = *static_cast<SerialSync*>(context);
        const uint64_t now = self.Now();
        if (self.matched == sizeof(request) - 1 && now >= self.pollAt) {
            self.pollAt = now + 1000000;
            self.ppp.Service(now);
        }
    }

    static void Detached(void* context) {
        auto& self = *static_cast<SerialSync*>(context);
        self.attached = false;
        self.board.SetSerialCradle(false);
        self.session->Stop();
    }

    uint64_t Now() const { return board.clock.getTimeF(board.clock.userdata); }

    static constexpr char request[] = "CLIENT";
    static constexpr char response[] = "CLIENTSERVER";
    X51vBoard& board;
    std::shared_ptr<frondSync::ActiveSyncSession> session = std::make_shared<frondSync::ActiveSyncSession>(true);
    frondNet::SlirpIp network{session};
    frondModem::PppServer ppp{network, {false, false}};
    size_t matched{}, replied{};
    uint64_t pollAt{};
    bool attached{};
};

X51vBoard::X51vBoard(const uint8_t* disk, size_t size, const MemoryBuffer& pageBuffer,
                     Reschedule reschedule, bool resumeSession)
    : nand(nandInit(nullptr, &pageBuffer, reschedule, X51vDoc::imageSize, &specs, nullptr, nullptr)),
      flash(nand, X51vDoc::floorCount),
      trace(std::getenv("FROND_X51V_BOOT_TRACE") != nullptr),
      tracePackets(std::getenv("FROND_X51V_PACKET_TRACE") != nullptr) {
    if (nand && !resumeSession && !RestoreFactoryFlash(disk, size)) {
        nandDestroy(nand);
        nand = nullptr;
        flash = DiskOnChip(nullptr, X51vDoc::floorCount);
    }
}

void X51vBoard::SetUsbCable(bool attached) {
    if (!attached) StopActiveSync();
    ReplugUsbCable(attached);
}

void X51vBoard::ReplugUsbCable(bool attached) {
    if (!attached && UsbCableAttached()) usbPlugReadyAt = clock.getTimeF(clock.userdata) + usbDisconnectNs;
    pxaGpioSetState(gpio, usbCablePin, !attached);
}

void X51vBoard::ReleaseDockInputs() {
    SetUsbCable(false);
    SetSerialCradle(false);
    usbPlugReadyAt = clock.getTimeF(clock.userdata) + usbDisconnectNs;
}

bool X51vBoard::UsbCableAttached() const {
    return !pxaGpioInputLevel(gpio, usbCablePin);
}

bool X51vBoard::UsbPullupEnabled() const {
    return UsbCableAttached() && (controlRegisters[(usbControl - controlBase) / 2] & 8);
}

void X51vBoard::SetSerialCradle(bool attached) {
    // peripheral.dll recognises 00 as the serial cradle and 11 as an empty connector.
    if (pxaGpioInputLevel(gpio, cradleId0Pin) == !attached &&
        pxaGpioInputLevel(gpio, cradleId1Pin) == !attached) return;
    pxaGpioSetState(gpio, cradleId0Pin, !attached);
    pxaGpioSetState(gpio, cradleId1Pin, !attached);
}

bool X51vBoard::StartSerialActiveSync() {
    StopSerialActiveSync();
    auto next = std::make_unique<SerialSync>(*this);
    if (!next->network.Valid() ||
        !pxaUartAttachExternal(ffUart, SerialSync::Read, SerialSync::Write, SerialSync::Active,
                              SerialSync::Tick, SerialSync::Detached, next.get())) return false;
    next->attached = true;
    next->session->Start();
    serialSync = std::move(next);
    pxaUartSetModemInputs(ffUart, PXA_UART_CTS | PXA_UART_DSR | PXA_UART_DCD);
    SetSerialCradle(true);
    return true;
}

bool X51vBoard::SerialActiveSyncAttached() const {
    return serialSync && serialSync->attached;
}

void X51vBoard::StopSerialActiveSync() {
    if (!serialSync) return;
    if (serialSync->attached) pxaUartDetachExternal(ffUart);
    serialSync.reset();
}

std::shared_ptr<frondSync::ActiveSyncSession> X51vBoard::StartActiveSync(bool listApplications) {
    StopActiveSync();
    StopSerialActiveSync();
    activeSync = std::make_shared<frondSync::ActiveSyncSession>(false, listApplications);
    activeSync->Start();
    return activeSync;
}

bool X51vBoard::NeedsFullRate() const {
    return (activeSync && activeSync->Busy()) || clock.getTimeF(clock.userdata) < usbPlugReadyAt;
}

bool X51vBoard::ActiveSyncRunning() const {
    return (activeSync && activeSync->Running()) ||
           (serialSync && serialSync->session->Running());
}

void X51vBoard::StopActiveSync() {
    usbDesktop.reset();
    activeSync.reset();
}

void X51vBoard::UsbEthernetOut(const uint8_t* frame, size_t size, uint64_t now) {
    if (usbDesktop) usbDesktop->Input(frame, size, now);
}

void X51vBoard::UsbEthernetPoll(uint64_t now, const uint8_t* mac, uint32_t link) {
    if (!usbDesktop || usbDesktopLink != link) {
        usbDesktop = std::make_unique<frondNet::DesktopLink>(mac, frondNet::DesktopLink::connectPort, activeSync);
        usbDesktopLink = link;
    }
    usbDesktop->Poll(now);
}

bool X51vBoard::UsbEthernetIn(std::vector<uint8_t>& frame) {
    return usbDesktop && usbDesktop->Receive(frame);
}

bool X51vBoard::RestoreFactoryFlash(const uint8_t* disk, size_t size) {
    return nand && nandReplaceData(nand, X51vDoc::MakeImage(disk, size));
}

X51vBoard::~X51vBoard() {
    StopSerialActiveSync();
    if (touchscreen) ad7873Destroy(touchscreen);
    if (nand) nandDestroy(nand);
}

bool X51vBoard::Attach(ArmMem* memory, PxaGpio* gpio, PxaSsp* ssp, PxaKpc* keypad, PxaUart* ffUart,
                       PxaMmc* mmc, GetEmuTime time, SoC& soc, Reschedule reschedule,
                       std::function<void()> usbPinsChanged) {
    this->gpio = gpio;
    this->keypad = keypad;
    this->ffUart = ffUart;
    this->mmc = mmc;
    this->usbPinsChanged = std::move(usbPinsChanged);
    touchscreen = ad7873Init(ssp, gpio, penPin, true);
    ad7873setVbattCount(touchscreen, 2600);
    clock = time;
    if (!wifi.Attach(memory, gpio, soc, reschedule)) return false;
    pxaGpioSetNotif(gpio, wifiResetPin, [](void* context, uint32_t, bool, bool) {
        static_cast<X51vBoard*>(context)->UpdateWifiPower();
    }, this);
    Reset();
    // The stock RAM probe attempts writes to the unpopulated SDCS3 bank.
    return nand && memRegionAddOpenBus(memory, 0xac000000, 64u << 20) &&
           memRegionAdd(memory, 0, 0x20000000, Access, this) &&
           memRegionAdd(memory, 0x24000000, 0x04000000, Access, this) &&
           memRegionAdd(memory, cfBase, 0x10000000, Access, this);
}

bool X51vBoard::AttachAudio(PxaI2c* control, PxaI2s* link) {
    if (!codec.Attach(control)) return false;
    audioLink = link;
    pxaI2sAttach(link, this,
        [](void* context, uint32_t frame, bool playing, bool msb, uint32_t n, uint32_t d) {
            auto& board = *static_cast<X51vBoard*>(context);
            const bool headphones = pxaGpioInputLevel(board.gpio, headsetDetectPin);
            board.codec.Output(frame, playing, msb, n, d, headphones, 0x30, Wm8750::SpeakerRoute::mono);
            return board.codec.InputFrame(board.codec.InputDemand(
                pxaI2sReceiveEnabled(board.audioLink), true, n, d, microphoneChannel,
                AudioInputRoute::internalMic, msb), microphoneChannel);
        }, [](void* context) { static_cast<X51vBoard*>(context)->codec.Boundary(); });
    return true;
}

AudioInputDemand X51vBoard::MicrophoneDemand() const {
    uint32_t numerator, denominator;
    pxaI2sGetRate(audioLink, numerator, denominator);
    return codec.InputDemand(pxaI2sReceiveEnabled(audioLink), true, numerator, denominator,
                             microphoneChannel, AudioInputRoute::internalMic);
}

void X51vBoard::SetHeadphones(bool inserted) { pxaGpioSetState(gpio, headsetDetectPin, inserted); }

void X51vBoard::AttachBluetooth(TiH4Bluetooth& radio) {
    bluetooth = &radio;
    RefreshBluetoothPower();
}

void X51vBoard::RefreshBluetoothPower() {
    if (bluetooth)
        bluetooth->SetPower((controlRegisters[(cardPower - controlBase) / 2] & bluetoothSupplyBit) &&
                            (controlRegisters[(cardReset - controlBase) / 2] & bluetoothRunBit));
}

void X51vBoard::Reset() {
    flash.Reset();
    wifi.Reset();
    codec.Reset();
    failedAddress = UINT32_MAX;
    traceFlash = traceFifo = 0;
    latch = 0;
    graphics.Reset(clock.getTimeF(clock.userdata));
    controlRegisters.fill(0);
    RefreshBluetoothPower();
    resettingCards = false;
    SetSdCard(sdCard, true);
    ResetCompactFlash();
    UpdateSlotPins();
    pxaGpioSetState(gpio, graphicsIrqPin, true);
    pxaGpioSetState(gpio, powerKeyPin, true);
    pxaGpioSetState(gpio, 1, true);
    pxaGpioSetState(gpio, holdPin, true);
    pxaGpioSetState(gpio, usbCablePin, true);
    SetHeadphones(false);
    pxaGpioSetState(gpio, headsetPttPin, true);
    SetSerialCradle(false);
    ad7873Reset(touchscreen);
    SetBattery(battery);
}

bool X51vBoard::WifiPowered() const {
    return (controlRegisters[(cardPower - controlBase) / 2] & wifiPowerBit) != 0;
}

bool X51vBoard::WifiResetHeld() const {
    return pxaGpioGetState(gpio, wifiResetPin) == PxaGpioStateHigh;
}

void X51vBoard::UpdateWifiPower() { wifi.SetLines(WifiPowered(), WifiResetHeld()); }

void X51vBoard::SetSdCard(VSD* card, bool restore) {
    sdCard = card;
    auto* powered = controlRegisters[(cardPower - controlBase) / 2] & sdPowerBit ? card : nullptr;
    if (restore) pxaMmcRestoreMemoryCard(mmc, powered);
    else pxaMmcInsert(mmc, powered);
    pxaGpioSetState(gpio, sdDetectPin, !card);
}

void X51vBoard::SetSdWriteProtected(bool locked) {
    pxaGpioSetState(gpio, sdWriteProtectPin, locked);
}

bool X51vBoard::CompactFlashInserted() const {
    return cfSectors && cfEpoch == sdCardStore(1).epoch();
}

X51vBoard::CfId X51vBoard::CompactFlashId() const {
    static_assert(SD_CARD_ID_MAX_LEN == CfId{}.size());
    CfId id{};
    if (CompactFlashInserted()) {
        const std::string_view value(sdCardStore(1).getId());
        std::copy(value.begin(), value.end(), id.begin());
    }
    return id;
}

bool X51vBoard::InsertCompactFlash(bool writeProtected) {
    const auto& card = sdCardStore(1);
    const auto sectors = card.sectorCount();
    if (CompactFlashInserted() || !sectors || sectors > CfAta::maxSectors || !*card.getId()) return false;
    cfEpoch = card.epoch();
    cfSectors = sectors;
    cfWritable = !writeProtected;
    ResetCompactFlash();
    SignalCompactFlashChange();
    return true;
}

void X51vBoard::EjectCompactFlash() {
    if (!cfSectors) return;
    cfSectors = 0;
    ResetCompactFlash();
    SignalCompactFlashChange();
}

void X51vBoard::SetCompactFlashWriteProtect(bool locked) {
    cfWritable = !locked;
    if (locked && CompactFlashInserted()) cfAta.AbortWrite(CompactFlashBus());
}

bool X51vBoard::CompactFlashPowered() const {
    return CompactFlashInserted() && (controlRegisters[(cardPower - controlBase) / 2] & cfPowerBit);
}

bool X51vBoard::CompactFlashReady() const {
    return CompactFlashPowered() && !(controlRegisters[(cardReset - controlBase) / 2] & cfResetBit) &&
           !cfConfig.ResetAsserted();
}

void X51vBoard::UpdateSlotPins() {
    pxaGpioSetState(gpio, cfChangePin, controlRegisters[0] & cfChangeBit);
    const bool ready = CompactFlashReady();
    pxaGpioSetState(gpio, cfReadyPin, cfConfig.IoMode() ? !ready || !cfAta.Irq() : ready);
}

void X51vBoard::SignalCompactFlashChange() {
    controlRegisters[0] |= cfChangeBit;
    UpdateSlotPins();
}

void X51vBoard::ResetCompactFlash() {
    cfConfig = {};
    cfAta = {};
}

CfAta::Bus X51vBoard::CompactFlashBus() {
    return {cfSectors, cfWritable, true, this,
            [](void*, uint32_t sector, uint8_t* data) { return sdCardStore1Read(sector, data); },
            [](void*, uint32_t sector, const uint8_t* data) { return sdCardStore1Write(sector, data); },
            [](void*) { return sdCardStore(1).commit(); },
            [](void* context) { static_cast<X51vBoard*>(context)->UpdateSlotPins(); }};
}

bool X51vBoard::AccessCompactFlash(uint32_t offset, uint_fast8_t size, bool write, uint8_t* data) {
    if (size != 1 && size != 2 && size != 4) return false;
    const auto space = offset / cardSpaceSize;
    offset %= cardSpaceSize;
    if (space == 2) {
        for (unsigned i = 0; i < size; ++i) {
            const auto reg = offset + i;
            const auto value = cfConfig.Attribute(reg, write, write ? data[i] : 0, CompactFlashPowered(),
                                                 CompactFlashReady(), cfAta.PendingIrq(), false, true, true);
            if (!write) data[i] = value;
            else if (reg == CfConfig::base) {
                if (cfConfig.ResetAsserted()) cfAta = {};
                UpdateSlotPins();
            }
        }
        return true;
    }

    const auto mode = cfConfig.IoMode();
    if (space == 3 && !mode && (offset & ~0x3ffu) == 0x400) offset &= 1;
    if (space == 0 && mode == 1) offset &= 0xf;
    if (space == 0 && (mode == 2 || mode == 3)) {
        // Dell maps the legacy ATA ports inside a relocatable PC Card I/O window.
        offset &= 0x3ff;
        const uint32_t task = mode == 2 ? 0x1f0 : 0x170;
        if (offset - task < 8) offset -= task;
        else if (offset - (task + 0x206) < 2) offset = offset - (task + 0x206) + 0xe;
        else offset = UINT32_MAX;
    }
    if (CompactFlashReady() && offset <= 0xf && ((space == 0 && mode >= 1 && mode <= 3) ||
                                                (space == 3 && !mode))) {
        cfAta.Access(CompactFlashBus(), offset, size, write, data);
    } else if (!write) {
        std::memset(data, 0xff, size);
    }
    return true;
}

void X51vBoard::SetBattery(const BatteryPower& value) {
    battery = value;
    pxaGpioSetState(gpio, acSensePin, !battery.ExternalPower());
    pxaGpioSetState(gpio, chargeDonePin, !battery.ChargeInProgress());
    RefreshBatteryAdc();
}

void X51vBoard::RefreshBatteryAdc() {
    const unsigned channel = controlRegisters[(batteryMux - controlBase) / 2] & 7;
    // battdrvr scales the voltage input by 4.5 V over the 12-bit range.
    constexpr uint16_t dischargeCurve[]{330, 356, 365, 371, 376, 380, 385, 391, 397, 405, 420};
    const auto centivolts = BatteryPower::CurveCentivolts(dischargeCurve, battery.Percent());
    uint16_t sample = 0;
    switch (channel) {
        case 0: sample = (centivolts * 4096 + 225) / 450; break;
        case 1: sample = battery.ChargeInProgress() ? 180 : 0; break;
        case 2: sample = 1460; break;  // Battery thermistor at room temperature.
        case 3: sample = 700; break;  // Pack identification resistor.
    }
    if (trace) std::fprintf(stderr, "X51v battery ADC mux %u sample %u\n", channel, sample);
    ad7873setVauxCount(touchscreen, sample);
}

bool X51vBoard::Hold() const { return !pxaGpioInputLevel(gpio, holdPin); }

void X51vBoard::SetHold(bool held) { pxaGpioSetState(gpio, holdPin, !held); }

AttentionState X51vBoard::Attention() const {
    if (!(controlRegisters[(ledEnable - controlBase) / 2] & 8)) return {};
    const auto value = controlRegisters[(ledControl - controlBase) / 2];
    return {uint8_t((value & 0x400 ? AttentionState::green : 0) |
                    (value & 0x100 ? AttentionState::red : 0))};
}

bool X51vBoard::Pwm2BacklightEnabled() const {
    return pxaGpioAlternateFunction(gpio, pwm2Pin) == 2;
}

bool X51vBoard::Pwm0BacklightSelected() const {
    return pxaGpioAlternateFunction(gpio, pwm0Pin) == 2;
}

void X51vBoard::Touch(int x, int y) {
    if (x < 0 || y < 0) {
        ad7873PenInput(touchscreen, -1, -1);
    } else {
        // Factory calibration moves about 1986 counts horizontally and 1927 vertically.
        const int rawX = 2062 - (std::clamp(x, 0, int(Mbx2700g::width) - 1) - 240) * 1986 / 288;
        const int rawY = 2058 + (std::clamp(y, 0, int(Mbx2700g::height) - 1) - 320) * 1927 / 384;
        ad7873PenInput(touchscreen, rawX, rawY);
    }
    ad7873Periodic(touchscreen);
}

void X51vBoard::Key(KeyId key, bool down) {
    if (key == keyIdPower) {
        pxaGpioSetState(gpio, powerKeyPin, !down);
        return;
    }

    // Entries in keybddr's table of seven rows and three columns.
    struct MatrixKey {
        KeyId key;
        unsigned row, column;
    };
    constexpr MatrixKey keys[]{
        {keyIdHard1, 3, 0}, {keyIdHard2, 4, 0}, {keyIdHard3, 5, 0}, {keyIdHard4, 6, 0},
        {keyIdUp, 0, 2}, {keyIdDown, 1, 2}, {keyIdLeft, 4, 2}, {keyIdRight, 3, 2},
        {keyIdSelect, 5, 2}, {keyIdVoice, 1, 0}, {keyIdWireless, 0, 0},
    };
    const auto* mapping = std::find_if(std::begin(keys), std::end(keys),
                                      [key](const MatrixKey& entry) { return entry.key == key; });
    if (mapping != std::end(keys))
        pxaKpcMatrixKeyChange(keypad, mapping->row, mapping->column, down);
}

bool X51vBoard::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& board = *static_cast<X51vBoard*>(context);
    if (board.Access(address, size, write, data)) return true;
    if (board.failedAddress == UINT32_MAX) {
        board.failedAddress = address;
        std::fprintf(stderr, "X51v unsupported %s of %u bytes at PA 0x%08x\n",
                     write ? "write" : "read", unsigned(size), address);
    }
    return false;
}

bool X51vBoard::Access(uint32_t address, uint_fast8_t size, bool write, void* data) {
    if (Contains(address, size, 0, 0x2000)) {
        // The stock driver performs dummy reads from the IPL and the end of the window.
        if (address + size <= 0x0800 || (address == 0x1fff && size == 1)) {
            if (!write) std::memset(data, 0xff, size);
            return true;
        }
        const bool accessed = flash.Access(address, size, write, data);
        if (trace && address >= 0x1000 && (traceFlash < 180 || !accessed)) {
            ++traceFlash;
            uint32_t value = 0;
            if ((accessed || write) && size <= sizeof(value)) std::memcpy(&value, data, size);
            std::fprintf(stderr, "X51v DOC %c %04x = %08x%s\n", write ? 'W' : 'R', address, value,
                         accessed ? "" : " unsupported");
        }
        return accessed;
    }
    if (Contains(address, size, cfBase, 0x10000000))
        return AccessCompactFlash(address - cfBase, size, write, static_cast<uint8_t*>(data));
    // The unused part of the socket 0 I/O window and optional SuperIO read as open bus.
    if (Contains(address, size, 0x20000000, 0x10000000) ||
        Contains(address, size, superIoBase, superIoBytes)) {
        if (!write) std::memset(data, 0xff, size);
        return true;
    }
    if (Contains(address, size, Mbx2700g::memoryBase, Mbx2700g::memoryBytes))
        return graphics.AccessMemory(address - Mbx2700g::memoryBase, size, write, data);
    if (Contains(address, size, Mbx2700g::registerBase, 0x20000)) {
        const auto offset = address - Mbx2700g::registerBase;
        const bool wasAsserted = graphics.InterruptAsserted();
        const bool accessed = graphics.AccessRegister(offset, size, write, data, clock.getTimeF(clock.userdata));
        UpdateGraphicsInterrupt(wasAsserted);
        if (!accessed && failedAddress == UINT32_MAX)
            std::fprintf(stderr, "X51v unsupported 2700G register offset 0x%05x\n", offset);
        if (trace && accessed) {
            uint32_t value = 0;
            std::memcpy(&value, data, size);
            std::fprintf(stderr, "X51v 2700G %c %08x = %08x\n", write ? 'W' : 'R', address, value);
        }
        return accessed;
    }
    if (Contains(address, size, Mbx2700g::videoMotionBase, 0x2000)) {
        if (trace && write && size == 4) {
            uint32_t value;
            std::memcpy(&value, data, sizeof(value));
            std::fprintf(stderr, "X51v 2700G video FIFO %08x = %08x\n", address, value);
        }
        if (graphics.AccessVideoFifo(address, size, write, data)) return true;
        if (failedAddress == UINT32_MAX && write && size == 4) {
            uint32_t value;
            std::memcpy(&value, data, sizeof(value));
            std::fprintf(stderr, "X51v unsupported 2700G video FIFO word 0x%08x at 0x%08x\n", value, address);
        }
        return false;
    }
    if (Contains(address, size, Mbx2700g3d::geometryBase, 0x1000) ||
        Contains(address, size, Mbx2700g3d::serviceKick, 0x1000)) {
        if (tracePackets && write && size == 4 && address < Mbx2700g3d::serviceKick) {
            uint32_t value;
            std::memcpy(&value, data, sizeof(value));
            std::fprintf(stderr, "X51v 2700G 3D FIFO %08x = %08x\n", address, value);
        }
        const bool wasAsserted = graphics.InterruptAsserted();
        const bool accessed = graphics.Access3d(address, size, write, data);
        UpdateGraphicsInterrupt(wasAsserted);
        if (trace && write && size == 4 && (!accessed || address >= Mbx2700g3d::serviceKick)) {
            uint32_t value;
            std::memcpy(&value, data, 4);
            std::fprintf(stderr, "X51v 2700G 3D %08x = %08x%s\n", address, value,
                         accessed ? "" : " unsupported");
        }
        return accessed;
    }
    if (Contains(address, size, Mbx2700g::slaveBase, 0x1000)) {
        if (write && size == 4 && trace && traceFifo < 120) {
            ++traceFifo;
            uint32_t value;
            std::memcpy(&value, data, sizeof(value));
            std::fprintf(stderr, "X51v 2700G FIFO %08x = %08x\n", address, value);
        }
        const bool wasAsserted = graphics.InterruptAsserted();
        const bool accessed = graphics.AccessSlave(address - Mbx2700g::slaveBase, size, write, data);
        UpdateGraphicsInterrupt(wasAsserted);
        if (accessed) return true;
        if (failedAddress == UINT32_MAX && write && size == 4) {
            uint32_t value;
            std::memcpy(&value, data, sizeof(value));
            std::fprintf(stderr, "X51v unsupported 2700G FIFO word 0x%08x at 0x%08x\n", value, address);
        }
        return false;
    }
    if (Contains(address, size, controlBase, sizeof(controlRegisters))) {
        if (size != 2 || (address & 1)) return false;
        auto& reg = controlRegisters[(address - controlBase) / 2];
        if (write) {
            uint16_t value;
            std::memcpy(&value, data, size);
            if (address == controlBase) {
                reg &= ~value;
                UpdateSlotPins();
            }
            else if (address == usbControl) {
                const bool wasEnabled = UsbPullupEnabled();
                reg = value;
                if (UsbPullupEnabled() != wasEnabled) usbPinsChanged();
            } else {
                const auto previous = reg;
                reg = value;
                if (address == cardPower && ((previous ^ value) & sdPowerBit) && sdCard) {
                    if (!(value & sdPowerBit)) vsdPowerOff(sdCard);
                    SetSdCard(sdCard, false);
                }
                if ((address == cardPower && ((previous ^ value) & cfPowerBit)) ||
                    (address == cardReset && (value & cfResetBit))) ResetCompactFlash();
                if (address == cardPower || address == cardReset) UpdateSlotPins();
                if (address == cardPower && ((previous ^ value) & wifiPowerBit)) UpdateWifiPower();
                if ((address == cardPower && ((previous ^ value) & bluetoothSupplyBit)) ||
                    (address == cardReset && ((previous ^ value) & bluetoothRunBit))) RefreshBluetoothPower();
                if (address == batteryMux) RefreshBatteryAdc();
            }
        } else {
            // Both straps low select panel 2.
            auto value = reg;
            if (address == panelId) value &= ~3u;
            if (address == socketStatus)
                value = (value & ~cfDetectBit) | (CompactFlashInserted() ? 0 : cfDetectBit);
            std::memcpy(data, &value, size);
        }
        return true;
    }
    if (Contains(address, size, latchBase, sizeof(latch))) {
        auto* bytes = reinterpret_cast<uint8_t*>(&latch) + (address - latchBase);
        if (write) std::memcpy(bytes, data, size);
        else std::memcpy(data, bytes, size);
        if (trace && write) std::fprintf(stderr, "X51v CS5 latch = %08x\n", latch);
        return true;
    }
    return false;
}

void X51vBoard::UpdateGraphicsInterrupt(bool wasAsserted) {
    const bool asserted = graphics.InterruptAsserted();
    if (wasAsserted != asserted) pxaGpioSetState(gpio, graphicsIrqPin, !asserted);
}

void X51vBoard::TickGraphics(uint64_t now) {
    const bool wasAsserted = graphics.InterruptAsserted();
    graphics.Tick(now);
    UpdateGraphicsInterrupt(wasAsserted);
}

template <typename T> void X51vBoard::Save(T& savestate) {
    graphics.Save(savestate);
    codec.Save(savestate);
    ad7873Save(touchscreen, savestate, ChunkType::x51vTouch);
    auto* chunk = savestate.GetChunk(ChunkType::x51vBoard, 3);
    if (!chunk) {
        savestate.NotifyError();
        return;
    }
    SaveChunkHelper helper(*chunk);
    helper.Do32(latch).DoBuffer16(controlRegisters.data(), controlRegisters.size());
    flash.State(helper, true);
    auto cfId = CompactFlashId();
    const uint32_t sectors = CompactFlashInserted() ? cfSectors : 0;
    helper.Do32(sectors).DoBuffer(cfId.data(), cfId.size());
    cfConfig.SaveLoad(helper);
    cfAta.SaveLoad(helper);
    wifi.Save(helper);
}

void X51vBoard::Load(SavestateLoader<ChunkType>& loader) {
    graphics.Load(loader);
    codec.Load(loader);
    if (loader.HasChunk(ChunkType::x51vTouch))
        ad7873Load(touchscreen, loader, Ad7873LoadInput::restore, ChunkType::x51vTouch);
    else
        ad7873Reset(touchscreen);
    uint32_t version;
    auto* chunk = loader.GetChunkOrFail(ChunkType::x51vBoard, 3, "X51v board", version);
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    helper.Do32(latch).DoBuffer16(controlRegisters.data(), controlRegisters.size());
    flash.Reset();
    if (version >= 1) {
        flash.State(helper, true);
        if (!flash.StateValid()) loader.NotifyError();
    }
    uint32_t sectors{};
    CfId cfId{};
    CfConfig restoredConfig;
    CfAta restoredAta;
    if (version >= 2) {
        helper.Do32(sectors).DoBuffer(cfId.data(), cfId.size());
        restoredConfig.SaveLoad(helper);
        restoredAta.SaveLoad(helper);
    }
    if (!wifi.Load(helper, version >= 3, WifiPowered(), WifiResetHeld())) {
        loader.NotifyError();
        return;
    }
    const bool sameCard = sectors == (CompactFlashInserted() ? cfSectors : 0) && cfId == CompactFlashId();
    if (chunk->HasError() || sectors > CfAta::maxSectors || !restoredAta.ValidTransfer(sectors) ||
        (!sameCard && !resettingCards && !(cfSwapOnLoad && (!sectors || !CompactFlashInserted())))) {
        loader.NotifyError();
        return;
    }
    if (sameCard && !resettingCards) {
        cfConfig = restoredConfig;
        cfAta = restoredAta;
        if (cfAta.Writing() && !cfWritable) cfAta.AbortWrite(CompactFlashBus());
    } else {
        ResetCompactFlash();
        if (!resettingCards) SignalCompactFlashChange();
    }
    // The PXA GPIO chunk restores the pin level and any unhandled edge for an unchanged card.
    failedAddress = UINT32_MAX;
}

template void X51vBoard::Save(Savestate<ChunkType>&);
template void X51vBoard::Save(SavestateProbe<ChunkType>&);
