#include "sibo_accessories.h"
#include "soc_Sibo.h"

#include <iostream>

#include <algorithm>
#include <cstdlib>

#include "audio_queue.h"
#include "storage/Io.h"
#include <utility>

namespace {

bool writeSsdSlotMarker(const std::filesystem::path& marker, std::string name) {
    name += '\n';
    std::filesystem::path temp;
    if (!frondStorage::createTemp(marker.parent_path(), ".frond-slot-", temp)) return false;
    const frondStorage::Fd out(::open(temp.c_str(), O_WRONLY | O_CLOEXEC));
    if (out.fd >= 0 && frondStorage::writeAllAt(out.fd, name.data(), name.size(), 0) &&
        fsync(out.fd) == 0 && ::rename(temp.c_str(), marker.c_str()) == 0)
        return true;
    frondStorage::removePath(temp);
    return false;
}

constexpr unsigned minimumKeyIntervalMs = 80;
constexpr uint16_t codecPowered = 0x4000;
constexpr uint16_t amplifierPowered = 0x0008;
constexpr uint16_t clamshellBacklight = 0x0020;
constexpr uint16_t workaboutOptionSense = 0x0004; // CD
constexpr uint16_t workaboutScannerPresent = 0x8000; // AB
constexpr uint16_t mainBatteryLowPin = 0x1000;
constexpr uint16_t mainBatteryCriticalPin = 0x2000;

// The guest sees voltage comparators. Map the host percentage to their two thresholds.
constexpr unsigned mainBatteryLowPercent = 20;
constexpr unsigned mainBatteryCriticalPercent = 5;

uint64_t nanoseconds(uint64_t clocks) {
    return uint64_t(__uint128_t(clocks) * 1000000000 / sibo::Asic9::oscillatorHz);
}

uint32_t lcdColour(unsigned darkness) {
    const uint32_t level = 255 - darkness;
    return 0xff000000 | level * 0x010101;
}
}

int SocSibo::keyIndex(KeyId key) const {
    if (isAsic1()) {
        switch (key) {
            case keyIdUp: key = siboKey(4, 0, type); break;
            case keyIdDown: key = siboKey(4, 7, type); break;
            case keyIdLeft: key = siboKey(3, 7, type); break;
            case keyIdRight: key = siboKey(0, 7, type); break;
            case keyIdSelect: key = siboKey(6, 6, type); break;
            case keyIdPower: key = siboKey(10, 0, type); break;
            default: break;
        }
        return siboKeyIndex(key, type);
    }
    if (isWorkabout()) {
        switch (key) {
            case keyIdUp: key = siboKey(4, 6, type); break;
            case keyIdDown: key = siboKey(0, 6, type); break;
            case keyIdLeft: key = siboKey(7, 5, type); break;
            case keyIdRight: key = siboKey(1, 6, type); break;
            case keyIdSelect: key = siboKey(1, 4, type); break;
            case keyIdPower: key = siboKey(0, workaboutOnRow(), type); break;
            default: break;
        }
    } else if (isSiena()) {
        switch (key) {
            case keyIdUp: key = siboKey(4, 4, type); break;
            case keyIdDown: key = siboKey(4, 3, type); break;
            case keyIdLeft: key = siboKey(3, 3, type); break;
            case keyIdRight: key = siboKey(5, 3, type); break;
            case keyIdSelect: key = siboKey(4, 5, type); break;
            case keyIdPower: key = siboKey(0, 8, type); break;
            default: break;
        }
    }

    switch (key) {
        case keyIdUp: key = siboKey(7, 5); break;
        case keyIdDown: key = siboKey(0, 5); break;
        case keyIdLeft: key = siboKey(0, 4); break;
        case keyIdRight: key = siboKey(0, 1); break;
        case keyIdSelect: key = siboKey(0, 0); break;
        case keyIdPower: key = siboKey(7, 8); break;
        default: break;
    }
    return siboKeyIndex(key, type);
}

SocSibo::SocSibo(DeviceType5 type, std::vector<uint8_t> rom, uint32_t ramBytes, bool fromSession, bool fast,
                 SerialConnector connector, bool nicd, unsigned sienaLocale)
    : type(type), serialConnector(connector), nicd(nicd), sienaLocale(sienaLocale & 3),
      machine(std::move(rom), ramBytes, CoreHz(), this, fast, isMx(), isAsic1()),
      pixels(lcdWidth() * lcdHeight(), 0xffffffff) {
    ramSize = ramBytes;
    if (hasEeprom()) {
        auto initial = eeprom.Save();
        initial.words.fill(0);
        // Use the ROM's fallback board settings and a valid checksum.
        initial.words[0] = 0x0001;
        initial.words[1] = 0x0010;
        initial.words[2] = 0x0011;
        eeprom.Load(initial);
        savedEeprom = initial.words;
    }
    displayConfiguration = deviceConfigurationDisplayConfigForDevice(type, GetDisplayMode());
    ConnectBoard();
    if (fromSession)
        ResetBoard(false);
}

bool SocSibo::Save() {
    bool ok = SaveEeprom();
    for (auto& card : cards) {
        std::string error;
        if (card && !card->flush(error)) {
            std::cerr << "SSD save: " << error << '\n';
            ok = false;
        }
    }
    return ok;
}

void SocSibo::ConnectBoard() {
    if (isMx()) mxUarts.connect(machine.hardware());
    else if (hasCondor()) condor.connect(machine.hardware());
    if (!hasCondor()) {
        unsigned channel = isAsic1() ? 7 : 4;
        if (!isMx()) {
            if (serialConnector == SerialConnector::expansionA) channel = 2;
            if (serialConnector == SerialConnector::expansionB) channel = 3;
        }
        link.connect(machine.hardware(), channel);
    }
    if (fax.inserted()) fax.connect(machine.hardware(), FaxChannel());
    ConnectScanner();
}

void SocSibo::ConnectScanner() {
    if (!isWorkabout()) return;
    if (isMx()) {
        if (serialConnector == SerialConnector::expansionB) return;
        scannerPort = mxUarts.scannerPort();
    } else {
        if (serialConnector == SerialConnector::expansionA) return;
        scannerLink.connect(machine.hardware(), 2);
        scannerLink.setScannerAttached();
        scannerPort = &scannerLink;
    }
    scannerDisableCount = scannerPort->DisableCount();
    const auto read = [](void* context) {
        auto& soc = *static_cast<SocSibo*>(context);
        soc.SyncScannerPort();
        return soc.scanner.read();
    };
    const auto write = [](uint_fast16_t byte, void* context) {
        auto& soc = *static_cast<SocSibo*>(context);
        soc.SyncScannerPort();
        if (byte <= 0xff) soc.scanner.write(uint8_t(byte));
    };
    if (scannerPort->Attach(read, write, nullptr, nullptr, this))
        scannerPort->SetInputs(hostUartDsr | hostUartDcd | (isMx() ? 0 : hostUartCts));
    else
        scannerPort = nullptr;
}

void SocSibo::SyncScannerPort() {
    const auto count = scannerPort->DisableCount();
    if (count == scannerDisableCount) return;
    scannerDisableCount = count;
    scanner.clearTransfer();
}

bool SocSibo::ScanBarcode(const std::string& text, std::string& error) {
    if (!scannerPort) {
        error = "The scanner port is unavailable.";
        return false;
    }
    if (text.empty() || text.size() > 256 ||
        std::any_of(text.begin(), text.end(), [](unsigned char ch) { return ch < 0x20 || ch > 0x7e; })) {
        error = "Use 1–256 printable ASCII characters.";
        return false;
    }
    SyncScannerPort();
    if (scanner.pending() || !triggeredScan.empty()) {
        error = "Wait for the current scan to finish.";
        return false;
    }
    if (!scannerPort->WantsInput()) {
        if (serialConnector == SerialConnector::laser && scanner.usesLegacyText()) {
            // The original scanner's SCAN key makes the guest open WLS for each label.
            JamKey(siboKey(3, 5, type), minimumKeyIntervalMs);
            triggeredScan = text;
            triggeredScanDeadline = machine.clocks() + 2 * CoreHz();
            return true;
        }
        error = "Open the guest's scanner port for input first.";
        return false;
    }
    bool rawTty = !isMx() && !scannerLink.WantsScannerInput();
    if (isMx()) {
        // TTY:D asserts DTR. The scanner driver WL2:D leaves it clear while receiving.
        uint64_t now = 0;
        scannerPort->ModemSide(now, rawTty);
    }
    if (!scanner.scan(text, rawTty)) {
        error = "The barcode is too long for this scanner.";
        return false;
    }
    scannerPort->Kick();
    return true;
}

void SocSibo::ResetBoard(bool cold) {
    SoC::Reset();
    SerialHostPort()->Detach();
    if (scannerPort) scannerPort->Detach();
    scannerPort = nullptr;
    scanner = {};
    triggeredScan.clear();
    if (hasEeprom()) {
        AdvanceEeprom();
        eeprom.ResetPins();
    }
    machine.reset(cold);
    ConnectBoard();
    ApplyBatteryPins();
    for (auto& card : cards)
        if (card) card->reset(machine.hardware());
    UpdateSsdDoor();
    keys.fill(0);
    keyChangeAfter.fill(0);
    jammedKey = keyInvalid;
    portCDOutputs = 0;
    expansionLatch = 0;
    speaker.restart(0);
    ResetPendingFrame();
    SetFramebufferDirty();
}

void SocSibo::Reset() { ResetBoard(false); }
void SocSibo::HardReset() { ResetBoard(true); }

Buffer SocSibo::GetRomData() {
    const auto& rom = machine.romImage();
    return {rom.size(), const_cast<uint8_t*>(rom.data())};
}

uint64_t SocSibo::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!maxCycles || !cyclesPerSecond)
        return 0;

    const uint64_t hz = CoreHz();
    const auto requested = (__uint128_t(maxCycles) * hz + cyclesPerSecond - 1) / cyclesPerSecond;
    const uint64_t start = machine.clocks();
    uint64_t ran = 0;
    do {
        PumpKeys();
        if (!triggeredScan.empty()) {
            if (machine.clocks() >= triggeredScanDeadline) {
                triggeredScan.clear();
            } else if (scannerLink.WantsScannerInput() && scanner.usesLegacyText() && !scanner.pending()) {
                SyncScannerPort();
                scanner.scan(triggeredScan);
                triggeredScan.clear();
            }
        }
        if (scannerPort && scanner.pending()) {
            SyncScannerPort();
            if (scanner.pending()) scannerPort->Kick();
        }
        const auto sliceEnd = std::min<__uint128_t>(requested, ran + hz / 1000);
        do {
            const auto result = machine.step(uint64_t(sliceEnd - ran));
            if (result == v30::Result::brkem || result == v30::Result::unsupported)
                throw std::runtime_error(result == v30::Result::brkem ? "SIBO reached BRKEM" :
                                                                      "SIBO encountered an unsupported instruction");
            ran = machine.clocks() - start;
        } while (ran < sliceEnd);
    } while (ran < requested && !HostInputPending());
    if (nicd && charger.advance(battery, ran, CoreHz())) ApplyBatteryPins();
    speaker.advanceTo(nanoseconds(machine.hardware().synchronizedClocks()), audioOut);
    if (machine.clocks() >= nextCardFlush) {
        Save();
        nextCardFlush = machine.clocks() + hz;
    }
    const __uint128_t credit = __uint128_t(ran) * cyclesPerSecond + runRemainder;
    runRemainder = uint64_t(credit % hz);
    return uint64_t(std::min<__uint128_t>(credit / hz, UINT64_MAX));
}

uint64_t SocSibo::GetTime() {
    return uint64_t(__uint128_t(machine.clocks()) * 1000000000 / CoreHz());
}

uint32_t* SocSibo::GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) {
    // Port CD drives the LCD bias DAC. The host maps its steps to shade intensity.
    const unsigned width = lcdWidth();
    const auto& asic = machine.hardware();
    const unsigned contrast = isAsic1() ? asic.lcdBias() : (portCDOutputs >> 8) & 15;
    const unsigned darkness = 135 + 8 * contrast;
    const bool lit = isWorkabout()
        ? (isMx() ? expansionLatch & 0x40 : portCDOutputs & 0x0001)
        : deviceTypeSiboHasBacklight5(type) && (portCDOutputs & clamshellBacklight);
    const auto shade = [lit](unsigned dark) {
        if (!lit) return lcdColour(dark);
        const unsigned level = 255 - dark;
        return 0xff000000 | (level * 164 / 255 << 16) | (level * 232 / 255 << 8) | (level * 184 / 255);
    };
    const uint32_t colours[] = {shade(0), shade(darkness * 105 / 255), shade(darkness)};
    for (unsigned y = 0; y < lcdHeight(); ++y) {
        bool changed = framebufferDirty;
        for (unsigned x = 0; x < width; ++x) {
            const uint32_t pixel = colours[unsigned(asic.pixel(x, y))];
            auto& previous = pixels[y * width + x];
            changed |= previous != pixel;
            previous = pixel;
        }
        if (changed) {
            dirtyFirst = std::min(dirtyFirst, y);
            dirtyLast = std::max(dirtyLast, y);
        }
    }
    ClearFramebufferDirty();
    if (dirtyFirst == lcdHeight())
        return nullptr;
    firstDirtyLine = dirtyFirst;
    lastDirtyLine = dirtyLast;
    return pixels.data();
}

void SocSibo::ResetPendingFrame() {
    dirtyFirst = lcdHeight();
    dirtyLast = 0;
}

bool SocSibo::SetBattery(const BatteryPower& value) {
    battery = nicd ? charger.configure(value, battery) : value;
    ApplyBatteryPins();
    return true;
}

void SocSibo::ApplyBatteryPins() {
    auto& asic = machine.hardware();
    asic.setMains(battery.ExternalPower());
    const bool hasMainPower = battery.Percent() > 0;
    asic.setBattery(hasMainPower, !battery.ExternalPower() && !hasMainPower);
}

void SocSibo::SetSsdDoor(bool open) {
    if (open == ssdDoorOpen) return;
    ssdDoorOpen = open;
    if (!open)
        for (auto& card : cards)
            if (card) card->reset(machine.hardware());
    UpdateSsdDoor();
}

void SocSibo::UpdateSsdDoor() {
    auto& asic = machine.hardware();
    for (unsigned slot = 0; slot < SsdSlots(); ++slot) {
        auto* card = cards[slot] ? &*cards[slot] : nullptr;
        asic.connectSerial(isAsic1() ? slot + 1 : isSiena() ? 4 : 1 - slot, ssdDoorOpen && !(slot == 0 && factorySpell) ? nullptr : card);
    }
    asic.setDoor(ssdDoorOpen);
}

const sibo::Ssd* SocSibo::GetSsd(unsigned slot) const {
    return slot < SsdSlots() && cards[slot] ? &*cards[slot] : nullptr;
}

std::filesystem::path SocSibo::SsdSlotFile(unsigned slot) const {
    return ssdFolder / (slot ? "slot-b" : "slot-a");
}

void SocSibo::AdoptEepromFolder(const std::filesystem::path& folder) {
    if (hasEeprom() && ssdFolder.empty()) ssdFolder = folder / "cards";
}

bool SocSibo::RestoreSsdSlots(const std::filesystem::path& folder, std::string& error) {
    if (folder.empty()) return true;
    ssdFolder = folder / "cards";
    if (!LoadEeprom(error)) return false;
    for (unsigned slot = 0; slot < SsdSlots(); ++slot) {
        const auto marker = SsdSlotFile(slot);
        std::error_code ec;
        if (!std::filesystem::exists(marker, ec) && !ec) continue;
        std::ifstream in(marker, std::ios::binary);
        std::string name;
        std::getline(in, name);
        const std::filesystem::path entry(name);
        if (!in || entry != entry.filename() || entry.extension() != ".frondssd") {
            error = "Can't read " + marker.string();
            return false;
        }
        if (!LoadSsd(slot, ssdFolder / entry, error)) return false;
        if (type == deviceTypeAcornPocketBook && slot == 0 && entry == sibo::acornSpellPack)
            factorySpell = cards[0]->isAcornSpell();
    }
    UpdateSsdDoor();
    return true;
}

bool SocSibo::CopySsdCards(const std::filesystem::path& folder, std::filesystem::path& copied, std::string& error) const {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto target = folder / "cards";
    const bool hasCards = !ssdFolder.empty() && fs::exists(ssdFolder, ec);
    const bool firstEepromSave = ssdFolder.empty() && hasEeprom() && eeprom.Save().words != savedEeprom;
    const bool firstSpellSave = ssdFolder.empty() && factorySpell;
    if (!ec && !hasCards && !firstEepromSave && !firstSpellSave) return true;
    if (ec) {
        error = ec.message();
        return false;
    }
    if (hasCards && fs::equivalent(ssdFolder, target, ec)) return true;
    ec.clear();
    if ((hasCards && fs::is_symlink(ssdFolder, ec)) || fs::exists(target, ec) || ec) {
        error = "Can't create the SSD copy folder.";
        return false;
    }
    auto pattern = (folder / ".frond-ssd-copy-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) {
        error = "Can't create a temporary SSD copy folder.";
        return false;
    }
    const fs::path stage(pattern);
    const auto fail = [&] {
        error = ec ? ec.message() : "Can't copy SSD files.";
        std::error_code ignored;
        fs::remove_all(stage, ignored);
        return false;
    };
    auto file = hasCards ? fs::directory_iterator(ssdFolder, ec) : fs::directory_iterator();
    for (fs::directory_iterator end; !ec && file != end; file.increment(ec)) {
        const auto& it = file;
        const auto name = it->path().filename().string();
        const bool pack = it->path().extension() == ".frondssd" ||
                          (it->path().extension() == ".bak" && it->path().stem().extension() == ".frondssd");
        if (!pack && name != "slot-a" && name != "slot-b" && !(hasEeprom() && name == "eeprom") &&
            !(sibo::supportsThreeLinkRom(type) && name == sibo::threeLinkRomFile) &&
            !(sibo::supportsThreeFax(type) && (name == sibo::threeFaxRomFile || sibo::faxPageFile(name)))) continue;
        const auto output = stage / name;
        if (it->is_symlink(ec) || !it->is_regular_file(ec) || !fs::copy_file(it->path(), output, ec)) return fail();
        fs::permissions(output, fs::perms::owner_read | fs::perms::owner_write, ec);
        if (ec) return fail();
    }
    if (ec || (firstEepromSave && !WriteEeprom(stage))) return fail();
    if (firstSpellSave && (!cards[0]->saveCopy(stage / sibo::acornSpellPack, error) ||
                          !writeSsdSlotMarker(stage / "slot-a", sibo::acornSpellPack)))
        return fail();
    fs::rename(stage, target, ec);
    if (ec) return fail();
    copied = target;
    return true;
}

bool SocSibo::MountAcornSpell(const std::filesystem::path& file, std::string& error) {
    if (factorySpell) return true;
    if (type != deviceTypeAcornPocketBook || cards[0]) {
        error = "Acorn Spell requires a Pocket Book with slot A free.";
        return false;
    }
    auto& card = cards[0].emplace(machine.hardware());
    if (!card.loadAcornSpell(file, error)) {
        cards[0].reset();
        return false;
    }
    if (!ssdFolder.empty()) {
        const auto destination = ssdFolder / sibo::acornSpellPack;
        if (!card.saveCopy(destination, error)) {
            cards[0].reset();
            return false;
        }
        if (!writeSsdSlotMarker(SsdSlotFile(0), sibo::acornSpellPack)) {
            frondStorage::removePath(destination);
            cards[0].reset();
            error = "Can't save the Acorn Spell SSD slot.";
            return false;
        }
    }
    factorySpell = true;
    UpdateSsdDoor();
    return true;
}

bool SocSibo::LoadSsd(unsigned slot, const std::filesystem::path& file, std::string& error) {
    auto& card = cards[slot].emplace(machine.hardware());
    if (card.load(file, error)) return true;
    cards[slot].reset();
    return false;
}

bool SocSibo::InsertSsd(unsigned slot, const std::filesystem::path& file, std::string& error) {
    if (slot >= SsdSlots()) {
        error = "This machine has no second SSD slot.";
        return false;
    }
    if (!ssdDoorOpen || cards.at(slot)) {
        error = ssdDoorOpen ? "Eject the SSD in this slot first." : "Open the SSD door first.";
        return false;
    }
    if (!LoadSsd(slot, file, error)) return false;
    if (writeSsdSlotMarker(SsdSlotFile(slot), file.filename().string())) return true;
    cards[slot].reset();
    error = "Can't save the SSD slot.";
    return false;
}

bool SocSibo::EjectSsd(unsigned slot, std::string& error) {
    if (slot >= SsdSlots()) {
        error = "This machine has no second SSD slot.";
        return false;
    }
    if (!ssdDoorOpen) {
        error = "Open the SSD door first.";
        return false;
    }
    auto& card = cards.at(slot);
    if (!card) return true;
    if (slot == 0 && factorySpell) {
        error = "Acorn Spell is installed in this Pocket Book.";
        return false;
    }
    if (card->writePending()) {
        error = "Wait for the SSD write to finish.";
        return false;
    }
    if (!card->flush(error)) return false;
    std::error_code ec;
    std::filesystem::remove(SsdSlotFile(slot), ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    card.reset();
    return true;
}

void SocSibo::AdvanceEeprom() {
    const uint64_t now = GetTime();
    eeprom.Advance(now - eepromNs);
    eepromNs = now;
}

bool SocSibo::LoadEeprom(std::string& error) {
    if (!hasEeprom()) return true;
    const auto path = ssdFolder / "eeprom";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) && !ec) return true;
    std::array<uint8_t, 128> bytes{};
    std::ifstream in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) || in.peek() != EOF) {
        error = "Can't read " + path.string();
        return false;
    }
    auto state = eeprom.Save();
    for (size_t i = 0; i < state.words.size(); ++i)
        state.words[i] = uint16_t(bytes[2 * i]) | (uint16_t(bytes[2 * i + 1]) << 8);
    if (!eeprom.Load(state)) {
        error = "Can't load " + path.string();
        return false;
    }
    savedEeprom = state.words;
    return true;
}

bool SocSibo::SaveEeprom() {
    if (!hasEeprom()) return true;
    AdvanceEeprom();
    const auto& words = eeprom.Save().words;
    if (words == savedEeprom || ssdFolder.empty()) return true;
    std::error_code ec;
    std::filesystem::create_directories(ssdFolder, ec);
    if (!ec && WriteEeprom(ssdFolder)) {
        savedEeprom = words;
        return true;
    }
    std::cerr << "Can't save Workabout EEPROM.\n";
    return false;
}

bool SocSibo::WriteEeprom(const std::filesystem::path& folder) const {
    std::array<uint8_t, 128> bytes{};
    const auto& words = eeprom.Save().words;
    for (size_t i = 0; i < words.size(); ++i) {
        bytes[2 * i] = words[i] & 0xff;
        bytes[2 * i + 1] = words[i] >> 8;
    }

    std::filesystem::path tmp;
    if (!frondStorage::createTemp(folder, ".eeprom-", tmp)) return false;
    std::error_code ec;
    const int fd = open(tmp.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        const bool written = frondStorage::writeAllAt(fd, bytes.data(), bytes.size(), 0) && fsync(fd) == 0;
        close(fd);
        if (written) {
            std::filesystem::rename(tmp, folder / "eeprom", ec);
            if (!ec) return frondStorage::syncDir(folder);
        }
    }
    frondStorage::removePath(tmp);
    return false;
}

void SocSibo::driveAB(uint16_t data, uint16_t outputs) {
    if (!hasEeprom()) return;
    AdvanceEeprom();
    eeprom.Pins(data & 0x0800, data & 0x0100, outputs & 0x0200, data & 0x0200);
}

bool SocSibo::writeExpansionLatch(uint8_t value) {
    if (!hasEeprom()) return false;
    expansionLatch = value;
    return true;
}

uint16_t SocSibo::portAB(uint8_t columns) {
    uint16_t rows = 0;
    for (unsigned c = 0; c < keys.size(); ++c)
        if (columns & (1u << c)) rows |= keys[c];

    if (serialConnector == SerialConnector::laser && scannerPort && (portCDOutputs & workaboutOptionSense))
        rows |= workaboutScannerPresent;
    if (hasEeprom()) {
        AdvanceEeprom();
        if (eeprom.DataOut().high) rows |= 0x0400;
    }
    if (!hasEeprom()) {
        const auto level = battery.Percent();
        if (level <= mainBatteryLowPercent) rows |= mainBatteryLowPin;
        if (level <= mainBatteryCriticalPercent) rows |= mainBatteryCriticalPin;
        if (nicd) rows |= 0x4000;
    }
    return rows;
}

uint16_t SocSibo::portCD() {
    // Locale straps: kernel index bit 0 is pin 1, bit 1 is pin 0, bit 2 is pin 5.
    if (!isSiena()) return 0;
    return (sienaLocale & 1 ? 0x02 : 0) | (sienaLocale & 2 ? 0x01 : 0);
}

uint8_t SocSibo::powerInputs() const {
    if (!hasEeprom()) return 0;
    const auto level = battery.Percent();
    return (nicd ? 0x02 : 0) |
           (level <= mainBatteryLowPercent ? 0x04 : 0) |
           (level <= mainBatteryCriticalPercent ? 0x08 : 0);
}

void SocSibo::SetKey(unsigned index, bool down) {
    const unsigned column = index / keyRows(), bit = 1u << (index % keyRows());
    if (down) keys[column] |= bit;
    else keys[column] &= ~bit;

    const bool active = std::any_of(keys.begin(), keys.end(), [](uint16_t rows) { return rows != 0; });
    const bool wake = isAsic1() ? down && column == 10 : isWorkabout() ? (keys[0] & (1u << workaboutOnRow())) : isSiena()
        ? ((keys[0] | keys[1] | keys[5] | keys[6]) & 0x100) ||
          ((keys[1] | keys[3] | keys[4] | keys[5] | keys[6] | keys[7]) & 0x200)
        : ((keys[0] | keys[1] | keys[2]) & 0x700) || (keys[7] & 0x100);
    machine.hardware().setKeyboard(active, wake);
}

void SocSibo::PumpKeys() {
    const uint64_t now = machine.clocks();
    if (jammedKey != keyInvalid && now >= releaseJammedKeyAt) {
        SetKey(keyIndex(jammedKey), false);
        jammedKey = keyInvalid;
    }

    while (keyEventQueue->GetSize()) {
        const auto event = keyEventQueue->Peek();
        const int index = keyIndex(event.key);
        if (index >= 0) {
            const bool down = keys[index / keyRows()] & (1u << (index % keyRows()));
            if (event.keyDown != down) {
                if (now < keyChangeAfter[index]) break;
                SetKey(index, event.keyDown);
                keyChangeAfter[index] = now + CoreHz() * minimumKeyIntervalMs / 1000;
            }
        }
        keyEventQueue->Pop();
    }
}

void SocSibo::JamKey(KeyId key, uint32_t durationMs) {
    const int index = keyIndex(key);
    if (index < 0) return;
    if (jammedKey != keyInvalid) SetKey(keyIndex(jammedKey), false);
    SetKey(index, true);
    jammedKey = key;
    releaseJammedKeyAt = machine.clocks() + uint64_t(durationMs) * (CoreHz() / 1000);
}

void SocSibo::driveCD(uint16_t data, uint16_t) {
    portCDOutputs = data;
}

void SocSibo::tone(int16_t sample, uint64_t clocks) {
    speaker.codec(nanoseconds(clocks), sample, audioOut);
}

void SocSibo::buzzer(bool high, uint64_t clocks) {
    speaker.buzzer(nanoseconds(clocks), high, false, 0, 0, 0, audioOut);
}

AudioInputDemand SocSibo::MicrophoneDemand() {
    return {!isAsic1() && !isSiena() && !isWorkabout() && bool(portCDOutputs & codecPowered) && machine.hardware().recording(),
            false, AudioInputRoute::internalMic, 8000, 1};
}

void SocSibo::SetMicrophoneSource(const AudioInputSource* source) {
    if (microphone == source) return;
    if (microphone && microphone->disarm) microphone->disarm(microphone->context);
    microphone = source;
}

uint8_t SocSibo::record() {
    const auto demand = MicrophoneDemand();
    if (!demand.active || !microphone || !microphone->pull) return 0xd5;
    return revoSound::encodeAlaw(microphone->pull(microphone->context, demand.route, demand.rateNumerator,
                                                 demand.rateDenominator));
}

void SocSibo::play(uint8_t sample, uint64_t clocks) {
    if (isSiena() || isWorkabout() || (portCDOutputs & (codecPowered | amplifierPowered)) != (codecPowered | amplifierPowered))
        return;
    const int gain = 4 - ((portCDOutputs >> 6) & 3);
    speaker.codec(nanoseconds(clocks), revoSound::alaw(sample) * gain / 4, audioOut);
}

bool SocSibo::SetPcmCapture(const std::string& path) {
    if (pcmCapture.is_open()) pcmCapture.close();
    if (path.empty()) return true;
    pcmCapture.open(path, std::ios::binary);
    if (!pcmCapture) return false;
    captured = audible = peak = 0;
    return true;
}

std::string SocSibo::PcmCaptureSummary() const {
    return "frames " + std::to_string(captured) + ", non-silent " + std::to_string(audible) +
           ", peak " + std::to_string(peak);
}

void SocSibo::PushAudio(uint32_t frame) {
    if (audioQueue && pcmEnabled && !pcmSuspended && !audioFenced) audioQueuePush(audioQueue, frame);
    if (!pcmCapture.is_open()) return;
    pcmCapture.write(reinterpret_cast<const char*>(&frame), sizeof(frame));
    ++captured;
    const int level = std::abs(int(int16_t(frame)));
    if (level) ++audible;
    peak = std::max(peak, level);
}
