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
constexpr uint8_t enterRow = 1u << 5;
constexpr uint8_t enterColumn = 1u << 2;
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

bool dramAddress(uint32_t address) { return address - ramBase < ramWindow; }

bool emptyCardAddress(uint32_t address) { return address >= cfBase && address < cardEnd; }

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

Machine::Machine(Board board, std::vector<uint8_t> rom, bool oracleTiming, bool modelCost)
    : board(board),
      cpuHz(oracleTiming ? oracleCpuHz : boardClock(board)),
      oracleTiming(oracleTiming),
      idleSkip(!oracleTiming && idleSkipEnabled()),
      flash(std::move(rom)),
      romHash(frondSync::Sha256Hex(flash.data(), flash.size())),
      ram(ramBytes),
      chip({
               this,
               [](void* context, uint32_t address, unsigned size, uint32_t& value) {
                   return static_cast<Machine*>(context)->read(address, size, value);
               },
               [](void* context, uint32_t address, unsigned size, uint32_t value) {
                   return static_cast<Machine*>(context)->write(address, size, value);
               },
           },
           boardClockInput(board, oracleTiming),
           {this, [](void* context, unsigned channel) {
                return static_cast<Machine*>(context)->adcSample(channel);
            }, nullptr, nullptr, [](void* context, Sh7707::Io::Port port) {
                auto& machine = *static_cast<Machine*>(context);
                if (machine.enterDown && port == Sh7707::Io::Port::b) machine.updateEnter();
                if (machine.penDown && port == Sh7707::Io::Port::h) machine.updatePen();
            }}, !oracleTiming && modelCost) {
    initialiseInputs();
}

void Machine::initialiseInputs() {
    using Port = Sh7707::Io::Port;
    auto& io = chip.io();
    io.setGpioInput(Port::l, 0x32, board == Board::luke ? 0x32 : 0x22);
    io.setGpioInput(Port::a, 0xff, 0xff);
    io.setGpioInput(Port::b, 0x07, 0x07);
    io.setGpioInput(Port::d, 0x10, 0x10);
    io.setGpioInput(Port::h, 0x04, 0x04);
    enterDown = penDown = false;
    updatePen();
}

void Machine::reset(bool cold) {
    chip.reset(cold);
    asic.fill(0);
    debug.clear();
    lastRunningHalfTicks = 2;
    peripheralPhase = busPhase = rtcPhase = 0;
    initialiseInputs();
}

void Machine::softReset() { reset(false); }

void Machine::hardReset() {
    std::fill(ram.begin(), ram.end(), 0);
    reset(true);
}

bool Machine::saveState(std::vector<uint8_t>& out, std::string& why) const {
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
    std::copy_n(data + dram->offset, ram.size(), ram.data());
    chip.reset(true);
    softReset();
    why.clear();
    return true;
}

void Machine::setEnter(bool down) {
    enterDown = down;
    updateEnter();
}

void Machine::updateEnter() {
    using Port = Sh7707::Io::Port;
    auto& io = chip.io();
    const bool rowLow = (io.gpioOutputMask(Port::b) & enterRow) && !(io.gpioOutput(Port::b) & enterRow);
    io.setGpioInput(Port::b, enterColumn, enterDown && rowLow ? 0 : enterColumn);
}

void Machine::setPen(bool down, int x, int y) {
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
    if (channel >= 2) return 0x3a0;
    if (!penDown) return 0;
    const auto& io = chip.io();
    if (!(io.gpioOutput(Port::h) & touchDrive)) return channel == 0 ? 0x3ff : 0;
    const uint8_t axis = io.gpioOutput(Port::k) & (touchX | touchY);
    if (axis == touchX && channel == 0) return penX;
    if (axis == touchY && channel == 1) return penY;
    return 0;
}

uint64_t Machine::clockTicks(uint64_t& phase, uint32_t rate, uint64_t halfTicks) const {
    const uint64_t timebaseHz = 2ull * cpuHz;
    phase += rate * halfTicks;
    if (phase < timebaseHz) return 0;
    const auto clocks = phase / timebaseHz;
    phase %= timebaseHz;
    return clocks;
}

uint64_t Machine::idleDuration(uint64_t budgetTicks, Sh7707::ClockRates rates) {
    const auto limits = chip.idleLimits();
    if (!limits) return 0;
    const uint64_t timebaseHz = 2ull * cpuHz;
    // Host input and replay deadlines can shorten a sleep interval.
    uint64_t halfTicks = 2 * std::min<uint64_t>(budgetTicks, cpuHz) - (elapsedHalfTicks & 1);
    const auto cap = [&](uint64_t ticks, uint64_t phase, uint32_t rate) {
        if (!rate || ticks == UINT64_MAX || (phase + halfTicks * rate) / timebaseHz <= ticks) return;
        halfTicks = ((ticks + 1) * timebaseHz - 1 - phase) / rate;
    };
    cap(limits->peripheral, peripheralPhase, rates.peripheral);
    cap(limits->bus, busPhase, rates.bus);
    cap(limits->rtc, rtcPhase, rates.rtc);
    return halfTicks / lastRunningHalfTicks * lastRunningHalfTicks;
}

void Machine::advance(Sh7707::ClockRates rates, uint64_t halfTicks) {
    const auto peripheral = clockTicks(peripheralPhase, rates.peripheral, halfTicks);
    const auto bus = clockTicks(busPhase, rates.bus, halfTicks);
    const auto rtc = clockTicks(rtcPhase, rates.rtc, halfTicks);
    if (peripheral || bus || rtc) chip.advance(peripheral, bus, rtc, rates.quarterBus);
    elapsedHalfTicks += halfTicks;
}

Sh7707::Soc::Step Machine::step(uint64_t budgetTicks) {
    const auto rates = chip.clocks();
    const uint64_t timebaseHz = 2ull * cpuHz;
    if (!oracleTiming && rates.cpu)
        lastRunningHalfTicks = rates.cpu == cpuHz ? 2 : timebaseHz / rates.cpu;

    if (idleSkip && budgetTicks > 1 && chip.cpu().sleeping()) {
        const uint64_t duration = idleDuration(budgetTicks, rates);
        if (duration >= 2 * lastRunningHalfTicks) {
            idleSteps += duration / lastRunningHalfTicks;
            chip.clearBusTiming();
            advance(rates, duration);
            return chip.busFault() ? Sh7707::Soc::Step::busFault : Sh7707::Soc::Step::halted;
        }
    }

    const auto result = chip.step();
    if (result == Sh7707::Soc::Step::busFault) return result;
    uint64_t duration = lastRunningHalfTicks;
    if (result != Sh7707::Soc::Step::halted) {
        duration *= chip.cpuCycles();
        if (chip.busCycles() && rates.bus) duration += chip.busCycles() * (timebaseHz / rates.bus);
    }
    advance(rates, duration);
    return chip.busFault() ? Sh7707::Soc::Step::busFault : result;
}

bool Machine::readPhysical(uint32_t address, unsigned size, uint32_t& value) const {
    if ((size != 1 && size != 2 && size != 4) || address % size) return false;
    if (address >= flashSize && !dramAddress(address)) return false;

    value = 0;
    for (unsigned i = 0; i < size; ++i) {
        const auto byte = address < flashSize
                              ? (address + i < flash.size() ? flash[address + i] : uint8_t{0xff})
                              : ram[(address + i - ramBase) % ramBytes];
        value |= uint32_t{byte} << (i * 8);
    }
    return true;
}

bool Machine::read(uint32_t address, unsigned size, uint32_t& value) const {
    if (readPhysical(address, size, value)) return true;
    if (emptyCardAddress(address)) {
        value = 0xffffffffu >> ((4 - size) * 8);
        return true;
    }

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
    if (emptyCardAddress(address)) return true;

    const unsigned offset = address - asicBase;
    if (size != 1 || !asicRegister(offset)) return false;
    if (offset == debugData) {
        debug.push_back(char(value & 0xff));
    } else {
        asic[offset] = uint8_t(value);
    }
    return true;
}

bool Machine::displayActive() const { return activeFrame(chip.io().lcdFrame()); }

bool Machine::screen(std::vector<uint8_t>& grey) const {
    const auto& io = chip.io();
    const auto frame = io.lcdFrame();
    if (!activeFrame(frame)) return false;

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
    const auto& palette = io.lcdPalette();
    const unsigned byteXor = frame.linearByteAddress ? 0 : 3;
    const unsigned pixelMask = (1u << frame.bitsPerPixel) - 1;
    for (unsigned y = 0; y < screenHeight; ++y) {
        const uint32_t panel = y < lineCount ? frame.upperAddress : frame.lowerAddress;
        const unsigned line = (y % lineCount) * bytesPerLine;
        for (unsigned x = 0; x < screenWidth; ++x) {
            const auto byte = ram[(panel - ramBase + line + ((x / pixelsPerByte) ^ byteXor)) % ramBytes];
            const unsigned shift = (pixelsPerByte - 1 - x % pixelsPerByte) * frame.bitsPerPixel;
            const auto shade = palette[(byte >> shift) & pixelMask] & 0xf;
            grey[y * screenWidth + x] = 255 - shade * 17;
        }
    }
    return true;
}

}  // namespace HpLx
