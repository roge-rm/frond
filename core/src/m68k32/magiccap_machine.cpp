#include "magiccap_machine.h"

#include <algorithm>
#include <random>
#include <stdexcept>
#include <utility>

#include "machine_state_archive.h"
#include "sync/Sha256.h"

namespace MagicCap {
namespace {

constexpr uint32_t cardBase = 0x04000000;
constexpr uint32_t cardWindow = 0x04000000;
constexpr uint32_t cardAttribute = 0x20000000;
constexpr uint32_t secondAttributeSony = cardBase + cardWindow + cardAttribute;
constexpr uint32_t envoySecondAttribute = 0x2c000000;
constexpr uint32_t cardStatusOffset = 0xee;
constexpr unsigned cardInterruptGroup = 1;
constexpr std::array<uint16_t, 2> cardInsertInterrupt{0x0800, 0x2000};
constexpr std::array<uint16_t, 2> envoyCardInsertInterrupt{0x4000, 0x8000};
constexpr std::array<uint16_t, 2> cardRemoveInterrupt{0x0400, 0x1000};
constexpr uint32_t pic1000Latch = 0x1e000000;
constexpr uint32_t pic2000SlotLatch = 0x0c000000;
constexpr uint32_t pic2000PowerLatch = 0x0c000006;
constexpr uint32_t pic2000StreamStatus = 0x0c000002;
constexpr uint32_t pic2000StackProbe = 0x0dffe612;
constexpr uint32_t envoyResetRom = 0x02400000;
constexpr uint32_t envoyRunRom = 0x00400000;
constexpr uint32_t mbarAddress = 0x0003ff00;
constexpr uint32_t mcuBase = 0x3c000000;
constexpr uint32_t sessionVersion = 1;
constexpr uint64_t sessionLayout = 0x4d434150534f4e59;  // MCAPSONY
constexpr auto identitySection = stateFourcc("IDEN");
constexpr auto communicatorSection = stateFourcc("MCID");
constexpr auto pimCheckpointSection = stateFourcc("MCPC");
constexpr size_t communicatorIdLength = 32;
constexpr auto boardSection = stateFourcc("BRD0");
constexpr auto ramSection = stateFourcc("DRAM");
constexpr auto envoySentrySection = stateFourcc("SENT");
constexpr auto envoyEepromSection = stateFourcc("EOEE");
constexpr auto envoyRavenSection = stateFourcc("RAVN");
constexpr auto powerSection = stateFourcc("PWR0");
constexpr auto keyboardSection = stateFourcc("MBUS");
constexpr auto infraredSection = stateFourcc("MIR0");
constexpr std::array cardSections{stateFourcc("CRD0"), stateFourcc("CRD1")};

template <class Archive>
void boardState(Archive& archive, M68k32::Cpu& cpu, Mc68349::Sim& sim, Asic& asic,
                uint16_t& powerLatch, uint16_t& slotLatch, bool& sleeping) {
    cpu.session(archive);
    sim.session(archive);
    asic.session(archive);
    archive.Do16(powerLatch).Do16(slotLatch).DoBool(sleeping);
}

uint32_t readBigEndian(const uint8_t* data, unsigned width) {
    uint32_t value = 0;
    for (unsigned i = 0; i < width; ++i) value = (value << 8) | data[i];
    return value;
}

}  // namespace

SonyMachine::SonyMachine(std::vector<uint8_t> image, SonyBoard model)
    : model(model),
      rom(std::move(image)),
      romHash(frondSync::Sha256Hex(rom.data(), rom.size())),
      ram(model == SonyBoard::pic2000 ? pic2000RamBytes : pic1000RamBytes),
      asic(model != SonyBoard::pic1000, model == SonyBoard::envoy),
      cpu({this, transfer, resetInstruction}, M68k32::Model::cpu32Plus) {
    if (rom.size() != romBytes) throw std::invalid_argument("Magic Link requires a 4 MiB ROM");
    cpu.setBackgroundDebug(false);
    sim.serial().setTransmit(this, [](void* context, unsigned channel, uint8_t byte) {
        auto& machine = *static_cast<SonyMachine*>(context);
        if (channel == 0)
            machine.uartPort.Transmit(byte);
        else {
            machine.magicBusUartPort.Transmit(byte);
            if (machine.debugSerialOutput)
                machine.debugSerialOutput(machine.debugSerialContext, byte);
        }
    });
}

bool SonyMachine::UartPort::Attach(Read read, Write output, Active, Detached notify, void* peer) {
    if (attached || !serial.external(channel)) return false;
    serial.setRead(channel, peer, read);
    context = peer;
    write = output;
    detached = notify;
    attached = true;
    return true;
}

void SonyMachine::UartPort::Detach() {
    serial.setRead(channel, nullptr, nullptr);
    serial.setCts(channel, false);
    context = nullptr;
    write = nullptr;
    detached = nullptr;
    attached = false;
}

void SonyMachine::UartPort::Reset() {
    const auto notify = detached;
    const auto peer = context;
    Detach();
    if (notify) notify(peer);
}

bool SonyMachine::UartPort::SetInputs(uint8_t asserted) {
    if (!serial.external(channel)) return false;
    serial.setCts(channel, asserted & hostUartCts);
    return true;
}

HostUartMode SonyMachine::UartPort::Mode() const {
    return {serial.baudTimesTwo(channel, false) / 2, serial.format(channel), ReceiverEnabled(),
            serial.transmitter(channel)};
}

bool SonyMachine::UartPort::ModemSide(uint64_t& nowNs, bool& dtr) const {
    if (channel != 0 || owner.model != SonyBoard::pic2000) return false;
    nowNs = owner.sim.elapsedNanoseconds();
    // The guest hangs up with ATH. The board's DTR wiring is unverified.
    dtr = !owner.sleeping;
    return true;
}

void SonyMachine::UartPort::Transmit(uint8_t byte) const {
    if (write) write(byte, context);
}

void SonyMachine::setDebugSerial(void* context, void (*output)(void*, uint8_t)) {
    debugSerialContext = context;
    debugSerialOutput = output;
}

bool SonyMachine::reset(bool cold) {
    uartPort.Reset();
    magicBusUartPort.Reset();
    setMicrophoneSource(nullptr);
    infrared.reset();
    envoyEeprom.resetWire();
    envoyRaven.reset();
    if (cold) {
        pimCheckpoint.clear();
        std::fill(ram.begin(), ram.end(), 0);
        const auto battery = asic.batteryReadings();
        const bool locked = asic.locked();
        asic = Asic(model != SonyBoard::pic1000, model == SonyBoard::envoy);
        asic.setBatteryReadings(battery);
        if (locked) asic.setPowerStatus(4);
        powerLatch = 0;
        slotLatch = 0;
        magicBus.reset();
    }
    sim.reset(cold ? 0x40 : 0x80);
    cpu.setCachedFetch(false);
    unsupported.reset();
    sleeping = false;
    guestResetPending = false;
    pc = 0;
    return cpu.reset();
}

const std::string& SonyMachine::syncIdentity() {
    if (communicatorId.empty()) {
        constexpr char digits[] = "0123456789abcdef";
        std::random_device random;
        std::uniform_int_distribution<unsigned> pick(0, 15);
        communicatorId.resize(communicatorIdLength);
        for (char& digit : communicatorId) digit = digits[pick(random)];
    }
    return communicatorId;
}

bool SonyMachine::saveState(std::vector<uint8_t>& out, std::string& why) const {
    if (unsupported) {
        why = "the Magic Link stopped on an unsupported board access";
        return false;
    }

    StateContainerWriter file(out, sessionVersion, sessionLayout, 0);
    auto identity = file.begin(identitySection, sessionVersion);
    auto board = static_cast<uint8_t>(model);
    identity.Fixed8(board).DoString(romHash, 64);
    file.end();

    if (!communicatorId.empty()) {
        auto idSection = file.begin(communicatorSection, sessionVersion);
        auto id = communicatorId;
        idSection.DoString(id, communicatorIdLength);
        file.end();
    }

    if (!pimCheckpoint.empty()) {
        auto checkpointSection = file.begin(pimCheckpointSection, sessionVersion);
        auto saved = pimCheckpoint;
        checkpointSection.DoString(saved, communicatorIdLength);
        file.end();
    }

    auto state = file.begin(boardSection, sessionVersion);
    auto savedCpu = cpu;
    auto savedSim = sim;
    auto savedAsic = asic;
    auto savedPower = powerLatch;
    auto savedSlot = slotLatch;
    auto savedSleep = sleeping;
    boardState(state, savedCpu, savedSim, savedAsic, savedPower, savedSlot, savedSleep);
    file.end();

    if (model == SonyBoard::envoy) {
        auto sentryState = file.begin(envoySentrySection, sessionVersion);
        savedAsic.envoySession(sentryState);
        file.end();

        auto serialState = file.begin(envoyEepromSection, sessionVersion);
        auto savedEeprom = envoyEeprom;
        savedEeprom.session(serialState);
        file.end();

        auto radioState = file.begin(envoyRavenSection, sessionVersion);
        auto savedRadio = envoyRaven;
        savedRadio.session(radioState);
        file.end();
    }

    auto dram = file.begin(ramSection, sessionVersion);
    dram.DoBuffer(const_cast<uint8_t*>(ram.data()), ram.size());
    file.end();

    auto battery = asic.batteryReadings();
    auto savedContrast = contrast;
    const Asic::BatteryReadings nominal;
    if (battery.main != nominal.main || battery.backup != nominal.backup || savedContrast != 50) {
        auto inputs = file.begin(powerSection, sessionVersion);
        inputs.Do16(battery.main).Do16(battery.backup).Do8(savedContrast);
        file.end();
    }

    if (magicBus.attached()) {
        auto keyboardState = file.begin(keyboardSection, sessionVersion);
        auto savedKeyboard = magicBus;
        savedKeyboard.session(keyboardState);
        file.end();
    }
    if (infrared.active()) {
        auto infraredState = file.begin(infraredSection, sessionVersion);
        auto savedInfrared = infrared;
        savedInfrared.session(infraredState);
        file.end();
    }
    for (unsigned slot = 0; slot < cards.size(); ++slot) {
        const auto& card = cards[slot];
        if (!card.present()) continue;
        auto cardState = file.begin(cardSections[slot], sessionVersion);
        auto type = card.kind();
        auto protectedCard = card.writeProtected();
        const auto length = card.media().Size();
        std::vector<uint8_t> bytes(length);
        if (!card.media().Read(0, length, bytes.data())) {
            out.clear();
            why = "could not read the Magic Link card for this session";
            return false;
        }
        cardState.DoEnum(type, 2).DoBool(protectedCard).DoBuffer(bytes.data(), bytes.size());
        file.end();
    }
    file.finish();
    why.clear();
    return true;
}

bool SonyMachine::loadState(const uint8_t* data, size_t size, std::string& why) {
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok) {
        why = "the Magic Link session is damaged";
        return false;
    }

    const auto* identitySectionInfo = file.find(identitySection);
    const auto* boardSectionInfo = file.find(boardSection);
    const auto* ramSectionInfo = file.find(ramSection);
    if (file.layoutFingerprint != sessionLayout || file.coreRevision != sessionVersion || file.flags ||
        !identitySectionInfo || !boardSectionInfo || !ramSectionInfo ||
        identitySectionInfo->version != sessionVersion || boardSectionInfo->version != sessionVersion ||
        ramSectionInfo->version != sessionVersion || ramSectionInfo->size != ram.size()) {
        why = "unsupported Magic Link session";
        return false;
    }

    auto identity = file.reader(*identitySectionInfo);
    auto board = static_cast<uint8_t>(model);
    std::string hash;
    identity.Fixed8(board).DoString(hash, 64);
    if (!identity.complete() || hash != romHash) {
        why = "the session needs the original Magic Link model and firmware";
        return false;
    }

    std::string restoredCommunicatorId;
    if (const auto* section = file.find(communicatorSection)) {
        auto idSection = file.reader(*section);
        idSection.DoString(restoredCommunicatorId, communicatorIdLength);
        if (section->version != sessionVersion || !idSection.complete() ||
            restoredCommunicatorId.size() != communicatorIdLength ||
            !std::all_of(restoredCommunicatorId.begin(), restoredCommunicatorId.end(),
                         [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); })) {
            why = "the Magic Link communicator identity is damaged";
            return false;
        }
    }

    std::string restoredPimCheckpoint;
    if (const auto* section = file.find(pimCheckpointSection)) {
        auto checkpointSection = file.reader(*section);
        checkpointSection.DoString(restoredPimCheckpoint, communicatorIdLength);
        if (section->version != sessionVersion || !checkpointSection.complete() ||
            restoredPimCheckpoint.size() != communicatorIdLength ||
            !std::all_of(restoredPimCheckpoint.begin(), restoredPimCheckpoint.end(),
                         [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); })) {
            why = "the Magic Link sync checkpoint is damaged";
            return false;
        }
    }

    auto state = file.reader(*boardSectionInfo);
    auto restoredCpu = cpu;
    auto restoredSim = sim;
    Asic restoredAsic(model != SonyBoard::pic1000, model == SonyBoard::envoy);
    uint16_t restoredPower{}, restoredSlot{};
    bool restoredSleep{};
    boardState(state, restoredCpu, restoredSim, restoredAsic, restoredPower, restoredSlot, restoredSleep);
    if (!state.complete()) {
        why = "the Magic Link board state is damaged";
        return false;
    }

    if (const auto* section = file.find(envoySentrySection)) {
        auto sentryState = file.reader(*section);
        restoredAsic.envoySession(sentryState);
        if (model != SonyBoard::envoy || section->version != sessionVersion || !sentryState.complete()) {
            why = "the Envoy Sentry state is damaged";
            return false;
        }
    }

    EnvoyEeprom restoredEeprom;
    if (const auto* section = file.find(envoyEepromSection)) {
        auto serialState = file.reader(*section);
        restoredEeprom.session(serialState);
        if (model != SonyBoard::envoy || section->version != sessionVersion ||
            !serialState.complete()) {
            why = "the Envoy EEPROM state is damaged";
            return false;
        }
    } else if (model == SonyBoard::envoy) {
        why = "the Envoy session has no EEPROM state";
        return false;
    }

    EnvoyRaven restoredRaven;
    if (const auto* section = file.find(envoyRavenSection)) {
        auto radioState = file.reader(*section);
        restoredRaven.session(radioState);
        if (model != SonyBoard::envoy || section->version != sessionVersion ||
            !radioState.complete()) {
            why = "the Envoy radio state is damaged";
            return false;
        }
    }

    Asic::BatteryReadings battery;
    uint8_t restoredContrast = 50;
    if (const auto* section = file.find(powerSection)) {
        auto inputs = file.reader(*section);
        inputs.Do16(battery.main).Do16(battery.backup).Do8(restoredContrast)
            .Require(restoredContrast <= 100, "LCD contrast");
        if (model == SonyBoard::pic1000 || section->version != sessionVersion || !inputs.complete()) {
            why = "the Magic Link power settings are damaged";
            return false;
        }
    }
    restoredAsic.setBatteryReadings(battery);

    MagicBusKeyboard restoredKeyboard;
    if (const auto* section = file.find(keyboardSection)) {
        auto keyboardState = file.reader(*section);
        restoredKeyboard.session(keyboardState);
        if (model != SonyBoard::pic2000 || section->version != sessionVersion ||
            !keyboardState.complete() || !restoredKeyboard.attached()) {
            why = "the Magic Link keyboard state is damaged";
            return false;
        }
    }

    Infrared restoredInfrared;
    if (const auto* section = file.find(infraredSection)) {
        auto infraredState = file.reader(*section);
        restoredInfrared.session(infraredState);
        if (model != SonyBoard::pic2000 || section->version != sessionVersion ||
            !infraredState.complete()) {
            why = "the Magic Link infrared state is damaged";
            return false;
        }
    }

    std::array<MemoryCard, 2> restoredCards;
    for (unsigned slot = 0; slot < restoredCards.size(); ++slot) {
        const auto* section = file.find(cardSections[slot]);
        if (!section) continue;
        constexpr unsigned metadata = 5;  // Type and write-protect flag.
        if (model == SonyBoard::pic1000 || section->version != sessionVersion ||
            section->size < metadata || !MemoryCard::validSize(section->size - metadata)) {
            why = "the Magic Link card state is damaged";
            return false;
        }
        auto cardState = file.reader(*section);
        auto type = MemoryCard::Kind::sram;
        bool protectedCard{};
        std::vector<uint8_t> bytes(section->size - metadata);
        cardState.DoEnum(type, 2).DoBool(protectedCard).DoBuffer(bytes.data(), bytes.size());
        if (!cardState.complete() ||
            !restoredCards[slot].attach(std::make_shared<RamCardBacking>(std::move(bytes)), type,
                                        protectedCard)) {
            why = "the Magic Link card state is damaged";
            return false;
        }
    }

    // Decode and validate all sections before changing live state.
    std::copy_n(data + ramSectionInfo->offset, ram.size(), ram.data());
    cpu = restoredCpu;
    sim = restoredSim;
    uartPort.Reset();
    magicBusUartPort.Reset();
    setMicrophoneSource(nullptr);
    infrared.restore(restoredInfrared);
    asic = restoredAsic;
    envoyEeprom = restoredEeprom;
    envoyRaven = restoredRaven;
    magicBus = restoredKeyboard;
    cards = std::move(restoredCards);
    powerLatch = restoredPower;
    slotLatch = restoredSlot;
    sleeping = restoredSleep;
    contrast = restoredContrast;
    communicatorId = std::move(restoredCommunicatorId);
    pimCheckpoint = std::move(restoredPimCheckpoint);
    pc = cpu.registers().pc;
    unsupported.reset();
    why.clear();
    return true;
}

bool SonyMachine::insertCard(unsigned slot, std::shared_ptr<CardBacking> media, MemoryCard::Kind kind,
                             bool writeProtected) {
    if (model == SonyBoard::pic1000 || slot >= cards.size() || cards[slot].present() ||
        !cards[slot].attach(std::move(media), kind, writeProtected))
        return false;
    const auto& inserts = model == SonyBoard::envoy ? envoyCardInsertInterrupt : cardInsertInterrupt;
    asic.raiseInterrupt(cardInterruptGroup, inserts[slot]);
    return true;
}

bool SonyMachine::removeCard(unsigned slot) {
    if (slot >= cards.size() || !cards[slot].present()) return false;
    cards[slot].detach();
    asic.raiseInterrupt(cardInterruptGroup, cardRemoveInterrupt[slot]);
    return true;
}

bool SonyMachine::copyCard(unsigned slot, std::vector<uint8_t>& bytes) const {
    if (slot >= cards.size() || !cards[slot].present()) return false;
    const auto& media = cards[slot].media();
    std::vector<uint8_t> copy(media.Size());
    if (!media.Read(0, copy.size(), copy.data())) return false;
    bytes = std::move(copy);
    return true;
}

uint16_t SonyMachine::cardStatus() const {
    uint16_t status = 0;
    for (unsigned slot = 0; slot < cards.size(); ++slot) {
        const auto& card = cards[slot];
        if (!card.present()) continue;
        status |= (model == SonyBoard::envoy ? 0x50u : 0x40u) << slot;
        if (card.writeProtected()) status |= 1u << slot;
        if (model == SonyBoard::envoy || (slotLatch & (0x100u << slot))) status |= 0x100u << slot;
        status |= 0x3000u << (slot * 2);  // Both battery voltage pins high.
    }
    return status;
}

void SonyMachine::setPowerButton(bool down) {
    if (asic.setPowerButton(down) && down && sleeping) reset(false);
}

void SonyMachine::setLockSwitch(bool locked) {
    if (model == SonyBoard::pic2000) asic.setLockSwitch(locked);
}

void SonyMachine::setBatteryReadings(Asic::BatteryReadings readings) {
    if (model != SonyBoard::pic1000) asic.setBatteryReadings(readings);
}

void SonyMachine::setContrast(unsigned percent) {
    if (model == SonyBoard::pic2000) contrast = std::min(percent, 100u);
}

void SonyMachine::setPen(unsigned x, unsigned y, bool down) {
    // Use Astro's factory calibration bounds. The guest can recalibrate.
    const auto rawX = 138 + std::min(x, screenWidth - 1) * (965 - 138) / screenWidth;
    const auto rawY = 175 + std::min(y, screenHeight - 1) * (895 - 175) / screenHeight;
    asic.setPen(rawX, rawY, down);
}

void SonyMachine::signalMagicBusEdge(bool wasAsserted) {
    if (magicBus.interrupt() != wasAsserted) asic.magicBusInterrupt(magicBus.interrupt());
}

void SonyMachine::setKeyboardAttached(bool attached) {
    if (model != SonyBoard::pic2000) return;
    const auto wasAsserted = magicBus.interrupt();
    magicBus.setAttached(attached);
    signalMagicBusEdge(wasAsserted);
    if (!attached) sim.dma().setRequest(1, false);
}

bool SonyMachine::keyboardKey(uint8_t hidUsage, bool down) {
    const auto wasAsserted = magicBus.interrupt();
    const auto queued = magicBus.key(hidUsage, down);
    signalMagicBusEdge(wasAsserted);
    return queued;
}

bool SonyMachine::readFrame(Frame& frame) const {
    const auto lcd = asic.lcd();
    frame.fill(255);
    if (sleeping || !lcd || lcd->stride < screenWidth / 4 || lcd->rows != screenHeight ||
        lcd->end > ram.size() || lcd->end < lcd->start ||
        lcd->end - lcd->start != lcd->stride * lcd->rows)
        return false;

    std::array<uint8_t, 4> palette{};
    for (unsigned shade = 0; shade < palette.size(); ++shade) {
        const int value = 255 - int(shade) * 85;
        palette[shade] = std::clamp(128 + (value - 128) * int(contrast) / 50, 0, 255);
    }
    for (unsigned y = 0; y < screenHeight; ++y) {
        const auto* row = ram.data() + lcd->start + y * lcd->stride;
        for (unsigned x = 0; x < screenWidth; ++x) {
            const auto shade = (row[x / 4] >> (6 - (x % 4) * 2)) & 3;
            frame[y * screenWidth + x] = palette[shade];
        }
    }
    return true;
}

void SonyMachine::setMicrophoneSource(const AudioInputSource* source) {
    if (microphone.disarm && (!source || microphone.context != source->context))
        microphone.disarm(microphone.context);
    microphone = source ? *source : AudioInputSource{};
}

bool SonyMachine::audioDmaActive() const {
    if (model != SonyBoard::pic2000 || !asic.audioEnabled()) return false;
    const auto& dma = sim.dma();
    const auto port = dma.read(12);
    return (dma.read(8) & 1) &&
           (port == Asic::base + 0x5c || port == Asic::base + 0x5e || port == Asic::base + 0x60);
}

AudioInputDemand SonyMachine::microphoneDemand() const {
    return {audioDmaActive() && sim.dma().read(12) != Asic::base + 0x5e,
            sleeping, AudioInputRoute::internalMic, asic.audioRateHz(), 1};
}

void SonyMachine::outputAudio(Asic::AudioEvents audio) {
    constexpr unsigned halfBytes = 2048;
    if (audio.endSample <= audio.firstSample) return;
    const auto address = asic.audioRingAddress() + (audio.ringHalf == 8 ? halfBytes : 0);
    if (address > ram.size() - halfBytes) return;

    std::array<int16_t, halfBytes / 2> pcm;
    const unsigned count = audio.endSample - audio.firstSample;
    for (unsigned i = 0; i < count; ++i) {
        const auto* sample = ram.data() + address + 2 * (audio.firstSample + i);
        const int word = (int(sample[0]) << 8) | sample[1];
        pcm[i] = word < 0x8000 ? word : word - 0x10000;
    }
    audioOutput(audioContext, pcm.data(), count, asic.audioRateHz());
}

M68k32::BusResult SonyMachine::audioAccess(const M68k32::Access& request,
                                         M68k32::BusResult result) {
    if (request.write || request.size != M68k32::Size::word) return result;

    const unsigned port = request.address - Asic::base;
    if (port != 0x5c && port != 0x5e && port != 0x60) return result;

    sim.dma().setRequest(0, false);
    int16_t sample = 0;
    if (port != 0x5e && microphone.pull && asic.audioEnabled())
        sample = microphone.pull(microphone.context, AudioInputRoute::internalMic,
                                 asic.audioRateHz(), 1);
    // The paired input port packs line audio in the high byte and the mic in the low byte.
    result.value = port == 0x60 ? uint16_t(sample) >> 8 : uint16_t(sample);
    return result;
}

M68k32::Step SonyMachine::step(unsigned idleGrant) {
    if (sleeping) {
        asic.advance(4, sim.clockHz());
        return {M68k32::StepResult::sleeping, 4};
    }
    if (unsupported) return {M68k32::StepResult::halted, 0};
    const bool capture = audioDmaActive();
    pc = cpu.registers().pc;
    cpu.setCachedFetch(sim.sram().instructionCacheEnabled());
    sim.setExternalInterrupt(5, asic.peripheralInterruptPending());
    sim.setExternalInterrupt(6, asic.interruptPending());
    cpu.setInterrupt(sim.interruptLevel());
    auto step = cpu.step();
    if (guestResetPending) {
        pimCheckpoint.clear();
        reset(false);
    }
    // Keep board time running while STOP waits for an interrupt.
    if (step.result == M68k32::StepResult::sleeping) {
        // LPSTOP holds internal devices except the PIT. Keep the original
        // four-clock wake boundary and stop at the first board event.
        const auto grant = std::clamp(idleGrant & ~3u, 4u, 65536u);
        step.cycles = capture ? 4 : infrared.idleClocks(magicBus.idleClocks(asic.idleClocks(sim.idleClocks(grant), sim.clockHz())));
    }
    if (magicBus.attached()) sim.dma().setRequest(1, magicBus.dmaRequested());
    sim.advance(step.cycles, (cpu.registers().sr >> 8) & 7, {this, transfer});
    const auto audio = asic.advance(step.cycles, sim.clockHz(), capture, audioOutput != nullptr);
    if (audioOutput) outputAudio(audio);
    if (audio.inputSample && audioDmaActive()) {
        sim.dma().setRequest(0, false);
        sim.dma().setRequest(0, true);
    }
    if (model == SonyBoard::pic2000 && infrared.powered())
        asic.infraredInterrupt(infrared.advance(step.cycles, sim.clockHz(), asic.infraredPending()));
    const auto wasAsserted = magicBus.interrupt();
    if (magicBus.advance(step.cycles)) {
        asic.magicBusReceiveComplete();
        signalMagicBusEdge(wasAsserted);
    }
    if (sim.watchdogReset() && !unsupported) reset(false);
    return step;
}

M68k32::BusResult SonyMachine::irAccess(const M68k32::Access& request, M68k32::BusResult result) {
    constexpr uint32_t control = Asic::base + 0x64;
    constexpr uint32_t data = Asic::base + 0x6c;
    if (request.size == M68k32::Size::word && request.address == control) {
        if (request.write) infrared.writeControl(request.value);
        else result.value = infrared.status();
    } else if (request.size == M68k32::Size::word && request.address == data) {
        if (request.write) infrared.writeData(request.value);
        else result.value = infrared.readData();
    } else if (!request.write && request.size == M68k32::Size::byte) {
        if (request.address == control) result.value = infrared.status() >> 8;
        if (request.address == control + 1) result.value = infrared.status() & 0xff;
    }
    return result;
}

M68k32::BusResult SonyMachine::transfer(void* context, const M68k32::Access& request) {
    return static_cast<SonyMachine*>(context)->access(request);
}

void SonyMachine::resetInstruction(void* context) {
    auto& machine = *static_cast<SonyMachine*>(context);
    machine.uartPort.Reset();
    machine.magicBusUartPort.Reset();
    machine.infrared.reset();
    machine.sim.resetInstruction();
    // Stock restore signals a board reset with RESET after saving RST2 in RAM.
    constexpr uint32_t restoredRecord = 0x52535432;
    constexpr unsigned reasonFromRamEnd = 0x80 - 4;
    machine.guestResetPending = machine.model == SonyBoard::pic2000 &&
        readBigEndian(machine.ram.data() + machine.ram.size() - reasonFromRamEnd, 4) == restoredRecord;
}

M68k32::BusResult SonyMachine::traced(const M68k32::Access& request, M68k32::BusResult result) {
    if (trace.transfer) trace.transfer(trace.context, pc, request, result);
    return result;
}

M68k32::BusResult SonyMachine::unexpected(const M68k32::Access& request) {
    if (!unsupported) unsupported = request;
    return traced(request, {0, 0, M68k32::BusStatus::error});
}

M68k32::BusResult SonyMachine::magicBusAccess(const M68k32::Access& request,
                                             M68k32::BusResult result) {
    const unsigned offset = request.address - Asic::base;
    if (request.write && request.size == M68k32::Size::word) {
        switch (offset) {
            case 0x90: magicBus.writeControl(request.value); break;
            case 0x94: {
                const auto wasAsserted = magicBus.interrupt();
                magicBus.writeCommand(request.value);
                signalMagicBusEdge(wasAsserted);
                break;
            }
            case 0x96: magicBus.writeCommandHigh(request.value); break;
        }
    } else if (!request.write && magicBus.receiving()) {
        if (offset == 0x92 && request.size == M68k32::Size::word) {
            result.value = magicBus.readData(asic.magicBusDivider());
            if (!magicBus.dmaRequested()) sim.dma().setRequest(1, false);
        } else if (offset == 0xb2) {
            // The ready bit polls high between command bytes. During a
            // receive it becomes pending after the last word leaves the bus.
            result.value &= ~(4u << (8 * (static_cast<unsigned>(request.size) - 1)));
        }
    }
    return result;
}

M68k32::BusResult SonyMachine::access(const M68k32::Access& request) {
    const auto address = request.address;
    if (request.size == M68k32::Size::longWord && (address & 0x1ff) == 0x1fe) {
        // One operand can straddle the 512-byte CIC or 1 KiB QDMM banks.
        auto word = request;
        word.size = M68k32::Size::word;
        word.value >>= 16;
        const auto high = access(word);
        if (high.status != M68k32::BusStatus::ok) return high;
        word.address += 2;
        word.value = request.value & 0xffff;
        const auto low = access(word);
        return {(high.value << 16) | low.value, high.waitCycles + low.waitCycles, low.status};
    }
    if (const auto result = sim.access(request)) {
        if (address == mbarAddress || address - mcuBase < 0x1000)
            return traced(request, *result);
        return *result;
    }

    if (request.space == M68k32::Space::cpu)
        return {0, 0, M68k32::BusStatus::error};

    const auto width = static_cast<unsigned>(request.size);
    const auto select = sim.chipSelect(request);
    if (select && select->number == 0 && !request.write) {
        uint32_t base = romBase;
        if (model == SonyBoard::envoy)
            base = address >= envoyResetRom ? envoyResetRom : envoyRunRom;
        const auto offset = address - base;
        if (offset <= romBytes - width)
            return {readBigEndian(rom.data() + offset, width), select->waitStates};
        if (address <= 8 - width)
            return {readBigEndian(rom.data() + address, width), select->waitStates};
    }

    if (address <= ram.size() - width) {
        auto* data = ram.data() + address;
        if (request.write) {
            for (unsigned i = 0; i < width; ++i)
                data[i] = request.value >> (8 * (width - i - 1));
            return {};
        }
        return {readBigEndian(data, width)};
    }

    // The OAK boot ROM reads this address as a stack bound. Model an open
    // bus for the read until the board's response can be measured.
    if (model == SonyBoard::pic2000 && address == pic2000StackProbe && !request.write &&
        request.size == M68k32::Size::longWord && request.cycle == M68k32::Cycle::data)
        return traced(request, {0xffffffffu});

    if (model == SonyBoard::envoy) {
        if (const auto result = envoyRaven.access(request))
            return traced(request, *result);
    }

    if (address - Asic::base < Asic::bytes) {
        if (auto result = asic.access(request)) {
            if (model == SonyBoard::envoy) {
                const auto offset = address - Asic::base;
                if (request.write && offset <= 0xe6 && offset + width > 0xe6) {
                    const unsigned shift = (offset + width - 1 - 0xe6) * 8;
                    envoyEeprom.drive((request.value >> shift) & 8u, sim.elapsedNanoseconds());
                }
                if (!request.write && offset <= 0xe7 && offset + width > 0xe7) {
                    const auto bit = 8u << ((offset + width - 1 - 0xe7) * 8);
                    result->value = (result->value & ~bit) | (envoyEeprom.read() ? bit : 0);
                }
            }
            if (model != SonyBoard::pic1000 && !request.write) {
                const auto offset = address - Asic::base;
                if (offset <= cardStatusOffset + 1 && offset + width > cardStatusOffset) {
                    const auto status = cardStatus();
                    for (unsigned i = 0; i < width; ++i) {
                        if (offset + i == cardStatusOffset)
                            result->value |= uint32_t(status >> 8) << (8 * (width - i - 1));
                        if (offset + i == cardStatusOffset + 1)
                            result->value |= uint32_t(status & 0xff) << (8 * (width - i - 1));
                    }
                }
            }
            // Astro powers down after writing its warm wake record and
            // clearing the ASIC power register.
            constexpr uint32_t sleepRecord = 0x534c4545;  // SLEE
            constexpr unsigned reasonFromRamEnd = 0x80 - 4;
            if (model == SonyBoard::pic2000 && address == Asic::base + 0xd0 &&
                request.write && width == 2 && request.value == 0 &&
                readBigEndian(ram.data() + ram.size() - reasonFromRamEnd, 4) == sleepRecord)
                sleeping = true;
            return traced(request, model == SonyBoard::pic2000 ? audioAccess(request, irAccess(request, magicBusAccess(request, *result)))
                                                                : *result);
        }
        return unexpected(request);
    }

    if (model != SonyBoard::pic1000) {
        const bool attribute = address & cardAttribute;
        const auto secondAttribute = model == SonyBoard::envoy ? envoySecondAttribute : secondAttributeSony;
        for (unsigned slot = 0; slot < cards.size(); ++slot) {
            const auto commonBase = cardBase + slot * cardWindow;
            const auto base = !attribute ? commonBase : slot ? secondAttribute : cardBase + cardAttribute;
            const auto offset = address - base;
            if (offset >= cardWindow) continue;
            const auto waitStates = select ? select->waitStates : 0;
            if (cards[slot].present() && (model == SonyBoard::envoy || (slotLatch & (0x100u << slot))))
                return traced(request, cards[slot].access(request, offset, attribute, waitStates));
            if (!request.write) return {0xffffffffu, waitStates};
            return {0, waitStates, M68k32::BusStatus::error};
        }
    }
    if (select && select->number == 2 && address - cardBase < cardWindow) {
        if (!request.write) return {0xffffffffu, select->waitStates};
        return {0, select->waitStates, M68k32::BusStatus::error};
    }

    const bool astro = model == SonyBoard::pic2000;
    if (astro && select && select->number == 3 && address == pic2000StreamStatus &&
        !request.write && request.size == M68k32::Size::byte)
        return traced(request, {magicBus.interrupt() ? 4u : 0u, select->waitStates});
    if (select && select->number == 3 && request.size == M68k32::Size::word) {
        if (astro && (address == pic2000SlotLatch || address == pic2000PowerLatch)) {
            auto& latch = address == pic2000SlotLatch ? slotLatch : powerLatch;
            if (request.write) latch = request.value;
            return traced(request, {request.write ? 0u : latch, select->waitStates});
        }
        if (!astro && address == pic1000Latch && request.write) {
            powerLatch = request.value;
            return traced(request, {0, select->waitStates});
        }
    }

    return unexpected(request);
}

}  // namespace MagicCap
