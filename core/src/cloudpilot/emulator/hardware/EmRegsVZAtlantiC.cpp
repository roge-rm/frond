#include "EmRegsVZAtlantiC.h"

#include <algorithm>
#include <cstdlib>

#include "EmBankRegs.h"
#include "EmRegsPLDAtlantiC.h"
#include "EmRegsVZPrv.h"
#include "EmSPISlaveADS784x.h"
#include "ExternalStorage.h"
#include "EmCPU68K.h"
#include "EmSession.h"
#include "EmTransportSerial.h"
#include "net/SlirpIp.h"
#include "radio/GsmModem.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

using VZ = EMPalmVZWithSD<EmRegsVZNoScreen>;

namespace {
    constexpr int kNumButtonRows = 3;
    constexpr int kNumButtonCols = 4;
    constexpr int hwrVZPalmI710PortKKbdRow0 = 0x01;
    constexpr int hwrVZPalmI710PortKKbdRow1 = 0x02;
    constexpr int hwrVZPalmI710PortKKbdRow2 = 0x04;
    constexpr int hwrVZPalmI710PortG232_SHDN_N = 0x08;
    constexpr int hwrVZPalmI710PortMIR_SD = 0x20;
    constexpr int hwrVZPalmM130PortGADC_CS_N = 0x20;

    constexpr uint16 kButtonMapPalmI710[kNumButtonRows][kNumButtonCols] = {
        {keyBitHard1, keyBitHard2, keyBitHard3, keyBitHard4},
        {keyBitPageUp, keyBitPageDown, 0, 0},
        {keyBitPower, keyBitContrast, 0, 0}};
}  // namespace

class TungstenWSerial final : public EmTransportSerial {
   public:
    TungstenWSerial()
        : modem(std::make_unique<frondNet::SlirpIp>(), Link(), frondRadio::GsmModem::Protocol::tiPmux) {
        modem.SetTrace(std::getenv("FROND_TUNGSTEN_W_GSM_TRACE") != nullptr);
    }

    static uint64 Now() {
        const uint64 cycles = gCPU68K->CycleNow();
        const uint64 clock = std::max(1u, gSession->GetClocksPerSecond());
        return cycles / clock * 1'000'000'000 + cycles % clock * 1'000'000'000 / clock;
    }

    bool Open() override { return true; }
    bool Close() override { return true; }
    bool Read(long& size, void* data) override {
        auto* bytes = static_cast<uint8*>(data);
        long actual = 0;
        while (actual < size && modem.Pending()) bytes[actual++] = modem.Read();
        size = actual;
        return actual != 0;
    }
    bool Write(long& size, const void* data) override {
        const auto* bytes = static_cast<const uint8*>(data);
        const auto now = Now();
        // MuxMgr opens the baseband command channel before PhoneLib turns RF on.
        if (size && !modem.Powered()) modem.SetPower(true, now);
        for (long i = 0; i < size; ++i) modem.Receive(bytes[i], now);
        return true;
    }
    bool CanRead() override { return BytesPending() != 0; }
    bool CanWrite() override { return true; }
    size_t BytesPending() override {
        const auto now = Now();
        modem.Service(now);
        if (modem.PollPeer(now)) {
            ringPending = true;
            ringUntil = now + 100'000'000;
        }
        return modem.BytesPending();
    }
    void SetRTS(RTSControl) override {}
    void SetDTR(bool) override {}
    void SetBreak(bool) override {}
    bool RequiresSync() override { return false; }
    void OnTransactionStateChange(EmUARTDragonball::TransactionState,
                                  EmUARTDragonball::TransactionState) override {}

    frondRadio::GsmModem modem;
    bool radioOn{false};
    bool ringPending{false};
    uint64 ringUntil{0};

   private:
    static std::unique_ptr<frondRadio::CellularLink> Link() {
        const auto* ports = std::getenv("FROND_TUNGSTEN_W_GSM_PEER");
        return ports ? frondRadio::CellularLink::Local(ports) : frondRadio::CellularLink::TestLine();
    }
};

EmRegsVZAtlantiC::EmRegsVZAtlantiC(bool keyboardPresent) : keyboardPresent(keyboardPresent) {
    fSPISlaveADC = new EmSPISlaveADS784x(kChannelSet1);
    if (keyboardPresent) radio = std::make_unique<TungstenWSerial>();
}

EmRegsVZAtlantiC::~EmRegsVZAtlantiC() { delete fSPISlaveADC; }

void EmRegsVZAtlantiC::Initialize() {
    VZ::Initialize();
    if (radio) fUART[1]->SetSerialBridge([this] { return radio.get(); });
}

void EmRegsVZAtlantiC::CycleSlowly(Bool sleeping) {
    VZ::CycleSlowly(sleeping);
    if (!radio || !radio->ringPending) return;
    radio->ringPending = false;
    auto* pld = static_cast<EmRegsPLDAtlantiC*>(EmBankRegs::GetSubBank(0x1080003e, 2));
    if (pld && pld->RingEnabled()) {
        WRITE_REGISTER(intPendingHi, READ_REGISTER(intPendingHi) | hwrVZ328IntHiIRQ6);
        UpdateInterrupts();
    }
}

void EmRegsVZAtlantiC::Reset(Bool hardwareReset) {
    VZ::Reset(hardwareReset);
    keyboardKeys = 0;
    if (radio) {
        radio->modem.SetPower(false, 0);
        radio->radioOn = false;
        radio->ringPending = false;
        radio->ringUntil = 0;
    }
}

void EmRegsVZAtlantiC::Load(SavestateLoader<ChunkType>& loader) {
    VZ::Load(loader);
    keyboardKeys = 0;
    if (!radio) return;
    radio->ringPending = false;
    radio->ringUntil = 0;
    if (!loader.HasChunk(ChunkType::tungstenWRadio)) {
        radio->modem.SetPower(false, 0);
        radio->radioOn = false;
        radio->modem.SetSim(true);
        radio->modem.SetSignal(24);
        return;
    }
    auto* chunk = loader.GetChunk(ChunkType::tungstenWRadio);
    if (chunk->Get32() != 1) {
        loader.NotifyError();
        return;
    }
    LoadChunkHelper helper(*chunk);
    helper.DoBool(radio->radioOn);
    if (!radio->modem.SettingsState(helper, true) || !radio->modem.State(helper) ||
        chunk->HasError() || !chunk->IsAtEnd()) {
        loader.NotifyError();
        return;
    }
    radio->modem.RestoreLinks();
}

template <typename T>
void EmRegsVZAtlantiC::SaveRadio(T& state) {
    if (!radio) return;
    auto* chunk = state.GetChunk(ChunkType::tungstenWRadio);
    if (!chunk) return;
    chunk->Put32(1);
    SaveChunkHelper helper(*chunk);
    helper.DoBool(radio->radioOn);
    radio->modem.SettingsState(helper, true);
    radio->modem.State(helper);
}

void EmRegsVZAtlantiC::Save(Savestate<ChunkType>& state) {
    VZ::Save(state);
    SaveRadio(state);
}

void EmRegsVZAtlantiC::Save(SavestateProbe<ChunkType>& state) {
    VZ::Save(state);
    SaveRadio(state);
}

bool EmRegsVZAtlantiC::RadioPowered() const {
    return radio && (radio->radioOn || radio->modem.RadioEnabled());
}

bool EmRegsVZAtlantiC::SimPresent() const { return radio && radio->modem.SimInserted(); }

bool EmRegsVZAtlantiC::PacketDataConnected() const {
    return radio && radio->modem.PacketDataConnected();
}

bool EmRegsVZAtlantiC::RingActive() const {
    return radio && radio->ringUntil && TungstenWSerial::Now() < radio->ringUntil;
}

void EmRegsVZAtlantiC::RadioPulse(uint16 address) {
    if (!radio) return;
    radio->radioOn = address == 0x42 && !RadioPowered();
    radio->modem.SetPower(radio->radioOn, TungstenWSerial::Now());
}

void EmRegsVZAtlantiC::SetKeyboardKey(unsigned index, bool down) {
    if (!keyboardPresent || index >= 48) return;
    const uint8 previous = GetKeyBits();
    const uint64 mask = uint64(1) << index;
    if (down) keyboardKeys |= mask;
    else keyboardKeys &= ~mask;
    fPortDEdge |= GetKeyBits() & ~previous;
    UpdatePortDInterrupts();
}

uint8 EmRegsVZAtlantiC::GetKeyBits() {
    if (!keyboardPresent) return VZ::GetKeyBits();

    uint64 held = keyboardKeys;
    if (fKeyBits & keyBitHard1) held |= uint64(1) << 0;
    if (fKeyBits & keyBitHard2) held |= uint64(1) << 1;
    if (fKeyBits & keyBitHard3) held |= uint64(1) << 2;
    if (fKeyBits & keyBitHard4) held |= uint64(1) << 3;
    if (fKeyBits & keyBitPower) held |= uint64(1) << 8;
    if (fKeyBits & keyBitPageUp) held |= uint64(1) << 44;
    if (fKeyBits & keyBitPageDown) held |= uint64(1) << 6;

    const uint8 portC = READ_REGISTER(portCDir) & ~READ_REGISTER(portCData) & READ_REGISTER(portCSelect);
    const uint8 portK = READ_REGISTER(portKDir) & ~READ_REGISTER(portKData) & READ_REGISTER(portKSelect);
    const uint16 rows = portC | (uint16(portK & 0xf0) << 4);
    uint8 columns = 0;
    for (unsigned row = 0; row < 12; ++row) {
        if (rows & (1 << row)) columns |= (held >> (4 * row)) & 0x0f;
    }
    return columns;
}

Bool EmRegsVZAtlantiC::GetLCDScreenOn() { return (READ_REGISTER(portGData) & 0x04) != 0; }

Bool EmRegsVZAtlantiC::GetLCDBacklightOn() { return true; }

uint8 EmRegsVZAtlantiC::GetPortInputValue(int port) {
    uint32 result = VZ::GetPortInputValue(port);

    if (radio && port == 'G') result = (result & ~0x02) | (RadioPowered() ? 0x02 : 0);
    if (port == 'B') {
        // The baseband follows the host's PG4 sleep request on PB6.
        return (result & ~0x40) | ((!radio || (READ_REGISTER(portGData) & 0x10)) ? 0x40 : 0);
    }
    if (keyboardPresent && port == 'K') {
        auto* card = gExternalStorage.GetImageInSlot(EmHAL::Slot::sdcard);
        if (card && card->IsReadOnly()) result |= 0x01;
    }

    return result;
}

uint8 EmRegsVZAtlantiC::GetPortInternalValue(int port) {
    uint32 result = VZ::GetPortInternalValue(port);

    if (port == 'D') result |= 0x80;

    return result;
}

void EmRegsVZAtlantiC::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = kNumButtonRows;
    *numCols = kNumButtonCols;

    memcpy(keyMap, kButtonMapPalmI710, sizeof(kButtonMapPalmI710));

    // Determine what row is being asked for.

    UInt8 portCDir = READ_REGISTER(portCDir);
    UInt8 portCData = READ_REGISTER(portCData);

    rows[0] =
        (portCDir & hwrVZPalmI710PortKKbdRow0) != 0 && (portCData & hwrVZPalmI710PortKKbdRow0) == 0;
    rows[1] =
        (portCDir & hwrVZPalmI710PortKKbdRow1) != 0 && (portCData & hwrVZPalmI710PortKKbdRow1) == 0;
    rows[2] =
        (portCDir & hwrVZPalmI710PortKKbdRow2) != 0 && (portCData & hwrVZPalmI710PortKKbdRow2) == 0;
}

Bool EmRegsVZAtlantiC::GetLineDriverState(EmUARTDeviceType type) {
    if (type == kUARTSerial) return (READ_REGISTER(portGData) & hwrVZPalmI710PortG232_SHDN_N) != 0;

    if (type == kUARTIR) return (READ_REGISTER(portMData) & hwrVZPalmI710PortMIR_SD) == 0;

    return false;
}

EmUARTDeviceType EmRegsVZAtlantiC::GetUARTDevice(int uartNum) {
    if (radio && uartNum == 1) return kUARTSerial;
    Bool serEnabled = this->GetLineDriverState(kUARTSerial);
    Bool irEnabled = this->GetLineDriverState(kUARTIR);

    if (uartNum == 0) {
        if (serEnabled) return kUARTSerial;

        if (irEnabled) return kUARTIR;
    }

    return kUARTNone;
}

Bool EmRegsVZAtlantiC::GetDTR(int uartNum) {
    if (uartNum == kUARTIR) {
        return (READ_REGISTER(portGData) & 0x10) != 0;
    }

    return false;
}

Bool EmRegsVZAtlantiC::GetVibrateOn(void) { return (READ_REGISTER(portFData) & 0x01) != 0; }

EmSPISlave* EmRegsVZAtlantiC::GetSPI2Slave(void) {
    if ((READ_REGISTER(portGData) & hwrVZPalmM130PortGADC_CS_N) == 0) {
        return fSPISlaveADC;
    }

    return NULL;
}
