#include "EmRegsVZTreo.h"

#include "BatteryPower.h"
#include "EmBattery.h"
#include "EmCommon.h"
#include "EmCPU68K.h"
#include "EmSession.h"
#include "EmRegsFrameBuffer.h"
#include "EmRegsVZPrv.h"
#include "EmSPISlaveADS784x.h"
#include "EmSystemState.h"
#include "EmTransportSerial.h"
#include "net/SlirpIp.h"
#include "radio/CdmaModem.h"
#include "radio/GsmModem.h"
#include "web/SpinSession.h"
#include "web/WebService.h"
#include "savestate/ChunkHelper.h"
#include "Frame.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

namespace {
constexpr uint8 powerFail = 0x04;       // PG2
constexpr uint8 lidSwitch = 0x80;       // PD7 on phone models
constexpr uint8 sdDetect = 0x80;        // PD7
constexpr uint8 serialDock = 0x01;      // PD0
constexpr uint8 powerKey = 0x04;        // PD2
constexpr uint8 cradleKey = 0x08;       // PD3
constexpr uint8 matrixInterrupt = 0x10; // PD4
constexpr uint16 sdInterrupt = 0x08;    // IRQ6

uint64 RadioTime() {
    const uint64 cycles = gCPU68K->CycleNow();
    const uint64 clocks = std::max(1u, gSession->GetClocksPerSecond());
    return (cycles / clocks) * 1'000'000'000 + (cycles % clocks) * 1'000'000'000 / clocks;
}

// Bytes the guest could have received from a radio since the mark at the baud rate the UART is set
// to (10 bits a byte), up to 64. The radio's serial line runs at that rate; a data burst handed
// over at once overflows Palm OS's serial receive queue and TCP loses all but the first segment
// of it. Saved with the radio from Treo CDMA chunk version 8 and GSM version 2; older saves
// load with credit 0 and mark 0.
class RadioBaudCredit {
   public:
    void Reset() {
        credit = 0;
        mark = RadioTime();
    }
    long Available(long baud) {
        const uint64 now = RadioTime();
        const uint64 perByte = 10'000'000'000ull / uint64(std::max<long>(baud, 300));
        if (now < mark) mark = now;
        const uint64 more = (now - mark) / perByte;
        if (more) {
            credit = long(std::min<uint64>(uint64(credit) + more, 64));
            mark += more * perByte;
        }
        return credit;
    }
    void Take(long count) { credit -= count; }

    template <typename T>
    void Save(SaveChunkHelper<T>& helper) const {
        helper.Do32(uint32(credit)).Do64(mark);
    }
    template <typename T>
    bool Load(LoadChunkHelper<T>& helper) {
        uint32 savedCredit = 0;
        uint64 savedMark = 0;
        helper.Do32(savedCredit).Do64(savedMark);
        if (savedCredit > 64) return false;
        credit = long(savedCredit);
        mark = savedMark;
        return true;
    }

   private:
    long credit{0};
    uint64 mark{0};
};

class TreoPhoneAdc final : public EmSPISlaveADS784x {
   public:
    TreoPhoneAdc() : EmSPISlaveADS784x(kChannelUnused, kChannelPenY, kChannelVirtualInput,
                                      kChannelUnused, kChannelUnused, kChannelPenX,
                                      kChannelDockPower, kChannelUnused) {}

   protected:
    uint16 ReadVirtualInput(unsigned) const override {
        // The phone HAL scales a 12-bit sample across 10 V. The battery curve is in millivolts.
        constexpr uint16_t curve[] = {3730, 3753, 3773, 3785, 3799, 3817, 3843, 3893, 3933, 3968, 4000};
        return (BatteryPower::CurveCentivolts(curve, gBattery.Percent()) * 4096u + 5000) / 10000;
    }
};

}

class TreoGsmSerial : public EmTransportSerial {
   public:
    TreoGsmSerial()
        : modem(Network(), Link(), frondRadio::GsmModem::Protocol::wavecom) {
        modem.SetTrace(std::getenv("FROND_TREO_GSM_TRACE") != nullptr);
    }

    // GPRS and circuit data, with Handspring's SPIN proxy for Blazer when Web pages is on, whose
    // TLS host is sproxy.handspring.com on the 180, 180g and 270.
    static std::unique_ptr<frondNet::SlirpIp> Network() {
        auto network = std::make_unique<frondNet::SlirpIp>();
        if (!frondWeb::WebPages().on) return network;
        auto spin = std::make_shared<frondWeb::SpinSession>();
        spin->SetSecureHost("sproxy.handspring.com");
        network->SetSpinSession(std::move(spin));
        return network;
    }

    static std::unique_ptr<frondRadio::CellularLink> Link() {
        const char* ports = std::getenv("FROND_TREO_GSM_PEER");
        return ports ? frondRadio::CellularLink::Local(ports) : frondRadio::CellularLink::TestLine();
    }

    bool Open() override {
        credit.Reset();
        return true;
    }
    bool Close() override { return true; }
    bool Read(long& size, void* data) override {
        auto* bytes = static_cast<uint8*>(data);
        const long allowed = std::min<long>(size, credit.Available(GetConfig().fBaud));
        long read = 0;
        while (read < allowed) {
            const int byte = modem.Read();
            if (byte < 0) break;
            bytes[read++] = byte;
        }
        credit.Take(read);
        size = read;
        return read != 0;
    }
    bool Write(long& size, const void* data) override {
        const auto* bytes = static_cast<const uint8*>(data);
        const auto now = RadioTime();
        for (long i = 0; i < size; ++i) modem.Receive(bytes[i], now);
        return true;
    }
    bool CanRead() override { return BytesPending() != 0; }
    bool CanWrite() override { return true; }
    size_t BytesPending() override {
        const auto now = RadioTime();
        modem.Service(now);
        modem.PollPeer(now);
        return std::min<size_t>(modem.BytesPending(), size_t(credit.Available(GetConfig().fBaud)));
    }
    void SetRTS(RTSControl) override {}
    void SetDTR(bool) override {}
    void SetBreak(bool) override {}

    bool RequiresSync() override { return false; }
    void OnTransactionStateChange(EmUARTDragonball::TransactionState,
                                  EmUARTDragonball::TransactionState) override {}

    void SetPower(bool on) { modem.SetPower(on, RadioTime()); }
    frondRadio::GsmModem modem;
    RadioBaudCredit credit;
};

class TreoCdmaSerial final : public EmTransportSerial, public EmSPISlave {
   public:
    TreoCdmaSerial() : modem(Network(), frondRadio::CdmaModem::Protocol::treo300) {
        trace = std::getenv("FROND_TREO_CDMA_TRACE") != nullptr;
        modem.SetTrace(trace);
    }

    // The 1x data link, with Handspring's SPIN proxy for Blazer when Web pages is on.
    static std::unique_ptr<frondNet::SlirpIp> Network() {
        auto network = std::make_unique<frondNet::SlirpIp>();
        if (frondWeb::WebPages().on) network->SetSpinSession(std::make_shared<frondWeb::SpinSession>());
        return network;
    }

    bool Open() override {
        credit.Reset();
        return true;
    }
    bool Close() override { return true; }
    bool Read(long& size, void* data) override {
        auto* bytes = static_cast<uint8*>(data);
        const long allowed = std::min<long>(size, credit.Available(GetConfig().fBaud));
        long count = 0;
        while (count < allowed) {
            const int byte = modem.ReadData();
            if (byte < 0) break;
            bytes[count++] = byte;
        }
        credit.Take(count);
        size = count;
        return count != 0;
    }
    bool Write(long& size, const void* data) override {
        const auto* bytes = static_cast<const uint8*>(data);
        const auto now = RadioTime();
        for (long i = 0; i < size; ++i) {
            if (trace) std::fprintf(stderr, "Treo 300 UART TX %02x\n", bytes[i]);
            modem.ReceiveData(bytes[i], now);
        }
        return true;
    }
    bool CanRead() override { return BytesPending() != 0; }
    bool CanWrite() override { return true; }
    size_t BytesPending() override {
        modem.Service(RadioTime());
        return std::min<size_t>(modem.DataBytesPending(), size_t(credit.Available(GetConfig().fBaud)));
    }
    void SetRTS(RTSControl) override {}
    void SetDTR(bool) override {}
    void SetBreak(bool) override {}
    bool RequiresSync() override { return false; }
    void OnTransactionStateChange(EmUARTDragonball::TransactionState,
                                  EmUARTDragonball::TransactionState) override {}

    uint16 DoExchange(uint16 control, uint16 word) override {
        if ((control & 15) != 15) return 0;
        switch (word & 0xc000) {
            case 0xc000:
                if (trace && bridgeConfig != (word & 0x3fff))
                    std::fprintf(stderr, "Treo 300 SPI config %04x\n", word);
                bridgeConfig = word & 0x3fff;
                return 0x4000;
            case 0x4000:
                return bridgeConfig | 0x4000;
            case 0x8000:
                if ((word & 0x0600) == 0x0200) modem.Receive(word & 0xff, RadioTime());
                break;
        }
        const auto now = RadioTime();
        modem.Service(now);
        const int byte = ControlReady(now) ? modem.Read() : -1;
        if (byte >= 0) nextControlByte = now + 87'000;
        if (trace && ((word != 0x8600 && word != 0) || byte >= 0))
            std::fprintf(stderr, "Treo 300 SPI %04x %d\n", word, byte);
        return byte < 0 ? 0x4000 : 0xc000 | byte;
    }

    void SetPower(bool powered) {
        if (!powered) nextControlByte = 0;
        modem.SetPower(powered, RadioTime());
    }
    bool ControlReady(uint64 now) const {
        return (bridgeConfig & 0x0c00) == 0x0400 && modem.BytesPending() && now >= nextControlByte;
    }

    frondRadio::CdmaModem modem;
    uint16 bridgeConfig{0};
    uint64 nextControlByte{0};

    RadioBaudCredit credit;

   private:
    bool trace{false};
};

class TreoFuelGauge {
   public:
    TreoFuelGauge() : trace(std::getenv("FROND_TREO300_GAUGE_TRACE") != nullptr) {}
    void HostDrive(bool high, uint64 now) {
        if (high == hostHigh) return;
        hostHigh = high;
        if (!high) {
            lowAt = now;
            nextEdge = 0;
            lineHigh = true;
            return;
        }
        if (!lowAt) return;
        const auto duration = now - lowAt;
        if (trace) std::fprintf(stderr, "Treo fuel gauge pulse %llu ns\n",
                                static_cast<unsigned long long>(duration));
        lowAt = 0;
        if (duration >= 160'000) {
            count = command = 0;
            return;
        }
        if (count == 8) return;
        if (duration < 75'000) command |= 1u << count;
        if (++count != 8 || command < 0x7a || command > 0x7f) return;
        bit = 0;
        reply = ReadCounter(command, now);
        if (trace) std::fprintf(stderr, "Treo fuel gauge read %02x = %02x\n", command, reply);
        nextEdge = now + 100'000;
    }

    bool Pending() const { return nextEdge != 0; }
    bool Busy(uint64 now) const {
        return Pending() || (!hostHigh && lowAt && now - lowAt < 60'000'000);
    }
    bool EdgeDue(uint64 now) const { return nextEdge && now >= nextEdge; }
    uint32 CyclesUntilEdge(uint64 now, uint32 clock) const {
        if (!nextEdge) return UINT32_MAX;
        if (now >= nextEdge) return 1;
        return std::max<uint64>(1, (nextEdge - now) * clock / 1'000'000'000);
    }
    bool NextEdge(uint64 now) {
        lineHigh = !lineHigh;
        if (!lineHigh) {
            nextEdge = now + ((reply >> bit) & 1 ? 35'000 : 105'000);
        } else {
            nextEdge = ++bit == 8 ? 0 : now + 95'000;
        }
        return lineHigh;
    }
    bool High() const { return lineHigh; }
    void RestoreHostDrive(bool high) { hostHigh = high; }
    void Reset() {
        nextEdge = lowAt = 0;
        count = command = bit = reply = 0;
        lineHigh = hostHigh = true;
    }

    template <typename Helper> bool State(Helper& helper) {
        helper.Do64(nextEdge).Do64(lowAt).Do8(count).Do8(command).Do8(bit).Do8(reply)
            .DoBool(lineHigh).DoBool(counterValid).Do8(previousPercent).Do16(charge).Do16(discharge)
            .Do16(selfDischarge);
        return count <= 8 && bit <= 8 && (!nextEdge || bit < 8) && previousPercent <= 100;
    }

   private:
    uint8 ReadCounter(uint8 address, uint64 now) {
        // HalGas reads the charge, discharge and self-discharge counters high byte first.
        if (address == 0x7f) {
            const uint8 percent = gBattery.Percent();
            if (counterValid) {
                const int change = int(percent) - previousPercent;
                if (change > 0) charge += change * 18;
                if (change < 0) discharge -= change * 18;
            }
            previousPercent = percent;
            counterValid = true;
            selfDischarge = (now / 3'600'000'000'000ull) & 0xffff;
        }
        const auto value = address >= 0x7e ? discharge : address >= 0x7c ? charge : selfDischarge;
        return address & 1 ? value >> 8 : value;
    }
    uint64 nextEdge{0}, lowAt{0};
    uint16 charge{0}, discharge{0}, selfDischarge{0};
    uint8 count{0}, command{0}, bit{0}, reply{0}, previousPercent{0};
    bool lineHigh{true}, hostHigh{true}, counterValid{false};
    const bool trace;
};

EmRegsVZTreo::EmRegsVZTreo(Model model) : model(model) {
    if (model == Model::treo90) {
        fSPISlaveADC = new EmSPISlaveADS784x(kChannelSet2);
    } else {
        fSPISlaveADC = new TreoPhoneAdc;
        if (model == Model::treo300) {
            cdma = std::make_unique<TreoCdmaSerial>();
            gauge = std::make_unique<TreoFuelGauge>();
        } else {
            radio = std::make_unique<TreoGsmSerial>();
        }
    }
}

EmRegsVZTreo::~EmRegsVZTreo() { delete fSPISlaveADC; }

void EmRegsVZTreo::Initialize() {
    EmRegsVZ::Initialize();
    if (radio) fUART[1]->SetSerialBridge([this] { return radio.get(); });
    if (cdma) {
        fUART[1]->SetSerialBridge([this] { return cdma.get(); });
        EmHAL::AddCycleConsumer(GaugeCycle, this);
    }
}

void EmRegsVZTreo::Dispose() {
    if (gauge) EmHAL::RemoveCycleConsumer(GaugeCycle, this);
    EmRegsVZ::Dispose();
}

void EmRegsVZTreo::GaugeCycle(void* context, uint64, bool) {
    auto* board = static_cast<EmRegsVZTreo*>(context);
    if (!board->GetAsleep()) board->ServiceTreo300();
}

void EmRegsVZTreo::ServiceTreo300() {
    const auto now = RadioTime();
    const auto callEvent = cdma->modem.NextCallEvent();
    if (callEvent && now >= callEvent) cdma->modem.Service(now);
    if (cdma->ControlReady(now)) ResumeSpi1();
    const bool hostDriving = READ_REGISTER(portBDir) & 0x40;
    if (hostDriving && !(READ_REGISTER(portBData) & 0x40)) {
        gauge->HostDrive(false, RadioTime());
        return;
    }
    if (!hostDriving && gauge->Pending()) {
        const uint64 now = RadioTime();
        if (gauge->EdgeDue(now)) CaptureTimer1(gauge->NextEdge(now));
    }
}

uint32 EmRegsVZTreo::CyclesToNextInterrupt(uint64 cycles) {
    const uint32 next = EmRegsVZ::CyclesToNextInterrupt(cycles);
    if (!gauge || GetAsleep() || !gauge->Pending() || READ_REGISTER(portBDir) & 0x40) return next;
    return std::min(next, gauge->CyclesUntilEdge(RadioTime(), gSession->GetClocksPerSecond()));
}

void EmRegsVZTreo::Reset(Bool hardwareReset) {
    EMPalmVZWithSD<EmRegsVZ>::Reset(hardwareReset);
    keyboardRows.fill(0);
    if (radio) radio->SetPower(false);
    if (cdma) {
        cdma->SetPower(false);
        gauge->Reset();
        if (hardwareReset) cdma->bridgeConfig = 0;
    }
}

template <typename T>
void EmRegsVZTreo::SaveRadio(T& state) {
    if (cdma) {
        auto* chunk = state.GetChunk(ChunkType::regsTreoCdma);
        if (!chunk) return;
        chunk->Put32(8);
        SaveChunkHelper helper(*chunk);
        helper.DoBool(lidOpen).Do16(cdma->bridgeConfig).Do64(cdma->nextControlByte);
        cdma->modem.SettingsState(helper, true);
        cdma->modem.State(helper);
        gauge->State(helper);
        cdma->modem.Treo300State(helper);
        cdma->modem.Treo300CallState(helper);
        cdma->modem.Treo300ProfileState(helper, true);
        cdma->modem.Treo300DataState(helper, true);
        cdma->credit.Save(helper);
        return;
    }
    if (!radio) return;
    auto* chunk = state.GetChunk(ChunkType::regsTreoGsm);
    if (!chunk) return;
    chunk->Put32(3);
    SaveChunkHelper helper(*chunk);
    helper.DoBool(lidOpen);
    radio->modem.SettingsState(helper, true);
    radio->modem.State(helper);
    radio->credit.Save(helper);
    radio->modem.CircuitDataState(helper, true);
}

void EmRegsVZTreo::Save(Savestate<ChunkType>& state) {
    EmRegsVZ::Save(state);
    SaveRadio(state);
}

void EmRegsVZTreo::Save(SavestateProbe<ChunkType>& state) {
    EmRegsVZ::Save(state);
    SaveRadio(state);
}

void EmRegsVZTreo::Load(SavestateLoader<ChunkType>& state) {
    EmRegsVZ::Load(state);
    if (cdma) {
        auto* chunk = state.GetChunk(ChunkType::regsTreoCdma);
        const auto version = chunk ? chunk->Get32() : 0;
        if (version < 1 || version == 3 || version > 8) {
            state.NotifyError();
            return;
        }
        LoadChunkHelper helper(*chunk);
        helper.DoBool(lidOpen).Do16(cdma->bridgeConfig);
        cdma->nextControlByte = 0;
        if (version >= 2) helper.Do64(cdma->nextControlByte);
        if (cdma->bridgeConfig > 0x3fff || !cdma->modem.SettingsState(helper, true) ||
            !cdma->modem.State(helper) || !gauge->State(helper) ||
            (version >= 4 && !cdma->modem.Treo300State(helper)) ||
            (version >= 5 && !cdma->modem.Treo300CallState(helper)) ||
            !cdma->modem.Treo300ProfileState(helper, version >= 6) ||
            !cdma->modem.Treo300DataState(helper, version >= 7) ||
            (version >= 8 && !cdma->credit.Load(helper)) ||
            chunk->HasError() || !chunk->IsAtEnd()) {
            state.NotifyError();
            return;
        }
        gauge->RestoreHostDrive(!(READ_REGISTER(portBDir) & 0x40) ||
                                (READ_REGISTER(portBData) & 0x40));
        cdma->modem.RestoreLinks();
        // Before version 7 the board sent idle polls itself, so an idle save has none queued.
        // Those saves also predate the 1x status event, so it comes now.
        if (version < 7 && cdma->modem.Powered()) {
            cdma->modem.Treo300ReportOneX();
            QueueSpi1Polls(0x8600);
        }
        return;
    }
    if (!radio) return;
    auto* chunk = state.GetChunk(ChunkType::regsTreoGsm);
    const auto version = chunk ? chunk->Get32() : 0;
    if (version < 1 || version > 3) {
        state.NotifyError();
        return;
    }
    LoadChunkHelper helper(*chunk);
    helper.DoBool(lidOpen);
    if (!radio->modem.SettingsState(helper, true) || !radio->modem.State(helper) ||
        (version >= 2 && !radio->credit.Load(helper)) || !radio->modem.CircuitDataState(helper, version >= 3) ||
        chunk->HasError() || !chunk->IsAtEnd()) {
        state.NotifyError();
        return;
    }
    radio->modem.RestoreLinks();
}

Bool EmRegsVZTreo::GetLCDScreenOn() {
    if (model == Model::treo180 || model == Model::treo180g)
        return (READ_REGISTER(portKData) & 0x20) != 0;
    return EmHALHandler::GetLCDScreenOn();
}

Bool EmRegsVZTreo::GetLCDBacklightOn() {
    if (model == Model::treo180 || model == Model::treo180g)
        return (READ_REGISTER(portKData) & 0x40) != 0;
    return GetLCDScreenOn();
}

Bool EmRegsVZTreo::GetLCDHasFrame() {
    if (model == Model::treo180 || model == Model::treo180g) return EmRegsVZ::GetLCDHasFrame();
    return EmHALHandler::GetLCDHasFrame();
}

bool EmRegsVZTreo::CopyLCDFrame(Frame& frame, bool fullRefresh) {
    if (model == Model::treo180 || model == Model::treo180g)
        return EmRegsVZ::CopyLCDFrame(frame, fullRefresh);
    return EmHALHandler::CopyLCDFrame(frame, fullRefresh);
}

Bool EmRegsVZTreo::GetLineDriverState(EmUARTDeviceType type) {
    if (!(READ_REGISTER(uControl) & hwrVZ328UControlUARTEnable)) return false;
    const bool infrared = READ_REGISTER(uMisc) & hwrVZ328UMiscIRDAEn;
    return infrared ? type == kUARTIR : type == kUARTSerial && !usbAttached;
}

EmUARTDeviceType EmRegsVZTreo::GetUARTDevice(int uart) {
    if (uart == 1 && (radio || cdma)) {
        return READ_REGISTER(u2Control) & hwrVZ328UControlUARTEnable ? kUARTSerial : kUARTNone;
    }
    if (uart != 0) return kUARTNone;
    if (GetLineDriverState(kUARTIR)) return kUARTIR;
    return GetLineDriverState(kUARTSerial) ? kUARTSerial : kUARTNone;
}

uint8 EmRegsVZTreo::GetPortInputValue(int port) {
    uint8 pins = EmRegsVZ::GetPortInputValue(port);
    // PG2 selects the active-low model straps on PE0–2.
    if (port == 'C' && model == Model::treo90) return KeyColumns();
    if (port == 'E' && !(READ_REGISTER(portGData) & powerFail)) {
        if (model == Model::treo90) pins |= 0x07;
        else if (model == Model::treo270) pins |= 0x02;
        else if (model == Model::treo300) pins |= 0x01;
        else pins |= 0x04;
    }
    // PE3 is the active-low radio DSR input.
    if (port == 'E' && radio && !radio->modem.Powered()) pins |= 0x08;
    if (port == 'B' && gauge) pins |= 0x20 | (gauge->High() ? 0x40 : 0);
    if (port == 'E' && cdma) pins |= 0x08;
    if (port == 'B' && model == Model::treo270) pins |= 0x20; // Modem reset pull-up
    // The Treo 90 extends the ID through PJ3.
    if (port == 'J' && model == Model::treo90) pins |= 0x08;
    if (port == 'G') pins |= powerFail;
    return pins;
}

uint8 EmRegsVZTreo::GetPortInternalValue(int port) {
    uint8 pins = EmRegsVZ::GetPortInternalValue(port);
    if (port == 'B' && gauge && gauge->High()) pins |= 0x40;
    if (port == 'D') {
        if (model == Model::treo90) {
            if (usbAttached || !serialAttached) pins |= serialDock;
            pins ^= powerKey | cradleKey;
            if (fKeyBits & ~keyBitPower) pins |= matrixInterrupt;
            if (!gExternalStorage.IsMounted(EmHAL::Slot::sdcard)) pins |= sdDetect;
        } else {
            if (!serialAttached && !usbAttached) pins |= 0x10; // PD4 dock detect
            pins ^= 0x01; // PD0 keyboard interrupt
            if (gBattery.ExternalPower()) pins |= cradleKey;
            if (!lidOpen) pins |= lidSwitch;
            if (cdma && cdma->modem.Powered()) pins |= 0x20;
        }
    }
    if (port == 'C' && model == Model::treo90) return KeyColumns();
    if (port == 'G') pins |= powerFail;
    return pins;
}

void EmRegsVZTreo::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    EMPalmVZWithSD<EmRegsVZ>::PortDataChanged(port, oldValue, newValue);
    if (gauge && port == 'B' && (READ_REGISTER(portBDir) & 0x40) && ((oldValue ^ newValue) & 0x40))
        gauge->HostDrive((newValue & 0x40) != 0, RadioTime());
    if (cdma && port == 'K') {
        const bool previousReady = cdma->modem.Powered();
        cdma->SetPower((newValue & 0xa0) == 0xa0);
        if (previousReady != cdma->modem.Powered()) UpdateIRQ2(previousReady ? 0x20 : 0);
    }
    if (!radio || (port != 'K' && port != 'B')) return;
    // PK7 powers the phone. The 270 holds the modem in reset while PB5 is low.
    const bool power = READ_REGISTER(portKData) & 0x80;
    const bool resetAsserted = model == Model::treo270 &&
                               (READ_REGISTER(portBDir) & ~READ_REGISTER(portBData) & 0x20);
    radio->SetPower(power && !resetAsserted);
}

void EmRegsVZTreo::GetKeyInfo(int* rows, int* cols, uint16*, Bool*) {
    *rows = *cols = 0;
}

uint8 EmRegsVZTreo::GetKeyBits() {
    if (model != Model::treo90) return fKeyBits || KeyboardHeld() ? 0x01 : 0;
    return (fKeyBits & keyBitPower ? powerKey : 0) |
           (fHotSyncButtonDown ? cradleKey : 0);
}

void EmRegsVZTreo::DispatchButtonEvent(ButtonEvent event) {
    EmRegsVZ::DispatchButtonEvent(event);
    if (model == Model::treo90) SetIrq1Line((fKeyBits & ~keyBitPower) != 0);
}

uint8 EmRegsVZTreo::ReadKeyboardColumns() {
    const uint8 columns = KeyColumns();
    // The boot code scans the matrix here and leaves port D alone, then waits on the logo until
    // every key is up. Let go of the session's boot keys well after its first two 13-read scans.
    constexpr uint32 bootKeyReads = 256;
    if (gSession->HoldingBootKeys() && ++fPortDDataCount >= bootKeyReads) gSession->ReleaseBootKeys();
    return columns;
}

uint8 EmRegsVZTreo::KeyColumns() {
    uint8 rows = READ_REGISTER(portKDir) & ~READ_REGISTER(portKData);
    uint8 columns = 0xff;
    if (model != Model::treo90) {
        rows &= 0x0f;
        if (model == Model::treo300) {
            rows &= ~1;
            if (READ_REGISTER(portEDir) & ~READ_REGISTER(portEData) & 0x08) rows |= 1;
            if (READ_REGISTER(portBDir) & ~READ_REGISTER(portBData) & 0x20) rows |= 0x20;
        } else if (model == Model::treo270) {
            if (READ_REGISTER(portJDir) & ~READ_REGISTER(portJData) & 0x02) rows |= 0x20;
        } else if (READ_REGISTER(portGDir) & ~READ_REGISTER(portGData) & 0x10) {
            rows |= 0x20;
        }
        if (READ_REGISTER(portGDir) & ~READ_REGISTER(portGData) & 0x08) rows |= 0x10;
        if (model == Model::treo180g) {
            // The Graffiti model has two fixed closures that identify its keyboard layout.
            if (rows & 0x04) columns &= ~0x10;
            if (rows & 0x08) columns &= ~0x01;
        }
        for (size_t row = 0; row < keyboardRows.size(); ++row) {
            if (rows & (1u << row)) columns &= ~keyboardRows[row];
        }
    }
    if (rows & 1) {
        if (model != Model::treo90 && fKeyBits & keyBitPower) columns &= ~0x01;
        if (fKeyBits & keyBitHard1) columns &= ~0x02;
        if (fKeyBits & keyBitHard2) columns &= ~0x04;
        if (fKeyBits & keyBitHard3) columns &= ~0x08;
        if (fKeyBits & keyBitHard4) columns &= ~0x10;
    }
    if (rows & 2) {
        if (fKeyBits & keyBitPageDown) columns &= model == Model::treo90 ? ~0x40 : ~0x80;
        if (fKeyBits & keyBitPageUp) columns &= model == Model::treo90 ? ~0x80 : ~0x40;
    }
    return columns;
}

bool EmRegsVZTreo::KeyboardHeld() const {
    return std::any_of(keyboardRows.begin(), keyboardRows.end(), [](auto row) { return row != 0; });
}

bool EmRegsVZTreo::SetKeyboardKey(char key, bool down) {
    if (model == Model::treo90 || model == Model::treo180g || !key) return false;
    // Rows are PK0–3, PG3 and PG4 (PJ1 on the 270). Bits are active-low columns.
    constexpr char matrix[6][9] = {
        "\0\0\0\0\0\0\0\0", "\0\0.\n \0\0\0", "opl\b\0\0\0\0",
        "\0zxcvbnm", "asdfghjk", "qwertyui"
    };
    for (size_t row = 0; row < keyboardRows.size(); ++row) {
        const auto match = std::string_view(matrix[row], 8).find(key);
        if (match == std::string_view::npos) continue;
        const auto previous = GetKeyBits();
        const auto bit = 1u << match;
        if (down) keyboardRows[row] |= bit;
        else keyboardRows[row] &= ~bit;
        fPortDEdge |= GetKeyBits() & ~previous;
        UpdatePortDInterrupts();
        return true;
    }
    return false;
}

void EmRegsVZTreo::ReleaseKeyboard() {
    if (!KeyboardHeld()) return;
    keyboardRows.fill(0);
    UpdatePortDInterrupts();
}

uint16 EmRegsVZTreo::GetLEDState() {
    if (model == Model::treo90) {
        return (READ_REGISTER(portKDir) & READ_REGISTER(portKData) & 0x10) ? kLEDGreen : kLEDOff;
    }
    if (model == Model::treo270 || model == Model::treo300) {
        const uint8 pins = READ_REGISTER(portCDir) & READ_REGISTER(portCData);
        return (pins & 0x02 ? kLEDGreen : kLEDOff) | (pins & 0x04 ? kLEDRed : kLEDOff);
    }
    const bool green = READ_REGISTER(portMDir) & READ_REGISTER(portMData) & 0x20;
    const bool red = READ_REGISTER(portJDir) & READ_REGISTER(portJData) & 0x08;
    return (green ? kLEDGreen : kLEDOff) | (red ? kLEDRed : kLEDOff);
}

Bool EmRegsVZTreo::GetVibrateOn() {
    return model != Model::treo90 && (READ_REGISTER(portKDir) & READ_REGISTER(portKData) & 0x10);
}

bool EmRegsVZTreo::KeyboardLight() {
    // PC0 drives the keyboard backlight on the 270 and 300; a double press of Power toggles it.
    if (model != Model::treo270 && model != Model::treo300) return false;
    return (READ_REGISTER(portCDir) & READ_REGISTER(portCData) & 0x01) != 0;
}

bool EmRegsVZTreo::SetLidOpen(bool open) {
    if (model == Model::treo90) return false;
    const bool previousHigh = !lidOpen;
    lidOpen = open;
    UpdateIrq6(previousHigh);
    return true;
}

bool EmRegsVZTreo::PacketDataConnected() const {
    return (cdma && cdma->modem.PacketDataUp()) || (radio && radio->modem.PacketDataConnected());
}

bool EmRegsVZTreo::CallVoiceActive() const {
    return (radio && radio->modem.VoiceActive()) || (cdma && cdma->modem.VoiceActive());
}

int16 EmRegsVZTreo::ExchangeCallVoice(int16 mic) {
    if (cdma) {
        cdma->modem.SendVoice(mic);
        return cdma->modem.ReceiveVoice();
    }
    if (!radio) return 0;
    // The peer's voice packets arrive between the guest's serial polls too; PollPeer waits 10 ms between reads.
    radio->modem.PollPeer(RadioTime());
    radio->modem.SendVoice(mic);
    return radio->modem.ReceiveVoice();
}

void EmRegsVZTreo::Mount(EmHAL::Slot, CardImage&) { UpdateIrq6(true); }

void EmRegsVZTreo::Unmount(EmHAL::Slot) { UpdateIrq6(false); }

void EmRegsVZTreo::UpdateIrq6(bool previousHigh) {
    if (READ_REGISTER(portDSelect) & sdDetect) return;
    const bool high = GetPortInternalValue('D') & sdDetect;
    const uint16 control = READ_REGISTER(intControl);
    const bool active = high == bool(control & 0x1000);
    uint16 pending = READ_REGISTER(intPendingHi);
    if (control & 0x0100) {
        if (active && high != previousHigh) pending |= sdInterrupt;
    } else if (active) {
        pending |= sdInterrupt;
    } else {
        pending &= ~sdInterrupt;
    }
    WRITE_REGISTER(intPendingHi, pending);
    UpdateInterrupts();
}

bool EmRegsVZTreo::SupportsImageInSlot(EmHAL::Slot slot, uint32 blocksTotal) {
    return model == Model::treo90 && EMPalmVZWithSD<EmRegsVZ>::SupportsImageInSlot(slot, blocksTotal);
}

bool EmRegsVZTreo::Spi1SlaveReady(uint16 control, uint16 word) {
    // The bridge raises SPI_RDY for a read word only once it has a modem byte to return.
    if (!cdma || (word & 0xc600) != 0x8600) return true;
    return cdma->ControlReady(RadioTime());
}

EmSPISlave* EmRegsVZTreo::GetSPI1Slave() {
    if (cdma) return cdma.get();
    return model == Model::treo90 ? EMPalmVZWithSD<EmRegsVZ>::GetSPI1Slave() : nullptr;
}

EmSPISlave* EmRegsVZTreo::GetSPI2Slave() { return fSPISlaveADC; }

void EmRegsTreoKeyboard::SetSubBankHandlers() {
    SetHandler((ReadFunction)&EmRegsTreoKeyboard::ReadColumns, (WriteFunction)&EmRegsTreoKeyboard::NullWrite,
               GetAddressStart(), GetAddressRange());
}

emuptr EmRegsTreoKeyboard::GetAddressStart() { return 0xa0000000; }

uint32 EmRegsTreoKeyboard::GetAddressRange() { return pins.size(); }

uint8* EmRegsTreoKeyboard::GetRealAddress(emuptr address) {
    return pins.data() + address - GetAddressStart();
}

uint32 EmRegsTreoKeyboard::ReadColumns(emuptr address, int size) {
    pins[1] = board.ReadKeyboardColumns();
    return StdReadBE(address, size);
}

EmRegsTreoDisplay::EmRegsTreoDisplay(EmRegsFrameBuffer& framebuffer)
    : framebuffer(framebuffer) {}

void EmRegsTreoDisplay::Reset(Bool hardwareReset) {
    EmRegs::Reset(hardwareReset);
    if (!hardwareReset) return;
    registers.fill(0);
    palette.fill(0);
    registers[0] = 0x2c;
    registers[2] = 0x1c;
    registers[3] = 0x2c;
}

template <typename T>
void EmRegsTreoDisplay::SaveRegisters(T& state) {
    auto* chunk = state.GetChunk(ChunkType::regsTreoDisplay);
    if (!chunk) return;
    chunk->Put32(1);
    chunk->PutBuffer(registers.data(), registers.size());
    chunk->PutBuffer32(palette.data(), palette.size());
}

void EmRegsTreoDisplay::Save(Savestate<ChunkType>& state) { SaveRegisters(state); }

void EmRegsTreoDisplay::Save(SavestateProbe<ChunkType>& state) { SaveRegisters(state); }

void EmRegsTreoDisplay::Load(SavestateLoader<ChunkType>& state) {
    auto* chunk = state.GetChunk(ChunkType::regsTreoDisplay);
    if (!chunk || chunk->Get32() != 1) {
        state.NotifyError();
        return;
    }
    chunk->GetBuffer(registers.data(), registers.size());
    chunk->GetBuffer32(palette.data(), palette.size());
    if (chunk->HasError() || !chunk->IsAtEnd()) state.NotifyError();
}

void EmRegsTreoDisplay::SetSubBankHandlers() {
    SetHandler((ReadFunction)&EmRegsTreoDisplay::ReadRegister,
               (WriteFunction)&EmRegsTreoDisplay::WriteRegister, GetAddressStart(),
               GetAddressRange());
}

emuptr EmRegsTreoDisplay::GetAddressStart() { return 0x08000000; }

uint32 EmRegsTreoDisplay::GetAddressRange() { return registers.size(); }

uint8* EmRegsTreoDisplay::GetRealAddress(emuptr address) {
    return registers.data() + address - GetAddressStart();
}

uint32 EmRegsTreoDisplay::ReadRegister(emuptr address, int size) {
    const auto offset = address - GetAddressStart();
    if (offset <= 0x17 && offset + size > 0x17) {
        // The ROM waits for vertical blanking before writing the colour table.
        const auto clocksPerFrame = std::max(1u, gSession->GetClocksPerSecond() / 60);
        const auto phase = gCPU68K->CycleNow() % clocksPerFrame;
        registers[0x17] = (registers[0x17] & 0x7f) |
                          (phase >= clocksPerFrame * 160 / 164 ? 0x80 : 0);
    }
    if (offset >= 0x18 && offset + size <= 0x1c) return 0;
    return StdReadBE(address, size);
}

void EmRegsTreoDisplay::WriteRegister(emuptr address, int size, uint32 value) {
    const auto offset = address - GetAddressStart();
    if (offset < 4) return;
    StdWriteBE(address, size, value);
    if (offset >= 0x18 && offset <= 0x1b && offset + size > 0x1b) {
        palette[registers[0x18]] = StdReadBE(GetAddressStart() + 0x18, 4) & 0x00fcfcfc;
    }
    if (offset == 0x1c) {
        const auto index = registers[0x1c];
        StdWriteBE(GetAddressStart() + 0x1c, 4, palette[index]);
    }
    gSystemState.MarkScreenDirty();
}

Bool EmRegsTreoDisplay::GetLCDScreenOn() {
    return !(registers[0x11] & 0x80) && registers[0x23];
}

Bool EmRegsTreoDisplay::GetLCDHasFrame() {
    const uint8 depth = registers[0x13];
    return depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16;
}

bool EmRegsTreoDisplay::CopyLCDFrame(Frame& frame, bool fullRefresh) {
    constexpr int width = 160, height = 160;
    if (!GetLCDHasFrame() || frame.GetBufferSize() < width * height * sizeof(uint32)) return false;
    const uint8 depth = registers[0x13];
    const uint32 rowBytes = width * depth / 8;
    const uint32 start = StdReadBE(GetAddressStart() + 0x50, 4);
    // The stock HAL programs the PIP window for 180-degree rotation, starting on the last row.
    const uint32 lastRow = (height - 1) * rowBytes / 4;
    if (start < lastRow || start - lastRow > (VideoSize - rowBytes * height) / 4) return false;
    const emuptr base = VideoBase + (start - lastRow) * 4;
    frame.bpp = 24;
    frame.lineWidth = width;
    frame.lines = height;
    frame.margin = 0;
    frame.bytesPerLine = width * sizeof(uint32);
    frame.scaleX = frame.scaleY = 1;
    frame.UpdateDirtyLines(gSystemState, base, rowBytes, fullRefresh);
    if (!frame.hasChanges) return true;

    for (uint32 y = frame.firstDirtyLine; y <= frame.lastDirtyLine; ++y) {
        auto* out = reinterpret_cast<uint32*>(frame.GetBuffer() + y * frame.bytesPerLine);
        const auto row = base + y * rowBytes;
        for (int x = 0; x < width; ++x) {
            if (depth == 16) {
                const uint16 pixel = framebuffer.GetWord(row + 2 * x);
                const uint32 r = (pixel >> 11) & 31, g = (pixel >> 5) & 63, b = pixel & 31;
                *out++ = 0xff000000 | ((b << 3 | b >> 2) << 16) |
                         ((g << 2 | g >> 4) << 8) | (r << 3 | r >> 2);
            } else {
                const unsigned bit = x * depth;
                const unsigned index = (framebuffer.GetByte(row + bit / 8) >> (8 - depth - bit % 8)) &
                                       ((1u << depth) - 1);
                const uint32 rgb = palette[index] | ((palette[index] >> 6) & 0x00030303);
                *out++ = 0xff000000 | ((rgb & 0xff) << 16) | (rgb & 0xff00) | (rgb >> 16);
            }
        }
    }
    return true;
}
