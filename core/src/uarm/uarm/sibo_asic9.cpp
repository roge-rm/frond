#include "sibo_asic9.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace sibo {
namespace {
constexpr uint16_t lowLane = 0x00ff;
constexpr uint16_t highLane = 0xff00;
constexpr uint16_t bothLanes = 0xffff;
constexpr uint16_t watchdogNmi = 0x0001;
constexpr uint16_t protectionNmi = 0x0002;
constexpr uint16_t doorNmi = 0x0004;
constexpr uint16_t batteryNmi = 0x0008;
constexpr uint16_t doorSwitch = 0x0010;
constexpr uint16_t mainsPresent = 0x0020;
constexpr uint16_t keyboardActive = 0x0080;
constexpr uint16_t codecFifoBlocked = 0x0800;
constexpr uint16_t noBattery = 0x1000;
constexpr uint16_t resetFlag = 0x2000;
constexpr uint16_t startFlags = 0xc000;
constexpr uint16_t armStandby = 0x0040;
constexpr uint16_t zeroIsGrey = 0x0080;
constexpr uint16_t enableDoorNmi = 0x0100;
constexpr uint16_t enableBatteryNmi = 0x0200;
constexpr uint16_t enableLcd = 0x0400;
constexpr uint16_t enableSound = 0x0800;
constexpr uint16_t frc1Prescale = 0x1000;
constexpr uint16_t frc1HighRate = 0x2000;
constexpr uint16_t frc2Prescale = 0x4000;
constexpr uint16_t frc2HighRate = 0x8000;
constexpr uint16_t buzzerToggle = 0x0010;
constexpr uint16_t buzzerCounter = 0x0020;
constexpr uint16_t soundPlayback = 0x0080;
constexpr uint16_t slaveInterruptEnable = 0x8000;
constexpr uint16_t serialClockEnable = 0x0100;
constexpr unsigned lcdBase = 0x400;
constexpr unsigned watchdogPeriod = Asic9::oscillatorHz / 4;
constexpr unsigned codecPeriod = Asic9::oscillatorHz / 8000;
constexpr unsigned serialFrameClocks = 24; // 12 bits at 3.84 MHz

std::string portError(uint16_t port, bool write) {
    char message[48];
    std::snprintf(message, sizeof(message), "ASIC9 unmapped %s at port 0x%04x",
                  write ? "write" : "read", unsigned(port));
    return message;
}

void merge(uint16_t& reg, uint16_t value, uint16_t lanes) {
    reg = (reg & ~lanes) | (value & lanes);
}
}

UnmappedAsic9Port::UnmappedAsic9Port(uint16_t address, bool writing)
    : std::runtime_error(portError(address, writing)), port(address), write(writing) {}

Asic9::Asic9(std::vector<uint8_t>& ram, const std::vector<uint8_t>& rom,
             unsigned ramBankBytes, Pins* pins, bool cold, uint32_t cpuHz, bool mx, bool asic1)
    : ram(ram), rom(rom), ramBankBytes(ramBankBytes),
      ramBanks(ramBankBytes ? ram.size() / ramBankBytes : 0),
      rateDivisor(cpuHz / std::gcd(cpuHz, oscillatorHz)),
      rateMultiplier(oscillatorHz / std::gcd(cpuHz, oscillatorHz)), pins(pins), mx(mx), asic1(asic1), coldStart(cold),
      status(mainsPresent | resetFlag | (cold ? startFlags : 0)) {
    if (!cpuHz)
        throw std::invalid_argument("Invalid ASIC9 CPU clock");
    if (asic1) {
        if ((ram.size() != 0x20000 && ram.size() != 0x40000) || rom.size() != 0x80000 || mx)
            throw std::invalid_argument("Invalid ASIC1 memory geometry");
        nextEvent = clocksToPeripheralEvent();
        return;
    }
    if ((ramBankBytes != 0x10000 && ramBankBytes != 0x40000 &&
         ramBankBytes != 0x100000 && ramBankBytes != 0x400000) ||
        ram.empty() || ram.size() % ramBankBytes || ram.size() / ramBankBytes > 4)
        throw std::invalid_argument("Invalid ASIC9 RAM geometry");
    if (rom.size() < 0x60000 || (rom.size() & (rom.size() - 1)) || rom.size() > 0x800000)
        throw std::invalid_argument("Invalid ASIC9 ROM size");
}

uint64_t Asic9::Clock::elapse(uint64_t clocks, uint32_t period) {
    const uint32_t remainder = phase + clocks % period;
    phase = remainder % period;
    return clocks / period + remainder / period;
}

uint64_t Asic9::Counter::count(uint64_t pulses, bool prescale) {
    if (pulses < value) {
        value -= pulses;
        return 0;
    }
    const uint32_t span = prescale ? uint32_t(reload) + 1 : 0x10000;
    const bool reachedZero = value != 0;
    const uint64_t afterZero = pulses - value;
    value = (span - afterZero % span) % span;
    return afterZero / span + reachedZero;
}

uint64_t Asic9::Counter::untilZero(unsigned period, bool prescale) const {
    const auto pulses = value ? value : prescale ? uint32_t(reload) + 1 : 0x10000u;
    return uint64_t(pulses) * period - clock.phase;
}

unsigned Asic9::tickPeriod() const {
    return oscillatorHz / (asic1 && !(control & 2) ? 4 : 32);
}

unsigned Asic9::frcPeriod() const {
    if (asic1) return control & 4 ? 15 : oscillatorHz / 4;
    return control & frc1HighRate ? 15 : oscillatorHz;
}

bool Asic9::frcPrescale() const { return control & (asic1 ? 1 : frc1Prescale); }

uint64_t Asic9::clocksToPeripheralEvent() const {
    uint64_t next = std::min({
        uint64_t(tickPeriod() - tickClock.phase),
        frc1.untilZero(frcPeriod(), frcPrescale()),
        frc2.untilZero(control & frc2HighRate ? 15 : 7500, control & frc2Prescale),
    });
    if (!standbyArmed())
        next = std::min(next, watchdogDeadline - peripheralClocks);
    if (asic1 ? pins && toneHz[0] : control & enableSound)
        next = std::min(next, uint64_t(codecPeriod - codecClock.phase));
    if (serialClocks)
        next = std::min(next, uint64_t(serialClocks));
    for (const auto* slave : slaves) {
        if (slave) next = std::min(next, slave->serialEvent() - peripheralClocks);
    }
    if (expansionIo) next = std::min(next, expansionIo->deadline() - peripheralClocks);
    return next;
}

uint64_t Asic9::clocksToEvent() const {
    return ((nextEvent - deferredClocks) * rateDivisor - clockRemainder + rateMultiplier - 1) / rateMultiplier;
}

void Asic9::advanceCpu(uint64_t clocks) {
    cpuTicks += clocks;
    if (rateDivisor != rateMultiplier) {
        const auto scaled = clocks * rateMultiplier + clockRemainder;
        clockRemainder = scaled % rateDivisor;
        clocks = scaled / rateDivisor;
    }
    deferredClocks += clocks;
    if (deferredClocks >= nextEvent) synchronize();
}

bool Asic9::standbyArmed() const { return asic1 ? !(bootLatch & 0x20) && post == 0xf0 : control & armStandby; }

unsigned Asic9::waitStates(bool io) const {
    if (asic1) return 0;
    // A9WControl bits 1 and 2 disable the I/O and memory waits respectively.
    return !(control & (io ? 0x0002 : 0x0004));
}

const uint8_t* Asic9::romPage(uint32_t address) const {
    if (address < 0x80000) return nullptr;
    const auto mapped = translated(address & 0xf0000);
    if (mapped < 0x800000) return nullptr;
    return rom.data() + (mapped & (rom.size() - 1));
}

bool Asic9::blockIoSafe(uint16_t port, bool write) const {
    if (asic1) return write && port == 0x10;
    // The watchdog expires on the 32 Hz tick grid, which already bounds the block.
    return write ? port == 0x10 : port == 0x80 || port == 0x82;
}

void Asic9::advanceBlock(unsigned clocks) {
    advanceCpu(uint64_t(clocks) * clockDivider());
}

bool Asic9::advanceRepeat(v30::Cpu& cpu, unsigned clocks) {
    advanceCpu(uint64_t(clocks) * repeatDivider);
    repeatDivider = clockDivider();
    if (takeNmi())
        cpu.nmi();
    cpu.irq(irqVector());
    return true;
}

void Asic9::advance(uint64_t clocks) {
    deferredClocks += clocks;
    synchronize();
}

void Asic9::synchronize() {
    if (!deferredClocks) return;
    const auto elapsed = deferredClocks;
    deferredClocks = 0;
    if (pins && (extra & (asic1 ? 0x10 : buzzerCounter))) {
        // Deliver each buzzer edge in order with the codec samples, even if a CPU step spans several.
        uint64_t remaining = elapsed;
        while (remaining) {
            const auto frc = frc1.untilZero(frcPeriod(), frcPrescale());
            const auto slice = std::min(remaining, frc);
            elapse(slice);
            remaining -= slice;
        }
    } else {
        elapse(elapsed);
    }
    nextEvent = elapsed < nextEvent ? nextEvent - elapsed : clocksToPeripheralEvent();
}

void Asic9::elapse(uint64_t clocks) {
    if (tickClock.elapse(clocks, tickPeriod()))
        setInterrupt(Interrupt::tick, true);

    const auto first = frc1.count(frc1.clock.elapse(clocks, frcPeriod()), frcPrescale());
    if (first)
        setInterrupt(Interrupt::frc1, true);
    if (!asic1 && frc2.count(frc2.clock.elapse(clocks, control & frc2HighRate ? 15 : 7500),
                   control & frc2Prescale))
        setInterrupt(Interrupt::frc2, true);

    peripheralClocks += clocks;
    // The guest leaves FRC1 running for alarms while standby stops the watchdog.
    if (standbyArmed()) {
        watchdogDeadline += clocks;
    } else if (peripheralClocks >= watchdogDeadline) {
        raiseNmi(watchdogNmi);
        watchdogDeadline = peripheralClocks - (peripheralClocks - watchdogDeadline) % oscillatorHz + oscillatorHz;
    }
    rtc += rtcClock.elapse(clocks, oscillatorHz);

    const auto samples = codecClock.elapse(clocks, codecPeriod);
    if (asic1) {
        if (pins && toneHz[0] && samples) renderTone(samples);
    } else if ((control & enableSound) && samples) {
        sound(samples);
    }
    if ((first & 1) && (extra & (asic1 ? 0x10 : buzzerCounter)))
        driveBuzzer(!buzzerLevel, peripheralClocks);
    if (expansionIo && expansionIo->deadline() <= peripheralClocks) expansionIo->advance(peripheralClocks);
    serialClocks -= std::min<uint64_t>(serialClocks, clocks);
    for (auto* slave : slaves) {
        if (slave && slave->serialEvent() <= peripheralClocks) slave->advanceSerial(peripheralClocks);
    }
}

int Asic9::irqVector() const {
    const unsigned active = pending & mask;
    if (!active)
        return -1;
    const unsigned bit = __builtin_ctz(active);
    return inService & ((2u << bit) - 1) ? -1 : bit >= 8 ? 0x76 + (bit - 8) : 0x78 + bit;
}

void Asic9::acknowledgeIrq(unsigned vector) {
    if (vector >= 0x78 && vector <= 0x7f)
        inService |= 1u << (vector - 0x78);
    else if (mx && (vector == 0x76 || vector == 0x77))
        inService |= 1u << (vector - 0x76 + 8);
}

bool Asic9::takeNmi() {
    const bool latched = pendingNmi;
    pendingNmi = false;
    return latched;
}

void Asic9::setStatus(uint16_t bit, bool active) {
    status = active ? status | bit : status & ~bit;
}

void Asic9::raiseNmi(uint16_t bit) {
    if (!(status & 0x000f))
        pendingNmi = true;
    status |= bit;
}

void Asic9::setInterrupt(Interrupt interrupt, bool active) {
    constexpr unsigned asic1Bits[] = {6, 0, 4, 1, 2, 3, 5, 7, 8, 9};
    const unsigned bit = 1u << (asic1 ? asic1Bits[unsigned(interrupt)] : unsigned(interrupt));
    pending = active ? pending | bit : pending & ~bit;
}

void Asic9::externalInterrupt(unsigned input, bool active) {
    if (input > 2)
        throw std::out_of_range("ASIC9 external interrupt");
    setInterrupt(Interrupt(unsigned(Interrupt::external0) + input), active);
}

void Asic9::mxUartInterrupt(bool uartB, bool active) {
    if (asic1) return;
    setInterrupt(uartB ? Interrupt::mxUartB : Interrupt::mxUartA, active);
}

void Asic9::slaveInterrupt(bool active) {
    slaveLine = active;
    if (asic1) active = onKey || (active && (indexedAsic2[0] & 0x40));
    setInterrupt(Interrupt::slave, active && (asic1 || (extra & slaveInterruptEnable)));
}

void Asic9::setMains(bool present) {
    setStatus(mainsPresent, present);
    if (asic1) externalInterrupt(0, present);
}

void Asic9::setBattery(bool present, bool critical) {
    // The ROM clears the removal latch and reads it again to detect new cells.
    if (!present) status |= noBattery;
    batteryPresent = present;
    batteryNmiWaiting = critical && (!criticalBattery || batteryNmiWaiting);
    criticalBattery = critical;
    checkBatteryNmi();
}

void Asic9::checkBatteryNmi() {
    if (batteryNmiWaiting && (asic1 ? post == 0xf0 : bool(control & enableBatteryNmi))) {
        raiseNmi(batteryNmi);
        batteryNmiWaiting = false;
    }
}

void Asic9::updateAsic2DoorNmi() {
    if ((asic2Control & 0x10) && doorOpen) {
        raiseNmi(doorNmi);
    } else if (status & doorNmi) {
        status &= ~doorNmi;
        if (!(status & 0x000f)) pendingNmi = false;
    }
}

void Asic9::setDoor(bool open) {
    if (asic1) {
        doorOpen = open;
        updateAsic2DoorNmi();
        return;
    }
    setStatus(doorSwitch, open);
    if (open != doorOpen && (control & enableDoorNmi))
        raiseNmi(doorNmi);
    doorOpen = open;
}

void Asic9::setKeyboard(bool active, bool wake) {
    if (asic1) {
        onKey |= wake;
        slaveInterrupt(slaveLine);
        return;
    }
    setStatus(keyboardActive, active);
    externalInterrupt(0, wake);
}

uint32_t Asic9::translated(uint32_t address) const {
    if (asic1) return address >= 0x80000 ? address | 0xf00000 : address;
    const unsigned page = address >> 16;
    switch (page) {
    case 6: return (uint32_t(ramPages & 0xff) << 16) | (address & 0xffff);
    case 7: return (uint32_t(ramPages >> 8) << 16) | (address & 0xffff);
    case 8: return (uint32_t(romPages & 0xff) << 16) | (address & 0xffff);
    case 9: return (uint32_t(romPages >> 8) << 16) | (address & 0xffff);
    default: return page >= 10 ? address | 0xf00000 : address;
    }
}

size_t Asic9::ramIndex(uint32_t address) const {
    if (asic1) return address;
    if (mx) {
        if (address < ram.size()) return address;
        // Port 30 selects the DRAM aperture. A larger aperture mirrors the fitted RAM
        // within its first bank, which the boot ROM tests before counting banks.
        const unsigned aperture = 1u << (19 + 2 * (mxMemoryControl >> 14));
        return address < aperture ? address & (ram.size() - 1) : ram.size();
    }
    const unsigned bank = (address >> ramWindowShift) & 3;
    return bank < ramBanks ? size_t(bank) * ramBankBytes + (address & ramOffsetMask) : ram.size();
}

uint8_t Asic9::readRam(uint32_t address) const {
    const size_t index = ramIndex(address);
    return index < ram.size() ? ram[index] : 0xff;
}

uint8_t Asic9::read8(uint32_t address) {
    address &= 0xfffff;
    const uint32_t mapped = translated(address);
    if (address < 0x80000)
        return readRam(mapped);
    return mapped >= 0x800000 ? rom[mapped & (rom.size() - 1)] : 0xff;
}

uint16_t Asic9::read16(uint32_t address) {
    if (address & 1) return Bus::read16(address);
    address &= 0xfffff;
    const uint32_t mapped = translated(address);
    if (address < 0x80000) {
        const auto index = ramIndex(mapped);
        return index < ram.size() ? ram[index] | (ram[index + 1] << 8) : 0xffff;
    }
    if (mapped < 0x800000) return 0xffff;
    const auto index = mapped & (rom.size() - 1);
    return rom[index] | (rom[index + 1] << 8);
}

bool Asic9::rejectWrite(uint32_t mapped) {
    if (!protection) return false;
    const uint32_t lower = uint32_t(protectLower) << 4;
    const uint32_t upper = (uint32_t(protectUpper) << 4) | 0xf;
    // The MX allows a process to write the first word of its data segment.
    const uint32_t first = lower + (mx ? 0 : 2);
    if (mapped >= first && mapped <= upper) return false;
    raiseNmi(protectionNmi);
    return true;
}

void Asic9::write16(uint32_t address, uint16_t value) {
    if (address & 1) {
        Bus::write16(address, value);
        return;
    }
    address &= 0xfffff;
    const uint32_t mapped = translated(address);
    if (rejectWrite(mapped) || address >= 0x80000) return;
    const auto index = ramIndex(mapped);
    if (index < ram.size()) {
        ram[index] = value;
        ram[index + 1] = value >> 8;
    }
}

void Asic9::write8(uint32_t address, uint8_t value) {
    address &= 0xfffff;
    const uint32_t mapped = translated(address);
    if (rejectWrite(mapped)) return;
    if (address < 0x80000) {
        const size_t index = ramIndex(mapped);
        if (index < ram.size())
            ram[index] = value;
    }
}

bool Asic9::lcdEnabled() const { return control & (asic1 ? 0x20 : enableLcd); }

unsigned Asic9::lcdWidth() const {
    if (asic1) return 240;
    return ((lcdSize >> 11) + 1) * 32;
}

unsigned Asic9::lcdHeight() const {
    if (asic1) return 80;
    return ((lcdSize & 0x7ff) + 1) * 128 / lcdWidth();
}

Asic9::Shade Asic9::pixel(unsigned x, unsigned y) const {
    if (!lcdEnabled() || x >= lcdWidth() || y >= lcdHeight())
        return Shade::white;

    const unsigned offset = lcdBase + y * (asic1 ? (((lcdSize >> 10) & 31) + 1) * 4 : lcdWidth() / 8) + x / 8;
    const unsigned planeBytes = ((lcdSize & 0x7ff) + 1) * 16;
    const unsigned bit = 1u << (x % 8);
    if (readRam(offset) & bit)
        return Shade::black;
    return (!asic1 && !(control & zeroIsGrey) && (readRam(offset + planeBytes) & bit))
        ? Shade::grey : Shade::white;
}

uint8_t Asic9::columns() const {
    const unsigned col = extra & 15;
    if (col == 0)
        return 0xff;
    return col >= 8 ? 1u << (col - 8) : 0;
}

void Asic9::driveBuzzer(bool level, uint64_t clocks) {
    if (level != buzzerLevel && pins)
        pins->buzzer(level, clocks);
    buzzerLevel = level;
}

uint8_t Asic9::popCodec() {
    if (!codecSize)
        return 0;
    const uint8_t sample = codec[codecHead];
    codecHead = (codecHead + 1) % codec.size();
    --codecSize;
    return sample;
}

void Asic9::pushCodec(uint8_t sample) {
    if (codecSize == codec.size())
        return;
    codec[(codecHead + codecSize) % codec.size()] = sample;
    ++codecSize;
}

bool Asic9::recording() const {
    return !asic1 && (control & enableSound) && !(extra & soundPlayback);
}

void Asic9::setTone(uint8_t code) {
    // PCD3311 parallel input codes, with frequencies in hundredths of a hertz.
    constexpr unsigned dtmf[] = {69790, 77046, 85045, 94323, 120645, 134166, 148221, 163824};
    constexpr std::array<unsigned, 2> pairs[] = {
        {3,5}, {0,4}, {0,5}, {0,6}, {1,4}, {1,5}, {1,6}, {2,4},
        {2,5}, {2,6}, {0,7}, {1,7}, {2,7}, {3,7}, {3,4}, {3,6},
    };
    constexpr unsigned single[] = {
        0,0,0,0,187510,197000,235810,247040,
        dtmf[0],dtmf[1],dtmf[2],dtmf[3],dtmf[4],dtmf[5],dtmf[6],dtmf[7],
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
        0,0,0,0,129694,210314,119717,219201,97882,117903,107333,126530,165566,185277,202120,222332,
        62250,65950,69790,74110,78210,83230,87930,93190,
        98500,104450,111170,124510,131890,140210,157200,176850,
    };
    code &= 0x3f;
    if (code >= 0x10 && code <= 0x1f) {
        const auto pair = pairs[code - 0x10];
        toneHz = {dtmf[pair[0]], dtmf[pair[1]]};
    } else {
        toneHz = {single[code], 0};
    }
    tonePhase = {};
    if (pins && !toneHz[0]) pins->tone(0, peripheralClocks);
}

void Asic9::renderTone(uint64_t samples) {
    constexpr unsigned phaseScale = 8000 * 100;
    constexpr double radians = 6.283185307179586 / phaseScale;
    uint64_t time = peripheralClocks - codecClock.phase - (samples - 1) * codecPeriod;
    const double gain = (4 - ((indexedAsic2[2] >> 5) & 3)) / 4.0;
    while (samples--) {
        tonePhase[0] = (tonePhase[0] + toneHz[0]) % phaseScale;
        tonePhase[1] = (tonePhase[1] + toneHz[1]) % phaseScale;
        pins->tone(static_cast<int16_t>(gain * (1800 * std::sin(radians * tonePhase[0]) +
                                             2250 * std::sin(radians * tonePhase[1]))), time);
        time += codecPeriod;
    }
}

void Asic9::sound(uint64_t samples) {
    if (extra & soundPlayback) {
        uint64_t time = peripheralClocks - codecClock.phase - (samples - 1) * codecPeriod;
        while (samples-- && codecSize) {
            const uint8_t sample = popCodec();
            if (pins)
                pins->play(sample, time);
            time += codecPeriod;
        }
    } else {
        while (samples-- && codecSize < codec.size())
            pushCodec(pins ? pins->record() : 0xd5);
    }
    setInterrupt(Interrupt::codec, true);
}

void Asic9::connectSerial(unsigned channel, SerialSlave* slave) {
    if (channel >= (asic1 ? 8u : 5u)) throw std::out_of_range("SIBO serial channel");
    synchronize();
    if (auto* previous = slaves.at(channel)) previous->setSerialClock(false, peripheralClocks);
    slaves[channel] = slave;
    if (slave) slave->setSerialClock(continuousClock(channel), peripheralClocks);
    serialTimingChanged();
}

void Asic9::connectExpansionIo(ExpansionIo* io) {
    synchronize();
    expansionIo = io;
    serialTimingChanged();
}

void Asic9::serialTimingChanged() {
    nextEvent = clocksToPeripheralEvent();
}

bool Asic9::selected(unsigned channel) const {
    if (!asic1) return channelSelect & (1u << channel);
    if (channel >= 1 && channel <= 4) return channelSelect & (1u << (channel - 1));
    return ((channelSelect >> 4) & 7) == (channel == 0 ? 4 : channel);
}

bool Asic9::continuousClock(unsigned channel) const {
    if (!asic1) return extra & (serialClockEnable << channel);
    if (channel >= 1 && channel <= 4) return indexedAsic2[1] & (1u << (channel - 1));
    return channel >= 5 && (extra & (1u << channel));
}

unsigned Asic9::frameClocks() const {
    constexpr unsigned clocks[] = {60, 60, 360, 24};
    return asic1 ? clocks[(keySelect >> 4) & 3] : serialFrameClocks;
}

void Asic9::updateSerialClocks() {
    for (unsigned channel = 0; channel < slaves.size(); ++channel)
        if (slaves[channel]) slaves[channel]->setSerialClock(continuousClock(channel), peripheralClocks);
}

uint8_t Asic9::readAsic2(uint16_t port) {
    switch (port) {
    case 0x80: return asic2Index;
    case 0x82: return asic2Index == 2 ? 0 : indexedAsic2[asic2Index];
    case 0x84: {
        if (!pins) return 0;
        const unsigned column = keySelect & 15;
        if (column >= 1 && column <= 10) return pins->keyboardColumn(column - 1);
        uint8_t keys = 0;
        if (column == 15) {
            for (unsigned i = 0; i < 10; ++i) keys |= pins->keyboardColumn(i);
        }
        return keys;
    }
    case 0x86: return (doorOpen ? 1 : 0) | (criticalBattery ? 0x20 : 0);
    case 0x88: {
        const uint8_t flags = (onKey ? 1 : 0) | (resetFlagAsic2 ? 4 : 0) | (busy() ? 0x10 : 0) | (slaveLine ? 0x20 : 0);
        onKey = resetFlagAsic2 = false;
        slaveInterrupt(slaveLine);
        return flags;
    }
    case 0x8a: {
        const uint8_t result = serialData;
        if ((serialControl & 0xf0) == 0xd0) {
            synchronize();
            serialData = receive();
            serialTimingChanged();
        }
        return result;
    }
    case 0x8c:
        return (indexedAsic2[2] & indexedAsic2[3]) |
               (((criticalBattery || !batteryPresent ? 2 : 3) | (coldStart ? 0 : 4) |
                 (status & mainsPresent ? 0 : 8)) & ~indexedAsic2[3]);
    default: return 0;
    }
}

void Asic9::writeAsic2(uint16_t port, uint8_t value) {
    synchronize();
    switch (port) {
    case 0x80: asic2Index = value & 3; break;
    case 0x82:
        indexedAsic2[asic2Index] = value;
        if (asic2Index == 0) slaveInterrupt(slaveLine);
        if (asic2Index == 1) updateSerialClocks();
        break;
    case 0x84: keySelect = value; break;
    case 0x86:
        extra = value;
        if (!(extra & 0x10)) driveBuzzer(extra & 4, peripheralClocks);
        updateSerialClocks();
        break;
    case 0x88:
        asic2Control = value;
        updateAsic2DoorNmi();
        if (value & 1) transmit(SerialSlave::Frame::null, 0);
        break;
    case 0x8a:
        if ((serialControl & 0xc0) == 0x80) {
            if (selected(0) && !slaves[0]) {
                if ((serialControl & 15) == 0) powerControl = value;
                if ((serialControl & 15) == 1) powerDac = value;
            }
            transmit(SerialSlave::Frame::data, value);
        }
        break;
    case 0x8c:
        serialControl = value;
        transmit(SerialSlave::Frame::control, value);
        if (value & 0x40) {
            serialData = receive();
            serialClocks += frameClocks();
            if (selected(0) && !slaves[0]) {
                const unsigned adcSelect = (powerDac >> 5) & 3;
                if (value == 0x43) serialData |= 0x80;
                if (value == 0xc0 && adcSelect != 2) serialData |= 0xff;
                if (value == 0xc1) {
                    serialData |= adcSelect == 2 ? 0 : 7;
                    if (powerControl & 4) serialData |= 0x20;
                    if (coldStart) serialData |= 0x40;
                }
            }
        }
        break;
    case 0x8e: channelSelect = value; break;
    }
    serialTimingChanged();
}

void Asic9::transmit(SerialSlave::Frame frame, uint8_t value) {
    serialClocks = frameClocks();
    for (unsigned channel = 0; channel < slaves.size(); ++channel) {
        if (selected(channel) && slaves[channel])
            slaves[channel]->transmit(frame, value);
    }
}

uint8_t Asic9::receive() {
    serialClocks = frameClocks();
    uint8_t value = 0;
    for (unsigned channel = 0; channel < slaves.size(); ++channel) {
        if (selected(channel) && slaves[channel])
            value |= slaves[channel]->receive();
    }
    return value;
}

uint8_t Asic9::in8(uint16_t port) {
    const unsigned shift = (port & 1) * 8;
    return readPort(port & ~1u, lowLane << shift) >> shift;
}

void Asic9::out8(uint16_t port, uint8_t value) {
    const unsigned shift = (port & 1) * 8;
    writePort(port & ~1u, uint16_t(value) << shift, lowLane << shift);
}

uint16_t Asic9::in16(uint16_t port) {
    if (port & 1)
        return Bus::in16(port);
    return readPort(port, bothLanes);
}

void Asic9::out16(uint16_t port, uint16_t value) {
    if (port & 1)
        Bus::out16(port, value);
    else
        writePort(port, value, bothLanes);
}

uint16_t Asic9::readPort(uint16_t port, uint16_t lanes) {
    if (asic1 && port >= 0x80) {
        if (port <= 0x8e && (lanes & lowLane)) return 0xff00 | readAsic2(port);
        return 0xffff;
    }
    if (mx && port >= 0x30 && port < 0x3e)
        return port == 0x30 ? mxMemoryControl : mxRegisters[(port - 0x30) / 2];
    const bool uart = mx && port >= 0x40 && port < 0x60;
    if (expansionIo && (uart || (!mx && port >= 0x100 && port < 0x120))) {
        synchronize();
        const uint16_t value = lanes & lowLane ? expansionIo->read((port - (uart ? 0x40 : 0x100)) / 2) : 0xff;
        serialTimingChanged();
        return 0xff00 | value;
    }
    switch (port) {
        case 0x12: case 0x1e: case 0x1a:
            synchronize();
            break;
    }
    switch (port) {
    case 0x00: return 0;
    case 0x02:
        return asic1 ? control | (status & watchdogNmi ? 0x0100 : 0) |
                       (status & (doorNmi | batteryNmi) ? 0x0200 : 0) : control;
    case 0x04: {
        // The kernel writes until the playback FIFO is full and reads until the record FIFO is empty.
        const bool blocked = extra & soundPlayback ? codecSize == codec.size() : recording() && !codecSize;
        const uint16_t value = status | (blocked ? codecFifoBlocked : 0);
        if (lanes & highLane)
            status &= ~resetFlag;
        return value;
    }
    case 0x06: return pending & mask;
    case 0x08: return mask;
    case 0x12: return frc1.value;
    case 0x14:
        if (lanes & lowLane)
            protection = false;
        return 0;
    case 0x1a: return lanes & lowLane ? popCodec() : 0;
    case 0x1e: return frc2.value;
    case 0x20:
        return (dataAB & directionAB) | ((pins ? pins->portAB(columns()) : 0) & ~directionAB);
    case 0x22: return directionAB;
    case 0x24:
        return (dataCD & ~directionCD) | ((pins ? pins->portCD() : 0) & directionCD);
    case 0x26: return directionCD;
    case 0x28: return ramPages;
    case 0x2a: return romPages;
    case 0x2c: return extra;
    case 0x2e: return pump;
    case 0x80: case 0x82: {
        const uint32_t current = rtc + (rtcClock.phase + deferredClocks) / oscillatorHz;
        return current >> (port == 0x82 ? 16 : 0);
    }
    case 0x86: return bootLatch | (pins ? uint16_t(pins->powerInputs()) << 8 : 0);
    case 0x88: return 0;
    case 0x8a: {
        const uint8_t value = serialData;
        if ((lanes & lowLane) && (serialControl & 0xf0) == 0xd0) {
            synchronize();
            serialData = receive();
            nextEvent = clocksToPeripheralEvent();
        }
        return value;
    }
    case 0x8e: return channelSelect;
    default: throw UnmappedAsic9Port(port + (lanes == highLane), false);
    }
}

void Asic9::writePort(uint16_t port, uint16_t value, uint16_t lanes) {
    if (asic1 && port >= 0x80) {
        if (!(lanes & lowLane)) return;
        if (port <= 0x8e) writeAsic2(port, value);
        else if (port == 0x100) {
            synchronize();
            bootLatch = value;
            if (pins) pins->writeExpansionLatch(value);
            serialTimingChanged();
        } else if (port == 0x200) {
            synchronize();
            setTone(value);
            serialTimingChanged();
        }
        return;
    }
    if (mx && port >= 0x30 && port < 0x3e) {
        synchronize();
        if (port == 0x30) merge(mxMemoryControl, value, lanes);
        else {
            merge(mxRegisters[(port - 0x30) / 2], value, lanes);
            if (lanes & lowLane) {
                if (port == 0x34) status &= ~batteryNmi;
                if (port == 0x36) status &= ~doorNmi;
                if (port == 0x38) status &= ~protectionNmi;
                if (port == 0x3c && expansionIo) {
                    expansionIo->configureMx(extra, value);
                    serialTimingChanged();
                }
            }
        }
        return;
    }
    const bool uart = mx && port >= 0x40 && port < 0x60;
    if (expansionIo && (uart || (!mx && port >= 0x100 && port < 0x120))) {
        synchronize();
        if (lanes & lowLane) expansionIo->write((port - (uart ? 0x40 : 0x100)) / 2, value);
        serialTimingChanged();
        return;
    }
    if (mx && port == 0x100 && pins && (!(lanes & lowLane) || pins->writeExpansionLatch(value)))
        return;
    const bool changesTiming = port == 0x02 || port == 0x12 || port == 0x1e ||
                               port == 0x1a || port == 0x24 || port == 0x26 || port == 0x2c ||
                               port == 0x80 || port == 0x82 || port == 0x84 || port == 0x8a || port == 0x8c;
    if (changesTiming) synchronize();
    const bool low = lanes & lowLane;
    const bool high = lanes & highLane;
    switch (port) {
    case 0x00:
        if (low) {
            post = value;
            if (asic1) checkBatteryNmi();
        }
        break;
    case 0x02: {
        const uint16_t changed = (control ^ value) & lanes;
        merge(control, value, lanes);
        if (asic1) {
            control &= 0xff;
            if (changed & 2) tickClock.phase = 0;
            if (changed & 4) frc1.clock.phase = 0;
            break;
        }
        if (changed & enableBatteryNmi)
            checkBatteryNmi();
        if (changed & 0x0018) {
            ramWindowShift = 16 + 2 * ((control >> 3) & 3);
            // When the guest probes a larger bank, the extra bank-select lines mirror.
            ramOffsetMask = std::min(ramBankBytes, 1u << ramWindowShift) - 1;
        }
        if (changed & frc1HighRate)
            frc1.clock.phase = 0;
        if (changed & frc2HighRate)
            frc2.clock.phase = 0;
        break;
    }
    case 0x04: merge(lcdSize, value, lanes); break;
    case 0x06: merge(lcdControl, value, lanes); break;
    case 0x08:
        if (asic1) {
            if (low) mask = value & 0xff;
        } else if (mx) merge(mask, value & 0x03ff, lanes);
        else {
            if (low) mask = value & 0xff;
            if (high) status &= ~0x000f;
        }
        break;
    case 0x0a:
        if (low && inService)
            inService &= inService - 1;
        if (asic1) {
            status &= ~(batteryNmi | protectionNmi);
            break;
        }
        if (high)
            status &= ~(startFlags | (batteryPresent ? noBattery : 0));
        break;
    case 0x0c:
        if (low) {
            setInterrupt(Interrupt::tick, false);
            if (mx) status &= ~watchdogNmi;
        }
        if (high)
            setInterrupt(Interrupt::slave, false);
        break;
    case 0x0e:
        if (low)
            setInterrupt(Interrupt::frc1, false);
        if (high)
            setInterrupt(Interrupt::frc2, false);
        break;
    case 0x10: {
        if (asic1) status &= ~watchdogNmi;
        // Feeding the watchdog clears its counter while its 4 Hz divider keeps running.
        const auto old = watchdogDeadline - peripheralClocks;
        const auto now = peripheralClocks + deferredClocks;
        watchdogDeadline = now - now % watchdogPeriod + 3 * watchdogPeriod;
        if (!standbyArmed())
            nextEvent = old == nextEvent ? clocksToPeripheralEvent() :
                                          std::min(nextEvent, watchdogDeadline - peripheralClocks);
        break;
    }
    case 0x12:
        merge(frc1.reload, value, lanes);
        frc1.value = frc1.reload;
        break;
    case 0x14: protection = asic1 || !high; break;
    case 0x16: merge(protectUpper, value, lanes); break;
    case 0x18: merge(protectLower, value, lanes); break;
    case 0x1a:
        if (low)
            pushCodec(value);
        break;
    case 0x1c:
        if (low)
            setInterrupt(Interrupt::codec, false);
        break;
    case 0x1e:
        merge(frc2.reload, value, lanes);
        frc2.value = frc2.reload;
        break;
    case 0x20:
        merge(dataAB, value, lanes);
        if (pins)
            pins->driveAB(dataAB & directionAB, directionAB);
        break;
    case 0x22:
        merge(directionAB, value, lanes);
        if (pins)
            pins->driveAB(dataAB & directionAB, directionAB);
        break;
    case 0x24:
        merge(dataCD, value, lanes);
        if (pins)
            pins->driveCD(dataCD & ~directionCD, ~directionCD);
        break;
    case 0x26:
        merge(directionCD, value, lanes);
        if (pins)
            pins->driveCD(dataCD & ~directionCD, ~directionCD);
        break;
    case 0x28: merge(ramPages, value, lanes); break;
    case 0x2a: merge(romPages, value, lanes); break;
    case 0x2c: {
        const uint16_t changed = (extra ^ value) & lanes;
        merge(extra, value, lanes);
        if (!(extra & (asic1 ? 0x10 : buzzerCounter)))
            driveBuzzer(extra & buzzerToggle, peripheralClocks);
        if (high) {
            for (unsigned channel = 0; channel < slaves.size(); ++channel) {
                const unsigned bit = serialClockEnable << channel;
                if ((changed & bit) && slaves[channel])
                    slaves[channel]->setSerialClock(extra & bit, peripheralClocks);
            }
            slaveInterrupt(slaveLine);
            if (mx && expansionIo)
                expansionIo->configureMx(extra, mxRegisters[(0x3c - 0x30) / 2]);
        }
        break;
    }
    case 0x2e: merge(pump, value, lanes); break;
    case 0x80: {
        uint16_t word = rtc;
        merge(word, value, lanes);
        rtc = (rtc & 0xffff0000) | word;
        break;
    }
    case 0x82: {
        uint16_t word = rtc >> 16;
        merge(word, value, lanes);
        rtc = (rtc & 0xffff) | (uint32_t(word) << 16);
        break;
    }
    case 0x84: transmit(SerialSlave::Frame::null, 0); break;
    case 0x86:
        // The 3a and Pocket Book II write this latch during cold start.
        if (low)
            bootLatch = value;
        break;
    case 0x8a:
        if (low && (serialControl & 0xc0) == 0x80)
            transmit(SerialSlave::Frame::data, value);
        break;
    case 0x8c:
        if (low) {
            serialControl = value;
            transmit(SerialSlave::Frame::control, serialControl);
            if ((serialControl & 0xe0) == 0xc0 ||
                ((serialControl & 0xc0) == 0x40 && (serialControl & 0x3f))) {
                serialData = receive();
                serialClocks += serialFrameClocks;
            }
        }
        break;
    case 0x8e:
        if (low)
            channelSelect = value;
        break;
    default: throw UnmappedAsic9Port(port + (lanes == highLane), true);
    }
    if (changesTiming) nextEvent = clocksToPeripheralEvent();
}

}
