#include "nokia_geos_board.h"
#include "nokia_geos_sms.h"
#include "radio/VirtualSim.h"
#include "nokia_geos_clock.h"
#include "machine_state_archive.h"
#include "audio_queue.h"
#include "modem/Class1Fax.h"
#include "modem/Class2Fax.h"

#include "sync/Sha256.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace frond::nokiaGeos {
namespace {
constexpr uint32_t OsFlash = 0x03c00000;
constexpr uint32_t UserFlash = 0x03a00000;
constexpr uint32_t FlashChipBytes = 0x200000;
constexpr uint32_t PhysicalMask = 0x03ffffff;
constexpr unsigned PhonePowerKey = 0x40, PhoneStatus = 0x10;
constexpr uint64_t SpeakerRate = 44100;

uint64_t speakerFramesBefore(uint64_t cycles, uint64_t clock) {
    return (cycles / clock) * SpeakerRate +
           ((cycles % clock) * SpeakerRate + clock - 1) / clock;
}
}

unsigned Board::Timer::period() const { return reload ? reload : 65536; }

uint16_t Board::Timer::count(uint64_t ticks) const {
    if (!loaded || !gate || ticks < started) return reload;
    const auto elapsed = ticks - started;
    return (mode == 2 || mode == 3) ? period() - elapsed % period() : period() - elapsed;
}

bool Board::Timer::output(uint64_t ticks) const {
    if (!loaded || !gate || ticks < started) return mode != 0;
    const auto elapsed = ticks - started;
    switch (mode) {
        case 0: case 1: return elapsed >= period();
        case 2: return elapsed % period() != period() - 1;
        case 3: return elapsed % period() < (period() + 1) / 2;
        default: return elapsed != period();
    }
}

void Board::Timer::configure(uint8_t value) {
    access = (value >> 4) & 3;
    mode = (value >> 1) & 7;
    if (mode >= 6) mode -= 4;
    bcd = value & 1;
    readHigh = writeHigh = false;
    loaded = countLatched = statusLatched = false;
}

void Board::Timer::latchCount(uint64_t ticks) {
    if (countLatched) return;
    countLatch = count(ticks);
    countLatched = true;
}

void Board::Timer::latchStatus(uint64_t ticks) {
    if (statusLatched) return;
    statusLatch = (output(ticks) ? 0x80 : 0) | (loaded ? 0 : 0x40) |
                  (access << 4) | (mode << 1) | bcd;
    statusLatched = true;
}

uint8_t Board::Timer::read(uint64_t ticks) {
    if (statusLatched) {
        statusLatched = false;
        return statusLatch;
    }
    const auto value = countLatched ? countLatch : count(ticks);
    if (access == 1) {
        countLatched = false;
        return value;
    }
    if (access == 2 || readHigh) {
        countLatched = false;
        readHigh = false;
        return value >> 8;
    }
    readHigh = true;
    return value;
}

void Board::Timer::write(uint8_t value, uint64_t ticks) {
    if (access == 3 && !writeHigh) {
        low = value;
        writeHigh = true;
        return;
    }
    reload = access == 1 ? value : (unsigned(value) << 8) | (access == 3 ? low : 0);
    started = ticks + 1;
    writeHigh = false;
    loaded = true;
}

uint8_t Board::Pic::read(bool data) const { return data ? mask : readService ? service : pending; }

int Board::Pic::next() const {
    const auto ready = pending & ~mask;
    if (!ready) return -1;
    for (int irq = 0; irq < 8; ++irq) {
        if (service & (1 << irq)) break;
        if (ready & (1 << irq)) return irq;
    }
    return -1;
}

void Board::Pic::acknowledge(unsigned irq) {
    pending &= ~(1 << irq);
    if (!automaticEoi) service |= 1 << irq;
}

void Board::Pic::write(bool data, uint8_t value) {
    if (data) {
        switch (sequence) {
            case 2: base = value & 0xf8; sequence = (icw1 & 2) ? ((icw1 & 1) ? 4 : 0) : 3; return;
            case 3: icw3 = value; sequence = (icw1 & 1) ? 4 : 0; return;
            case 4: automaticEoi = value & 2; sequence = 0; return;
            default: mask = value; return;
        }
    }
    if (value & 0x10) {
        icw1 = value;
        sequence = 2;
        mask = pending = service = 0;
        automaticEoi = false;
    } else if (value & 8) {
        if (value & 2) readService = value & 1;
    } else if (value & 0x20) {
        if (value & 0x40) service &= ~(1 << (value & 7));
        else if (service) service &= service - 1;
    }
}

Board::Board(std::vector<uint8_t> os, std::vector<uint8_t> user, x86::Engine engine, BoardModel model)
    : model(model), firmwareIdentity(frondSync::Sha256Hex(os.data(), os.size())),
      osFlash(std::move(os)), userFlash(std::move(user)), ram(2u << 20),
      cpu(*this, isE3g() ? x86::Model::i386 : x86::Model::i486, engine),
      phoneUart(this, [](void* board) -> uint64_t {
          return static_cast<Board*>(board)->Time();
      }, true),
      externalUart(this, [](void* board) -> uint64_t { return static_cast<Board*>(board)->Time(); }, true),
      phone(isE3g() ? RbusPeer::Wire::E3g : RbusPeer::Wire::Fbus) {
    csc[0x20] = 2;
    csc[0xc7] = 0xff;
    cmos[0x06] = 7;
    cmos[0x07] = cmos[0x08] = 1;
    cmos[0x09] = 0x00;
    cmos[0x0a] = 0x26;
    cmos[0x0b] = 2;
    cmos[0x0d] = 0x80;
    cmos[0x15] = 0x80;
    cmos[0x16] = 2;
    cmos[0x17] = 0;
    cmos[0x18] = 4;
    cmos[0x32] = 0x20;
    scheduleRtc();
    slave.base = 0x70;
    timers[2].gate = false;
    phoneUart.Attach([](void* obj) -> uint_fast16_t {
        auto& board = *static_cast<Board*>(obj);
        return board.phone.readable() ? board.phone.read() : hostUartNone;
    }, [](uint_fast16_t byte, void* obj) {
        auto& board = *static_cast<Board*>(obj);
        board.receivePhoneByte(byte);
    }, [](void* obj) {
        const auto& board = *static_cast<Board*>(obj);
        return board.phonePowered && board.timerCycles >= board.phoneDeadline;
    }, nullptr, this);
    phoneUart.SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
    externalUart.Attach([](void* obj) -> uint_fast16_t {
        auto& board = *static_cast<Board*>(obj);
        const auto& hooks = board.externalHooks();
        return (board.infraredPowered(2) || board.cableSelected()) && hooks.read ? hooks.read(hooks.context) : hostUartNone;
    }, [](uint_fast16_t byte, void* obj) {
        auto& board = *static_cast<Board*>(obj);
        const auto& hooks = board.externalHooks();
        if ((board.infraredPowered(1) || board.cableSelected()) && hooks.write) hooks.write(byte, hooks.context);
    }, [](void* obj) {
        auto& board = *static_cast<Board*>(obj);
        return board.PowerEnabled() || (board.cableSelected() && board.cableHooks.context);
    }, nullptr, this);
}

Board::CircuitData::CircuitData(std::unique_ptr<frondNet::IpNetwork> backend,
                               std::shared_ptr<frondModem::ModemLine> terminal, std::string terminalNumber,
                               std::unique_ptr<frondModem::FaxModem> faxDevice)
    : network(std::move(backend)),
      ppp(network ? std::make_unique<frondModem::PppServer>(*network, frondModem::PppServer::Options{false}) : nullptr),
      terminal(std::move(terminal)),
      line(ppp ? static_cast<frondModem::ModemLine&>(*ppp) : offline, this->terminal.get(), std::move(terminalNumber)),
      fax(std::move(faxDevice)),
      modem(line, frondModem::HayesModem::Options{9600, 1'000'000'000, {}, false, fax.get()}) {}

bool Board::enableCircuitData(std::unique_ptr<frondNet::IpNetwork> network,
                              std::shared_ptr<frondModem::ModemLine> terminal,
                              std::string terminalNumber, frondModem::FaxModem::SavePage saveFax,
                              bool class1Fax) {
    if ((!network && !saveFax && !terminal) || circuitData || bool(terminal) != !terminalNumber.empty()) return false;
    std::unique_ptr<frondModem::FaxModem> fax;
    if (saveFax) {
        if (class1Fax) fax = std::make_unique<frondModem::Class1Fax>(std::move(saveFax));
        else fax = std::make_unique<frondModem::Class2Fax>(std::move(saveFax));
    }
    circuitData = std::make_unique<CircuitData>(std::move(network), std::move(terminal),
                                                std::move(terminalNumber), std::move(fax));
    circuitDeadline = timerCycles;
    return true;
}

bool Board::queueIncomingFax(std::vector<uint8_t> page) {
    if (!circuitData || !circuitData->fax || !circuitData->incomingFax.empty() ||
        !circuitData->fax->CanOfferPage() || page.empty() || page.size() > frondModem::FaxModem::maxPageBytes)
        return false;
    circuitData->incomingFax = std::move(page);
    return true;
}

void Board::disableCircuitData() {
    if (!circuitData) return;
    if (circuitData->modem.OffHook()) droppedCircuitCall = circuitData->modem.SavedCall();
    circuitData->modem.SetPower(false, Time());
    circuitData.reset();
    phone.takeVserInput();
    circuitDeadline = droppedCircuitCall.empty() ? UINT64_MAX : timerCycles;
}

void Board::resetCircuitData() {
    if (!circuitData) return;
    circuitData->modem.SetPower(false, Time());
    circuitData->pending = 0;
    circuitData->status = 0;
    circuitDeadline = timerCycles;
}

void Board::pollCircuitData() {
    if (!phonePowered || sim.isLocked() || timerCycles < phoneDeadline) {
        circuitDeadline = timerCycles + cpuClock() / 100;
        return;
    }
    if (!circuitData) {
        constexpr uint8_t noCarrier[] = "\r\nNO CARRIER\r\n";
        if (phone.sendVser(noCarrier, sizeof noCarrier - 1)) droppedCircuitCall.clear();
        circuitDeadline = droppedCircuitCall.empty() ? UINT64_MAX : timerCycles + cpuClock() / 100;
        return;
    }
    auto& data = *circuitData;
    const auto now = Time();
    circuitDeadline = timerCycles + cpuClock() / 100;
    if (data.status == 0) {
        if (phone.sendDataPhonePowered()) {
            data.status = 1;
            circuitDeadline = timerCycles + cpuClock() / 10;
        }
        return;
    }
    if (data.status == 1) {
        if (!phone.sendDataNetworkRegistered()) return;
        data.status = 2;
        data.modem.SetPower(true, now);
        if (!droppedCircuitCall.empty()) data.modem.LineDropped(droppedCircuitCall, now);
        droppedCircuitCall.clear();
    }
    if (!data.incomingFax.empty() && !guestVoiceSlot && !data.modem.OffHook() &&
        data.fax->CanOfferPage() && phone.sendIncomingFax(1, "12025550100"))
        data.fax->OfferPage(std::exchange(data.incomingFax, {}));
    if (!data.pending && !data.modem.Available()) {
        std::array<uint8_t, 64> input{};
        // Service runs every 10 ms. Online, supply at most nine 10-bit bytes at 9600 bps.
        const size_t limit = data.modem.GetState() == frondModem::HayesModem::State::Online ? 9 : input.size();
        const auto size = phone.readVser(input.data(), limit);
        if (size) data.modem.Write(input.data(), size, now);
    }
    data.modem.Service(now);
    if (!data.pending) data.pending = data.modem.Read(data.output.data(), data.output.size());
    if (data.pending && phone.sendVser(data.output.data(), data.pending)) data.pending = 0;
}

bool Board::setMessaging(std::shared_ptr<frondRadio::MessagingRouter> router, std::string_view number) {
    if (!voiceLine.SetMessaging(std::move(router), number, {true, false})) return false;
    voiceDeadline = timerCycles;
    return true;
}

void Board::setPhonePeer(std::unique_ptr<frondRadio::CellularLink> peer) {
    if (voiceLine.Linked()) resetSmsTransfer();
    voiceLine.SetLink(std::move(peer));
    clearVoiceConnection();
}

void Board::clearVoiceConnection() {
    voiceLine.HangUp();
    pendingDialNumber.clear();
    pendingDialKind = 0;
    guestVoiceConnected = false;
    deskAudio = false;
    syncCallAudio();
    voiceDeadline = voiceLine.Connected() || guestVoiceSlot || smsSubmitReply || smsOffered ? timerCycles : UINT64_MAX;
}

void Board::receivePhoneByte(uint8_t byte) {
    if (!phonePowered) return;
    const auto eci = phone.eciReceived();
    const auto dials = phone.dialRequests();
    const auto hangups = phone.hangupRequests();
    const auto resyncs = phone.resyncCount();
    phone.receive(byte);
    if (phone.resyncCount() != resyncs) {
        if (smsOffered) {
            retrySms();
            smsReady = 0;
        }
        batteryReady = false;
        batteryPending = batteryEnabled || batteryReported;
    }
    if (phone.eciReceived() != eci && phone.lastEci() == 11010 && !phone.lastEciFieldCount()) {
        batteryReady = true;
        batteryPending = batteryEnabled || batteryReported;
    }
    if (circuitData && phone.resyncCount() != resyncs) {
        if (circuitData->modem.OffHook()) droppedCircuitCall = circuitData->modem.SavedCall();
        phone.takeVserInput();
        resetCircuitData();
    }
    if (phone.eciReceived() != eci) {
        phone.answerPhoneIdentity();
        if (voiceLine.Connected()) {
            const auto state = sim.cardState();
            phone.answerVirtualSimQuery(sim, coverBook);
            if (sim.cardState() != state) {
                clearCoverCodes();
                if (sim.isLocked()) {
                    voiceLine.HangUp();
                    resetCircuitData();
                    smsReady = 0;
                }
            }
        }
        const auto count = phone.lastEciFieldCount();
        if (phone.lastEciStartsClockAlert()) {
            flushSpeaker();
            clockAlertAt = timerCycles;
        } else if (phone.lastEci() == 3022 && !count && clockAlertAt != UINT64_MAX) {
            flushSpeaker();
            clockAlertAt = UINT64_MAX;
        }
        const bool e3g = isE3g();
        if (phone.lastEci() == (e3g ? 7020u : 7000u) && count == 1) {
            const auto route = phone.lastEciFields()[0];
            if (route <= (e3g ? 2 : 1) && phone.sendAudioRouting(route)) {
                deskAudio = e3g ? route == 1 : route == 0;
                syncCallAudio();
            }
        }
        if (phone.lastEci() == 8011 && phone.lastEciFieldCount() == 1 && smsOffered) {
            if (phone.lastEciFields()[0] == 1) {
                voiceLine.AcceptSms();
                smsRetryAt = 0;
                if (!offeredText.empty()) {
                    if (coverMessages.size() == coverHistoryLength) coverMessages.pop_back();
                    coverMessages.insert(coverMessages.begin(), offeredText);
                    coverOffset = 0;
                }
                offeredText.clear();
                smsOffered = false;
            } else retrySms();
        } else if (phone.lastEci() == 8101 && voiceLine.Connected() && !smsSubmitReply) {
            const auto message = sms::submit(phone.lastEciFields(), phone.lastEciFieldCount(), e3g);
            using Result = frondRadio::MessagingRouter::Result;
            const bool accepted = !phoneLinkPaused && !sim.isLocked() && !message.empty() &&
                                  voiceLine.SendSms(message) == Result::Accepted;
            smsSubmitReply = accepted ? 1 : 2;
        }
    }
    if (phoneLinkPaused || sim.isLocked() || !voiceLine.Linked()) return;
    if (phone.eciReceived() != eci && phone.lastEci() == 2012 && phone.lastEciFieldCount() == 1 &&
        guestVoiceSlot && phone.lastEciFields()[0] == guestVoiceSlot && voiceLine.Answer()) {
        rememberCoverCall(CoverCallKind::received, voiceLine.PeerNumber());
        syncCallAudio();
        voiceDeadline = timerCycles + cpuClock() / 100;
    }
    if (phone.hangupRequests() != hangups && guestVoiceSlot == phone.lastHangupSlot()) {
        if (voiceLine.State() == frondRadio::PhoneLine::Call::Incoming)
            rememberCoverCall(CoverCallKind::missed, voiceLine.PeerNumber());
        voiceLine.HangUp();
        syncCallAudio();
        voiceDeadline = timerCycles + cpuClock() / 100;
    }
    if (phone.dialRequests() == dials || guestVoiceSlot) return;
    const auto kind = phone.lastDialKind();
    if ((kind != 1 && kind != 5) || !voiceLine.Dial(phone.lastDialNumber(), Time())) return;
    pendingDialNumber = phone.lastDialNumber();
    rememberCoverCall(CoverCallKind::dialled, pendingDialNumber);
    pendingDialKind = kind;
    // Let the UART deliver the guest request's ACK before sending a call event.
    voiceDeadline = timerCycles + cpuClock() / 100;
}

void Board::setBattery(const BatteryPower& value) {
    // Leave the stock indicator alone until a battery setting is selected.
    if (value == hostBattery) return;
    hostBattery = value;
    batteryEnabled = true;
    batteryPending = true;
}

void Board::pollBattery() {
    if (!phonePowered || timerCycles < phoneDeadline || phone.readable()) return;
    const auto level = uint8_t((hostBattery.Percent() + 24) / 25);
    if (phone.sendBatteryLevel(level) && phone.sendBatteryCharging(hostBattery.ChargeInProgress())) {
        batteryReported = true;
        batteryPending = false;
    }
}

void Board::pollVoice() {
    voiceDeadline = timerCycles + cpuClock() / 100;
    if (phoneLinkPaused || !phonePowered || timerCycles < phoneDeadline) return;
    using Call = frondRadio::PhoneLine::Call;
    // Send a pending release before accepting a new call for the same slot.
    if (voiceLine.State() != Call::Idle || !guestVoiceSlot) {
        const auto before = voiceLine.State();
        voiceLine.Poll(Time());
        if (sim.isLocked()) voiceLine.HangUp();
        if (before != Call::Incoming && voiceLine.State() == Call::Incoming) closeCoverMenu();
        if (before == Call::Incoming && voiceLine.State() == Call::Idle)
            rememberCoverCall(CoverCallKind::missed, voiceLine.PeerNumber());
    }
    pollSms();
    switch (voiceLine.State()) {
        case Call::Incoming:
            if (!guestVoiceSlot && phone.sendIncomingCall(1, voiceLine.PeerNumber())) guestVoiceSlot = 1;
            break;
        case Call::Idle:
            pendingDialNumber.clear();
            if (guestVoiceSlot && reportVoiceCallEnded(guestVoiceSlot)) {
                guestVoiceSlot = 0;
                guestVoiceConnected = false;
                deskAudio = false;
            }
            break;
        case Call::Outgoing:
        case Call::Active:
            if (!guestVoiceSlot) {
                if (!pendingDialNumber.empty() && reportOutgoingCallStarted(1, pendingDialKind, pendingDialNumber)) {
                    guestVoiceSlot = 1;
                    pendingDialNumber.clear();
                }
            } else if (voiceLine.State() == Call::Active && !guestVoiceConnected) {
                guestVoiceConnected = reportVoiceCallConnected(guestVoiceSlot);
            }
            break;
    }
    syncCallAudio();
    if (!voiceLine.Connected() && !guestVoiceSlot && !smsSubmitReply && !smsOffered) voiceDeadline = UINT64_MAX;
}

void Board::resetSmsTransfer() {
    voiceLine.RestartSms();
    offeredText.clear();
    smsOffered = false;
    smsReady = smsSubmitReply = 0;
    smsRetryAt = 0;
}

void Board::retrySms() {
    voiceLine.RestartSms();
    offeredText.clear();
    smsOffered = false;
    smsRetryAt = timerCycles + 5 * cpuClock();
}

void Board::pollSms() {
    if (smsOffered && timerCycles >= smsRetryAt) retrySms();
    if (smsSubmitReply && phone.sendSmsSubmitResult(smsSubmitReply == 1)) smsSubmitReply = 0;
    if (!voiceLine.Connected() || sim.isLocked()) return;
    if (smsReady == 0 && phone.sendDataPhonePowered()) ++smsReady;
    else if (smsReady == 1 && phone.sendDataNetworkRegistered()) ++smsReady;
    if (smsReady != 2 || smsOffered || timerCycles < smsRetryAt) return;
    auto message = voiceLine.PendingSms(Time());
    if (!message) return;
    std::array<uint8_t, sms::incomingBytes> fields;
    if (!sms::delivery(*message, fields)) {
        voiceLine.RejectSms();
        return;
    }
    smsOffered = phone.sendSmsDelivery(fields);
    if (smsOffered) {
        smsRetryAt = timerCycles + smsReplySeconds * cpuClock();
        offeredText = reinterpret_cast<const char*>(fields.data() + 5);
        offeredText += " ";
        offeredText.append(reinterpret_cast<const char*>(fields.data() + 62), fields[60]);
    }
}

bool Board::CablePort::Attach(Read read, Write write, Active active, Detached detached, void* context) {
    if (this->context || !context) return false;
    const SerialHostHooks hooks{
        this,
        [](void* peer) -> uint_fast16_t {
            auto& port = *static_cast<CablePort*>(peer);
            return port.read ? port.read(port.context) : hostUartNone;
        },
        [](uint_fast16_t value, void* peer) {
            auto& port = *static_cast<CablePort*>(peer);
            if (port.write) port.write(value, port.context);
        },
        [](void* peer) {
            auto& port = *static_cast<CablePort*>(peer);
            return !port.active || port.active(port.context);
        },
        [](void* peer) { static_cast<CablePort*>(peer)->replaced(); }
    };
    if (!board.setCableHooks(&hooks, false)) return false;
    this->read = read;
    this->write = write;
    this->active = active;
    this->detached = detached;
    this->context = context;
    return true;
}

void Board::CablePort::Detach() {
    if (!context) return;
    board.setCableHooks(nullptr);
    context = nullptr;
}

bool Board::CablePort::SetInputs(uint8_t asserted) {
    if (!context) return false;
    board.setCableDsr(bool(asserted & hostUartDsr));
    return true;
}

bool Board::CablePort::WantsInput() const {
    return board.cableSelected() && board.externalUart.WantsInput();
}

void Board::CablePort::Kick() {
    if (board.cableSelected()) board.externalUart.Poll();
}

void Board::CablePort::replaced() {
    const auto oldContext = context;
    context = nullptr;
    if (detached) detached(oldContext);
}

bool Board::SetHooks(const SerialHostHooks* hooks) {
    if (hooks && infraredHooks.context && infraredHooks.context != hooks->context) return false;
    infraredHooks = hooks ? *hooks : SerialHostHooks{};
    return true;
}

bool Board::setCableHooks(const SerialHostHooks* hooks, bool initialDsr) {
    if (hooks && cableHooks.context && cableHooks.context != hooks->context) return false;
    if (!cableHooks.context || !hooks) cableDsr = initialDsr;
    cableHooks = hooks ? *hooks : SerialHostHooks{};
    updateCableInputs();
    return true;
}

const SerialHostHooks& Board::externalHooks() const {
    return cableSelected() ? cableHooks : infraredHooks;
}

void Board::setCableDsr(bool active) {
    cableDsr = active;
    updateCableInputs();
}

void Board::updateCableInputs() {
    externalUart.SetInputs(cableSelected() && cableHooks.context && cableDsr ? hostUartDsr : 0);
}

HostUartMode Board::cableMode() const {
    auto mode = externalUart.Mode();
    mode.receive = mode.receive && cableSelected();
    mode.transmit = mode.transmit && cableSelected();
    return mode;
}

void Board::replaceExternalPeers() {
    const auto oldCable = cableHooks;
    cableHooks = {};
    cableDsr = true;
    if (oldCable.replaced) oldCable.replaced(oldCable.context);
    // The infrared route drops its old peer and reopens with the same UART hooks.
    if (infraredHooks.replaced) infraredHooks.replaced(infraredHooks.context);
    updateCableInputs();
}

HostUartMode Board::Mode() {
    auto mode = externalUart.Mode();
    mode.receive = mode.receive && infraredPowered(2);
    mode.transmit = mode.transmit && infraredPowered(1);
    return mode;
}

void Board::writeExternal(uint16_t address, uint8_t value) {
    const auto before = Mode();
    const auto cableBefore = cableMode();
    if (address == 0xf3f8) e3gPorts[0x3f8] = value;
    else if (address >= 0x3f8) externalUart.WriteRegister(address - 0x3f8, value);
    else if (address == 0x200) latch = value;
    else writeCsc(value);
    updateCableInputs();
    const auto after = Mode();
    if (infraredHooks.modeChanged && (before.baud != after.baud || before.format != after.format ||
        before.receive != after.receive || before.transmit != after.transmit))
        infraredHooks.modeChanged(infraredHooks.context);
    const auto cableAfter = cableMode();
    if (cableHooks.modeChanged && (cableBefore.baud != cableAfter.baud ||
        cableBefore.format != cableAfter.format || cableBefore.receive != cableAfter.receive ||
        cableBefore.transmit != cableAfter.transmit)) cableHooks.modeChanged(cableHooks.context);
}


std::array<std::string, 3> Board::memoryDigests() const {
    const auto digest = [](const auto& bytes) { return frondSync::Sha256Hex(bytes.data(), bytes.size()); };
    return {digest(ram), digest(userFlash), digest(osFlash)};
}

uint64_t Board::ticks() const { return timing::pitTime(timerCycles, cpuClock(), pitClock()).ticks; }

AudioInputDemand Board::microphoneDemand() const {
    return {callAudio, false, AudioInputRoute::internalMic, frondRadio::CallVoice::voiceRate, 1};
}

void Board::setMicrophoneSource(const AudioInputSource* source) {
    if (microphone == source) return;
    if (microphone && microphone->disarm) microphone->disarm(microphone->context);
    microphone = source;
}

void Board::syncCallAudio() {
    const bool enabled = voiceLine.VoiceActive() && (!lidOpened || deskAudio);
    const bool ringing = !silent && voiceLine.State() == frondRadio::PhoneLine::Call::Incoming;
    if (callAudio == enabled && ringing == (ringStartFrame != UINT64_MAX)) return;
    flushSpeaker();
    ringStartFrame = ringing ? speakerFramesBefore(timerCycles, cpuClock()) : UINT64_MAX;
    callAudio = enabled;
    callVoice.Reset();
}

void Board::setSpeakerQueue(AudioQueue* queue) {
    if (queue == speakerQueue) return;
    flushSpeaker();
    speakerQueue = queue;
    resetSpeakerOutput();
}

void Board::resetSpeakerOutput() {
    speakerFrame = speakerFramesBefore(timerCycles, cpuClock());
    speakerFlushDeadline = timerCycles + (cpuClock() / 200);
    if (speakerQueue) {
        audioQueueClear(speakerQueue);
        audioQueueMark(speakerQueue, Time());
    }
}

void Board::flushSpeaker() {
    const uint64_t end = speakerFramesBefore(timerCycles, cpuClock());
    if (!speakerQueue && !callAudio) {
        speakerFrame = end;
        return;
    }
    const auto& timer = timers[2];
    const bool enabled = (ppi & 3) == 3 && timer.loaded && !scSuspended();
    const uint64_t alertStart = clockAlertAt == UINT64_MAX ? UINT64_MAX : speakerFramesBefore(clockAlertAt, cpuClock());
    while (speakerFrame < end) {
        const uint64_t pitTick = speakerFrame * pitClock() / SpeakerRate;
        int16_t sample = !enabled ? 0 : timer.output(pitTick) ? 4096 : -4096;
        if (speakerFrame >= alertStart) {
            // The phone-side alert uses a plain beep, in half-second bursts.
            const auto phase = (speakerFrame - alertStart) % SpeakerRate;
            if (phase < SpeakerRate / 2) sample += (phase * 880 * 2 / SpeakerRate) % 2 ? -4096 : 4096;
        }
        if (speakerFrame >= ringStartFrame) {
            // The phone rings for one second in three, alternating two pitches.
            const auto phase = (speakerFrame - ringStartFrame) % (3 * SpeakerRate);
            if (phase < SpeakerRate) {
                const unsigned frequency = (phase * 10 / SpeakerRate) % 2 ? 1200 : 900;
                sample += (phase * frequency * 2 / SpeakerRate) % 2 ? -4096 : 4096;
            }
        }
        if (callAudio) {
            callVoice.Mix(&sample, 1, [this] {
                const auto demand = microphoneDemand();
                return microphone && microphone->pull
                    ? microphone->pull(microphone->context, demand.route, demand.rateNumerator, demand.rateDenominator)
                    : int16_t(0);
            }, [this](int16_t uplink) {
                voiceLine.SendVoice(uplink);
                return voiceLine.ReceiveVoice();
            });
        }
        const auto mono = static_cast<uint16_t>(sample);
        if (speakerQueue) audioQueuePush(speakerQueue, uint32_t(mono) | (uint32_t(mono) << 16));
        ++speakerFrame;
    }
    if (speakerQueue) audioQueueMark(speakerQueue, Time());
    speakerFlushDeadline = timerCycles + (cpuClock() / 200);
}

#include "nokia_geos_e3g.ipp"

uint32_t Board::decodeAddress(uint32_t address) const {
    if (isE3g()) return decodeE3gAddress(address);
    const bool resetArea = address >= 0xffff0000;
    address &= PhysicalMask;
    const bool keyboardA20 = !(csc[0xc0] & 2) && (keyboardOutput & 2);
    if (!resetArea && !forcedA20 && !(systemControl & 2) && !keyboardA20)
        address &= ~(1u << 20);
    if (address >= 0x03ff0000 && (csc[0x21] & 8)) return PhysicalMask + 1;
    if (address >= 0xc0000 && address < 0x100000) {
        const auto control = csc[0x21];
        const unsigned segment = (address >> 16) & 0xf;
        const bool rom = segment == 0xf ? !(control & 0x10) : control & (1u << (0xe - segment));
        if (rom) return (control & 0x20) ? address : OsFlash + 0x200000 + address;
    }
    if (address >= 0xb8000 && address < 0xbc000 && (crtc[0x4f] & 0x40)) {
        return (uint32_t(crtc[0x4d]) << 16) + ((crtc[0x4f] & 0x30) << 10) + (address & 0x3fff);
    }
    if (address >= 0xb0000 && address < 0xb8000 && (csc[0x33] & 8)) {
        const uint32_t target = (uint32_t(csc[0x32]) << 15) |
                                (uint32_t(csc[0x33] & 7) << 23) | (address & 0x7fff);
        const unsigned device = csc[0x33] >> 6;
        if (device == 3) return target;
        return (device == 2 ? UserFlash : OsFlash + (device == 0 ? 0x200000 : 0)) +
               (target & 0x1fffff);
    }
    for (unsigned i = 0; i < windows.size(); ++i) {
        const auto& window = windows[i];
        if (!(window[1] & 0x80)) continue;
        const uint32_t start = (window[0] | ((window[1] & 0xf) << 8)) << 12;
        const uint32_t end = (window[2] | ((window[3] & 0xf) << 8)) << 12;
        if (address < start || (address & ~0xfffu) > end) continue;
        const auto page = window[4] | ((window[5] & 0x3f) << 8);
        const auto translated = (address + (page << 12)) & PhysicalMask;
        const auto device = (csc[0x31] >> (i * 2)) & 3;
        if (device == 3 || translated >= UserFlash) return translated;
        return (device == 2 ? UserFlash : OsFlash + (device == 0 ? 0x200000 : 0)) +
               (translated & 0x1fffff);
    }
    return address;
}

std::array<uint8_t, 5> Board::displayRegisters() const {
    return {displayMode, crtc[0x43], crtc[0x4d], crtc[0x4f], crtc[0x50]};
}

std::vector<uint8_t> Board::innerFrame() const {
    if (isE3g()) return e3gInnerFrame();
    constexpr unsigned Width = 640, Height = 200;
    std::vector<uint8_t> pixels(Width * Height, 0xff);
    const uint32_t base = uint32_t(crtc[0x4d]) << 16;
    if (!(displayMode & 8) || !(crtc[0x50] & 0x80) || !(crtc[0x4f] & 0x80) ||
        base > ram.size() || ram.size() - base < pixels.size() / 2)
        return pixels;
    for (size_t i = 0; i < pixels.size(); ++i) {
        const auto packed = ram[base + i / 2];
        const auto code = (packed >> ((i & 1) ? 0 : 4)) & 15;
        const auto palette = (crtc[0x44 + code / 2] >> ((code & 1) * 4)) & 15;
        const auto shade = (crtc[0x43] & 3) == 3 ? palette : code;
        pixels[i] = uint8_t(255 - shade * 17);
    }
    return pixels;
}

uint8_t Board::readByte(uint32_t address) const {
    if (address >= UserFlash && address <= PhysicalMask) {
        const auto chip = (address - UserFlash) / FlashChipBytes;
        if (flash[chip].command == 0x70) return flash[chip].status;
        if (isE3g() && chip == 0 && flash[chip].command == 0x90) {
            // The TrueFFS BIOS probes an Intel 16-Mbit device with word-spaced ID registers.
            switch (address & 0xffff) {
                case 0: return 0x89;
                case 2: return 0xa0;
                default: return 0;
            }
        }
        if (chip == 0 && address - UserFlash < userFlash.size()) return userFlash[address - UserFlash];
        if (chip != 0 && address - OsFlash < osFlash.size()) return osFlash[address - OsFlash];
    }
    if (address < ram.size()) return ram[address];
    return 0xff;
}

uint32_t Board::decodeReadAddress(uint32_t address) {
    const auto source = address & ~0xfffu;
    auto& page = readPages[(address >> 12) & (readPages.size() - 1)];
    if (page.source != source) page = {source, decodeAddress(source)};
    return page.target + (address & 0xfff);
}

uint32_t Board::read(uint32_t address, unsigned bytes) {
    uint32_t value = 0;
    auto mapped = decodeReadAddress(address);
    for (unsigned i = 0; i < bytes; ++i) {
        // CSC windows and all aliases start on 4 KiB boundaries.
        if (i && ((address + i) & 0xfff) == 0) mapped = decodeReadAddress(address + i);
        value |= uint32_t(readByte(mapped++)) << (8 * i);
    }
    return value;
}

x86::CodeView Board::codeBytes(uint32_t address) {
    const size_t pageRemaining = 0x1000 - (address & 0xfff);
    const auto mapped = decodeReadAddress(address);
    if (mapped < ram.size()) return {ram.data() + mapped, std::min(pageRemaining, ram.size() - mapped)};
    if (mapped < UserFlash || mapped > PhysicalMask) return {};
    const auto chip = (mapped - UserFlash) / FlashChipBytes;
    if (flash[chip].command == 0x70 || flash[chip].command == 0x90) return {};
    const auto& image = chip == 0 ? userFlash : osFlash;
    const auto offset = mapped - (chip == 0 ? UserFlash : OsFlash);
    if (offset >= image.size()) return {};
    return {image.data() + offset, std::min(pageRemaining, image.size() - offset)};
}

void Board::writeByte(uint32_t address, uint8_t value) {
    if (address < ram.size()) ram[address] = value;
}

void Board::write(uint32_t address, unsigned bytes, uint32_t value) {
    const auto mapped = decodeAddress(address);
    const auto physical = address & PhysicalMask;
    if (!isE3g() && physical >= 0xb0000 && physical < 0xb8000 && (csc[0x33] & 0x28) == 0x28)
        return;
    if (mapped < UserFlash || mapped > PhysicalMask) {
        for (unsigned i = 0; i < bytes; ++i) writeByte(decodeAddress(address + i), value >> (8 * i));
        return;
    }
    const auto chip = (mapped - UserFlash) / FlashChipBytes;
    auto& state = flash[chip];
    auto& data = chip == 0 ? userFlash : osFlash;
    const auto offset = mapped - (chip == 0 ? UserFlash : OsFlash);
    const auto program = [&](FlashState::Word word) {
        for (unsigned i = 0; i < word.size && word.offset + i < data.size(); ++i) {
            auto& byte = data[word.offset + i];
            const uint8_t updated = byte & (word.data >> (8 * i));
            if (chip == 0 && updated != byte) programmedUserFlash = true;
            byte = updated;
        }
    };
    const auto command = uint8_t(value);
    if (state.pending == 0x40) {
        program({offset, bytes, value});
        state.pending = 0;
    } else if (state.pending == 0x20) {
        if (command == 0xd0 && offset < data.size()) {
            const auto start = offset & ~0xffffu;
            std::fill(data.begin() + start, data.begin() + std::min<size_t>(start + 0x10000, data.size()), 0xff);
        } else state.status |= 0x20;
        state.pending = 0;
    } else if (state.pending == 0xe8) {
        state.expected = (command & 0xf) + 1;
        state.buffered = 0;
        state.pending = 0xe9;
    } else if (state.pending == 0xe9) {
        if (state.buffered < state.expected) state.buffer[state.buffered++] = {offset, bytes, value};
        else {
            if (command == 0xd0)
                for (unsigned i = 0; i < state.expected; ++i) program(state.buffer[i]);
            else state.status |= 0x10;
            state.pending = 0;
        }
    } else if (state.pending == 0x60) {
        state.pending = 0;
    } else {
        switch (command) {
            case 0xff: case 0x70: state.command = command; break;
            case 0x90: if (isE3g() && chip == 0) state.command = command; break;
            case 0x50: state.status = 0x80; break;
            case 0x10: case 0x40: state.pending = 0x40; state.command = 0x70; break;
            case 0x20: case 0x60: case 0xe8: state.pending = command; state.command = 0x70; break;
            default: break;
        }
    }
}

void Board::resumeSc() {
    if (!scSuspended()) return;
    flushSpeaker();
    csc[0x41] = 5 << 3;
}

void Board::keyboardEvent(uint8_t cause) {
    if (isE3g()) {
        if (cause == 0x10) {
            e3gPowerEvent(8);
            if (e3gPorts[0xc36] || e3gPorts[0xc37]) master.pending |= 2;
        }
        return;
    }
    if (cause == 0x10 && (csc[0x52] & 0x40)) resumeSc();
    if (!(csc[0x91] & cause)) return;
    csc[0x95] |= cause;
    if ((csc[0x98] & 8) && (csc[0x9d] & 4)) keyboardNmi = true;
}

void Board::setKey(unsigned column, unsigned row, bool pressed) {
    if (!lidOpened || column >= keys.size() || row >= 10) return;
    const bool wasPressed = (keys[column] & (1u << row)) != 0;
    if (wasPressed == pressed) return;
    if (pressed) keys[column] |= 1u << row;
    else keys[column] &= ~(1u << row);
    if (pressed || isE3g()) keyboardEvent(0x10);
}

void Board::setLidOpen(bool open) {
    if (open == lidOpened) return;
    lidOpened = open;
    syncCallAudio();
    if (callAudio) flushSpeaker();
    voiceLine.SetKeyTone(0);
    keys.fill(0);
    coverKeys = 0;
    coverButtons = 0;
    closeCoverMenu();
    if (isE3g()) {
        e3gPowerEvent(0);
        return;
    }
    const unsigned trigger = (csc[0x50] >> 2) & 3;
    if ((csc[0x50] & 2) && open == (trigger == 0 || trigger == 3)) resumeSc();
    const uint8_t edge = open ? 8 : 4;
    if (csc[0x90] & edge) {
        csc[0x94] |= edge;
        if ((csc[0x98] & 8) && (csc[0x9d] & 4)) lidNmi = true;
    }
}

void Board::setCoverKey(char key, bool pressed) {
    constexpr std::string_view labels = "0123456789*#\b";
    const auto index = labels.find(key);
    if (lidOpened || index == labels.npos) return;
    const uint16_t bit = uint16_t(1u << index);
    if (voiceLine.VoiceActive()) {
        if (index == 12) return;
        const auto held = coverKeys;
        if (pressed) {
            if (held & bit) return;
            coverKeys = bit;
            flushSpeaker();
            voiceLine.SetKeyTone(key);
        } else if (held & bit) {
            coverKeys = 0;
            flushSpeaker();
            voiceLine.SetKeyTone(0);
        }
        return;
    }
    if (!pressed) {
        coverKeys &= ~bit;
        return;
    }
    if (coverKeys & bit) return;
    coverKeys |= bit;
    if (coverPage == CoverPage::sim && sim.isLocked()) {
        if (index == 12 && !coverCode.empty()) coverCode.pop_back();
        else if (index < 10 && coverCode.size() < 8 &&
                 sim.cardState() != frondRadio::SimLock::State::Blocked) coverCode += key;
        return;
    }
    if (coverPage != CoverPage::dial) {
        if (isE3g() && sim.isLocked() && coverPage == CoverPage::book) { closeCoverMenu(); return; }
        if (index == 12 && coverPage == CoverPage::book && !coverLength && !coverBook.empty()) {
            coverPage = CoverPage::erase;
        } else if (index == 12) closeCoverMenu();
        return;
    }
    if (index == 12) {
        if (coverLength) coverDigits[--coverLength] = 0;
    } else if (coverLength < coverDigits.size()) {
        coverDigits[coverLength++] = index;
    }
}

void Board::closeCoverMenu() {
    clearCoverCodes();
    coverPage = coverHelpFrom = CoverPage::dial;
    coverSelection = 0;
    coverCallIndex = 0;
}

void Board::rememberCoverCall(CoverCallKind kind, std::string_view number) {
    if (number.empty() || number.size() > coverNumberLength ||
        number.find_first_not_of("+0123456789*#") != number.npos) return;
    auto& list = coverHistory[unsigned(kind)];
    if (list.size() == coverHistoryLength) list.pop_back();
    list.emplace(list.begin(), number);
}

const std::vector<std::string>& Board::coverCallList() const {
    if (coverPage == CoverPage::book) return coverBook;
    return coverHistory.at(coverSelection);
}

void Board::setCoverButton(CoverButton button, bool pressed) {
    if (lidOpened) return;
    const uint8_t bit = uint8_t(1 << unsigned(button));
    if (!pressed) {
        coverButtons &= ~bit;
        return;
    }
    if (coverButtons & bit) return;
    coverButtons |= bit;

    if (button == CoverButton::help || button == CoverButton::right) clearCoverCodes();
    if (button == CoverButton::help) {
        if (coverPage == CoverPage::help) coverPage = coverHelpFrom;
        else {
            coverHelpFrom = coverPage;
            coverPage = CoverPage::help;
        }
        return;
    }
    if (button == CoverButton::right) {
        if (coverPage == CoverPage::help) coverPage = coverHelpFrom;
        else if (coverPage == CoverPage::dial) coverPage = CoverPage::number;
        else if (coverPage == CoverPage::menu) closeCoverMenu();
        else if (coverPage == CoverPage::erase) coverPage = CoverPage::book;
        else coverPage = CoverPage::menu;
        return;
    }
    if (button == CoverButton::left) {
        if (coverPage == CoverPage::dial) coverPage = CoverPage::menu;
        else if (coverPage == CoverPage::menu) {
            constexpr std::array<CoverPage, coverOptions> pages{
                CoverPage::calls, CoverPage::calls, CoverPage::calls, CoverPage::number,
                CoverPage::book, CoverPage::messages, CoverPage::sim, CoverPage::ring};
            coverPage = pages[coverSelection];
            coverOffset = 0;
            coverCallIndex = 0;
        } else if (isE3g() && sim.isLocked() && coverPage == CoverPage::book) {
            return;
        } else if (coverPage == CoverPage::erase) {
            coverBook.erase(coverBook.begin() + coverCallIndex);
            coverCallIndex = 0;
            coverPage = CoverPage::book;
        } else if (coverPage == CoverPage::sim && sim.isLocked()) {
            if (sim.cardState() == frondRadio::SimLock::State::PukNeeded && coverPuk.empty()) {
                if (coverCode.size() == frondRadio::VirtualSim::puk.size()) {
                    coverPuk = coverCode;
                    coverCode.clear();
                }
            } else if (coverCode.size() >= 4) {
                if (coverPuk.empty()) sim.unlock(coverCode, {});
                else sim.unlock(coverPuk, coverCode);
                clearCoverCodes();
            }
        } else if (coverPage == CoverPage::ring) {
            flushSpeaker();
            silent = !silent;
            syncCallAudio();
        } else if (coverPage == CoverPage::book && coverLength) {
            std::string number;
            for (unsigned i = 0; i < coverLength; ++i) number += "0123456789*#"[coverDigits[i]];
            auto found = std::find(coverBook.begin(), coverBook.end(), number);
            if (found != coverBook.end()) coverBook.erase(found);
            if (coverBook.size() == coverHistoryLength) return;
            coverBook.insert(coverBook.begin(), number);
            coverDigits.fill(0);
            coverLength = coverCallIndex = 0;
        } else if (coverPage == CoverPage::messages && !coverMessages.empty()) {
            coverOffset += 24;
            if (coverOffset >= coverMessages[coverCallIndex].size()) coverOffset = 0;
        } else if (coverPage == CoverPage::calls || coverPage == CoverPage::book) {
            coverCall(false);
        }
        return;
    }
    const bool up = button == CoverButton::up;
    if (coverPage == CoverPage::dial && !coverLength && voiceLine.State() == frondRadio::PhoneLine::Call::Idle) {
        coverPage = CoverPage::calls;
        coverSelection = 0;
        coverCallIndex = 0;
    } else if (coverPage == CoverPage::menu) {
        const size_t count = coverOptions;
        coverSelection = (coverSelection + (up ? count - 1 : 1)) % count;
    } else if (coverPage == CoverPage::messages && !coverMessages.empty()) {
        const size_t count = coverMessages.size();
        coverCallIndex = (coverCallIndex + (up ? count - 1 : 1)) % count;
        coverOffset = 0;
    } else if ((coverPage == CoverPage::calls || coverPage == CoverPage::book) && !coverCallList().empty()) {
        const size_t count = coverCallList().size();
        coverCallIndex = (coverCallIndex + (up ? count - 1 : 1)) % count;
    }
}

void Board::coverCall(bool end) {
    if (lidOpened) return;
    using Call = frondRadio::PhoneLine::Call;
    if (end && coverPage != CoverPage::dial && voiceLine.State() == Call::Idle) {
        closeCoverMenu();
        return;
    }
    if (phoneLinkPaused || !phonePowered || sim.isLocked() || !voiceLine.Linked()) return;
    if (end) {
        if (voiceLine.State() == Call::Idle) {
            coverDigits.fill(0);
            coverLength = 0;
            return;
        }
        if (voiceLine.State() == Call::Incoming)
            rememberCoverCall(CoverCallKind::missed, voiceLine.PeerNumber());
        voiceLine.HangUp();
    } else if (voiceLine.State() == Call::Incoming) {
        if (!guestVoiceSlot || !voiceLine.Answer()) return;
        rememberCoverCall(CoverCallKind::received, voiceLine.PeerNumber());
    } else {
        constexpr std::string_view digits = "0123456789*#";
        std::string number;
        if (coverPage == CoverPage::calls || coverPage == CoverPage::book) {
            if (isE3g() && sim.isLocked() && coverPage == CoverPage::book) return;
            if (coverCallIndex >= coverCallList().size()) return;
            number = coverCallList()[coverCallIndex];
        } else {
            if (coverPage != CoverPage::dial) return;
            for (unsigned i = 0; i < coverLength; ++i) number += digits[coverDigits[i]];
        }
        if (guestVoiceSlot || !voiceLine.Dial(number, Time())) return;
        rememberCoverCall(CoverCallKind::dialled, number);
        pendingDialNumber = std::move(number);
        pendingDialKind = 1;
        coverDigits.fill(0);
        coverLength = 0;
    }
    closeCoverMenu();
    syncCallAudio();
    voiceDeadline = timerCycles + cpuClock() / 100;
}

std::array<uint8_t, Board::coverWidth * Board::coverHeight> Board::coverFrame() const {
    std::array<uint8_t, coverWidth * coverHeight> frame;
    frame.fill(255);
    if (lidOpened) return frame;
    const auto width = coverScreenWidth();
    const bool compact = isE3g();
    const auto stroke = [&](unsigned x, unsigned y, unsigned w, unsigned h) {
        for (unsigned row = y; row < y + h; ++row)
            std::fill_n(frame.data() + row * width + x, w, uint8_t(0));
    };
    if (coverPage != CoverPage::dial) {
        constexpr std::string_view characters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+#*";
        // Each octal digit is one row of a 3 by 5 glyph, from top to bottom.
        constexpr std::array<unsigned, 39> glyphs{
            025755, 065656, 034443, 065556, 074647, 074644, 034553, 055755, 072227,
            011153, 055655, 044447, 057755, 057775, 025552, 065644, 025573, 065655,
            034216, 072222, 055557, 055552, 055775, 055255, 055222, 071247,
            025552, 026227, 061247, 061616, 055711, 074616, 034652, 071222, 025252,
            025613, 002720, 057575, 052250,
        };
        const auto text = [&](unsigned x, unsigned y, std::string_view line) {
            for (unsigned i = 0; i < line.size() && x + i * 4 + 3 <= width; ++i) {
                const auto index = characters.find(line[i] >= 'a' && line[i] <= 'z' ? line[i] - 32 : line[i]);
                if (index == characters.npos) continue;
                for (unsigned row = 0; row < 5; ++row)
                    for (unsigned col = 0; col < 3; ++col)
                        if (glyphs[index] & (1u << ((4 - row) * 3 + 2 - col)))
                            stroke(x + i * 4 + col, y + row, 1, 1);
            }
        };
        const auto number = [&](std::string_view value) {
            text(1, 14, value.substr(0, 12));
            if (value.size() > 12) text(1, 21, value.substr(12));
        };
        constexpr std::array<std::string_view, coverOptions> options{
            "DIALLED", "RECEIVED", "MISSED", "MY NUMBER", "PHONE BOOK", "MESSAGES", "SIM", "RING"};
        stroke(1, 9, width - 2, 1);
        switch (coverPage) {
            case CoverPage::dial: break;
            case CoverPage::menu:
                text(1, 2, "PHONE MENU");
                text(1, 15, options[coverSelection]);
                text(1, 31, "OPEN");
                break;
            case CoverPage::number:
                text(1, 2, "MY NUMBER");
                if (voiceLine.Number().empty()) text(1, 15, "NO LINE");
                else number(voiceLine.Number());
                break;
            case CoverPage::erase:
                text(1, 2, "DELETE");
                number(coverBook[coverCallIndex]);
                text(1, 31, "YES");
                break;
            case CoverPage::ring:
                text(1, 2, "RING");
                text(1, 15, silent ? "SILENT" : "ON");
                text(1, 31, "CHANGE");
                break;
            case CoverPage::sim:
                text(1, 2, "SIM");
                if (sim.cardState() == frondRadio::SimLock::State::Blocked) text(1, 15, "BLOCKED");
                else if (sim.isLocked()) {
                    const bool puk = sim.cardState() == frondRadio::SimLock::State::PukNeeded;
                    text(1, 14, !coverPuk.empty() ? "NEW PIN" : puk ? "PUK" : "PIN");
                    text(width - 9, 14, std::to_string(sim.tries()));
                    text(1, 21, std::string(coverCode.size(), '*'));
                    text(1, 31, "OK");
                } else if (!voiceLine.Connected()) text(1, 15, "NO LINE");
                else {
                    text(1, 14, frondRadio::VirtualSim::operatorName);
                    text(1, 21, frondRadio::VirtualSim::operatorCode);
                }
                break;
            case CoverPage::messages:
                text(1, 2, "MESSAGES");
                if (coverMessages.empty()) text(1, 15, "EMPTY");
                else {
                    const auto message = std::string_view(coverMessages[coverCallIndex]);
                    number(message.substr(coverOffset, 24));
                    if (message.size() > 24) text(1, 31, "MORE");
                }
                break;
            case CoverPage::book:
                if (isE3g() && sim.isLocked()) {
                    text(1, 15, "PIN LOCK");
                    break;
                }
                if (coverLength) {
                    text(1, 2, "PHONE BOOK");
                    std::string value;
                    for (unsigned i = 0; i < coverLength; ++i) value += "0123456789*#"[coverDigits[i]];
                    number(value);
                    text(1, 31, coverBook.size() == coverHistoryLength ? "FULL" : "SAVE");
                    break;
                }
                [[fallthrough]];
            case CoverPage::calls: {
                text(1, 2, options[coverSelection]);
                const auto& list = coverCallList();
                if (coverCallIndex >= list.size()) text(1, 15, coverPage == CoverPage::book ? "EMPTY" : "NO CALLS");
                else {
                    number(list[coverCallIndex]);
                    text(1, 31, "CALL");
                }
                break;
            }
            case CoverPage::help:
                text(1, 2, "KEY HELP");
                text(1, 13, "ARROWS MOVE");
                text(1, 20, "LEFT OPENS");
                break;
        }
        text(width - 17, 31, "BACK");
        return frame;
    }
    // A small handset mark and two rows of digits.
    const unsigned iconX = compact ? 4 : 7, iconY = compact ? 2 : 5;
    stroke(iconX, iconY, 3, 9);
    stroke(iconX + 2, iconY, 4, 3);
    stroke(iconX + 2, iconY + 6, 4, 3);
    const unsigned margin = compact ? 3 : 5;
    stroke(margin, compact ? 13 : 18, width - 2 * margin, 1);
    using Call = frondRadio::PhoneLine::Call;
    constexpr std::array<std::array<uint8_t, 5>, 4> statusGlyphs{{
        {{2, 5, 7, 5, 5}},  // A
        {{6, 5, 6, 5, 5}},  // R
        {{3, 4, 4, 4, 3}},  // C
        {{4, 4, 4, 4, 7}},  // L
    }};
    std::string_view status;
    switch (voiceLine.State()) {
        case Call::Idle: break;
        case Call::Incoming: if (guestVoiceSlot) status = "R"; break;
        case Call::Outgoing: status = "CALL"; break;
        case Call::Active: status = "A"; break;
    }
    for (unsigned i = 0; i < status.size(); ++i) {
        const auto& glyph = statusGlyphs[std::string_view("ARCL").find(status[i])];
        for (unsigned row = 0; row < glyph.size(); ++row)
            for (unsigned col = 0; col < 3; ++col)
                if (glyph[row] & (4 >> col)) stroke((compact ? 14 : 20) + i * 8 + col * 2, iconY + row * 2, 2, 2);
    }

    constexpr std::array<uint8_t, 10> segments{
        0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f
    };
    for (unsigned i = 0; i < coverLength; ++i) {
        const unsigned x = (compact ? 2 : 7) + i % 6 * (compact ? 8 : 12);
        const unsigned y = (compact ? 15 : 21) + i / 6 * (compact ? 11 : 14);
        if (coverDigits[i] == 10) {
            stroke(x, y + 5, 7, 1);
            for (unsigned row = 0; row < 7; ++row) {
                stroke(x + row, y + 2 + row, 1, 1);
                stroke(x + 6 - row, y + 2 + row, 1, 1);
            }
            continue;
        }
        if (coverDigits[i] == 11) {
            stroke(x + 2, y + 1, 1, 9);
            stroke(x + 4, y + 1, 1, 9);
            stroke(x, y + 4, 7, 1);
            stroke(x, y + 7, 7, 1);
            continue;
        }
        const uint8_t bits = segments[coverDigits[i]];
        if (bits & 1) stroke(x + 1, y, 5, 1);
        if (bits & 2) stroke(x + 6, y + 1, 1, 4);
        if (bits & 4) stroke(x + 6, y + 6, 1, 4);
        if (bits & 8) stroke(x + 1, y + 10, 5, 1);
        if (bits & 16) stroke(x, y + 6, 1, 4);
        if (bits & 32) stroke(x, y + 1, 1, 4);
        if (bits & 64) stroke(x + 1, y + 5, 5, 1);
    }
    return frame;
}

uint8_t Board::readCsc() const {
    if (cscIndex == 0x72) return (csc[0x72] & ~0x10) | (lidOpened ? 0x10 : 0);
    if (cscIndex == 0xa7) return (csc[0xa7] & ~(PhoneStatus | 1)) | (phonePowered ? PhoneStatus : 0) | (mmc.present() ? 0 : 1);
    if (cscIndex == 0xe5) return csc[0xe5] | (ticks() < terminationDeadline ? 1 : 0);
    if (cscIndex == 0xc5) return (csc[0xc5] & 0xfc) | (keyboardReady ? 1 : 0);
    if (cscIndex == 0xc3) return keyboardData;
    if (cscIndex == 0xc8 || cscIndex == 0xc9) {
        uint16_t rows = 0x3ff;
        for (unsigned column = 0; column < keys.size(); ++column)
            if (!(csc[0xc7] & (1u << column))) rows &= ~keys[column];
        return cscIndex == 0xc8 ? rows & 0xff : rows >> 8;
    }
    const auto& window = windows[csc[0x2b] & 3];
    if (cscIndex >= 0x2c && cscIndex <= 0x2f) return window[cscIndex - 0x2c];
    if (cscIndex == 0x36 || cscIndex == 0x37) return window[cscIndex - 0x32];
    return csc[cscIndex];
}

void Board::writeCsc(uint8_t value) {
    if (cscIndex == 0x41) return;
    if (cscIndex == 0x40) {
        // The force register retains the request after the current mode changes.
        flushSpeaker();
        csc[0x41] = ((csc[0x41] & 7) << 3) | (value & 7);
    }
    if (cscIndex == 0x21 || cscIndex == 0x31 || cscIndex == 0x32 || cscIndex == 0x33 || cscIndex == 0xc0 ||
        (cscIndex >= 0x2c && cscIndex <= 0x2f) || cscIndex == 0x36 || cscIndex == 0x37)
        invalidateReadPages();
    auto& window = windows[csc[0x2b] & 3];
    if (cscIndex >= 0x2c && cscIndex <= 0x2f) window[cscIndex - 0x2c] = value;
    else if (cscIndex == 0x36 || cscIndex == 0x37) window[cscIndex - 0x32] = value;
    else if (cscIndex == 0xc3) {
        if (!keyboardReady && (csc[0xc0] & 0x10)) master.pending |= 2;
        keyboardData = value;
        keyboardReady = true;
    } else if (cscIndex == 0xc6) {
        if (value && !csc[0xc6])
            keyboardDeadline = ticks() + pitClock() * (2 * value + 5) * 391 / 200000;
        else if (!value) keyboardDeadline = 0;
        csc[cscIndex] = value;
    } else if (cscIndex == 0xe5) {
        if (value & 1) terminationDeadline = ticks() + 1;
        csc[cscIndex] = value & 0xfe;
    } else if (cscIndex == 0xa6) {
        if ((csc[0xa6] & PhonePowerKey) && !(value & PhonePowerKey) && !phonePowered) {
            phonePowered = true;
            phone.start();
            phoneDeadline = timerCycles + cpuClock() / 4;
        }
        csc[cscIndex] = value;
    } else if (cscIndex == 0x72) csc[cscIndex] = value & ~0x10;
    else if (cscIndex == 0x94) csc[cscIndex] &= value;
    else if (cscIndex != 0x20) csc[cscIndex] = value;
}

#include "nokia_geos_rtc.ipp"

uint8_t Board::readPort(uint16_t address) {
    if (isE3g() && address >= 0xf000) return readE3gPort(address);
    if (!isE3g() && (address == 0x24 || address == 0x25)) return mmc.read(address);
    if (address >= 0x3f8 && address <= 0x3ff) return externalUart.ReadRegister(address - 0x3f8);
    if (address >= 0x2f8 && address <= 0x2ff) return phoneUart.ReadRegister(address - 0x2f8);
    if (address >= 0x40 && address <= 0x42) return timers[address - 0x40].read(ticks());
    switch (address) {
        case 0x20: case 0x21: return master.read(address & 1);
        case 0xa0: case 0xa1: return slave.read(address & 1);
        case 0x22: return cscIndex;
        case 0x23: return readCsc();
        case 0x60:
            if (keyboardReady) keyboardEvent(0x80);
            keyboardReady = false;
            return keyboardData;
        case 0x61: return (ppi & 0xcf) | ((ticks() & 0x10) ? 0x10 : 0) | (timers[2].output(ticks()) ? 0x20 : 0);
        case 0x64: return (keyboardReady ? 1 : 0) | 4;
        case 0x70: return cmosIndex;
        case 0x71: return readRtc();
        case 0x92: return systemControl;
        case 0xee: invalidateReadPages(); forcedA20 = true; return 0xff;
        case 0xef: resetPending = true; return 0xff;
        case 0x200: return latch;
        case 0x201: return 0;
        case 0x203: case 0x204: return 0x40;
        case 0x206: return contrast;
        case 0x3d4: return crtcIndex;
        case 0x3d5: return crtc[crtcIndex];
        case 0x3d8: return displayMode;
        case 0x3d9: return colour;
        case 0x3da: return ((ticks() / 19900) & 1) ? 9 : 0;
        case 0x2fd: case 0x3fd: return 0x60;
        default: return 0xff;
    }
}

void Board::writePort(uint16_t address, uint8_t value) {
    if (isE3g() && address >= 0xf000) {
        writeE3gPort(address, value);
        return;
    }
    if (!isE3g() && mmc.write(address, value, ram, csc[0xd9])) {
        if (mmc.takeIrq()) master.pending |= 0x40;
        return;
    }
    if ((address >= 0x3f8 && address <= 0x3ff) || address == 0x200 ||
        (address == 0x23 && cscIndex == 0xea)) {
        writeExternal(address, value);
        return;
    }
    if (address >= 0x2f8 && address <= 0x2ff) {
        phoneUart.WriteRegister(address - 0x2f8, value);
        return;
    }
    if (address >= 0x40 && address <= 0x42) {
        if (address == 0x42) flushSpeaker();
        timers[address - 0x40].write(value, ticks());
        return;
    }
    switch (address) {
        case 0x20: case 0x21: master.write(address & 1, value); break;
        case 0xa0: case 0xa1: slave.write(address & 1, value); break;
        case 0x22: cscIndex = value; break;
        case 0x23: writeCsc(value); break;
        case 0x43: {
            const auto channel = value >> 6;
            if (channel < 3) {
                if (value & 0x30) {
                    if (channel == 2) flushSpeaker();
                    timers[channel].configure(value);
                } else timers[channel].latchCount(ticks());
            } else {
                for (unsigned i = 0; i < timers.size(); ++i) if (value & (2 << i)) {
                    if (!(value & 0x20)) timers[i].latchCount(ticks());
                    if (!(value & 0x10)) timers[i].latchStatus(ticks());
                }
            }
            break;
        }
        case 0x60:
            if (keyboardCommand == 0x60) keyboardConfig = value;
            else if (keyboardCommand == 0xd1) {
                if (!(csc[0xc0] & 2)) {
                    invalidateReadPages();
                    keyboardOutput = (keyboardOutput & ~2u) | (value & 2);
                }
                if (!(csc[0xc0] & 4) && !(value & 1)) resetPending = true;
            }
            else { keyboardData = 0xfa; keyboardReady = true; }
            keyboardCommand = 0;
            break;
        case 0x61:
            if ((ppi ^ value) & 3) flushSpeaker();
            ppi = value;
            if (!timers[2].gate && (value & 1)) timers[2].started = ticks();
            timers[2].gate = value & 1;
            break;
        case 0x64:
            keyboardCommand = value;
            switch (value) {
                case 0x20: keyboardData = keyboardConfig; keyboardReady = true; break;
                case 0xaa: keyboardData = 0x55; keyboardReady = true; break;
                case 0xab: keyboardData = 0; keyboardReady = true; break;
                case 0xd0: keyboardData = keyboardOutput | 1; keyboardReady = true; break;
                case 0xfe: resetPending = true; break;
                default: break;
            }
            break;
        case 0x70: cmosIndex = value & 0x7f; break;
        case 0x71: writeRtc(value); break;
        case 0x80: if (post.size() < 256) post.push_back(value); break;
        case 0x92: invalidateReadPages(); systemControl = value & 0xfe; if (value & 1) resetPending = true; break;
        case 0xee: invalidateReadPages(); forcedA20 = false; break;
        case 0x206: contrast = value & 0x7f; break;
        case 0x3d4: crtcIndex = value; break;
        case 0x3d5:
            if (crtcIndex == 0x4d || crtcIndex == 0x4f) invalidateReadPages();
            crtc[crtcIndex] = value;
            break;
        case 0x3d8: displayMode = value; break;
        case 0x3d9: colour = value; break;
        default: break;
    }
}

uint32_t Board::in(uint16_t address, unsigned bytes) {
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        value |= uint32_t(readPort(address + i)) << (8 * i);
    ++ioOperations;
    port = address;
    portWrite = false;
    portValue = value;
    return value;
}

void Board::out(uint16_t address, unsigned bytes, uint32_t value) {
    for (unsigned i = 0; i < bytes; ++i) writePort(address + i, value >> (8 * i));
    ++ioOperations;
    port = address;
    portWrite = true;
    portValue = value;
}

x86::StepResult Board::step(bool* shutdownReset) {
    if (shutdownReset) *shutdownReset = false;
    deliveredVector = 256;
    const auto before = cpu.state().cycles;
    if (batteryPending && batteryReady) pollBattery();
    if (timerCycles >= voiceDeadline) pollVoice();
    if (timerCycles >= circuitDeadline) pollCircuitData();
    if (phonePowered && phone.readable()) phoneUart.Poll();
    const bool uartIrq = (phoneUart.ModemControl() & 8) && phoneUart.Irq();
    if (uartIrq && !phoneIrq) {
        master.pending |= 8;
        if (isE3g()) e3gPowerEvent(5);
        else if (csc[0x54] & 8) resumeSc();
    }
    phoneIrq = uartIrq;
    if (infraredHooks.read || cableHooks.read) {
        const auto& serial = externalHooks();
        if (serial.read && (infraredPowered(2) || cableSelected()) &&
            (!serial.pending || serial.pending(serial.context))) externalUart.Poll();
    }
    const bool externalLine = (externalUart.ModemControl() & 8) && externalUart.Irq();
    if (externalLine && !externalIrq) master.pending |= 0x10;
    if (externalLine && !externalIrq && (csc[0x52] & 0x10)) resumeSc();
    externalIrq = externalLine;
    if (scSuspended() && !resetPending) {
        // RTC and phone time continue while the CPU and PIT clocks are stopped.
        const auto previous = ticks();
        timerCycles += 64;
        const auto elapsed = ticks() - previous;
        for (auto& timer : timers) timer.started += elapsed;
        if (keyboardDeadline) keyboardDeadline += elapsed;
        if (terminationDeadline) terminationDeadline += elapsed;
        lastPitTick = previous + elapsed;
        if (timerCycles >= rtcDeadline) advanceRtc();
        if ((speakerQueue || callAudio) && timerCycles >= speakerFlushDeadline) flushSpeaker();
        return x86::StepResult::halted;
    }
    const auto slaveLine = slave.next();
    if (slaveLine >= 0) master.pending |= 4;
    const auto irq = master.next();
    const bool asleep = isE3g() && (e3gPorts[0xcae] & 0x80) && cpu.state().halted;
    if (!asleep && (keyboardNmi || lidNmi) && cpu.nmi()) {
        keyboardNmi = lidNmi = false;
        deliveredVector = 2;
    } else if (!asleep && irq >= 0) {
        const auto cascade = irq == 2 && slaveLine >= 0;
        const auto vector = cascade ? slave.base + slaveLine : master.base + irq;
        if (cpu.interrupt(vector)) {
            deliveredVector = vector;
            master.acknowledge(irq);
            if (cascade) slave.acknowledge(slaveLine);
        }
    }
    auto result = cpu.step();
    if (result == x86::StepResult::fault) {
        // CPU shutdown drives the same warm reset as the keyboard controller.
        if (shutdownReset) *shutdownReset = true;
        resetPending = true;
        result = x86::StepResult::executed;
    }
    timerCycles += cpu.state().cycles - before;
    if (result == x86::StepResult::halted && cpu.state().cycles == before) timerCycles += 64;
    if (timerCycles >= rtcDeadline) advanceRtc();
    if ((speakerQueue || callAudio) && timerCycles >= speakerFlushDeadline) flushSpeaker();
    if (timerCycles >= nextPitTickCycle) {
        const auto [currentTicks, pitPhase] = timing::pitTime(timerCycles, cpuClock(), pitClock());
        if (keyboardDeadline && currentTicks >= keyboardDeadline) {
            keyboardDeadline = 0;
            keyboardEvent(0x20);
        }
        const auto& timer = timers[0];
        if (lastPitTick != currentTicks && timer.loaded && lastPitTick >= timer.started &&
            (lastPitTick - timer.started) / timer.period() != (currentTicks - timer.started) / timer.period())
            master.pending |= 1;
        lastPitTick = currentTicks;
        nextPitTickCycle = timing::nextPitDeadline(timerCycles, pitPhase, cpuClock(), pitClock());
    }
    if (resetPending) {
        resetPending = false;
        resumeSc();
        if (clockAlertAt != UINT64_MAX) {
            flushSpeaker();
            clockAlertAt = UINT64_MAX;
        }
        if (isE3g()) e3gPorts[0xcae] &= ~0x80;
        batteryReady = false;
        batteryPending = batteryEnabled || batteryReported;
        guestVoiceSlot = 0;
        clearVoiceConnection();
        resetSmsTransfer();
        droppedCircuitCall.clear();
        phone.takeVserInput();
        resetCircuitData();
        csc[0x21] &= ~8;
        invalidateReadPages();
        cpu.reset();
        auto state = cpu.state();
        state.segments[x86::CS].base = 0xf0000;
        cpu.restore(state);
    }
    return result;
}

#include "nokia_geos_state.ipp"

}
