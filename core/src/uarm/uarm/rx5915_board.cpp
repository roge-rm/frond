#include "rx5915_board.h"

#include "rx5915_english.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <random>
#include <utility>

#include "machine_state_archive.h"
#include "rx1950_board.h"

namespace {
    constexpr uint32_t secBoard = 0x35395852;  // "RX95"
    constexpr uint32_t boardStateVersion = 11;

    // A halfword on the flash's bus in HCLKs, from the bootloader's BANKCON0 0x640: Tacc 10 and Tcoh 1.
    constexpr uint64_t flashBusClocks = 11;
    // The bus time is counted at each flash command, and after this many halfwords without one.
    constexpr uint32_t flashHalfwordsKept = 4096;

    // The clock registers' virtual addresses, which nk's entry code writes before it turns the MMU on.
    constexpr uint32_t earlyClockBase = 0xb0c00000, earlyClockEnd = 0xb0c0001c;

    // The USB host's registers, HcRevision to HcRhPortStatus2, and its clock in CLKCON.
    constexpr uint32_t usbHostBase = 0x49000000, usbHostBytes = 0x5c, clkconAddress = 0x4c00000c, usbHostClock = 1u << 6;
    constexpr unsigned usbHostPorts = 2;

    // The panel's serial port: its lines are written through GPBDAT and it answers on GPJ5.
    constexpr uint32_t gpbdatAddress = 0x56000014, panelAnswer = 1u << 5;

    // serial_smdk2440.dll (COM_Open 0x1676720, COM_Close 0x1676aa4) powers the GPS with GPA6 and GPA14, both high, and
    // holds it in reset with GPJ7 low.
    constexpr uint32_t gpaconAddress = 0x56000000, gpadatAddress = 0x56000004, gpjconAddress = 0x560000d0, gpjdatAddress = 0x560000d4;
    constexpr uint32_t gpsPower = 1u << 6 | 1u << 14;
    constexpr unsigned gpsResetBit = 7, gpsUart = 0;

    // CheetahGSP.dll drives the Wi-Fi chip's power with GPH1 (on 0x1a717dc, off 0x1a71864), its reset, low, with GPH0 and
    // its select, low, with GPH10. The chip asks on GPF3 (EINT3).
    constexpr uint32_t gphconAddress = 0x56000070, gphdatAddress = 0x56000074, spiBase = 0x59000000;
    constexpr unsigned wifiResetBit = 0, wifiPowerBit = 1, wifiSelectBit = 10, wifiInterruptBit = 3;
    // The driver waits 6 halfwords after a register's address and 15 after a port's (0x1a7178c, 0x1a719d8), and wants
    // firmware 5.0.4.149.
    constexpr LibertasGspi::Bus wifiBus{6, 15};
    constexpr LibertasGspi::Version wifiFirmware{4, 0, 5, 149};

    // The input pins a real unit reads low with nothing pressed or plugged in; the others are high. The card's own pins
    // aren't here: the slot sets them (rx5915_board.h).
    constexpr struct { S3cGpio::Port port; uint32_t mask; } idleLow[] = {
        {S3cGpio::c, 1u << 0}, {S3cGpio::e, 1u << 3}, {S3cGpio::f, 1u << 6}, {S3cGpio::g, 1u << 6 | 1u << 8},
        {S3cGpio::h, 1u << 0 | 1u << 1}, {S3cGpio::j, 1u << 1 | 1u << 6},
    };

    constexpr uint64_t padRollNs = 20000000;
    // The external power sense, low with power in (battdrvr.dll 0x14f573c, EINT6).
    constexpr S3cGpio::Port powerSensePort = S3cGpio::f;
    constexpr unsigned powerSenseBit = 6;
    // ASSUMPTION "rx5915 charged": GPF7 stays low. battdrvr.dll (0x14f5c1c) updates its battery thresholds, which is how
    // it notices a full battery, only while the pin is low. The unit's log had it high when full on the charger.
    constexpr unsigned chargedBit = 7;
    // Long enough for battdrvr.dll to see power go: it reads the pin 100 ms after the interrupt.
    constexpr uint64_t powerGapNs = 500000000;
    // The same asleep. Windows wakes as power goes and sleeps again at once; the second edge, with the cable in, wakes it
    // for good.
    constexpr uint64_t sleepPowerGapNs = 2000000000;
    // How often a missing display driver is looked for.
    constexpr uint64_t displaySearchNs = 500000000;

    Pxa270Ohci::ExternalDma usbHostDma(S3c2442Machine& machine) {
        return {[&machine](uint32_t address, unsigned size) { return machine.sdramSpan(address, size) != nullptr; },
                [&machine](uint32_t address, void* data, unsigned size, bool write) {
                    if (write) return machine.writeDmaSdram(address, static_cast<const uint8_t*>(data), size);
                    const uint8_t* from = machine.sdramSpan(address, size);
                    if (from) std::memcpy(data, from, size);
                    return from != nullptr;
                }, usbHostPorts};
    }

    // MdocH1::State's calls on a section's archive.
    template <class A>
    class ChipArchive {
       public:
        class Pack8 {
           public:
            Pack8& operator<<(uint8_t& v) { bytes[count++] = &v; return *this; }
            uint8_t* bytes[4]{};
            unsigned count{0};
        };
        explicit ChipArchive(A& archive) : archive(archive) {}
        ChipArchive& Do(Pack8& pack) {
            for (unsigned i = 0; i < pack.count; ++i) archive.Do8(*pack.bytes[i]);
            return *this;
        }
        ChipArchive& Do16(uint16_t& v) { archive.Do16(v); return *this; }
        ChipArchive& Do32(uint32_t& v) { archive.Do32(v); return *this; }
        ChipArchive& DoBool(bool& v) { archive.DoBool(v); return *this; }
        ChipArchive& DoBuffer(void* data, size_t bytes) { archive.DoBuffer(data, bytes); return *this; }
        ChipArchive& DoBuffer16(uint16_t* data, size_t count) { archive.DoBuffer16(data, count); return *this; }
        ChipArchive& DoBuffer32(uint32_t* data, size_t count) { archive.DoBuffer32(data, count); return *this; }

       private:
        A& archive;
    };

    template <class A>
    void boardState(A& a, Rx5915Doc::UniqueId& id, uint32_t& nextBoot, uint16_t& language,
                    Pxa270Ohci::ControllerState& usb, Rx5915Panel& panel, MdocH1& doc, Ds2762& gauge, Wm8978& codec, SirfGps& gps,
                    S3cSpi& spi, LibertasGspi& wifi, Bcm2045Usb& bluetooth, uint32_t& flashHalfwords,
                    uint64_t& bluetoothStart, uint32_t version) {
        a.DoBuffer(id.data(), id.size());
        a.Do32(nextBoot);
        a.Do16(language);
        a.DoBuffer32(usb.registers.data(), usbHostBytes / 4).Do64(usb.nextFrame).Do64(usb.portResetAt).Do64(usb.doneAt);
        // Version 3 had no battery chip: it starts as a new one.
        if (version >= 4) gauge.state(a);
        panel.state(a);
        ChipArchive<A> chip(a);
        doc.State(chip);
        // Versions 3 and 4 had no codec: it starts reset, and wavedev.dll sets it up again with the next sound.
        if (version >= 5) codec.state(a);
        // Older ones had no GPS: it starts new, on or off as the pins have it.
        // Version 6 had no speed and course, and no Wi-Fi: that starts new, as the pins have it.
        if (version >= 6) gps.state(a, version >= 7);
        if (version >= 7) {
            spi.state(a);
            wifi.state(a);
        }
        // Version 7 had no Bluetooth: the chip starts new, as its pin has it.
        if (version >= 8) bluetooth.state(a);
        // Up to version 8 the flash was never busy.
        if (version >= 9) {
            doc.BusyState(a);
            a.Do32(flashHalfwords);
        }
        // Up to version 9 the Bluetooth chip was on the bus as soon as it had power.
        if (version >= 10) a.Do64(bluetoothStart);
    }

    // Measured on the unit, to 2 ms: with its power on the chip shows on the USB, drops off 10 ms later and is back for
    // good 117 ms after the power.
    constexpr uint64_t bluetoothDropNs = 10000000, bluetoothReadyNs = 117000000;

    // nk's IOCTL 0x01012ee4 (0x802473ec) drives GPJ4 low to switch the Bluetooth chip on.
    bool bluetoothPowered(uint32_t jcon, uint32_t jdat) { return (jcon >> 8 & 3) == 1 && !(jdat & 1u << 4); }

    bool knownBoot(uint32_t value) {
        switch (Rx5915Boot(value)) {
            case Rx5915Boot::powerOn: case Rx5915Boot::watchdog: case Rx5915Boot::formatStore: case Rx5915Boot::formatAll:
                return true;
        }
        return false;
    }
}

S3c2442Options Rx5915Board::options() {
    S3c2442Options options;
    options.ramBytes = 64u << 20;
    options.spinSkip = true;
    // The ARM920T manual's instruction timings with the unit's measured line fills (67 clocks) and stores come to 2.56
    // clocks an instruction for reading files, 2.63 for a boot and 2.95 for a busy screen. The unit's own file reads give
    // 2.56. This is their mean. flashAccess counts the flash's bus time.
    options.instructionClocks = 270;
    // Measured on the unit: 78 ns a GPIO or timer register, 54 ns a clock register, the instruction included.
    options.ahbClocks = 7;
    options.apbClocks = 10;
    options.rx1950Board = false;
    // sdhc_sc2440.dll powers the card with GPJ3 (on 0x14323b8, off 0x14324c4).
    options.sdPowerBit = 3;
    // sc2440usbfn.dll reads the cable on GPJ6 (0x1572598) and drives the D+ pull-up with GPJ2 (0x1572134).
    options.usbSensePort = S3cGpio::j;
    options.usbSenseBit = 6;
    options.usbSenseActiveHigh = true;
    options.usbPullupPort = S3cGpio::j;
    options.usbPullupBit = 2;
    // Only nGCS0 has a chip on it.
    // ASSUMPTION "rx5915 power key wake": nk masks EINT4 in EINTMASK before it sleeps and leaves GPF0-3 as inputs, yet
    // the power key wakes the unit, so the mask doesn't stop that pin.
    options.maskedWakeEints = 1u << 4;
    options.debugBoardEmpty = false;
    options.wifiBusEmpty = false;
    // wavedev.dll (0x1644af0) starts the sound once the transmit FIFO isn't empty.
    options.iisManualFlags = true;
    // wavedev.dll (0x1643c70) takes GPG6 high as headphones in.
    options.headphonePort = S3cGpio::g;
    options.headphoneBit = 6;
    options.headphonesActiveHigh = true;
    // nk (0x802408c8, 0x802409e4) keeps the year as BCD from 1980.
    options.rtcBcdBaseYear = 1980;
    // Windows sets its own first date, 18 September 2006, at its first start.
    options.rtcStart = {uint8_t(2006 - 1950), 1, 1, 1, 12, 0, 0};
    return options;
}

Rx5915Doc::UniqueId Rx5915Board::newUniqueId() {
    std::random_device random;
    Rx5915Doc::UniqueId id;
    for (auto& byte : id) byte = uint8_t(random());
    return id;
}

Rx5915Board::Rx5915Board(S3c2442Machine& machine, NAND* nand, Rx5915Loader loader)
    : machine(machine), nand(nand), doc(nand),
      usb(usbHostDma(machine), [&machine](bool on) { machine.intc.level(s3cIrq::usbh, on); },
          [this] { this->scheduleTick(); }), wifi(wifiBus, wifiFirmware, [this] { return this->machine.nanoseconds(); }), loader(std::move(loader)) {
    wifi.ethernetOut = [this](const uint8_t* frame, size_t size) {
        if (this->machine.wifiEthernetOut) this->machine.wifiEthernetOut(frame, size);
    };
    doc.SetClock([&machine] { return machine.nanoseconds(); });
    doc.SetReport([this](const char* what, uint32_t offset, uint16_t value, bool write) {
        char line[160];
        std::snprintf(line, sizeof line, "mDOC: %s, %s 0x%04x at offset 0x%04x, pc %08x", what, write ? "wrote" : "read",
                      value, offset, this->machine.pc());
        say(line);
    });
    machine.boardBus = this;
    machine.boardCodec = &codec;
    machine.iic.device = &codec;
    // The battery chip's 1-Wire bus is UART2, both ways.
    machine.boardUartSink = [this](unsigned channel, uint8_t byte) {
        if (channel == 2) this->machine.uartReceive(channel, gauge.exchange(byte));
        if (channel == gpsUart) {
            gps.receive(byte, this->machine.uartBaud(gpsUart), this->machine.nanoseconds());
            scheduleTick();
        }
    };
    machine.resetLoader = [this] { boot(); };
    machine.saveOwnerSections = [this](StateContainerWriter& file) {
        const bool secure = security && security->Protected();
        auto a = file.begin(secBoard, secure ? boardStateVersion : 10);
        Rx5915Doc::UniqueId id{};
        uniqueId(id);
        uint32_t next = uint32_t(nextBoot);
        auto host = usb.CaptureControllerState();
        boardState(a, id, next, this->loader.language, host, panel, doc, gauge, codec, gps, spi, wifi, bluetooth, flashHalfwords, bluetoothStart, boardStateVersion);
        if (secure) {
            auto bytes = security->Save();
            a.DoVector(bytes, 65536);
        }
        file.end();
    };
}

Rx5915Board::~Rx5915Board() {
    machine.boardBus = nullptr;
    machine.boardCodec = nullptr;
    machine.iic.device = nullptr;
    machine.boardUartSink = nullptr;
    machine.boardNextNs = UINT64_MAX;
    machine.resetLoader = nullptr;
    machine.saveOwnerSections = nullptr;
}

void Rx5915Board::say(const std::string& line) const {
    if (log) log(line);
    else std::fprintf(stderr, "rx5915: %s\n", line.c_str());
}

bool Rx5915Board::uniqueId(Rx5915Doc::UniqueId& id) const {
    std::vector<uint8_t> page(MdocH1::pageBytes);
    if (!MdocH1::ReadPage(nand, MdocH1::uniqueIdPage, page.data())) return false;
    std::memcpy(id.data(), page.data(), id.size());
    return true;
}

bool Rx5915Board::diskEnglish() const {
    std::array<uint8_t, 512> sector;
    if (!Rx5915Doc::ReadSectors(nand, 0, 1, sector.data())) return false;
    const uint32_t record = rx5915English::RecordSector(sector.data());
    return record && Rx5915Doc::ReadSectors(nand, record, 1, sector.data()) &&
           rx5915English::IsRecord(sector.data());
}

namespace {
    bool readOsDisk(NAND* nand, std::vector<uint8_t>& disk, std::string& why) {
        disk.resize(size_t{Rx5915Doc::diskSectors} * 512);
        if (!Rx5915Doc::DiskInPlace(nand)) why = "Windows has moved parts of the OS disk in flash";
        else if (!Rx5915Doc::ReadSectors(nand, 0, Rx5915Doc::diskSectors, disk.data())) why = "the OS disk in flash can't be read";
        return why.empty();
    }
}

bool Rx5915Board::applyLanguage(std::string& why) {
    if (loader.english == diskEnglish()) return true;
    std::vector<uint8_t> disk;
    if (!readOsDisk(nand, disk, why)) return false;
    const auto old = disk;
    if (!(loader.english ? rx5915English::PatchDisk(disk, why) : rx5915English::RestoreDisk(disk))) {
        if (why.empty()) why = "the record of the English change is damaged";
        return false;
    }
    for (unsigned sector = 0; sector < Rx5915Doc::diskSectors; ++sector) {
        const size_t at = size_t{sector} * 512;
        if (std::memcmp(disk.data() + at, old.data() + at, 512) &&
            !Rx5915Doc::WriteSectors(nand, sector, 1, disk.data() + at)) {
            why = "the flash can't be written";
            return false;
        }
    }
    return true;
}

bool Rx5915Board::setEnglish(bool on, std::string& why) {
    why.clear();
    if (on && !loader.english) {
        // A dry run, so English is never chosen for a ROM it can't change.
        std::vector<uint8_t> xip = loader.xip, disk;
        if (!rx5915English::PatchXip(xip, why)) return false;
        if (!readOsDisk(nand, disk, why)) return false;
        if (!rx5915English::PatchDisk(disk, why)) return false;
    }
    loader.english = on;
    return true;
}

void Rx5915Board::boot() {
    constexpr uint32_t watchdogReset = 4;  // in GSTATUS2
    auto type = std::exchange(nextBoot, Rx5915Boot::powerOn);
    if (machine.gpio.gstatus[2] & watchdogReset) {
        uint32_t asked;
        std::memcpy(&asked, machine.sdramSpan(rx5915SharedPage + rx5915BootTypeOffset + 4, 4), 4);
        asked &= 0xffff0000;
        type = asked == rx5915ResetPlain ? Rx5915Boot::powerOn : asked == rx5915ResetFormat ? Rx5915Boot::formatStore
                                                                                           : Rx5915Boot::watchdog;
    }
    // The language changes only as the root store is formatted.
    bootError.clear();
    std::string languageError;
    if ((type == Rx5915Boot::formatStore || type == Rx5915Boot::formatAll) && !applyLanguage(languageError))
        say("language not changed: " + languageError);
    constexpr uint32_t sleepReset = 2;  // in GSTATUS2
    const bool wake = machine.gpio.gstatus[2] & sleepReset;
    // A reset ends a gap in the power, a wake doesn't: the gap may be what woke the machine.
    if (!wake) powerAt = UINT64_MAX;
    applyPower();
    // ASSUMPTION "rx5915 mDOC asleep": the flash isn't reset by a wake, its driver put it in deep power down.
    if (!wake) doc.Reset();
    panel.reset();
    machine.gpio.setInputs(S3cGpio::j, panelAnswer, panelAnswer, machine.intc);
    usb.ResetController();
    gpsPins();
    spi.reset();
    wifiPins(machine.gpio.con[S3cGpio::h], machine.gpio.dat[S3cGpio::h]);
    bluetoothPins();
    usbClock();
    if (wake && resume()) return;
    Rx5915Doc::UniqueId id{};
    if (!uniqueId(id)) bootError = "the flash has no unique ID page";
    else rx5915StartKernel(machine, loader, type, id, diskEnglish(), bootError);
    if (!bootError.empty()) say(bootError);
}

// EBOOT (0x80021148): with GSTATUS2 saying a wake, GSTATUS3 must hold bit 0 of each of the 25 words nk left at
// 0x300FF000, counted in bits 30 and 31. It then turns the MMU on with the second to fourth words and jumps to the first.
bool Rx5915Board::resume() {
    constexpr uint32_t sleepWords = 0x300ff000, count = 25;
    const uint8_t* from = machine.sdramSpan(sleepWords, count * 4);
    if (!from) return false;
    uint32_t words[count], sum = 0;
    std::memcpy(words, from, sizeof words);
    for (const uint32_t w : words) sum += (w & 1) * 0xc0000000u;
    if (sum != machine.gpio.gstatus[3] || !words[0]) return false;
    rx5915LoaderWake(machine);
    return machine.startMapped(words[0], words[1], words[2], words[3]);
}

bool Rx5915Board::start(Rx5915Boot type, std::string& why) {
    nextBoot = type;
    for (const auto& pins : idleLow) machine.gpio.setInputs(pins.port, pins.mask, 0, machine.intc);
    releaseInput();
    boot();
    why = bootError;
    return why.empty();
}

void Rx5915Board::reset() {
    nextBoot = Rx5915Boot::powerOn;
    machine.reset();
}

void Rx5915Board::hardReset() {
    nextBoot = Rx5915Boot::formatStore;
    machine.powerOnReset();
}

// The display driver's object, in gwes's heap: its vtable, the size as turned, the rotation (1 as the machine starts, then
// 2, 4 and 0, a quarter clockwise each) and the panel's size. It stays where it is until a reset, and its page isn't always
// mapped, so it's looked for in SDRAM.
unsigned Rx5915Board::orientation() {
    constexpr uint32_t vtable = 0x014b1128;
    constexpr size_t ramWords = (64u << 20) / 4, objectWords = 9;
    const auto* ram = reinterpret_cast<const uint32_t*>(machine.sdram());
    const auto found = [&](size_t at) {
        const uint32_t* w = ram + at;
        return w[0] == vtable && w[7] == rx5915PanelWidth && w[8] == rx5915PanelHeight &&
               ((w[2] == rx5915PanelWidth && w[3] == rx5915PanelHeight) || (w[2] == rx5915PanelHeight && w[3] == rx5915PanelWidth));
    };
    if (!displayObject || !found(displayObject)) {
        displayObject = 0;
        const uint64_t now = machine.nanoseconds();
        if (now < displaySearchAt && displaySearchAt - now <= displaySearchNs) return 0;
        displaySearchAt = now + displaySearchNs;
        for (size_t at = 1; at + objectWords <= ramWords && !displayObject; ++at)
            if (ram[at] == vtable && found(at)) displayObject = at;
        if (!displayObject) return 0;
    }
    switch (ram[displayObject + 6]) {
        case 1: return 2;
        case 2: return 1;
        case 4: return 4;
        case 0: return 3;
    }
    return 0;
}

const Rx5915Key* rx5915Key(const char* name) {
    for (const auto& k : rx5915Keys)
        if (!std::strcmp(k.name, name)) return &k;
    return nullptr;
}

// ASSUMPTION "rx5915 pad roll": the press line is up for padRollNs when the direction changes under the thumb.
void Rx5915Board::setKeyPin(S3cGpio::Port port, uint8_t bit, bool up) {
    unsigned n = 0;
    while (n < std::size(rx5915Keys) && (rx5915Keys[n].port != port || rx5915Keys[n].bit != bit)) ++n;
    if (n == std::size(rx5915Keys)) return;
    const auto& key = rx5915Keys[n];
    if (key.scan < 6 || key.scan > 0xa) {
        machine.setPin(port, bit, up != key.activeHigh);
        return;
    }
    const uint32_t before = padHeld;
    padHeld = up ? padHeld & ~(1u << n) : padHeld | 1u << n;
    if (padHeld == before) return;
    if (key.scan != 0xa) machine.setPin(port, bit, up);
    const bool rolled = before && padHeld && machine.nanoseconds() != padChangedAt;
    padChangedAt = machine.nanoseconds();
    if (padPressAt != UINT64_MAX && padHeld) return;
    padPressAt = rolled ? padChangedAt + padRollNs : UINT64_MAX;
    machine.setPin(S3cGpio::g, 14, rolled || !padHeld);
    scheduleTick();
}

void Rx5915Board::setPen(bool down, unsigned x, unsigned y) {
    x = std::min(x, rx5915PanelWidth - 1);
    y = std::min(y, rx5915PanelHeight - 1);
    machine.setStylus(down, down ? rx5915TouchRow(y) : 0, down ? rx5915TouchColumn(x) : 0);
}

void Rx5915Board::releaseInput() {
    padHeld = 0;
    padPressAt = UINT64_MAX;
    for (const auto& k : rx5915Keys) machine.setPin(k.port, k.bit, !k.activeHigh);
    setPen(false, 0, 0);
    scheduleTick();
}

bool Rx5915Board::flashTimed(uint32_t address, unsigned size, bool write) const {
    return doc.Timed(address, size, write) || flashHalfwords >= flashHalfwordsKept;
}

bool Rx5915Board::flashAccess(uint32_t address, unsigned size, bool write, void* data) {
    if (flashTimed(address, size, write)) {
        machine.boardSync();
        machine.boardAdvance(uint64_t(std::exchange(flashHalfwords, 0)) * flashBusClocks * 1000000000 /
                             std::max<uint64_t>(machine.clock.hclk(), 1));
        if (!write && doc.ReadyAt() > machine.nanoseconds()) machine.boardWait(doc.ReadyAt());
    }
    if (!doc.Access(address, uint_fast8_t(size), write, data)) return false;
    flashHalfwords += size == 4 ? 2 : 1;
    ++accesses;
    if (docTrace) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        docTrace(address, size, write, value);
    }
    return true;
}

bool Rx5915Board::flashLean(uint32_t address, unsigned size, bool write) const {
    static const bool on = [] {
        const char* v = std::getenv("FROND_FLASH_LEAN");
        return !v || std::strcmp(v, "0");
    }();
    return on && !docTrace && !flashTimed(address, size, write);
}

void Rx5915Board::applyPower() {
    const bool external = battery.ExternalPower() || machine.usbVbus();
    gauge.setBattery(battery.Percent(), external);
    machine.setPin(powerSensePort, chargedBit, false);
    if (powerAt == UINT64_MAX || !external) {
        powerAt = UINT64_MAX;
        machine.setPin(powerSensePort, powerSenseBit, !external);
    }
    scheduleTick();
}

void Rx5915Board::setBattery(const BatteryPower& value) {
    battery = value;
    applyPower();
}

// battdrvr.dll (0x14f5234) drives GPB0 high while charging and GPB3 high when full; nleddrvr.dll blinks GPB0 for a
// notification. ASSUMPTION "rx5915 LED colours": GPB0 is amber and GPB3 green.
uint8_t Rx5915Board::ledColour() const {
    const auto lit = [&](unsigned pin) {
        return ((machine.gpio.con[S3cGpio::b] >> (pin * 2)) & 3) == 1 && (machine.gpio.dat[S3cGpio::b] & 1u << pin);
    };
    return lit(0) ? 3 : lit(3) ? 1 : 0;
}

// nk's Wi-Fi light call (0x80247298, from CheetahGSP.dll) drives GPJ9.
bool Rx5915Board::radioLight() const {
    const auto& gpio = machine.gpio;
    if (((gpio.con[S3cGpio::j] >> 18) & 3) == 1 && (gpio.dat[S3cGpio::j] & 1u << 9)) return true;
    // GPB1 (nk 0x80246bb0): driven high, or timer 1's output for the blink, which shows as steady.
    const unsigned mode = gpio.con[S3cGpio::b] >> 2 & 3;
    return mode == 2 || (mode == 1 && (gpio.dat[S3cGpio::b] & 2));
}

// GPJ6 has no interrupt: the USB driver looks at it when battdrvr.dll sees external power come or go. The charger and
// the cable share the connector, so power goes for powerGapNs as one replaces the other. Asleep, that wakes it.
void Rx5915Board::setUsbCable(bool in) {
    const bool changed = in != bool(machine.gpio.input[S3cGpio::j] >> 6 & 1);
    const bool powered = !(machine.gpio.input[powerSensePort] >> powerSenseBit & 1);
    machine.setUsbVbus(in);
    if (changed && powered && (in || battery.ExternalPower())) {
        machine.setPin(powerSensePort, powerSenseBit, true);
        powerAt = machine.nanoseconds() + (machine.asleep() ? sleepPowerGapNs : powerGapNs);
    }
    applyPower();
}

// backlight.dll (0x1591904): GPB8 switches the light and timer 2's output on GPB2 sets it, to 48 % at the brightest.
// Before the driver has set either pin the light is as the loader leaves it, on.
unsigned Rx5915Board::backlightLight() const {
    const auto mode = [&](unsigned pin) { return (machine.gpio.con[S3cGpio::b] >> (pin * 2)) & 3; };
    if (mode(8) == 1 && !(machine.gpio.dat[S3cGpio::b] & 1u << 8)) return 0;
    if (mode(2) != 2) return 255;
    const int duty = machine.pwmPinLevel(2);
    // The driver never goes below 2 %, so none is the timer before its start.
    return duty <= 0 ? 255 : std::min(255, 64 + 191 * duty / 480);
}

// The reset line is pulled up, so it's low only when driven low.
void Rx5915Board::gpsPins(uint32_t acon, uint32_t adat, uint32_t jcon, uint32_t jdat) {
    const bool powered = !(acon & gpsPower) && (adat & gpsPower) == gpsPower;
    const bool held = (jcon >> (gpsResetBit * 2) & 3) == 1 && !(jdat >> gpsResetBit & 1);
    gps.pins(powered, !held, machine.nanoseconds());
    scheduleTick();
}

void Rx5915Board::gpsPins() {
    const auto& gpio = machine.gpio;
    gpsPins(gpio.con[S3cGpio::a], gpio.dat[S3cGpio::a], gpio.con[S3cGpio::j], gpio.dat[S3cGpio::j]);
}

// ASSUMPTION "rx5915 Wi-Fi pins": the chip has power only while GPH1 is driven high, and an undriven reset holds it.
void Rx5915Board::wifiPins(uint32_t hcon, uint32_t hdat) {
    const auto driven = [&](unsigned bit, bool high) { return (hcon >> (2 * bit) & 3) == 1 && bool(hdat >> bit & 1) == high; };
    wifi.pins(driven(wifiPowerBit, true), driven(wifiResetBit, true), driven(wifiSelectBit, false));
    wifiLine();
    scheduleTick();
}

void Rx5915Board::wifiLine() {
    const bool level = wifi.interruptLine();
    if (level == wifiLineWas) return;
    wifiLineWas = level;
    machine.setPin(S3cGpio::f, wifiInterruptBit, level);
}

void Rx5915Board::bluetoothPins(uint32_t jcon, uint32_t jdat) {
    const uint64_t now = machine.nanoseconds();
    const bool was = bluetooth.Powered();
    bluetooth.Poll(bluetoothPowered(jcon, jdat), now);
    if (bluetooth.Powered() != was) bluetoothStart = was ? UINT64_MAX : now;
    bluetoothBus(now);
    scheduleTick();
}

void Rx5915Board::bluetoothBus(uint64_t now) {
    if (bluetoothStart != UINT64_MAX && now >= bluetoothStart + bluetoothReadyNs) bluetoothStart = UINT64_MAX;
    const bool on = bluetooth.Powered() && (bluetoothStart == UINT64_MAX || now < bluetoothStart + bluetoothDropNs);
    usb.SetDevice(on ? &bluetooth : nullptr);
}

uint64_t Rx5915Board::bluetoothWake() const {
    if (bluetoothStart == UINT64_MAX) return UINT64_MAX;
    const uint64_t drop = bluetoothStart + bluetoothDropNs;
    return machine.nanoseconds() < drop ? drop : bluetoothStart + bluetoothReadyNs;
}

void Rx5915Board::bluetoothPins() {
    bluetoothPins(machine.gpio.con[S3cGpio::j], machine.gpio.dat[S3cGpio::j]);
}

void Rx5915Board::setWifiNetwork(bool on) {
    wifi.setNetwork(on);
    if (on && wifi.associated()) wifi.pollSecurity(machine.nanoseconds());
    wifiLine();
}

void Rx5915Board::wifiEthernetIn(const uint8_t* frame, size_t size) {
    wifi.ethernetIn(frame, size);
    wifiLine();
}

// ASSUMPTION "rx5915 GPS time": the satellites' time is the guest's clock as the receiver starts, so a run is the same
// every time. The clock holds local time; UTC is that plus nk's bias in minutes, KInfoTable[15], which is at this
// physical address in every copy of this kernel.
int64_t Rx5915Board::gpsTime() const {
    constexpr uint32_t biasAddress = 0x304e5b3c;
    int64_t seconds;
    if (!rx1950RtcSeconds(machine.rtc, seconds)) return 1136116800;  // 2006-01-01 12:00
    int32_t bias = 0;
    if (const uint8_t* at = machine.sdramSpan(biasAddress, 4)) std::memcpy(&bias, at, 4);
    return bias >= -14 * 60 && bias <= 14 * 60 ? seconds + bias * 60 : seconds;
}

bool Rx5915Board::setGpsPosition(const std::string& text) {
    const bool done = gps.setPosition(text, machine.nanoseconds());
    scheduleTick();
    return done;
}

bool Rx5915Board::useHostGps() {
    gps.useHost(machine.nanoseconds());
    scheduleTick();
    return true;
}

bool Rx5915Board::setGpsHostFix(const std::string& text) {
    const bool done = gps.setHostFix(text, machine.nanoseconds());
    scheduleTick();
    return done;
}

void Rx5915Board::disableGps() {
    gps.disable(machine.nanoseconds());
    scheduleTick();
}

const char* Rx5915Board::gpsSource() const {
    return gps.source() == SirfGps::Source::manual ? "manual" : gps.source() == SirfGps::Source::host ? "host" : "off";
}

void Rx5915Board::usbClock() {
    usb.SetBus(machine.clock.clkcon & usbHostClock, true, machine.nanoseconds());
    scheduleTick();
}

void Rx5915Board::boardTick(uint64_t now) {
    if (padPressAt <= now) {
        padPressAt = UINT64_MAX;
        machine.setPin(S3cGpio::g, 14, !padHeld);
    }
    if (powerAt <= now) {
        powerAt = UINT64_MAX;
        machine.setPin(powerSensePort, powerSenseBit, false);
    }
    gps.tick(now, [this] { return gpsTime(); }, [this](uint8_t byte, uint32_t baud) {
        const uint32_t own = machine.uartBaud(gpsUart);
        if (!machine.asleep() && own >= baud - baud / 25 && own <= baud + baud / 25) machine.uartReceive(gpsUart, byte);
    });
    wifi.tick(now);
    wifiLine();
    if (bluetoothStart != UINT64_MAX) bluetoothBus(now);
    // The USB host has no power asleep.
    if (!machine.asleep()) {
        usbClock();
        if (usb.Wake() <= now) {
            if (bluetooth.Powered()) bluetooth.Poll(true, now);
            usb.Tick(now);
        }
    }
    scheduleTick();
}

// The early clock writes reach no chip: the loader's settings stand.
S3cAccess Rx5915Board::ioAccess(uint32_t address, unsigned size, bool write, uint32_t& value) {
    if (address - usbHostBase < usbHostBytes) {
        if (size != 4 || address % 4) return S3cAccess::unsupported;
        usbClock();
        const bool known = usb.AccessRegister((address - usbHostBase) / 4, write, value);
        scheduleTick();
        return known ? S3cAccess::ok : S3cAccess::unknown;
    }
    if (address - spiBase < S3cSpi::bytes) {
        const uint32_t offset = address - spiBase;
        // SPTDAT takes bytes too.
        if (size != 4 && !(size == 1 && write && offset == 0x10)) return S3cAccess::unsupported;
        const uint64_t wake = wifi.wake();
        const auto result = write ? spi.write(offset, value, wifi) : spi.read(offset, value, wifi);
        wifiLine();
        if (wifi.wake() != wake) scheduleTick();
        return result;
    }
    if (address == gpbdatAddress && write && size == 4)
        machine.gpio.setInputs(S3cGpio::j, panelAnswer, panel.write(value) ? panelAnswer : 0, machine.intc);
    if (write && size == 4) {
        const auto& gpio = machine.gpio;
        const uint32_t acon = gpio.con[S3cGpio::a], adat = gpio.dat[S3cGpio::a], jcon = gpio.con[S3cGpio::j], jdat = gpio.dat[S3cGpio::j];
        switch (address) {
            case gpaconAddress: gpsPins(value, adat, jcon, jdat); break;
            case gpadatAddress: gpsPins(acon, value, jcon, jdat); break;
            case gpjconAddress: gpsPins(acon, adat, value, jdat); bluetoothPins(value, jdat); break;
            case gpjdatAddress: gpsPins(acon, adat, jcon, value); bluetoothPins(jcon, value); break;
            case gphconAddress: wifiPins(value, gpio.dat[S3cGpio::h]); break;
            case gphdatAddress: wifiPins(gpio.con[S3cGpio::h], value); break;
            default: break;
        }
    }
    // The USB host's clock goes on or off: looked at just after the write.
    if (address == clkconAddress && write && (value ^ machine.clock.clkcon) & usbHostClock)
        machine.boardNextNs = machine.nanoseconds();
    if (address < earlyClockBase || address >= earlyClockEnd) return S3cAccess::unknown;
    if (!write || size != 4) return S3cAccess::unsupported;
    char line[96];
    std::snprintf(line, sizeof line, "clock write to %08x with the MMU off dropped, value %08x", address, value);
    say(line);
    return S3cAccess::ok;
}

bool Rx5915Board::loadState(const uint8_t* data, size_t size, std::string& why) {
    StateContainerReader file;
    if (file.open(data, size) != StateContainerError::ok) {
        why = "not a saved rx5915, or a damaged one";
        return false;
    }
    const auto* section = file.find(secBoard);
    if (!section || section->version < 3 || section->version > boardStateVersion) {
        why = "no saved rx5915 board, or one from another version";
        return false;
    }
    auto a = file.reader(*section);
    uint32_t next = 0;
    uint16_t language = 0;
    MdocH1 saved(doc);
    saved.ClearBusy();
    uint32_t savedHalfwords = 0;
    uint64_t savedStart = UINT64_MAX;
    Rx5915Panel screen;
    Pxa270Ohci::ControllerState host;
    Pxa270Ohci checked(usbHostDma(machine), nullptr, nullptr);
    Rx5915Doc::UniqueId savedId{}, flashId{};
    Ds2762 monitor;
    Wm8978 sound;
    SirfGps receiver;
    S3cSpi port;
    LibertasGspi radio(wifiBus, wifiFirmware, nullptr);
    Bcm2045Usb bluetoothChip;
    boardState(a, savedId, next, language, host, screen, saved, monitor, sound, receiver, port, radio, bluetoothChip, savedHalfwords, savedStart, section->version);
    libertas::Security restored;
    if (section->version >= 11) {
        std::vector<uint8_t> bytes;
        a.DoVector(bytes, 65536);
        if (!security || !a.complete() || !restored.Load(bytes)) {
            why = "the saved Wi-Fi security state doesn't fit";
            return false;
        }
    }
    if (!a.complete() || !monitor.stateValid() || !sound.stateValid() || !receiver.stateValid() || !port.stateValid() || !radio.stateValid() || !bluetoothChip.stateValid() || !knownBoot(next) || !saved.StateValid() || !screen.stateValid() ||
        !checked.RestoreControllerState(host)) {
        why = "the saved flash chip, panel, GPS, Wi-Fi, Bluetooth or USB host doesn't fit";
        return false;
    }
    if (!uniqueId(flashId) || flashId != savedId) {
        why = "it was saved with another machine's flash";
        return false;
    }
    if (!machine.loadState(data, size, why)) return false;
    doc = saved;
    doc.LimitBusy(machine.nanoseconds());
    flashHalfwords = savedHalfwords;
    panel = screen;
    gauge = monitor;
    codec = sound;
    gps = receiver;
    gps.loaded(machine.nanoseconds());
    gpsPins();
    spi = port;
    wifi.take(radio);
    if (security) *security = std::move(restored);
    wifiPins(machine.gpio.con[S3cGpio::h], machine.gpio.dat[S3cGpio::h]);
    wifiLineWas = wifi.interruptLine();
    bluetooth.take(bluetoothChip, bluetoothPowered(machine.gpio.con[S3cGpio::j], machine.gpio.dat[S3cGpio::j]));
    bluetoothStart = savedStart;
    bluetoothPins();
    // Again after the clock, as a clock that comes on starts a new frame.
    usb.RestoreControllerState(host);
    usbClock();
    usb.RestoreControllerState(host);
    // A state from before Bluetooth can have the chip on and its port empty.
    bluetoothPins();
    padHeld = 0;
    padPressAt = UINT64_MAX;
    powerAt = UINT64_MAX;
    applyPower();
    loader.language = language;
    nextBoot = Rx5915Boot(next);
    return true;
}
