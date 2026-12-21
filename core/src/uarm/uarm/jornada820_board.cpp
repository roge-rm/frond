#include "jornada820_board.h"

#include "jornada820_image.h"
#include "machine_state_archive.h"
#include "ucb1200_audio.h"

#include <algorithm>

namespace {
constexpr uint32_t boardId = 0x3032384a;
constexpr unsigned keyboardReadyPin = 0, companionPin = 14, lcdPowerPin = 23;
constexpr std::array<uint8_t, 3> keyboardInit{0x1b, 0xa0, 0x7b};
constexpr std::array<uint8_t, 3> keyboardInitAck{0x80, 0xa1, 0x21};
constexpr uint32_t cardAbsent = 0x3ffc;
constexpr unsigned audioControlA = 7, audioControlB = 8;
constexpr uint16_t speakerOff = 1u << 3, microphoneOn = 1u << 4;
constexpr uint8_t acNotPresent = 1u << 5;
constexpr uint32_t usbOhciInterrupt = 1u << (52 - 32), usbPortResume = 1u << (63 - 32);
constexpr uint32_t usbClock = 1, usbPhyPower = 4;
constexpr uint32_t usbStateTag = 0x31485355;
constexpr uint32_t vgaStateTag = 0x31414756;
constexpr uint32_t vgaPower = 1u << 1, vgaInterrupt = 1u << (Sa1101Vga::interrupt - 32);
constexpr uint32_t dramBankZero = 0xc0000000, stockSnoopAddressing = 0x88000000;
constexpr uint32_t trackpadTransmit = 1u << (42 - 32), trackpadReceive = 1u << (43 - 32);

template <typename T>
bool reg(bool write, uint32_t& value, T& storage, uint32_t mask) {
    if (write) storage = value & mask;
    else value = storage;
    return true;
}
}

std::unique_ptr<Sa1110WinCeMachine> Jornada820Board::create(std::vector<uint8_t> image, std::string& error) {
    std::vector<uint8_t> flash;
    const auto status = jornada820Image::Inspect(image.data(), image.size(), &flash);
    if (status != jornada820Image::Status::accepted) {
        error = jornada820Image::Error(status);
        return nullptr;
    }

    Sa1110WinCeMachine::Config config;
    config.jornadaSerial = true;
    config.banks[0].bytes = 16u << 20;
    config.cpuid = 0x4401a119;  // SA-1100 E stepping.
    config.boardId = boardId;
    config.sa1110 = false;
    return Sa1110WinCeMachine::create(config, std::move(flash), std::make_unique<Jornada820Board>(), error);
}

void Jornada820Board::bindMachine(Sa1110WinCeMachine& core) {
    machine = &core;
    usbHost = std::make_shared<Pxa270Ohci>(Pxa270Ohci::ExternalDma{
        [&core](uint32_t address, unsigned size) { return core.dmaRamRange(address, size); },
        [&core](uint32_t address, void* data, unsigned size, bool write) {
            return core.dmaRamAccess(address, data, size, write);
        },
    }, [this](bool asserted) { setUsbInterrupt(asserted); }, [&core] { core.kickPeripheral(); });
    cards.setClock(&core, [](void* context) {
        return static_cast<Sa1110WinCeMachine*>(context)->nanoseconds();
    });
}

void Jornada820Board::reset(Sa11x0& s, Sa11x0::Reset cause) {
    audioOutput.reset();
    if (cause == Sa11x0::Reset::sleep) {
        batteryTelemetry.reset();
        return;
    }
    const auto power = battery;
    auto media = std::move(cards);
    auto output = std::move(audioOutput);
    const auto* source = audioSource;
    auto usb = std::move(usbHost);
    auto* core = machine;
    *this = Jornada820Board{};
    machine = core;
    usbHost = std::move(usb);
    soc = &s;
    battery = power;
    cards = std::move(media);
    audioOutput = std::move(output);
    audioSource = source;
    codec[audioControlA] = 6;
    soc->setGpio(companionPin, false, false);
    soc->setGpio(keyboardReadyPin, true, false);
    soc->mcpCodec = [this](unsigned index, bool write, uint16_t value) { return codecAccess(index, write, value); };
    soc->mcpAudioTransfer = [this](uint16_t sample, bool play, bool record, uint32_t clock, uint32_t divide) {
        return audioTransfer(sample, play, record, clock, divide);
    };
    if (cards.active()) refreshCards(false);
    if (usbHost) {
        refreshUsbBus();
        usbHost->ResetController();
    }
}

AudioInputDemand Jornada820Board::audioInputDemand() const {
    if (!soc) return {};
    const auto& audio = soc->mcpAudioPort();
    const bool ready = !soc->sleeping() && audio.recording() && (codec[0] & microphoneOn) &&
                       !(codec[audioControlB] & ucb1200Audio::loop);
    return {ready, false, AudioInputRoute::internalMic, audio.rateNumerator(), audio.rateDenominator()};
}

uint16_t Jornada820Board::audioTransfer(uint16_t sample, bool play, bool record, uint32_t clock, uint32_t divide) {
    auto& control = codec[audioControlB];
    const auto pcm = ucb1200Audio::playback(sample, control);
    if (play) {
        const int16_t mono = (codec[0] & speakerOff) ? 0 : pcm;
        audioOutput.sample(jornadaAudio::stereo(mono, mono), clock, divide);
    }
    if (!record) return 0;
    const int16_t input = control & ucb1200Audio::loop ? pcm : microphoneSample();
    return ucb1200Audio::record(input, codec[audioControlA], control);
}

uint16_t Jornada820Board::codecAccess(unsigned index, bool write, uint16_t value) {
    constexpr unsigned adcControl = 10, adcData = 11;
    constexpr uint16_t adcEnable = 0x8000, adcSync = 1, adcStart = 0x0080, adcValid = 0x8000;
    if (index == 12) return 0x1004;
    if (index == adcData) {
        // Unsynchronised conversions finish within two MCP frames. AD0 senses the backup cells.
        if (!write && (codec[adcControl] & (adcEnable | adcStart | adcSync)) == (adcEnable | adcStart)) {
            constexpr unsigned backupBattery = 0x300;
            const unsigned input = (codec[adcControl] >> 2) & 7;
            const unsigned sample = input == 4 ? backupBattery : 0;
            codec[adcData] = adcValid | (sample << 5);
        }
        return codec[adcData];
    }
    if (write) {
        if (index == adcControl && (value & adcStart) && !(codec[adcControl] & adcStart))
            codec[adcData] &= ~adcValid;
        if (index == audioControlA) value &= ucb1200Audio::controlAMask;
        if (index == audioControlB) {
            if (!(value & ucb1200Audio::output)) audioOutput.reset();
            value = ucb1200Audio::writeControlB(codec[index], value);
        }
        codec[index] = value;
    }
    return codec[index];
}

void Jornada820Board::updateCompanionIrq(bool acknowledge) {
    const bool active = (pending[0] & enables[0]) || (pending[1] & enables[1]);
    if (acknowledge && companionIrq && active) soc->setGpio(companionPin, false);
    companionIrq = active;
    soc->setGpio(companionPin, active);
}

bool Jornada820Board::companionAccess(uint32_t offset, unsigned width, bool write, uint32_t& value) {
    // The boot ROM checks the parallel data pins for board timings and HPIrDA uses them to select the SIR route.
    if (offset == 0x083800 && !write && (width == 1 || width == 4)) {
        value = 0;
        return true;
    }
    if (offset >= 0x1a0000 && offset <= 0x1a1000)
        return trackpadAccess(offset - 0x1a0000, write, value);
    if (width != 4) return false;
    if (offset >= 0x180000 && offset < 0x1a0000)
        return usbAccess(offset - 0x180000, write, value);

    if (offset >= Sa1101Vga::companionOffset && offset < Sa1101Vga::companionOffset + Sa1101Vga::paletteEnd) {
        if (!vga.access(offset - Sa1101Vga::companionOffset, width, write, value)) return false;
        if (write) refreshVgaInterrupt();
        return true;
    }
    const unsigned group = (offset >> 10) & 1;
    switch (offset) {
        case 0x000000:
            reg(write, value, skcr, 0x7f);
            if (write) refreshVgaInterrupt();
            return true;
        case 0x000400:
            reg(write, value, skpcr, 0x7f);
            if (write) {
                refreshUsbBus();
                refreshVgaInterrupt();
            }
            return true;
        case 0x040000:
            reg(write, value, skcdr, UINT32_MAX);
            if (write) refreshVgaInterrupt();
            return true;
        case 0x060000: return reg(write, value, dac1, UINT32_MAX);
        case 0x060400: return reg(write, value, dac2, UINT32_MAX);
        case 0x100000: return reg(write, value, videoMemoryControl, ~4u);
        case 0x120000: return reg(write, value, videoFifoControl, 0x7f);
        case 0x120400:
            if (write) return false;
            value = 0x80; // Frame-level snoop keeps the update FIFO empty.
            return true;
        case 0x140000: return reg(write, value, smcr, UINT32_MAX);
        case 0x140400: return reg(write, value, snpr, UINT32_MAX);
        case 0x162000: case 0x162400:
            reg(write, value, enables[group], UINT32_MAX);
            if (write) updateCompanionIrq(false);
            return true;
        case 0x163000: case 0x163400:
            return reg(write, value, polarity[group], UINT32_MAX);
        case 0x165000: return reg(write, value, interruptTestSelect, 3);
        case 0x166000: case 0x166400:
            if (!write) value = pending[group];
            else {
                const bool acknowledge = (pending[group] & enables[group] & value) != 0;
                pending[group] &= ~value;
                if (acknowledge) updateCompanionIrq(true);
            }
            return true;
        case 0x167000: case 0x167400:
            if (!write) return false;
            pending[group] |= value;
            updateCompanionIrq(false);
            return true;
        case 0x1c0000: return reg(write, value, keypadX, 0xff);
        case 0x1c0400: return reg(write, value, keypadY, 0xffff);
        case 0x1e0000:
            reg(write, value, pccr, 0xfff);
            if (write && cards.active()) refreshCards();
            return true;
        case 0x1e0400: return reg(write, value, pcssr, 0x3ff);
        case 0x1e0800:
            if (write) return false;
            value = cardStatus();
            return true;
        case 0x300000: case 0x300400:
            if (write) {
                gpioOut[group] = value & (group ? 0x7f : 0xff);
                if (group) refreshUsbBus();
            } else {
                // hplib reads the active-low AC-present signal on companion port B.
                const unsigned inputs = group && !battery.ExternalPower() ? acNotPresent : 0;
                value = (gpioOut[group] & ~gpioDir[group]) | (inputs & gpioDir[group]);
            }
            return true;
        case 0x300800: case 0x300c00: return reg(write, value, gpioDir[group], group ? 0x7f : 0xff);
        case 0x301000: case 0x301400: return reg(write, value, gpioSleep[group], group ? 0x7f : 0xff);
        default: return false;
    }
}

bool Jornada820Board::usbAccess(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x11800:
            if (write) return false;
            value = usbReset ? 0 : (usbInterrupt ? 0x400 : 0x600);
            return true;
        case 0x11c00:
            reg(write, value, usbReset, 7);
            if (write) {
                refreshUsbBus();
                if ((usbReset & 2) && usbHost) usbHost->ResetController();
            }
            return true;
        case 0x11400:
            return reg(write, value, usbTest, 0xfff);
        default:
            break;
    }
    const unsigned index = offset >> 10;
    return usbHost && !(offset & 0x3ff) && usbHost->AccessRegister(index, write, value);
}

void Jornada820Board::refreshUsbBus() {
    if (usbHost)
        usbHost->SetBus((skpcr & usbClock) && !usbReset && !soc->sleeping(),
                       gpioOut[1] & usbPhyPower, machine->nanoseconds());
}

void Jornada820Board::setUsbInterrupt(bool asserted) {
    if (usbInterrupt == asserted) return;
    usbInterrupt = asserted;
    if (asserted == bool(polarity[1] & usbOhciInterrupt)) {
        pending[1] |= usbOhciInterrupt;
        updateCompanionIrq(false);
    }
}

bool Jornada820Board::attachUsbMouse(bool attached) {
    if (!usbHost) return false;
    if (usbHost->Attached() == attached) return true;
    if (attached) {
        if (!usbHost->AttachAccessory(Pxa270Ohci::Accessory::mouse)) return false;
    } else usbHost->Eject();
    // The physical port can wake the companion even while the OHCI clock is off.
    pending[1] |= usbPortResume;
    updateCompanionIrq(false);
    machine->kickPeripheral();
    return true;
}

bool Jornada820Board::moveUsbMouse(int dx, int dy, unsigned buttons) {
    return usbHost && buttons <= 7 && usbHost->Mouse(buttons, std::clamp(dx, -127, 127), std::clamp(dy, -127, 127));
}

std::string Jornada820Board::usbMouseStatus() const {
    return usbHost ? usbHost->Diagnostics() : "off";
}

void Jornada820Board::stateReplaced() {
    refreshUsbBus();
    if (usbHost) usbHost->MediaStateReplaced();
    if (cards.takeCompactFlashRemoval()) refreshCards();
}

uint32_t Jornada820Board::vgaClock() const {
    if (!soc || soc->sleeping() || (skcr & 4)) return 0;
    return Sa1101Vga::pixelClock(skpcr, skcdr);
}

void Jornada820Board::refreshVgaInterrupt() {
    const bool asserted = vga.irq(vgaClock());
    if (vgaIrq == asserted) return;
    vgaIrq = asserted;
    if (asserted != bool(polarity[1] & vgaInterrupt)) {
        pending[1] |= vgaInterrupt;
        updateCompanionIrq(false);
    }
}

void Jornada820Board::advance(uint64_t ns, Sa11x0& pins) {
    vga.advance(ns, vgaClock());
    refreshVgaInterrupt();
    batteryTelemetry.advance(ns, pins, battery);
    if (cards.advance(ns)) refreshCards();
    if (usbHost) {
        refreshUsbBus();
        if (usbHost->Wake() <= machine->nanoseconds()) usbHost->Tick(machine->nanoseconds());
    }
}

uint64_t Jornada820Board::nsToEvent() const {
    uint64_t remaining = std::min(soc ? batteryTelemetry.nsToEvent(*soc) : UINT64_MAX, cards.nsToEvent());
    remaining = std::min(remaining, vga.nsToEvent(vgaClock()));
    if (usbHost && !soc->sleeping()) {
        const uint64_t wake = usbHost->Wake();
        const uint64_t now = machine->nanoseconds();
        if (wake != UINT64_MAX) remaining = std::min(remaining, wake > now ? wake - now : 0);
    }
    return remaining;
}

bool Jornada820Board::lcdPowered() const {
    return soc && soc->gpioLevel(lcdPowerPin);
}

unsigned Jornada820Board::backlightLevel() const {
    // HP settings uses DAC2, from 0x5f for full brightness to 0xeb for off.
    if (!lcdPowered() || soc->sleeping()) return 0;
    return (0xeb - std::clamp(int(dac2 & 0xff), 0x5f, 0xeb)) * 255 / (0xeb - 0x5f);
}

int Jornada820Board::panelContrast() const {
    // DAC1 has the stock driver's contrast range. Zero is the reset value.
    return dac1 ? 0x90 - std::clamp(int(dac1 & 0xff), 0x4c, 0xd4) : 0;
}

bool Jornada820Board::vgaFrame(Sa11x0::Frame& frame) const {
    if (!machine || !(gpioOut[1] & vgaPower)) return false;
    return vga.frame(vgaClock(), {}, [this](uint32_t offset, void* pixels, size_t bytes) {
        // HP Show mirrors the bank-zero LCD pixels through the dedicated snoop aperture.
        if ((snpr & 0xff800000) != stockSnoopAddressing) return false;
        const uint32_t start = (snpr & 0xfff) * 1024;
        const uint32_t size = ((snpr >> 12) & 0x7ff) * 1024;
        return offset >= start && uint64_t(offset) + bytes <= start + size &&
               machine->dmaRamAccess(dramBankZero + offset, pixels, bytes, false);
    }, frame);
}

void Jornada820Board::setBattery(const BatteryPower& value) {
    battery = value;
}

bool Jornada820Board::setKey(uint8_t scan, bool down) {
    if (!soc || scan >= heldKeys.size()) return false;
    if (heldKeys[scan] == down) return true;
    if (!down && soc->sleeping()) {
        heldKeys.reset(scan);
        return true;
    }
    if (keyEvents.size() == inputQueueLimit) return false;
    heldKeys[scan] = down;
    keyEvents.push_back(scan | (down ? 0x80 : 0));
    if (soc->sleeping()) soc->setGpio(keyboardReadyPin, true);
    soc->setGpio(keyboardReadyPin, false);
    return true;
}

bool Jornada820Board::movePointer(int dx, int dy, bool left, bool right) {
    if (!soc || !trackpadReporting || trackpadRemote || !(trackpadControl & 8)) return false;
    const uint8_t buttons = (left ? 1 : 0) | (right ? 2 : 0);
    if (!dx && !dy && buttons == pointerButtons) return true;

    // Host motion can be coalesced before it reaches the board. Queue the whole
    // motion or leave it for the caller to retry.
    const auto distance = std::max({int64_t(dx), -int64_t(dx), int64_t(dy), -int64_t(dy)});
    const auto packets = std::max<int64_t>(1, (distance + 126) / 127);
    if (packets > int64_t((inputQueueLimit - pointerBytes.size()) / 3)) return false;
    pointerButtons = buttons;
    for (int64_t i = 0; i < packets; ++i) {
        const int x = std::clamp(dx, -127, 127), y = std::clamp(dy, -127, 127);
        pointerBytes.push_back(8 | buttons | (x < 0 ? 0x10 : 0) | (y > 0 ? 0x20 : 0));
        pointerBytes.push_back(uint8_t(x));
        pointerBytes.push_back(uint8_t(-y));
        dx -= x;
        dy -= y;
    }
    pending[1] |= trackpadReceive;
    updateCompanionIrq(false);
    return true;
}

void Jornada820Board::trackpadCommand(uint8_t command) {
    trackpadReplyOffset = 0;
    trackpadReplySize = 1;
    trackpadReply[0] = 0xfa;
    if (trackpadParameter) {
        trackpadParameter = 0;
    } else {
        switch (command) {
            case 0xff:
                trackpadReporting = trackpadRemote = false;
                pointerBytes.clear();
                pointerButtons = 0;
                trackpadReply[1] = 0xaa;
                trackpadReply[2] = 0;
                trackpadReplySize = 3;
                break;
            case 0xf2:
                trackpadReply[1] = 0;
                trackpadReplySize = 2;
                break;
            case 0xe8: case 0xf3:
                trackpadParameter = command;
                break;
            case 0xea:
                trackpadRemote = false;
                break;
            case 0xf0:
                trackpadRemote = true;
                pointerBytes.clear();
                break;
            case 0xf4:
                trackpadReporting = true;
                break;
            case 0xf6:
                trackpadRemote = false;
                [[fallthrough]];
            case 0xf5:
                trackpadReporting = false;
                pointerBytes.clear();
                break;
            case 0xe6: case 0xe7:
                break;
            case 0xfe:
                trackpadReply[0] = trackpadLastReply;
                break;
            default:
                trackpadReply[0] = 0xfe;
                break;
        }
    }
    pending[1] |= trackpadTransmit | trackpadReceive;
    updateCompanionIrq(false);
}

bool Jornada820Board::trackpadAccess(uint32_t offset, bool write, uint32_t& value) {
    constexpr uint32_t enable = 8;
    const bool enabled = trackpadControl & enable;
    switch (offset) {
        case 0:
            reg(write, value, trackpadControl, 0xb);
            if (write && !(trackpadControl & enable)) {
                trackpadReplyOffset = trackpadReplySize = 0;
                pointerBytes.clear();
            }
            return true;
        case 0x400:
            if (write) return true;
            value = (~trackpadControl & 3) | (enabled ? 0x88 : 0);
            if (trackpadReplyOffset < trackpadReplySize || !pointerBytes.empty()) {
                const uint8_t data = trackpadReplyOffset < trackpadReplySize
                                         ? trackpadReply[trackpadReplyOffset] : pointerBytes.front();
                value |= 0x20 | ((__builtin_parity(data) ^ 1) << 2);
            }
            return true;
        case 0x800:
            if (write) {
                if (enabled) trackpadCommand(value);
            } else {
                value = 0;
                if (trackpadReplyOffset < trackpadReplySize) {
                    value = trackpadLastReply = trackpadReply[trackpadReplyOffset++];
                } else if (!pointerBytes.empty()) {
                    value = trackpadLastReply = pointerBytes.front();
                    pointerBytes.pop_front();
                }
                if (trackpadReplyOffset < trackpadReplySize || !pointerBytes.empty()) {
                    pending[1] |= trackpadReceive;
                    updateCompanionIrq(false);
                }
            }
            return true;
        case 0xc00: return reg(write, value, trackpadDiv, 0xf);
        case 0x1000: return reg(write, value, trackpadPrecount, 0xff);
        default: return false;
    }
}

bool Jornada820Board::staticAccess(unsigned chip, uint32_t offset, uint16_t, unsigned width, bool write,
                                   uint32_t& value) {
    if (chip == 2 && offset == 0x02000400 && width == 4) return reg(write, value, post, UINT32_MAX);
    // The boot probe can time out if the optional CS2 peripheral never responds.
    if (chip == 2 && offset == 0x02000014 && width == 1 && !write) {
        value = 0xff;
        return true;
    }
    // The stock modem driver checks two ID pairs on the unmodelled chip.
    if (chip == 3 && width == 1 && !write &&
        (offset == 0x02000068 || offset == 0x0200006c || offset == 0x02000070 || offset == 0x02000074)) {
        value = 0xff;
        return true;
    }
    if (chip == 3) return companionAccess(offset, width, write, value);
    return false;
}

bool Jornada820Board::socAccess(uint32_t address, unsigned width, bool write, uint32_t& value) {
    if (width != 4) return false;
    // The startup delay's floating-point helper uses this RAM VA before the MMU is on.
    // The physical address lies in the unused peripheral aperture.
    if (address == 0x88081220) {
        if (!write) value = 0;
        return true;
    }
    // The ROM reads the write-only GPSR and GPCR before writing them.
    if (write || (address != 0x90040008 && address != 0x9004000c)) return false;
    value = 0;
    return true;
}

bool Jornada820Board::cardAccess(unsigned socket, Sa11x0::CardSpace space, uint32_t offset,
                                 unsigned width, bool write, uint32_t& value) {
    if (socket >= JornadaCards::socketCount) return false;
    if (!(pccr & (1u << (10 + socket)))) {
        if (!write) value = UINT32_MAX;
        return true;
    }
    const bool accepted = cards.access(socket, space, offset, width, write, value);
    if (cards.active()) refreshCards();
    return accepted;
}

bool Jornada820Board::insertCard(unsigned socket, SdCardStore& store, bool writeProtected) {
    if (!soc || !cards.insertStorage(socket, store, writeProtected)) return false;
    refreshCards();
    return true;
}

bool Jornada820Board::insertPcCard(JornadaCards::Type type) {
    if (!soc || !cards.insertIo(type)) return false;
    refreshCards();
    return true;
}

void Jornada820Board::ejectCard(unsigned socket) {
    if (cards.type(socket) == JornadaCards::Type::empty) return;
    cards.eject(socket);
    refreshCards();
}

uint32_t Jornada820Board::cardStatus() const {
    uint32_t status = cardAbsent;
    for (unsigned i = 0; i < JornadaCards::socketCount; ++i) {
        const auto* slot = cards.socket(i);
        if (!slot || slot->type() == JornadaCards::Type::empty) continue;
        status &= ~(1u << (2 + i));
        if (slot->readyPin()) status |= 1u << i;
        if (slot->type() == JornadaCards::Type::storage) status &= ~(1u << (4 + 2 * i));
        if (!slot->writeProtected()) status &= ~(1u << (8 + i));
    }
    return status;
}

uint32_t Jornada820Board::cardInterruptLevels() const {
    const auto status = cardStatus();
    return ((status & 0xf) << 25) | ((status & 0x400) << 19) | ((status & 0x1000) << 18);
}

void Jornada820Board::refreshCards(bool detectEdge) {
    for (unsigned i = 0; i < JornadaCards::socketCount; ++i) {
        auto* slot = cards.socket(i);
        if (!slot) continue;
        const bool powered = pccr & (4u << (4 * i));
        slot->setPins(powered, pccr & (1u << (8 + i)));
    }
    const auto levels = cardInterruptLevels();
    if (detectEdge && !(interruptTestSelect & 1)) {
        const uint32_t edges = (levels ^ cardIrqLevels) & (levels ^ polarity[1]);
        if (edges) {
            pending[1] |= edges;
            updateCompanionIrq(false);
        }
    }
    cardIrqLevels = levels;
}

uint16_t Jornada820Board::sspTransfer(uint16_t value, uint64_t) {
    if (keyboardReplyOffset < keyboardInitAck.size() && value == 0) {
        const uint8_t reply = keyboardInitAck[keyboardReplyOffset++];
        if (keyboardReplyOffset == keyboardInitAck.size()) soc->setGpio(keyboardReadyPin, keyEvents.empty());
        return uint16_t(reply) * 0x101;
    }
    if (value == 0 && !keyEvents.empty()) {
        // The keyboard sends presses with bit 7 clear.
        const uint8_t event = keyEvents.front() ^ 0x80;
        keyEvents.pop_front();
        soc->setGpio(keyboardReadyPin, true);
        if (!keyEvents.empty()) soc->setGpio(keyboardReadyPin, false);
        return uint16_t(event) * 0x101;
    }
    const uint8_t byte = value;
    if (byte != keyboardInit[keyboardCommandBytes]) {
        keyboardCommandBytes = byte == keyboardInit[0] ? 1 : 0;
    } else if (++keyboardCommandBytes == keyboardInit.size()) {
        keyboardCommandBytes = keyboardReplyOffset = 0;
        soc->setGpio(keyboardReadyPin, false);
    }
    return 0xffff;
}

void Jornada820Board::save(StateWriter& a) const {
    auto saved = *this;
    Pxa270Ohci::ControllerState controller;
    if (usbHost) {
        controller = usbHost->CaptureControllerState();
        std::copy_n(controller.registers.begin(), saved.usbRegs.size(), saved.usbRegs.begin());
    }
    a.Do32(saved.post).Do32(saved.skcr).Do32(saved.skpcr).Do32(saved.skcdr).Do32(saved.smcr).Do32(saved.snpr)
     .Do32(saved.dac1).Do32(saved.dac2).Do32(saved.pccr).Do32(saved.pcssr).DoBool(saved.companionIrq);
    a.DoBuffer32(saved.enables.data(), 2).DoBuffer32(saved.polarity.data(), 2).DoBuffer32(saved.pending.data(), 2);
    for (auto* gpio : {&saved.gpioOut, &saved.gpioDir, &saved.gpioSleep}) a.DoBuffer(gpio->data(), 2);
    for (auto& value : saved.codec) a.Do16(value);
    a.Do8(saved.trackpadControl).Do8(saved.trackpadDiv).Do8(saved.trackpadPrecount).Do8(saved.trackpadParameter)
     .Do8(saved.trackpadReplyOffset).Do8(saved.trackpadReplySize).Do8(saved.trackpadLastReply);
    a.DoBuffer(saved.trackpadReply.data(), saved.trackpadReply.size());
    a.Do8(saved.keyboardCommandBytes).Do8(saved.keyboardReplyOffset);
    a.Do8(saved.interruptTestSelect).Do32(saved.videoMemoryControl);
    a.Do16(saved.keypadX).Do16(saved.keypadY);
    a.Do32(saved.usbReset).Do32(saved.usbTest).DoBuffer32(saved.usbRegs.data(), saved.usbRegs.size());
    for (const auto* queue : {&keyEvents, &pointerBytes}) {
        auto bytes = std::vector<uint8_t>(queue->begin(), queue->end());
        a.DoVector(bytes, inputQueueLimit);
    }
    for (unsigned n = 0; n < heldKeys.size(); ++n) {
        bool down = heldKeys[n];
        a.DoBool(down);
    }
    a.DoBool(saved.trackpadReporting).DoBool(saved.trackpadRemote).Do8(saved.pointerButtons);
    saved.batteryTelemetry.state(a);
    if (usbHost) {
        uint32_t tag = usbStateTag;
        a.Do32(tag).Do64(controller.nextFrame).Do64(controller.portResetAt).Do64(controller.doneAt);
        a.DoBool(saved.usbInterrupt);
    }
    uint32_t tag = vgaStateTag;
    a.Do32(tag).Do32(saved.videoFifoControl).DoBool(saved.vgaIrq);
    saved.vga.state(a);
    cards.save(a);
}

bool Jornada820Board::load(StateReader& a) {
    Jornada820Board next;
    next.battery = battery;
    next.soc = soc;
    next.cards = cards;
    a.Do32(next.post).Do32(next.skcr).Do32(next.skpcr).Do32(next.skcdr).Do32(next.smcr).Do32(next.snpr)
     .Do32(next.dac1).Do32(next.dac2).Do32(next.pccr).Do32(next.pcssr).DoBool(next.companionIrq);
    a.DoBuffer32(next.enables.data(), 2).DoBuffer32(next.polarity.data(), 2).DoBuffer32(next.pending.data(), 2);
    for (auto* gpio : {&next.gpioOut, &next.gpioDir, &next.gpioSleep}) a.DoBuffer(gpio->data(), 2);
    for (auto& value : next.codec) a.Do16(value);
    a.Do8(next.trackpadControl).Do8(next.trackpadDiv).Do8(next.trackpadPrecount).Do8(next.trackpadParameter)
     .Do8(next.trackpadReplyOffset).Do8(next.trackpadReplySize).Do8(next.trackpadLastReply);
    a.DoBuffer(next.trackpadReply.data(), next.trackpadReply.size());
    a.Do8(next.keyboardCommandBytes).Do8(next.keyboardReplyOffset);
    a.Do8(next.interruptTestSelect).Do32(next.videoMemoryControl);
    a.Do16(next.keypadX).Do16(next.keypadY);
    a.Do32(next.usbReset).Do32(next.usbTest).DoBuffer32(next.usbRegs.data(), next.usbRegs.size());
    if (!a.complete()) {
        for (auto* queue : {&next.keyEvents, &next.pointerBytes}) {
            std::vector<uint8_t> bytes;
            a.DoVector(bytes, inputQueueLimit);
            queue->assign(bytes.begin(), bytes.end());
        }
        for (unsigned n = 0; n < next.heldKeys.size(); ++n) {
            bool down = false;
            a.DoBool(down);
            next.heldKeys[n] = down;
        }
        a.DoBool(next.trackpadReporting).DoBool(next.trackpadRemote).Do8(next.pointerButtons);
    }
    if (!a.complete()) next.batteryTelemetry.state(a);
    Pxa270Ohci::ControllerState controller;
    std::copy(next.usbRegs.begin(), next.usbRegs.end(), controller.registers.begin());
    if (!a.complete()) {
        auto peek = a;
        uint32_t tag = 0;
        peek.Do32(tag);
        if (tag == usbStateTag) {
            a = peek;
            a.Do64(controller.nextFrame).Do64(controller.portResetAt).Do64(controller.doneAt);
            a.DoBool(next.usbInterrupt);
        }
    }
    if (!a.complete()) {
        auto peek = a;
        uint32_t tag = 0;
        peek.Do32(tag);
        if (tag == vgaStateTag) {
            a = peek;
            a.Do32(next.videoFifoControl).DoBool(next.vgaIrq);
            next.vga.state(a);
            if (!a.ok() || next.videoFifoControl > 0x7f) return false;
        }
    }
    if (!next.cards.load(a) || next.pointerButtons > 3 || next.keyboardCommandBytes >= keyboardInit.size() ||
        next.keyboardReplyOffset > keyboardInitAck.size() || next.trackpadReplySize > next.trackpadReply.size() ||
        next.trackpadReplyOffset > next.trackpadReplySize) return false;
    if (usbHost && !usbHost->RestoreControllerState(controller)) return false;
    next.usbHost = usbHost;
    next.machine = machine;
    next.cardIrqLevels = next.cardInterruptLevels();
    // The saved card was present. Let its active-low detect line rise after loading.
    if (next.cards.compactFlashRemovedOnLoad()) next.cardIrqLevels &= ~(1u << 28);
    next.audioOutput = std::move(audioOutput);
    next.audioOutput.reset();
    next.audioSource = audioSource;
    *this = std::move(next);
    return true;
}
