#include "soc_HpLx.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <optional>
#include <utility>

#include "HostUartPort.h"
#include "audio_queue.h"
#include "sdcard.h"
#include "hplx_pc_uart.h"
#include "net/WifiRouter.h"
#include "SerialModem.h"
#include "spitz_cf_ethernet.h"

namespace {

constexpr uint64_t nsPerSecond = 1000000000;
constexpr uint64_t penHoldMs = 100;
constexpr uint64_t keyHoldMs = 50;
constexpr int powerKeyIndex = hp360lxKeyCount;

int hpKeyIndex(KeyId key) {
    return key == keyIdPower ? powerKeyIndex : hp360lxKeyIndex(key);
}
constexpr auto hostSlice = std::chrono::milliseconds(12);

}  // namespace

struct SocHpLx::SerialPort final : HostUartPort {
    explicit SerialPort(SocHpLx& soc) : soc(soc) {}
    static constexpr unsigned channel = HpLx::Machine::serialChannel;
    SocHpLx& soc;
    Read read{};
    Write write{};
    Active active{};
    Detached detached{};
    void* context{};
    uint64_t nextReceive{};
    uint_fast16_t receiving{hostUartNone};
    uint32_t receiveDisables{};

    Sh7707::Io& Io() const { return soc.machine.soc().io(); }

    bool Attach(Read r, Write w, Active a, Detached d, void* c) override {
        if (context || soc.Halted()) return false;
        read = r;
        write = w;
        active = a;
        detached = d;
        context = c;
        soc.machine.setSerialOutput(this, [](void* self, uint8_t byte) {
            auto& port = *static_cast<SerialPort*>(self);
            if (port.write) port.write(byte, port.context);
        });
        return true;
    }

    void Detach() override {
        soc.machine.setSerialOutput(nullptr, nullptr);
        soc.machine.setSerialInputs(false, false);
        read = nullptr;
        write = nullptr;
        active = nullptr;
        detached = nullptr;
        context = nullptr;
        receiving = hostUartNone;
        nextReceive = 0;
    }

    void Replaced() {
        if (!context) return;
        const auto notify = detached;
        void* const host = context;
        Detach();
        if (notify) notify(host);
    }

    bool SetInputs(uint8_t asserted) override {
        if (soc.Halted()) return false;
        soc.machine.setSerialInputs(asserted & hostUartDsr, asserted & hostUartCts);
        return true;
    }

    bool WantsInput() const override { return Io().serialMode(channel).receiveRoom; }
    bool ReceiverEnabled() const override { return Io().serialMode(channel).receive; }
    uint32_t DisableCount() const override { return Io().serialReceiveDisables(channel); }
    void Kick() override { if (receiving == hostUartNone) nextReceive = 0; }

    HostUartMode Mode() const override {
        const auto mode = Io().serialMode(channel);
        return {soc.machine.soc().clocks().peripheral / mode.bitCycles, mode.format,
                mode.receive, mode.transmit};
    }

    bool ModemSide(uint64_t& nowNs, bool& dtr) const override {
        nowNs = soc.GetTime();
        dtr = soc.machine.serialDtr();
        return true;
    }

    void Pump(uint64_t now) {
        if (now < nextReceive) return;
        if (receiving != hostUartNone && DisableCount() == receiveDisables)
            Io().receiveSerial(channel, uint8_t(receiving));
        receiving = hostUartNone;

        // Poll idle peers at one millisecond. An incoming byte takes a
        // complete frame time before the SCIF sees it.
        const auto hz = soc.CoreHz();
        nextReceive = now + hz / 1000;
        const auto mode = Io().serialMode(channel);
        if (!mode.receiveRoom || (active && !active(context))) return;
        const uint64_t peripheral = soc.machine.soc().clocks().peripheral;
        if (!peripheral) return;
        const auto value = read(context);
        if (value & ~0xffu) return;
        receiving = value;
        receiveDisables = DisableCount();
        nextReceive = now + (hz * mode.bitCycles * mode.frameBits + peripheral - 1) / peripheral;
    }
};

struct SocHpLx::InfraredPort final : HostInfraredPort {
    explicit InfraredPort(SocHpLx& soc) : soc(soc) {}
    static constexpr unsigned channel = HpLx::Machine::infraredChannel;
    SocHpLx& soc;
    SerialHostHooks hooks{};
    HostUartMode previousMode{};
    bool previousPower{};
    uint32_t receiveDisables{};
    uint_fast16_t receiving{hostUartNone};
    uint64_t nextReceive{};

    const Sh7707::Io& Io() const { return soc.machine.soc().io(); }

    uint64_t Time() override { return soc.GetTime(); }
    bool SetHooks(const SerialHostHooks* next) override {
        if (next && (hooks.read || soc.Halted())) return false;
        soc.machine.flushClocks();
        hooks = next ? *next : SerialHostHooks{};
        receiving = hostUartNone;
        nextReceive = 0;
        if (!next) {
            soc.machine.setInfraredOutput(nullptr, nullptr, nullptr);
            return true;
        }
        previousMode = Mode();
        previousPower = PowerEnabled();
        receiveDisables = Io().serialReceiveDisables(channel);
        soc.machine.setInfraredOutput(this, [](void* context, uint8_t value) {
            auto& port = *static_cast<InfraredPort*>(context);
            if (port.hooks.write) port.hooks.write(value, port.hooks.context);
        }, [](void* context) {
            static_cast<InfraredPort*>(context)->ObserveMode();
        });
        return true;
    }

    void Replaced() {
        if (!hooks.read) return;
        receiving = hostUartNone;
        nextReceive = 0;
        if (hooks.replaced) hooks.replaced(hooks.context);
    }

    bool PowerEnabled() override { return Io().infraredEnabled(); }
    bool ReceiveEnabled() override { return PowerEnabled() && Io().serialMode(channel).receive; }
    HostUartMode Mode() override {
        if (!PowerEnabled()) return {};
        const auto mode = Io().serialMode(channel);
        return {soc.machine.soc().clocks().peripheral / mode.bitCycles, mode.format,
                mode.receive, mode.transmit};
    }

    void Kick() override { if (receiving == hostUartNone) nextReceive = 0; }
    bool HostIoPaused() override { return false; }
    bool Sleeping() override { return soc.PowerSleeping(); }
    bool KeyboardAttached() override { return false; }

    void ObserveMode() {
        const auto mode = Mode();
        const bool power = PowerEnabled();
        const bool changed = mode.baud != previousMode.baud || mode.format != previousMode.format ||
                             mode.receive != previousMode.receive || power != previousPower;
        const auto disables = Io().serialReceiveDisables(channel);
        if (changed || disables != receiveDisables) {
            receiving = hostUartNone;
            nextReceive = 0;
        }
        previousMode = mode;
        previousPower = power;
        receiveDisables = disables;
        if (changed && hooks.modeChanged) hooks.modeChanged(hooks.context);
    }

    void Pump(uint64_t now) {
        ObserveMode();
        if (now < nextReceive) return;
        auto& io = soc.machine.soc().io();
        if (receiving != hostUartNone && ReceiveEnabled()) io.receiveSerial(channel, uint8_t(receiving));
        receiving = hostUartNone;
        const auto hz = soc.CoreHz();
        nextReceive = now + hz / 1000;
        const auto mode = io.serialMode(channel);
        if (!PowerEnabled() || !mode.receiveRoom || (hooks.pending && !hooks.pending(hooks.context))) return;
        const uint64_t peripheral = soc.machine.soc().clocks().peripheral;
        if (!peripheral) return;
        const auto value = hooks.read(hooks.context);
        if (value & ~0xffu) return;
        receiving = value;
        nextReceive = now + (hz * mode.bitCycles * mode.frameBits + peripheral - 1) / peripheral;
    }
};

HostInfraredPort* SocHpLx::InfraredHostPort() {
    if (!infrared) infrared = std::make_unique<InfraredPort>(*this);
    return infrared.get();
}

HostUartPort* SocHpLx::SerialHostPort() {
    if (!serial) serial = std::make_unique<SerialPort>(*this);
    return serial.get();
}

struct SocHpLx::PcCard {
    // The stock CE serial detector looks for an eight-port ISA serial range.
    static constexpr uint8_t modemCis[] = {
        0x15, 23, 4, 1, 'F','r','o','n','d',0, 'P','C',' ','C','a','r','d',' ','M','o','d','e','m',0,0xff,
        0x21, 2, 2, 0,
        0x22, 4, 0, 2, 0, 0,
        0x1a, 5, 1, 1, 0, 2, 1,
        0x1b, 12, 0xc1, 0x41, 0x19, 1, 0xb5, 0x1e, 0xa3, 0x60, 0xf8, 0x02, 7, 0x20,
        0x14, 0,
        0xff,
    };
    explicit PcCard(SocHpLx& soc) : soc(soc), uart(&soc, [](void* context) {
        return static_cast<SocHpLx*>(context)->GetTime();
    }) {}
    ~PcCard() { modem.Stop(); }

    SocHpLx& soc;
    HpLx::PcUart uart;
    SerialModem modem;
    std::unique_ptr<frondNet::WifiRouter> network;
    std::optional<SpitzCfEthernet> ethernet;
    uint64_t nextPoll{}, sent{}, received{};
    // For the card state: ARP frames the guest sent, its IPv4 source address and the address of a DHCP ACK it got.
    uint64_t arpSent{};
    uint32_t guestAddress{}, leased{};

    void NoteReceived(const std::vector<uint8_t>& frame) {
        // Ethernet, IPv4 with a 20-byte header, UDP 67 to 68, BOOTP reply, magic cookie, then option 53 = 5 (ACK).
        if (frame.size() < 14 + 20 + 8 + 240 || frame[12] != 0x08 || frame[13] != 0 || frame[14] != 0x45 ||
            frame[23] != 17 || frame[34] != 0 || frame[35] != 67 || frame[36] != 0 || frame[37] != 68 || frame[42] != 2)
            return;
        constexpr size_t options = 14 + 20 + 8 + 240;
        for (size_t at = options; at + 1 < frame.size() && frame[at] != 0xff;) {
            if (frame[at] == 0) { ++at; continue; }
            if (frame[at] == 53 && frame[at + 1] == 1 && at + 2 < frame.size() && frame[at + 2] == 5) {
                leased = uint32_t(frame[58]) << 24 | frame[59] << 16 | frame[60] << 8 | frame[61];
                return;
            }
            at += 2 + frame[at + 1];
        }
    }

    void NoteSent(const uint8_t* frame, size_t count) {
        if (count < 14) return;
        const unsigned type = frame[12] << 8 | frame[13];
        if (type == 0x0806) ++arpSent;
        if (type == 0x0800 && count >= 34) {
            const uint32_t source = uint32_t(frame[26]) << 24 | frame[27] << 16 | frame[28] << 8 | frame[29];
            if (source) guestAddress = source;
        }
    }

    // Host-side only: the card state counts from the last card or machine reset.
    void ClearCounts() { sent = received = arpSent = 0; guestAddress = leased = 0; }

    void Reset() {
        if (ethernet) ethernet->Reset();
        else uart.Reset();
        nextPoll = 0;
        ClearCounts();
    }

    void Poll(uint64_t now) {
        if (now < nextPoll) return;
        nextPoll = now + 1000000;
        if (ethernet) {
            network->Poll(now);
            std::vector<uint8_t> frame;
            for (unsigned i = 0; i < 64 && network->Receive(frame); ++i)
                if (ethernet->Receive(frame.data(), frame.size())) {
                    ++received;
                    NoteReceived(frame);
                }
        } else {
            modem.Service();
            uart.Poll();
        }
        soc.machine.refreshCardPins(HpLx::Machine::pcCardSocket);
    }

    void Access(bool attribute, uint32_t offset, bool write, uint8_t* data, unsigned size) {
        if (attribute) {
            if (write || offset & 1) return;
            if (ethernet) data[0] = SpitzCfEthernet::SocketLpeAttribute(offset);
            else if (offset / 2 < sizeof(modemCis)) data[0] = modemCis[offset / 2];
            return;
        }
        if (ethernet) {
            const unsigned port = offset & 0x1f;
            const auto transmit = [](void* context, const uint8_t* frame, size_t count) {
                auto& card = *static_cast<PcCard*>(context);
                ++card.sent;
                card.NoteSent(frame, count);
                card.network->Input(frame, count, card.soc.GetTime());
            };
            if (port >= 0x10) {
                // The LP-E decodes the data and reset ports in eight-byte windows.
                ethernet->Access(port >= 0x18 ? 0x1f : 0x10, write, data, size, transmit, this);
            } else {
                for (unsigned i = 0; i < size && port + i < 0x10; ++i)
                    ethernet->Access(port + i, write, data + i, 1, transmit, this);
            }
            return;
        }
        for (unsigned i = 0; i < size; ++i) {
            const unsigned reg = (offset + i) & 7;
            if (write) uart.WriteRegister(reg, data[i]);
            else data[i] = uart.ReadRegister(reg);
        }
    }
};

bool SocHpLx::SetPcCard(const std::string& type) {
    constexpr unsigned socket = HpLx::Machine::pcCardSocket;
    if (type == "off") {
        if (pcCard) machine.ejectCard(socket);
        pcCard.reset();
        return true;
    }
    if (type != "ethernet" && type != "modem") return false;
    if (pcCard) return pcCard->ethernet.has_value() == (type == "ethernet");

    auto next = std::make_unique<PcCard>(*this);
    if (type == "ethernet") {
        next->network = std::make_unique<frondNet::WifiRouter>();
        if (!next->network->Valid()) return false;
        next->ethernet.emplace();
    } else {
        std::string error;
        if (!next->modem.Start(&next->uart, error)) return false;
    }
    const HpLx::Machine::IoCard bus{next.get(),
        [](void* context, bool attribute, uint32_t offset, bool write, uint8_t* data, unsigned size) {
            static_cast<PcCard*>(context)->Access(attribute, offset, write, data, size);
        }, [](void* context) {
            static_cast<PcCard*>(context)->Reset();
        }, [](void* context) {
            auto& card = *static_cast<PcCard*>(context);
            return card.ethernet ? card.ethernet->Irq() : card.uart.Irq();
        }};
    if (!machine.insertIoCard(bus)) return false;
    pcCard = std::move(next);
    return true;
}

std::string SocHpLx::PcCardState() const {
    if (!pcCard) return machine.cardInserted(HpLx::Machine::pcCardSocket) ? "storage" : "off";
    if (!pcCard->ethernet) return pcCard->modem.Describe();
    auto state = "ethernet tx=" + std::to_string(pcCard->sent) + " rx=" + std::to_string(pcCard->received) +
                 " arp=" + std::to_string(pcCard->arpSent);
    const auto dotted = [](uint32_t ip) {
        return std::to_string(ip >> 24) + '.' + std::to_string(ip >> 16 & 0xff) + '.' + std::to_string(ip >> 8 & 0xff) +
               '.' + std::to_string(ip & 0xff);
    };
    if (pcCard->leased) state += " lease=" + dotted(pcCard->leased);
    if (pcCard->guestAddress) state += " ip=" + dotted(pcCard->guestAddress);
    return state;
}

SocHpLx::SocHpLx(std::vector<uint8_t> rom, bool emulatedTime, bool fastEngine)
    : machine(HpLx::Board::spitfire, std::move(rom), false, true, fastEngine),
      emulatedTime(emulatedTime),
      pixels(HpLx::Machine::screenWidth * HpLx::Machine::screenHeight, 0xff000000) {
    ramSize = HpLx::Machine::ramBytes;
    displayConfiguration = deviceConfigurationDisplayConfigForDevice(GetDeviceType(), GetDisplayMode());
}

SocHpLx::~SocHpLx() = default;

bool SocHpLx::StartDebugger(const Debug::Options& options, std::string& error) {
    debugger = std::make_unique<HpLx::MachineDebugger>(machine);
    if (debugger->start(options, error)) return true;
    debugger.reset();
    return false;
}

void SocHpLx::ClearInputAndFrame() {
    if (serial) serial->Replaced();
    if (infrared) infrared->Replaced();
    keys = {};
    penRelease = 0;
    penHeld = false;
    if (audioQueue) audioQueueClear(audioQueue);
    UpdateAudioSink();
    ResetPendingFrame();
    SetFramebufferDirty();
}

void SocHpLx::Reset() {
    SoC::Reset();
    machine.softReset();
    ClearInputAndFrame();
    if (pcCard) pcCard->ClearCounts();
}

void SocHpLx::HardReset() {
    SoC::Reset();
    machine.hardReset();
    ClearInputAndFrame();
    if (pcCard) pcCard->ClearCounts();
}

bool SocHpLx::Save() {
    std::string why;
    if (machine.saveState(saved, why)) return true;
    std::cerr << "HP 360LX: save refused: " << why << '\n';
    return false;
}

bool SocHpLx::Load(size_t size, void* data) {
    if (!size && !data) return true;
    std::string why;
    if (!machine.loadState(static_cast<const uint8_t*>(data), size, why)) {
        std::cerr << "HP 360LX: state refused: " << why << '\n';
        return false;
    }
    SoC::Reset();
    ClearInputAndFrame();
    return true;
}

Buffer SocHpLx::GetRomData() {
    const auto& image = machine.romImage();
    return {image.size(), const_cast<uint8_t*>(image.data())};
}

uint64_t SocHpLx::GetTime() {
    return uint64_t(__uint128_t(machine.ticks()) * nsPerSecond / CoreHz());
}

std::string SocHpLx::StopText() const {
    const auto& fault = machine.soc().busFault();
    if (!fault) return {};
    char text[96];
    std::snprintf(text, sizeof(text), "unmapped %s%s at %08x (%u bytes)", fault->dma ? "DMA " : "",
                  fault->write ? "write" : "read", fault->address, fault->size);
    return text;
}

bool SocHpLx::SetCfInPcCard(bool value) {
    if (CompactFlashInserted()) return value == cfInPcCard;
    if (value && pcCard) return false;
    cfInPcCard = value;
    return true;
}

bool SocHpLx::InsertCompactFlash(bool writeProtected) {
    const unsigned socket = CfSocket();
    if (cfInPcCard && pcCard) return false;
    auto& store = sdCardStore(1);
    const auto sectors = store.sectorCount();
    if (!sectors || sectors > CfAta::maxSectors) return false;
    if (machine.cardInserted(socket) && !CompactFlashInserted()) EjectCompactFlash();
    const CfAta::Bus bus{uint32_t(sectors), !writeProtected, true, this,
        [](void* context, uint32_t sector, uint8_t* data) {
            return static_cast<SocHpLx*>(context)->CompactFlashInserted() && sdCardStore1Read(sector, data);
        },
        [](void* context, uint32_t sector, const uint8_t* data) {
            return static_cast<SocHpLx*>(context)->CompactFlashInserted() && sdCardStore1Write(sector, data);
        },
        [](void* context) {
            return static_cast<SocHpLx*>(context)->CompactFlashInserted() && sdCardStore(1).commit();
        }, nullptr};
    if (!machine.insertStorage(socket, bus)) return false;
    cfEpoch = store.epoch();
    return true;
}

bool SocHpLx::CompactFlashInserted() const {
    return (!cfInPcCard || !pcCard) && machine.cardInserted(CfSocket()) &&
           cfEpoch == sdCardStore(1).epoch();
}

void SocHpLx::EjectCompactFlash() {
    if (!cfInPcCard || !pcCard) machine.ejectCard(CfSocket());
}

void SocHpLx::SetCompactFlashWriteProtect(bool locked) {
    machine.setStorageWritable(CfSocket(), !locked);
}

bool SocHpLx::PenPanel(int& left, int& top, int& right, int& bottom) const {
    left = top = 0;
    right = HpLx::Machine::screenWidth - 1;
    bottom = HpLx::Machine::screenHeight - 1;
    return true;
}

void SocHpLx::UpdateAudioSink() {
    if (audioQueue && pcmEnabled && !pcmSuspended) {
        machine.setAudioOutput(audioQueue, [](void* context, uint32_t frame) {
            audioQueuePush(static_cast<AudioQueue*>(context), frame);
        });
    } else {
        machine.setAudioOutput(nullptr, nullptr);
    }
}

bool SocHpLx::SetBattery(const BatteryPower& value) {
    battery = value;
    machine.setBattery(value);
    return true;
}

void SocHpLx::SetKey(unsigned index, bool down) {
    if (index == powerKeyIndex) machine.setPowerKey(down);
    else machine.setKey(index, down);
}

void SocHpLx::JamKey(KeyId key, uint32_t durationMsec) {
    const int index = hpKeyIndex(key);
    if (index < 0) return;
    auto& hold = keys[index];
    hold.jamRelease = std::max(hold.jamRelease, machine.ticks() + CoreHz() / 1000 *
                              std::max<uint64_t>(keyHoldMs, durationMsec));
    SetKey(index, true);
}

void SocHpLx::PumpInput() {
    const uint64_t now = machine.ticks();
    const uint64_t holdTicks = CoreHz() / 1000 * keyHoldMs;
    for (unsigned i = 0; i < keys.size(); ++i) {
        auto& hold = keys[i];
        if (!hold.jamRelease || now < hold.jamRelease) continue;
        hold.jamRelease = 0;
        SetKey(i, hold.down);
        if (!hold.down) hold.nextChange = now + holdTicks;
    }
    while (keyEventQueue->GetSize()) {
        const auto event = keyEventQueue->Peek();
        const int index = hpKeyIndex(event.key);
        if (index >= 0) {
            auto& hold = keys[index];
            if (event.keyDown != hold.down) {
                if (!hold.jamRelease && now < hold.nextChange) break;
                hold.down = event.keyDown;
                if (!hold.jamRelease) {
                    SetKey(index, hold.down);
                    hold.nextChange = now + holdTicks;
                }
            }
        }
        keyEventQueue->Pop();
    }

    while (penEventQueue->GetSize()) {
        const auto event = penEventQueue->Peek();
        if (!event.penDown && penHeld && now < penRelease) break;
        if (event.penDown && !penHeld) penRelease = now + CoreHz() / 1000 * penHoldMs;
        machine.setPen(event.penDown, event.x, event.y);
        penHeld = event.penDown;
        penEventQueue->Pop();
    }
}

frondTools::TimedInput* SocHpLx::TimedInput() {
    if (!timed) {
        timed = &machine.timedInput();
        timed->setChanged(this, [](void* context) {
            auto& soc = *static_cast<SocHpLx*>(context);
            soc.runStop = std::min(soc.runStop, std::max(soc.timed->nextCycle(), soc.machine.ticks()));
        });
    }
    return timed;
}

bool SocHpLx::TimedKey(KeyId key) const { return hpKeyIndex(key) >= 0; }

bool SocHpLx::HostMarker(uint32_t id, uint32_t value) {
    machine.hostMarker(id, value);
    return true;
}

// Straight to the board: the holds that PumpInput adds for a person's taps start at times the host decides.
void SocHpLx::DeliverTimedInput() {
    using Kind = frondTools::TimedInput::Event::Kind;
    while (const auto* event = timed->due()) {
        const uint64_t now = machine.ticks();
        if (event->kind == Kind::marker) {
            machine.hostMarker(event->id, event->value);
        } else if (event->kind == Kind::pen) {
            if (event->down && !penHeld) penRelease = now + CoreHz() / 1000 * penHoldMs;
            machine.setPen(event->down, event->x, event->y);
            penHeld = event->down;
        } else if (const int index = hpKeyIndex(KeyId(event->id)); index >= 0) {
            keys[index] = {now + CoreHz() / 1000 * keyHoldMs, 0, event->down};
            SetKey(index, event->down);
        }
    }
}

struct SocHpLx::Checkpoint {
    std::shared_ptr<const HpLx::Machine::Checkpoint> machine;
    decltype(SocHpLx::keys) keys;
    uint64_t penRelease{}, wakes{}, cfEpoch{};
    bool penHeld{}, penDown{}, cfInPcCard{};
    BatteryPower battery{};
    std::shared_ptr<const CardSnapshot> card;  // With a card in
};

bool SocHpLx::HostAttached() const { return pcCard || (serial && serial->context) || (infrared && infrared->hooks.read); }

std::shared_ptr<const void> SocHpLx::TakeCheckpoint(std::string& why) {
    if (HostAttached()) why = "Disconnect the serial port, infrared and the PC Card first.";
    else if (keyEventQueue->GetSize() || penEventQueue->GetSize() ||
             std::any_of(keys.begin(), keys.end(), [](const auto& key) { return key.jamRelease != 0; }))
        why = "The guest hasn't taken the last pen or key event yet. Try again.";
    if (!why.empty()) return nullptr;
    auto saved = std::make_shared<Checkpoint>();
    if (!(saved->machine = machine.checkpoint(why))) {
        why = "No checkpoint: " + why + '.';
        return nullptr;
    }
    saved->keys = keys;
    saved->penRelease = penRelease;
    saved->wakes = wakes;
    saved->penHeld = penHeld;
    saved->penDown = penDown;
    saved->battery = battery;
    saved->cfInPcCard = cfInPcCard;
    if (CompactFlashInserted()) {
        saved->cfEpoch = cfEpoch;
        saved->card = sdCardStore(1).snapshot();
        if (!saved->card) {
            why = "The card can't be kept.";
            return nullptr;
        }
    }
    return saved;
}

bool SocHpLx::RestoreCheckpoint(const void* from, bool keepCard, std::string& why) {
    const auto& saved = *static_cast<const Checkpoint*>(from);
    auto& store = sdCardStore(1);
    if (HostAttached()) why = "Disconnect the serial port, infrared and the PC Card first.";
    else if (!saved.card && CompactFlashInserted()) why = "The checkpoint has no card. Eject this one first.";
    else if (saved.card && (!CompactFlashInserted() || saved.cfEpoch != store.epoch())) why = "The checkpoint's card was replaced.";
    else if (saved.card && !keepCard && !store.restore(saved.card)) why = "The card can't go back to the checkpoint.";
    if (!why.empty()) return false;
    if (saved.card && !keepCard) {
        // A save since the checkpoint may hold other bytes, so the next one copies the card whole.
        store.markStale();
        store.setDirty(true);
    }
    if (!machine.restore(*saved.machine, why)) return false;
    keyEventQueue->Clear();
    penEventQueue->Clear();
    keys = saved.keys;
    penRelease = saved.penRelease;
    wakes = saved.wakes;
    penHeld = saved.penHeld;
    penDown = saved.penDown;
    battery = saved.battery;
    cfInPcCard = saved.cfInPcCard;
    if (saved.card) cfEpoch = saved.cfEpoch;
    if (debugger) debugger->restored();
    if (audioQueue) audioQueueClear(audioQueue);
    UpdateAudioSink();
    ResetPendingFrame();
    SetFramebufferDirty();
    return true;
}

uint64_t SocHpLx::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (debugger && Halted()) debugger->halted(StopText());
    if (Halted() || !maxCycles || !cyclesPerSecond) return maxCycles;
    const uint64_t hz = CoreHz();
    const uint64_t start = machine.ticks();
    const auto requested = (__uint128_t(maxCycles) * hz + cyclesPerSecond - 1) / cyclesPerSecond;
    const auto deadline = std::chrono::steady_clock::now() + hostSlice;
    do {
        const bool wasSleeping = PowerSleeping();
        PumpInput();
        if (pcCard && !wasSleeping) pcCard->Poll(GetTime());
        const auto sliceEnd = std::min<__uint128_t>(requested, machine.ticks() - start + hz / 1000);
        do {
            if (timed) DeliverTimedInput();
            auto* const jobs = machine.guestJobs();
            if (jobs) jobs->service();
            auto stop = sliceEnd;
            if (serial && serial->read) {
                serial->Pump(machine.ticks());
                stop = std::min<__uint128_t>(stop, serial->nextReceive - start);
            }
            if (infrared && infrared->hooks.read) {
                infrared->Pump(machine.ticks());
                stop = std::min<__uint128_t>(stop, infrared->nextReceive - start);
            }
            runStop = start + uint64_t(stop);
            if (timed) runStop = std::min(runStop, timed->nextCycle());
            if (jobs) runStop = std::min(runStop, jobs->nextCycle(hz));
            do {
                const auto budget = runStop - machine.ticks();
                const auto result = debugger ? debugger->step(budget) : machine.step(budget, true);
                if (result == Sh7707::Soc::Step::busFault) {
                    machine.flushClocks();
                    if (debugger) debugger->halted(StopText());
                    return maxCycles;
                }
            } while (machine.ticks() < runStop);
        } while (machine.ticks() - start < sliceEnd);
        machine.flushClocks();
        if (wasSleeping && !PowerSleeping()) ++wakes;
        // The host takes the screen before the guest goes on and ends the program.
        if (auto* const jobs = machine.guestJobs(); jobs && jobs->screenWanted()) break;
        if (!emulatedTime && (HostInputPending() || std::chrono::steady_clock::now() >= deadline)) break;
    } while (machine.ticks() - start < requested);
    return uint64_t(std::min<__uint128_t>(maxCycles,
        (__uint128_t(machine.ticks() - start) * cyclesPerSecond + hz - 1) / hz));
}

uint32_t* SocHpLx::GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) {
    constexpr unsigned width = HpLx::Machine::screenWidth, height = HpLx::Machine::screenHeight;
    const bool visible = machine.screen(grey);
    const bool backlight = machine.backlightOn();
    for (unsigned y = 0; y < height; ++y) {
        bool changed = framebufferDirty;
        for (unsigned x = 0; x < width; ++x) {
            const size_t index = y * width + x;
            const uint32_t pixel = visible ? HpLx::Machine::panelPixel(grey[index], backlight) : 0xff000000u;
            changed |= pixel != pixels[index];
            pixels[index] = pixel;
        }
        if (changed) {
            dirtyFirst = std::min(dirtyFirst, y);
            dirtyLast = std::max(dirtyLast, y);
        }
    }
    ClearFramebufferDirty();
    if (dirtyFirst == UINT32_MAX) return nullptr;
    firstDirtyLine = dirtyFirst;
    lastDirtyLine = dirtyLast;
    return pixels.data();
}

void SocHpLx::ResetPendingFrame() {
    dirtyFirst = UINT32_MAX;
    dirtyLast = 0;
}
