#include "hplx_machine.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "machine_state_archive.h"
#include "sync/Sha256.h"

namespace HpLx {
namespace {

constexpr uint32_t flashSize = 32u << 20;
constexpr uint32_t ramBase = 0x0c000000;
constexpr uint32_t ramWindow = 64u << 20;
constexpr uint32_t asicBase = 0x02000000;
constexpr uint32_t cfBase = 0x14000000;
constexpr uint32_t pcCardBase = 0x18000000;
constexpr uint32_t cardEnd = 0x1c000000;
constexpr uint32_t oracleCpuHz = 58'982'400;
constexpr uint32_t oraclePeripheralHz = 11'059'200;

constexpr unsigned command = 0x0a;
constexpr unsigned linkControl = 0x56;
constexpr unsigned linkStatus = 0x5c;
constexpr unsigned debugData = 0xc6;
constexpr unsigned debugStatus = 0xce;
constexpr unsigned debugBankStatus = 0xd4;
constexpr unsigned audioControl = 0x100;
constexpr uint8_t backlightPin = 1u << 3;
constexpr int defaultContrast = 0x70;
constexpr uint32_t audioRate = 44100;

using Port = Sh7707::Io::Port;
struct KeyRow { Port port; uint8_t mask; };
constexpr KeyRow keyboardRows[] = {
    {Port::b, 0x08}, {Port::b, 0x10}, {Port::b, 0x20}, {Port::b, 0x40},
    {Port::b, 0x80}, {Port::j, 0x10}, {Port::sc, 0x08}, {Port::d, 0x80},
};
// Row in the high nibble, column in the low nibble (PA0–7, then PB0–2).
// keybddr.dll's matrix at RVA 0x49c lists the PB columns first.
constexpr uint8_t keyboardSwitches[] = {
    0x11, 0x22, 0x13, 0x14, 0x15, 0x05, 0x06, 0x17, 0x07, 0x08, 0x18, 0x09, 0x4a, 0x0a,
    0x10, 0x12, 0x23, 0x24, 0x25, 0x16, 0x26, 0x27, 0x37, 0x38, 0x28, 0x29, 0x19, 0x1a,
    0x21, 0x20, 0x44, 0x45, 0x35, 0x36, 0x46, 0x47, 0x48, 0x58, 0x59, 0x49, 0x2a,
    0x00, 0x54, 0x73, 0x64, 0x55, 0x65, 0x66, 0x56, 0x57, 0x67, 0x68, 0x69, 0x3a,
    0x41, 0x52, 0x63, 0x74, 0x71, 0x76, 0x77, 0x78, 0x79, 0x39,
};
constexpr unsigned spaceKey = 58;
constexpr unsigned fnKey = 59;
constexpr unsigned powerChordRow = keyboardSwitches[spaceKey] >> 4;
static_assert(powerChordRow == keyboardSwitches[fnKey] >> 4);
constexpr uint16_t powerChordColumns =
    (1u << (keyboardSwitches[spaceKey] & 15)) | (1u << (keyboardSwitches[fnKey] & 15));
constexpr uint8_t onContact = 1u << 1;   // PA1
constexpr uint8_t externalPower = 1u << 4;   // PD4
constexpr unsigned onIrq = 0;
constexpr unsigned acIrq = 1;
constexpr unsigned serialIrq = 2;
constexpr uint8_t serialCablePin = 1u << 2;  // PH2, low with the cable in
constexpr uint8_t serialDtrPin = 1u << 2;  // PC2, low when asserted
constexpr uint16_t fullBatteryAdc = 0x3a0;
constexpr uint16_t emptyMainAdc = 0x290;
constexpr uint16_t emptyBackupAdc = 0x280;
constexpr uint8_t touchDrive = 1u << 7;
constexpr uint8_t touchX = 1u << 2;
constexpr uint8_t touchY = 1u << 0;

constexpr uint32_t sessionVersion = 1;
constexpr uint32_t secIdentity = stateFourcc("HPLI");
constexpr uint32_t secDram = stateFourcc("DRAM");
constexpr size_t hashBytes = 64;
constexpr size_t sessionBytes = stateContainerHeaderBytes + 2 * stateContainerEntryBytes +
                                sizeof(uint32_t) + hashBytes + Machine::ramBytes;
constexpr uint64_t sessionLayout = stateLayoutMix(stateLayoutMix(0xcbf29ce484222325ull, secIdentity), sessionVersion);

uint32_t boardId(Board board) {
    return board == Board::luke ? stateFourcc("LUKE") : stateFourcc("SPIT");
}

uint16_t touchReading(int point, int extent) {
    return 64 + std::clamp(point, 0, extent - 1) * 896 / extent;
}

uint32_t boardClock(Board board) { return board == Board::luke ? 44'000'000 : 60'000'000; }

Sh7707::ClockInput boardClockInput(Board board, bool oracleTiming) {
    // Luke uses an 11 MHz crystal with PLL1. Spitfire's 2x mode doubles EXTAL.
    if (oracleTiming) return {oraclePeripheralHz, 3, true};
    return board == Board::luke ? Sh7707::ClockInput{11'000'000, 3, true}
                                : Sh7707::ClockInput{30'000'000, 0, true};
}

bool idleSkipEnabled() {
    const char* value = std::getenv("FROND_POLL_SKIP");
    return !value || std::string_view(value) != "0";
}

// Test only: FROND_SH3_SINGLE_STEP=1 runs Exact without the block runner or quiet chains, as the
// reference the runner is checked against. The ROM delay and fill loop skips still take one step.
bool singleStepEnabled() {
    const char* value = std::getenv("FROND_SH3_SINGLE_STEP");
    return value && std::string_view(value) == "1";
}

template <size_t Count>
bool romWords(const std::vector<uint8_t>& rom, uint32_t offset, const uint16_t (&words)[Count]) {
    if (rom.size() < offset + Count * 2) return false;
    for (size_t i = 0; i < Count; ++i)
        if ((rom[offset + i * 2] | (rom[offset + i * 2 + 1] << 8)) != words[i]) return false;
    return true;
}

constexpr uint32_t delayLoopAddress = 0x8000b5f6;
constexpr uint32_t fillLoopAddress = 0x8000c3a0;
constexpr uint16_t delayWords[] = {0x7101, 0x3143, 0x8bfc};
constexpr uint16_t fillWords[] = {0x2668, 0x8905, 0x6143, 0x7404, 0x2182, 0x76fc, 0xaff8, 0x0009};

bool dramAddress(uint32_t address) { return address - ramBase < ramWindow; }

bool cardAddress(uint32_t address) { return address >= cfBase && address < cardEnd; }

// A CF card supplies a memory configuration and the three ATA I/O layouts.
constexpr uint8_t hpCfCis[] = {
    0x01, 3, 0xdb, 0x01, 0xff,
    0x17, 3, 0xdb, 0x01, 0xff,
    0x20, 4, 0x45, 0x00, 0x01, 0x04,
    0x21, 2, 4, 0,
    0x22, 2, 1, 1,
    0x1a, 5, 1, 3, 0, 2, 1,
    0x1b, 6, 0x80, 0x40, 0x01, 0x01, 0xb5, 0x1e,
    0x1b, 12, 0xc1, 0x41, 0x09, 0x01, 0xb5, 0x1e, 0xe4, 0x51, 0, 7, 0x0e, 1,
    0x1b, 14, 0x82, 0x41, 0x09, 0x01, 0xb5, 0x1e, 0xea, 0x61, 0xf0, 1, 7, 0xf6, 3, 1,
    0x1b, 14, 0x83, 0x41, 0x09, 0x01, 0xb5, 0x1e, 0xea, 0x61, 0x70, 1, 7, 0x76, 3, 1,
    0x14, 0,
    0xff,
};

bool activeFrame(const Sh7707::Io::LcdFrame& frame) {
    // The HP OAL clears DON when it enables panel scanout.
    return frame.dmaOn && frame.width == Machine::screenWidth &&
           frame.height == Machine::screenHeight &&
           (frame.bitsPerPixel == 2 || frame.bitsPerPixel == 4);
}

bool asicRegister(unsigned offset) {
    // Byte registers accessed by the OAL's ASIC initialisation and debug I/O.
    switch (offset) {
        case command:
        case 0x0c:
        case 0x10:
        case 0x12:
        case 0x14:
        case 0x1c:
        case 0x3c:
        case 0x3e:
        case 0x40:
        case 0x42:
        case linkControl:
        case linkStatus:
        case 0x86:
        case 0xc4:
        case debugData:
        case debugStatus:
        case 0xd0:
        case debugBankStatus:
        case 0xd6:
        case 0xd8:
        case 0xe0:
        case 0xe2:
        case 0xe4:
        case 0xec:
        case 0xf0:
        case 0xf8:
        case 0xfc:
        case audioControl: return true;
        default: return false;
    }
}

}  // namespace

Machine::Machine(Board board, std::vector<uint8_t> rom, bool oracleTiming, bool modelCost, bool fastEngine)
    : board(board),
      cpuHz(oracleTiming ? oracleCpuHz : boardClock(board)),
      oracleTiming(oracleTiming),
      idleSkip(!oracleTiming && idleSkipEnabled()),
      flash(std::move(rom)),
      romHash(frondSync::Sha256Hex(flash.data(), flash.size())),
      delayLoop(idleSkip && romWords(flash, delayLoopAddress & 0x1fffffff, delayWords)),
      fillLoop(idleSkip && romWords(flash, fillLoopAddress & 0x1fffffff, fillWords)),
      ram(ramBytes),
      readMap{{{{ram.data(), ramBase, ramWindow, ramBytes - 1, true},
                {flash.data(), 0, uint32_t(std::min<size_t>(flash.size(), flashSize)), UINT32_MAX}}}},
      chip({
               this,
               [](void* context, uint32_t address, unsigned size, uint32_t& value) {
                   return static_cast<Machine*>(context)->read(address, size, value);
               },
               [](void* context, uint32_t address, unsigned size, uint32_t value) {
                   return static_cast<Machine*>(context)->write(address, size, value);
               },
               nullptr,
               [](void* context, uint32_t address, unsigned size, uint32_t& value) {
                   return static_cast<const Machine*>(context)->readPhysical(address, size, value);
               },
               [](void* context, uint32_t address, unsigned words, uint32_t value) {
                   if (!dramAddress(address) || !dramAddress(address + words * 4 - 1)) return false;
                   auto& ram = static_cast<Machine*>(context)->ram;
                   auto* out = ram.data() + (address - ramBase) % ramBytes;
                   for (unsigned i = 0; i < words * 4; ++i)
                       out[i] = uint8_t(value >> ((i & 3) * 8));
                   return true;
               },
               [](void* context, uint32_t address, Sh3::Bus::CodeLine& words) {
                   const auto& machine = *static_cast<const Machine*>(context);
                   if (address & 15) return false;
                   const uint8_t* line;
                   if (dramAddress(address)) line = machine.ram.data() + (address - ramBase) % ramBytes;
                   else if (address < flashSize && address + 16 <= machine.flash.size())
                       line = machine.flash.data() + address;
                   else return false;
                   for (unsigned i = 0; i < words.size(); ++i)
                       words[i] = line[i * 2] | (uint16_t{line[i * 2 + 1]} << 8);
                   return true;
               },
           },
           boardClockInput(board, oracleTiming),
           {this, [](void* context, unsigned channel) {
                return static_cast<Machine*>(context)->adcSample(channel);
            }, nullptr, [](void* context, unsigned channel, uint8_t value, bool irda) {
                const auto& machine = *static_cast<Machine*>(context);
                if (channel == serialChannel && machine.serialOutput)
                    machine.serialOutput(machine.serialContext, value);
                if (channel == infraredChannel && irda && machine.infraredOutput)
                    machine.infraredOutput(machine.infraredContext, value);
            }, [](void* context, Sh7707::Io::Port port) {
                auto& machine = *static_cast<Machine*>(context);
                if ((machine.keysHeld || machine.powerKey == PowerKey::chord) &&
                    (port == Port::b || port == Port::j || port == Port::sc || port == Port::d))
                    machine.updateKeys();
                if (machine.penDown && port == Port::h) machine.updatePen();
            }, [](void* context) {
                const auto& machine = *static_cast<Machine*>(context);
                if (machine.infraredChanged) machine.infraredChanged(machine.infraredContext);
            }, [](void* context, unsigned socket, uint8_t old, uint8_t value) {
                static_cast<Machine*>(context)->cardControlChanged(socket, old, value);
            }}, !oracleTiming && modelCost, &readMap),
      fastOn(!oracleTiming && modelCost && fastEngine),
      singleStep(!fastOn && singleStepEnabled()),
      runnerOn(!oracleTiming && modelCost && !singleStep) {
    initialiseInputs();
}

void Machine::initialiseInputs() {
    using Port = Sh7707::Io::Port;
    auto& io = chip.io();
    io.setGpioInput(Port::l, 0x32, board == Board::luke ? 0x32 : 0x22);
    io.setGpioInput(Port::a, 0xff, 0xff);
    io.setGpioInput(Port::b, 0x07, 0x07);
    updateBatteryPins();
    chip.setNmi(true);
    chip.setIrq(onIrq, true);
    setSerialInputs(serialCable, serialCts);
    keysByRow.fill(0);
    keysHeld = penDown = spaceWake = false;
    powerKey = PowerKey::released;
    updatePen();
}

void Machine::reset(bool cold) {
    chip.reset(cold);
    asic.fill(0);
    debug.clear();
    lastRunningHalfTicks = 2;
    peripheralPhase = busPhase = rtcPhase = audioPhase = executionDeadline = 0;
    previousQuietStep = false;
    audioActive = false;
    initialiseInputs();
    for (unsigned socket = 0; socket < cards.size(); ++socket) resetCard(socket);
}

void Machine::softReset() { reset(false); }

void Machine::hardReset() {
    flushClocks();
    std::fill(ram.begin(), ram.end(), 0);
    reset(true);
}

bool Machine::saveState(std::vector<uint8_t>& out, std::string& why) const {
    chip.flushClocks();
    if (chip.busFault()) {
        why = "the HP 360LX has stopped";
        return false;
    }

    StateContainerWriter file(out, sessionVersion, sessionLayout, 0);
    auto identity = file.begin(secIdentity, sessionVersion);
    auto model = boardId(board);
    identity.Fixed32(model).DoBuffer(const_cast<char*>(romHash.data()), romHash.size());
    file.end();
    auto dram = file.begin(secDram, sessionVersion);
    dram.DoBuffer(const_cast<uint8_t*>(ram.data()), ram.size());
    file.end();
    file.finish();
    why.clear();
    return true;
}

bool Machine::loadState(const uint8_t* data, size_t size, std::string& why) {
    StateContainerReader file;
    if (!data || size != sessionBytes || file.open(data, size) != StateContainerError::ok) {
        why = "the HP 360LX session is damaged";
        return false;
    }
    const auto* identity = file.find(secIdentity);
    const auto* dram = file.find(secDram);
    if (file.layoutFingerprint != sessionLayout || file.coreRevision != sessionVersion || file.flags ||
        !identity || !dram || identity->version != sessionVersion || dram->version != sessionVersion) {
        why = "unsupported HP 360LX session";
        return false;
    }

    auto reader = file.reader(*identity);
    auto model = boardId(board);
    std::array<char, hashBytes> hash{};
    reader.Fixed32(model).DoBuffer(hash.data(), hash.size());
    if (!reader.complete() || std::string_view(hash.data(), hash.size()) != romHash) {
        why = "the session needs the original HP board and firmware";
        return false;
    }
    if (dram->size != ram.size()) {
        why = "the HP 360LX session has the wrong RAM size";
        return false;
    }

    // The archive has already checked both sections and their bounds.
    flushClocks();
    std::copy_n(data + dram->offset, ram.size(), ram.data());
    chip.reset(true);
    softReset();
    why.clear();
    return true;
}

void Machine::setKey(unsigned key, bool down) {
    if (key >= std::size(keyboardSwitches)) return;
    flushClocks();
    if (key == spaceKey && (spaceWake || (down && powerSleeping()))) {
        const bool previous = onKeyDown();
        spaceWake = down;
        updatePowerKey(previous);
        return;
    }
    const unsigned position = keyboardSwitches[key];
    const uint16_t column = 1u << (position & 15);
    auto& row = keysByRow[position >> 4];
    if (down) row |= column;
    else row &= ~column;
    keysHeld = std::any_of(keysByRow.begin(), keysByRow.end(), [](uint16_t keys) { return keys != 0; });
    updateKeys();
}

bool Machine::powerSleeping() const {
    const auto power = chip.power();
    return power == Sh7707::Cpg::Power::standby || power == Sh7707::Cpg::Power::waking;
}

void Machine::setPowerKey(bool down) {
    if (down == (powerKey != PowerKey::released)) return;
    flushClocks();
    const bool wasOn = onKeyDown();
    // Fn+Space asks Windows CE to suspend. In standby the ON contact
    // reaches IRQ0 and the wake handler reads it back on PA1.
    powerKey = !down ? PowerKey::released : powerSleeping() ? PowerKey::contact : PowerKey::chord;
    updatePowerKey(wasOn);
}

void Machine::updatePowerKey(bool wasOn) {
    const bool on = onKeyDown();
    if (wasOn != on) chip.setIrq(onIrq, !on);
    updateKeys();
}

void Machine::setSerialOutput(void* context, SerialOutput output) {
    flushClocks();
    serialContext = context;
    serialOutput = output;
}

void Machine::setInfraredOutput(void* context, SerialOutput output, void (*changed)(void*)) {
    flushClocks();
    infraredContext = context;
    infraredOutput = output;
    infraredChanged = changed;
}

void Machine::setSerialInputs(bool cable, bool cts) {
    flushClocks();
    serialCable = cable;
    serialCts = cts;
    chip.io().setGpioInput(Port::h, serialCablePin, cable ? 0 : serialCablePin);
    chip.setIrq(serialIrq, !cable);
    chip.io().setSerialCts(!cts);
}

bool Machine::serialDtr() const {
    const auto& io = chip.io();
    return !powerSleeping() && (io.gpioOutputMask(Port::c) & serialDtrPin) &&
           !(io.gpioOutput(Port::c) & serialDtrPin);
}

void Machine::setBattery(const BatteryPower& value) {
    flushClocks();
    battery = value;
    updateBatteryPins();
}

void Machine::updateBatteryPins() {
    const bool onAc = battery.ExternalPower();
    chip.io().setGpioInput(Port::d, externalPower, onAc ? externalPower : 0);
    chip.setIrq(acIrq, onAc);
}

void Machine::updateKeys() {
    auto& io = chip.io();
    uint16_t columns = onKeyDown() ? onContact : 0;
    for (unsigned i = 0; i < keysByRow.size(); ++i) {
        uint16_t row = keysByRow[i];
        if (i == powerChordRow && powerKey == PowerKey::chord) row |= powerChordColumns;
        if (!row) continue;
        const auto pin = keyboardRows[i];
        if ((io.gpioOutputMask(pin.port) & pin.mask) && !(io.gpioOutput(pin.port) & pin.mask))
            columns |= row;
    }
    io.setGpioInput(Port::a, 0xff, uint8_t(~columns));
    io.setGpioInput(Port::b, 0x07, uint8_t(~(columns >> 8)));
}

void Machine::setPen(bool down, int x, int y) {
    flushClocks();
    penDown = down;
    penX = touchReading(x, screenWidth);
    penY = touchReading(y, screenHeight);
    updatePen();
}

void Machine::updatePen() {
    // Pen contact asserts IRQ3 high while PH7 is low.
    chip.setIrq(3, penDown && !(chip.io().gpioOutput(Sh7707::Io::Port::h) & touchDrive));
}

uint16_t Machine::adcSample(unsigned channel) const {
    using Port = Sh7707::Io::Port;
    channel &= 3;
    if (channel >= 2) {
        const auto empty = channel == 2 ? emptyMainAdc : emptyBackupAdc;
        return empty + (fullBatteryAdc - empty) * battery.Percent() / 100;
    }
    if (!penDown) return 0;
    if (!(chip.gpioOutput(Port::h) & touchDrive)) return channel == 0 ? 0x3ff : 0;
    const uint8_t axis = chip.gpioOutput(Port::k) & (touchX | touchY);
    if (axis == touchX && channel == 0) return penX;
    if (axis == touchY && channel == 1) return penY;
    return 0;
}

uint64_t Machine::clockTicks(uint64_t& phase, uint32_t rate, uint64_t halfTicks) const {
    const uint64_t timebaseHz = 2ull * cpuHz;
    phase += rate * halfTicks;
    if (phase < timebaseHz) return 0;
    if (phase < 2 * timebaseHz) {
        phase -= timebaseHz;
        return 1;
    }
    const auto clocks = phase / timebaseHz;
    phase %= timebaseHz;
    return clocks;
}

uint64_t Machine::idleDuration(uint64_t budgetTicks, Sh7707::ClockRates rates) {
    auto limits = chip.settlingLimits();
    if (!limits) limits = powerSleeping() ? chip.standbyLimits() : chip.idleLimits();
    if (!limits) return 0;
    // Host input and replay deadlines can shorten a sleep interval.
    const uint64_t budget = 2 * std::min<uint64_t>(budgetTicks, cpuHz) - (elapsedHalfTicks & 1);
    const uint64_t halfTicks = timeBeforeEvent(*limits, rates, budget);
    return halfTicks / lastRunningHalfTicks * lastRunningHalfTicks;
}

uint64_t Machine::timeBeforeEvent(const Sh7707::Soc::IdleLimits& limits, Sh7707::ClockRates rates,
                                  uint64_t halfTicks) const {
    const uint64_t timebaseHz = 2ull * cpuHz;
    const auto cap = [&](uint64_t ticks, uint64_t phase, uint32_t rate) {
        if (!rate || ticks == UINT64_MAX || (rate <= timebaseHz && ticks >= halfTicks) ||
            (phase + halfTicks * rate) / timebaseHz <= ticks) return;
        halfTicks = ((ticks + 1) * timebaseHz - 1 - phase) / rate;
    };
    cap(limits.peripheral, peripheralPhase, rates.peripheral);
    cap(limits.bus, busPhase, rates.bus);
    cap(limits.rtc, rtcPhase, rates.rtc);
    return halfTicks;
}

void Machine::advanceClocks(Sh7707::ClockRates rates, uint64_t halfTicks) {
    const auto peripheral = clockTicks(peripheralPhase, rates.peripheral, halfTicks);
    const auto bus = clockTicks(busPhase, rates.bus, halfTicks);
    const auto rtc = clockTicks(rtcPhase, rates.rtc, halfTicks);
    if (peripheral || bus || rtc) chip.advance(peripheral, bus, rtc, rates.quarterBus);
    if (audioOutput) updateAudio(halfTicks);
}

void Machine::setAudioOutput(void* context, void (*output)(void*, uint32_t)) {
    flushClocks();
    audioContext = context;
    audioOutput = output;
    audioPhase = 0;
    audioActive = output && chip.io().dacOutputEnabled(1);
    audioLevel = chip.io().dacLevel(1);
}

void Machine::updateAudio(uint64_t halfTicks) {
    if (audioActive) {
        // Hold the previous DAC output to this step's boundary. CMT-paced DMA
        // updates the DAC through the same bus path as an SH-3 write.
        audioPhase += audioRate * halfTicks;
        const uint64_t timebase = 2ull * cpuHz;
        if (audioPhase >= timebase) {
            const uint32_t sample = uint16_t((int(audioLevel) - 128) * 256);
            const uint32_t frame = sample | (sample << 16);
            do {
                audioOutput(audioContext, frame);
                audioPhase -= timebase;
            } while (audioPhase >= timebase);
        }
    }
    audioActive = chip.io().dacOutputEnabled(1);
    if (audioActive) audioLevel = chip.io().dacLevel(1);
    else audioPhase = 0;
}

bool Machine::updateDeadline(Sh7707::ClockRates rates) {
    if (deferredHalfTicks && elapsedHalfTicks < executionDeadline) return true;
    const auto generation = chip.deadlineGeneration();
    if (elapsedHalfTicks < executionDeadline && generation == deadlineGeneration) return true;

    flushClocks();
    const auto limits = chip.runningLimits();
    if (!limits) return false;
    constexpr uint64_t maxHalfTicks = 2 * 65536;
    executionDeadline = elapsedHalfTicks + timeBeforeEvent(*limits, rates, maxHalfTicks);
    deadlineGeneration = generation;
    // A peripheral can change at zero input clocks, e.g. starting serial TX.
    mayDeferUntilDeadline = limits->peripheral != 0;
    return true;
}

bool Machine::deferClocks(Sh7707::ClockRates rates, uint64_t halfTicks) {
    if ((!deferredHalfTicks && (!updateDeadline(rates) || !mayDeferUntilDeadline)) ||
        halfTicks > executionDeadline - elapsedHalfTicks) return false;
    if (!deferredHalfTicks) {
        deferredRates = rates;
        chip.deferClocks([](void* context) {
            auto& machine = *static_cast<Machine*>(context);
            const auto elapsed = machine.deferredHalfTicks;
            machine.deferredHalfTicks = 0;
            ++machine.deferredBatches;
            machine.advanceClocks(machine.deferredRates, elapsed);
        });
    }
    deferredHalfTicks += halfTicks;
    ++deferredSteps;
    return true;
}

Sh7707::Soc::Step Machine::step(uint64_t budgetTicks, bool batchClocks) {
    if (!batchClocks) flushClocks();
    const bool clocksDeferred = deferredHalfTicks != 0;
    // Clock changes flush the window before touching the clock generator.
    const auto rates = clocksDeferred ? deferredRates : chip.clocks();
    const uint64_t timebaseHz = 2ull * cpuHz;
    if (!clocksDeferred && !oracleTiming && rates.cpu)
        lastRunningHalfTicks = rates.cpu == cpuHz ? 2 : timebaseHz / rates.cpu;

    if (idleSkip && budgetTicks > 1 && !rates.cpu) {
        const uint64_t duration = idleDuration(budgetTicks, rates);
        if (duration >= 2 * lastRunningHalfTicks) {
            idleSteps += duration / lastRunningHalfTicks;
            chip.clearBusTiming();
            advanceClocks(rates, duration);
            elapsedHalfTicks += duration;
            previousQuietStep = false;
            return chip.busFault() ? Sh7707::Soc::Step::busFault : Sh7707::Soc::Step::halted;
        }
    }

    struct Context {
        Machine& machine;
        Sh7707::ClockRates rates;
        uint64_t budget;
    };
    const auto pc = chip.cpu().registers().pc;
    const auto loop = debugStep ? Sh3::RomLoop::none : delayLoop && pc == delayLoopAddress ? Sh3::RomLoop::delay :
                      fillLoop && pc == fillLoopAddress ? Sh3::RomLoop::fill : Sh3::RomLoop::none;
    constexpr uint64_t delayLoopLimit = 65536;
    const uint64_t limit = loop == Sh3::RomLoop::delay ? delayLoopLimit :
                           (loop == Sh3::RomLoop::none && fastOn) ? 1024 : 256;
    Context context{*this, rates, std::min(budgetTicks, limit)};
    // Both engines run the block runner; Exact keeps its shorter step limit.
    const auto result = chip.step(runnerOn && !debugStep, {&context, [](void* opaque) {
        const auto& context = *static_cast<Context*>(opaque);
        auto& machine = context.machine;
        if (context.budget < 2) return 0u;
        const auto now = machine.elapsedHalfTicks;
        if (!machine.updateDeadline(context.rates)) return 0u;
        // Leave the boundary instruction to the interpreter if it could cross the
        // requested stop tick. This also preserves the probe's end-of-run state.
        const auto budget = 2 * context.budget - (now & 1) - 1;
        return unsigned(std::min(budget, machine.executionDeadline - now) / machine.lastRunningHalfTicks);
    }, loop, !singleStep && !debugStep});
    if (result == Sh7707::Soc::Step::retired) {
        const auto& cpu = chip.cpu();
        retiredCount += cpu.retiredInstructions();
        const auto native = cpu.compiledInstructions();
        const auto shortPlan = cpu.shortPlanInstructions();
        if (native || shortPlan) {
            jitInstructions += native;
            shortInstructions += shortPlan;
        } else if (cpu.retiredInstructions() > 1 && !cpu.interpretedInstructions()) {
            loopInstructions += cpu.retiredInstructions();
        }
    }
    if (result == Sh7707::Soc::Step::busFault) return result;
    uint64_t duration = lastRunningHalfTicks;
    if (result != Sh7707::Soc::Step::halted) {
        duration *= chip.cpuCycles();
        if (chip.busCycles() && rates.bus) duration += chip.busCycles() * (timebaseHz / rates.bus);
    }
    if (deferredHalfTicks && result == Sh7707::Soc::Step::retired &&
        duration <= executionDeadline - elapsedHalfTicks) {
        deferredHalfTicks += duration;
        ++deferredSteps;
        elapsedHalfTicks += duration;
        return result;
    }

    const bool quiet = batchClocks && result == Sh7707::Soc::Step::retired &&
                       (deferredHalfTicks || chip.runningClocksCanWait());
    if (!(quiet && previousQuietStep && deferClocks(rates, duration))) {
        flushClocks();
        advanceClocks(rates, duration);
    }
    previousQuietStep = quiet;
    elapsedHalfTicks += duration;
    return chip.busFault() ? Sh7707::Soc::Step::busFault : result;
}

bool Machine::readPhysical(uint32_t address, unsigned size, uint32_t& value) const {
    if ((size != 1 && size != 2 && size != 4) || (address & (size - 1))) return false;

    if (readMap.read(address, size, value)) return true;
    if (address >= flashSize) return false;

    value = 0;
    for (unsigned i = 0; i < size; ++i) {
        const uint32_t offset = address + i;
        value |= uint32_t(offset < flash.size() ? flash[offset] : 0xff) << (i * 8);
    }
    return true;
}

bool Machine::insertStorage(unsigned socket, CfAta::Bus storage) {
    if (socket >= cards.size() || cardInserted(socket) || !storage.sectors ||
        storage.sectors > CfAta::maxSectors || !storage.read || !storage.write || !storage.flush) return false;
    flushClocks();
    cards[socket].storage = storage;
    resetCard(socket);
    return true;
}

bool Machine::insertIoCard(IoCard card) {
    if (cardInserted(pcCardSocket) || !card.access || !card.reset || !card.irq) return false;
    flushClocks();
    cards[pcCardSocket].io = card;
    resetCard(pcCardSocket);
    return true;
}

bool Machine::cardInserted(unsigned socket) const {
    return socket < cards.size() && (cards[socket].storage.sectors || cards[socket].io.access);
}

void Machine::ejectCard(unsigned socket) {
    if (!cardInserted(socket)) return;
    flushClocks();
    cards[socket] = {};
    refreshCardPins(socket);
}

void Machine::setStorageWritable(unsigned socket, bool writable) {
    if (socket >= cards.size() || !cards[socket].storage.sectors) return;
    flushClocks();
    auto& card = cards[socket];
    card.storage.writable = writable;
    if (!writable) card.ata.AbortWrite(card.storage);
    refreshCardPins(socket);
}

void Machine::resetCard(unsigned socket) {
    auto& card = cards[socket];
    card.ata = {};
    card.config = {};
    if (card.io.reset) card.io.reset(card.io.context);
    refreshCardPins(socket);
}

void Machine::refreshCardPins(unsigned socket) {
    if (socket >= cards.size()) return;
    flushClocks();
    uint8_t pins = 0xff;
    if (cardInserted(socket)) {
        const auto& card = cards[socket];
        const uint8_t control = chip.io().cardControl(socket);
        const bool reset = (control & 0x40) || card.config.ResetAsserted();
        const bool irq = !reset && (card.io.irq ? card.io.irq(card.io.context) : card.ata.Irq());
        // RDY provides a rising completion edge for the memory-only socket.
        const bool ready = socket == compactFlashSocket ? (irq || !card.ata.Writing()) : !irq;
        pins = 0x23 | (ready && !reset ? 0x80 : 0);
        if (card.storage.sectors && !card.storage.writable) pins |= 0x40;
    }
    chip.io().setCardPins(socket, pins);
}

void Machine::cardControlChanged(unsigned socket, uint8_t old, uint8_t value) {
    if (!(old & 0x40) && (value & 0x40)) resetCard(socket);
    else refreshCardPins(socket);
}

bool Machine::accessCard(uint32_t address, unsigned size, bool write, uint32_t& value) {
    const unsigned socket = address >= pcCardBase ? pcCardSocket : compactFlashSocket;
    uint32_t offset = address - (socket == pcCardSocket ? pcCardBase : cfBase);
    uint8_t bytes[4]{};
    for (unsigned i = 0; i < size; ++i) bytes[i] = write ? uint8_t(value >> (8 * i)) : 0xff;
    auto& card = cards[socket];
    const uint8_t control = chip.io().cardControl(socket);
    if (cardInserted(socket) && !(control & 0x40)) {
        constexpr uint32_t space = 0x1000000;
        const bool smallWindow = control & 8;
        const bool ioSpace = socket == pcCardSocket && offset >= 2 * space;
        const bool attribute = !ioSpace && (smallWindow ? offset < space : !(control & 1));
        const bool available = ioSpace ? offset < (smallWindow ? 3 : 4) * space : offset < 2 * space;
        if (available) {
            if (ioSpace) offset -= 2 * space;
            else if (smallWindow) offset &= space - 1;
            if (!ioSpace && !attribute)
                offset |= uint32_t(control & (smallWindow ? 6 : 4)) << 23;
            if (card.io.access && ioSpace) {
                if (card.config.IoMode() && !card.config.ResetAsserted())
                    card.io.access(card.io.context, false, offset, write, bytes, size);
            } else if (attribute) {
                for (unsigned i = 0; i < size; ++i) {
                    const auto reg = offset + i;
                    const bool wasReset = card.config.ResetAsserted();
                    if (card.io.access && (reg < CfConfig::base || reg > CfConfig::base + 6)) {
                        if (!wasReset) card.io.access(card.io.context, true, reg, write, bytes + i, 1);
                        continue;
                    }
                    if (card.storage.sectors && reg < CfConfig::base) {
                        if (!write && !wasReset && !(reg & 1) && reg / 2 < sizeof(hpCfCis))
                            bytes[i] = hpCfCis[reg / 2];
                        continue;
                    }
                    const bool irq = card.io.irq ? card.io.irq(card.io.context) : card.ata.PendingIrq();
                    const auto byte = card.config.Attribute(reg, write, bytes[i], true, !wasReset, irq);
                    if (!write) bytes[i] = byte;
                    if (write && !wasReset && card.config.ResetAsserted()) {
                        card.ata = {};
                        if (card.io.reset) card.io.reset(card.io.context);
                    }
                }
            } else if (card.storage.sectors && !card.config.ResetAsserted()) {
                const unsigned mode = card.config.IoMode();
                if (ioSpace) {
                    if (mode == 1 && offset < 0x400) offset &= 15;
                    else if (mode == 2 || mode == 3) {
                        const unsigned task = mode == 2 ? 0x1f0 : 0x170;
                        const unsigned control = mode == 2 ? 0x3f6 : 0x376;
                        if (offset == control) offset = 0x0e;
                        else if (offset - task < 8) offset -= task;
                        else offset = UINT32_MAX;
                    } else offset = UINT32_MAX;
                } else {
                    if (mode && (socket == pcCardSocket || mode != 1)) offset = UINT32_MAX;
                    if ((offset & ~0x3ffu) == 0x400) offset = 0;
                }
                if (offset < 16) {
                    // The CF task file finishes commands synchronously. Latch the RDY edge.
                    if (socket == compactFlashSocket && write && offset == 7)
                        chip.io().setCardPins(socket, card.storage.writable ? 0x23 : 0x63);
                    card.ata.Access(card.storage, offset, size, write, bytes);
                }
            }
        }
        refreshCardPins(socket);
    }
    if (!write) {
        value = 0;
        for (unsigned i = 0; i < size; ++i) value |= uint32_t(bytes[i]) << (8 * i);
    }
    return true;
}

bool Machine::read(uint32_t address, unsigned size, uint32_t& value) {
    if (readPhysical(address, size, value)) return true;
    flushClocks();
    if (cardAddress(address)) return accessCard(address, size, false, value);

    const unsigned offset = address - asicBase;
    if (size != 1 || !asicRegister(offset)) return false;
    switch (offset) {
        case command: value = 0; break;
        case debugStatus:
        case debugBankStatus: value = 0x02; break;
        case linkStatus: value = 0x08 | ((asic[linkControl] & 0x40) ? 0 : 0x02); break;
        default: value = asic[offset]; break;
    }
    return true;
}

bool Machine::write(uint32_t address, unsigned size, uint32_t value) {
    if (dramAddress(address)) {
        for (unsigned i = 0; i < size; ++i)
            ram[(address + i - ramBase) % ramBytes] = uint8_t(value >> (i * 8));
        return true;
    }
    flushClocks();
    if (cardAddress(address)) return accessCard(address, size, true, value);

    const unsigned offset = address - asicBase;
    if (size != 1 || !asicRegister(offset)) return false;
    if (offset == debugData) {
        debug.push_back(char(value & 0xff));
    } else {
        asic[offset] = uint8_t(value);
    }
    return true;
}

bool Machine::displayActive() const { return !powerSleeping() && activeFrame(chip.lcdFrame()); }

bool Machine::backlightOn() const {
    const auto& io = chip.io();
    return (io.gpioOutputMask(Port::c) & backlightPin) && !(io.gpioOutput(Port::c) & backlightPin);
}

uint32_t Machine::panelPixel(uint8_t grey, bool backlight) {
    if (!backlight) return 0xff000000u | (uint32_t(grey) * 0x010101);
    // Frond's frame stores red, green and blue in the lowest three bytes.
    return 0xff000000u | (uint32_t(grey) * 245 / 255 << 16) |
           (uint32_t(grey) * 250 / 255 << 8) | (uint32_t(grey) * 216 / 255);
}

bool Machine::screen(std::vector<uint8_t>& grey) const {
    const auto frame = chip.lcdFrame();
    if (powerSleeping() || !activeFrame(frame)) return false;

    const unsigned pixelsPerByte = 8 / frame.bitsPerPixel;
    const unsigned bytesPerLine = frame.width / pixelsPerByte;
    const unsigned lineCount = frame.mode == 2 ? frame.height / 2 : frame.height;
    const unsigned panelBytes = lineCount * bytesPerLine;
    if (frame.bytesPerScreen < frame.height * bytesPerLine ||
        !dramAddress(frame.upperAddress) || !dramAddress(frame.upperAddress + panelBytes - 1) ||
        (frame.mode == 2 &&
         (!dramAddress(frame.lowerAddress) || !dramAddress(frame.lowerAddress + panelBytes - 1))))
        return false;

    grey.resize(screenWidth * screenHeight);
    const auto& palette = chip.lcdPalette();
    const unsigned byteXor = frame.linearByteAddress ? 0 : 3;
    const unsigned pixelMask = (1u << frame.bitsPerPixel) - 1;
    const auto& io = chip.io();
    const int contrast = io.dacOutputEnabled(0) ? io.dacLevel(0) - defaultContrast : 0;
    std::array<uint8_t, 16> ramp{};
    for (unsigned i = 0; i <= pixelMask; ++i) {
        const int level = 255 - (palette[i] & 0xf) * 17;
        ramp[i] = std::clamp(128 + (level - 128) * (256 + contrast) / 256, 0, 255);
    }
    for (unsigned y = 0; y < screenHeight; ++y) {
        const uint32_t panel = y < lineCount ? frame.upperAddress : frame.lowerAddress;
        const unsigned line = (y % lineCount) * bytesPerLine;
        for (unsigned x = 0; x < screenWidth; ++x) {
            const auto byte = ram[(panel - ramBase + line + ((x / pixelsPerByte) ^ byteXor)) % ramBytes];
            const unsigned shift = (pixelsPerByte - 1 - x % pixelsPerByte) * frame.bitsPerPixel;
            grey[y * screenWidth + x] = ramp[(byte >> shift) & pixelMask];
        }
    }
    return true;
}

}  // namespace HpLx
