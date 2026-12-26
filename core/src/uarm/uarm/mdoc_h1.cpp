#include "mdoc_h1.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>

#include "SparseCardBacking.h"
#include "nand.h"

namespace {
constexpr uint32_t dataStart = 0x0800, registerStart = 0x1000, registerEnd = 0x1080, bootBlockAlias = 0x1800;
constexpr uint32_t chipId = 0x1000, nop = 0x1002, marker = 0x1004, endian = 0x1008, floorSelect = 0x100a,
                   control = 0x100c, configuration = 0x100e, interruptControl = 0x1010, outputControl = 0x1014,
                   downloadStatus = 0x1018, sequence = 0x1032, flashCommand = 0x1034, flashAddress = 0x1036,
                   dieSelect = 0x1038, flashStatus = 0x103a, byteData = 0x103c, driverScratch = 0x103e,
                   eccControl = 0x1040, eccStatus = 0x1042, hamming = 0x1046, bch = 0x1048, bchEnd = 0x1050,
                   badBlockPage = 0x1054, otpStatus = 0x1056, protectionStart = 0x105c, reservedUnits = 0x106a,
                   protectionEnd = 0x1070, downloadErrors = 0x1070, controlConfirm = 0x1072, chipIdInverse = 0x1074;
// 16 bit bus, two floors at most.
constexpr uint16_t configured = 0x89;
constexpr uint8_t modeWriteEnable = 4, bootDetect = 8, resetLatch = 0x10;
constexpr uint8_t stickyLock = 0x10;
constexpr uint8_t flashReady = 0x01, sequenceErrorBit = 0x10;
constexpr uint8_t downloaded = 2;
constexpr uint16_t eccRead = 0x8000, eccBch = 0x0800;
constexpr uint8_t bchError = 0x80, pageWritten = 0x20, eccSettings = 0x1f;
// BCH(14, 4) syndrome of 527 erased bytes, polynomial 0x4443. No four bit errors give it.
constexpr std::array<uint16_t, 4> erasedSyndrome{0x72cf, 0x1bfc, 0xc7a9, 0x00b9};
constexpr uint8_t toshiba = 0x98, die4Gb = 0xdc;
constexpr uint8_t dieReady = 0xc0;
// The flash is kept inverted, so erased bytes are zeros.
constexpr uint8_t erased = 0xff;
constexpr unsigned maxReports = 200;
// ASSUMPTION "mDOC H1 busy times": the data sheet has none. A program is fitted to the time the unit's registry flush takes
// before a sleep, to 0.1 ms; the data sheet's sustained 3.8 MB/s needs 0.9 ms or more. A load and an erase are what 90 nm
// MLC flash usually takes.
constexpr uint64_t loadNs = 50000, programNs = 1000000, eraseNs = 2000000;

constexpr NandSpecs specs{MdocH1::pageBytes, MdocH1::pages / MdocH1::pagesPerBlock, 7, 0, 0, {}};
static_assert(MdocH1::pagesPerBlock == 1u << specs.pagesPerBlockLg2);

// The sequence number TrueFFS 7.1 gives the chip before each command.
bool SequenceFits(uint8_t command, uint8_t number) {
    switch (command) {
        case 0xff: return true;
        case 0x90: return number == 0x09;
        case 0x00: return number == 0x8c;
        case 0x30: return number == 0x8c;
        case 0x31: return number == 0xdc;
        case 0x3f: return number == 0x80;
        case 0x05: case 0xe0: return number == 0x87;
        case 0x80: case 0x10: case 0x11: case 0x15:
            return number == 0x95 || number == 0x9b || number == 0xa8 || number == 0xb2 || number == 0xca || number == 0xbe;
        case 0x60: case 0xd0: return number == 0xa4 || number == 0xd6;
        case 0x70: return number == 0x0d;
        case 0x71: return number == 0x84;
        default: return false;
    }
}

bool Erased(const uint8_t* bytes, size_t size) {
    return std::all_of(bytes, bytes + size, [](uint8_t b) { return b == erased; });
}
}

NAND* MdocH1::InitNand(const MemoryBuffer* pageBuffer, Reschedule reschedule) {
    NAND* nand = nandInit(nullptr, pageBuffer, reschedule, imageBytes, &specs, nullptr, nullptr);
    if (nand) nandRefuseRawImage(nand, "this device's 2 GB flash can't be saved as a raw NAND image; save a session to keep it");
    return nand;
}

bool MdocH1::ClearFlash(NAND* nand) {
    // The main bytes of every page, then the spare bytes, as in nand.frondnand.
    constexpr uint64_t mainBytes = uint64_t{pages} * sectorsPerPage * dataBytes;
    static_assert(mainBytes % (1u << 20) == 0);
    if (!nand || nandRawBytes(nand) != imageBytes || nandPageBytes(nand) != pageBytes ||
        !nandAdoptBacking(nand, std::make_unique<SparseCardBacking>(imageBytes), mainBytes))
        return false;
    nandSetDirty(nand, true);
    return true;
}

bool MdocH1::ReadPage(NAND* nand, unsigned page, uint8_t* bytes) {
    std::array<uint8_t, pageBytes> stored;
    if (!nandReadRawPage(nand, page, stored.data())) return false;
    for (auto& byte : stored) byte ^= erased;
    for (unsigned sector = 0; sector < sectorsPerPage; ++sector) {
        std::memcpy(bytes + sector * sectorBytes, stored.data() + sector * dataBytes, dataBytes);
        std::memcpy(bytes + sector * sectorBytes + dataBytes,
                    stored.data() + sectorsPerPage * dataBytes + sector * spareBytes, spareBytes);
    }
    return true;
}

bool MdocH1::WritePage(NAND* nand, unsigned page, const uint8_t* bytes) {
    std::array<uint8_t, pageBytes> stored;
    for (unsigned sector = 0; sector < sectorsPerPage; ++sector) {
        std::memcpy(stored.data() + sector * dataBytes, bytes + sector * sectorBytes, dataBytes);
        std::memcpy(stored.data() + sectorsPerPage * dataBytes + sector * spareBytes,
                    bytes + sector * sectorBytes + dataBytes, spareBytes);
    }
    for (auto& byte : stored) byte ^= erased;
    if (!nandWriteRawPage(nand, page, stored.data())) return false;
    nandSetDirty(nand, true);
    return true;
}

void MdocH1::Reset() {
    auto handler = std::move(report);
    auto time = std::move(clock);
    *this = MdocH1(nand);
    report = std::move(handler);
    clock = std::move(time);
    Register(control) = resetLatch;
    Register(outputControl) = 1;
}

bool MdocH1::StateValid() const {
    return mode <= powerDownMode && addressCount <= address.size() && eraseCount <= maxEraseBlocks &&
           eccSector < sectorsPerPage && column <= pageBytes && row < 1u << 24 && nextRow <= pagesPerDie &&
           (loadedPage == noPage || loadedPage < pages) && failedPlanes < 1u << planes &&
           std::all_of(eraseRows.begin(), eraseRows.end(), [](uint32_t value) { return value < 1u << 24; });
}

void MdocH1::Unsupported(const char* what, uint32_t offset, uint16_t value, bool write) {
    if (report) return report(what, offset, value, write);
    if (reported > maxReports) return;
    if (reported++ == maxReports) {
        std::fprintf(stderr, "mdoc: more unsupported accesses, not listed\n");
        return;
    }
    std::fprintf(stderr, "mdoc: %s, %s %04x value %04x (floor %u, die select %02x)\n", what,
                 write ? "write" : "read", unsigned(offset), value, Register(floorSelect), Register(dieSelect));
}

uint32_t MdocH1::DieBase() const {
    const auto select = Register(dieSelect);
    const unsigned die = select >> 2 & 3;
    if (!FloorPresent() || (select & 0xf3) != 0x50 || die >= dies) return noPage;
    return Register(floorSelect) * pagesPerFloor + die * pagesPerDie;
}

bool MdocH1::Cache() {
    if (loadedPage == noPage) return false;
    if (cachedPage != loadedPage) {
        cachedPage = noPage;
        if (!ReadPage(nand, loadedPage, cache.data())) return false;
        cachedPage = loadedPage;
    }
    return true;
}

bool MdocH1::SectorProgrammed(unsigned sector) {
    return Cache() && !Erased(cache.data() + sector * sectorBytes, sectorBytes);
}

void MdocH1::EnterMode(uint8_t value) {
    if (value == resetMode) {
        // The latches and output control outlast this mode.
        const auto latches = Register(control), output = Register(outputControl);
        registers.fill(0);
        Register(control) = latches;
        Register(outputControl) = output;
        Command(0xff);
    }
    mode = value;
}

void MdocH1::ConfirmControl(uint8_t value) {
    if (value != uint8_t(~pendingControl)) {
        Unsupported("control confirm that isn't the inverse", controlConfirm, value, true);
        return;
    }
    Register(control) &= ~(pendingControl & (bootDetect | resetLatch));
    if (!(pendingControl & modeWriteEnable)) return;
    if ((pendingControl & 3) > powerDownMode) Unsupported("mode", control, pendingControl, true);
    else EnterMode(pendingControl & 3);
}

void MdocH1::LoadPage(uint32_t page) {
    const auto base = DieBase();
    loadedPage = base == noPage || page >= pagesPerDie ? noPage : base + page;
    column = 0;
}

void MdocH1::Program() {
    if (!programming) return;
    programming = false;
    const unsigned plane = row / pagesPerBlock / blocksPerPlane % planes;
    const auto base = DieBase();
    std::array<uint8_t, pageBytes> page;
    bool ok = base != noPage && row < pagesPerDie && ReadPage(nand, base + row, page.data());
    if (ok) {
        // Programming only clears bits.
        for (size_t i = 0; i < page.size(); ++i) page[i] &= pending[i];
        cachedPage = noPage;
        ok = WritePage(nand, base + row, page.data());
    }
    if (!ok) failedPlanes |= 1u << plane;
}

void MdocH1::Erase() {
    const auto base = DieBase();
    std::array<uint8_t, pageBytes> page;
    cachedPage = noPage;
    for (unsigned i = 0; i < eraseCount; ++i) {
        const unsigned block = eraseRows[i] / pagesPerBlock;
        bool ok = base != noPage && eraseRows[i] < pagesPerDie;
        for (unsigned at = 0; ok && at < pagesPerBlock; ++at) {
            const auto number = base + block * pagesPerBlock + at;
            ok = ReadPage(nand, number, page.data());
            if (!ok || Erased(page.data(), page.size())) continue;
            page.fill(erased);
            ok = WritePage(nand, number, page.data());
        }
        if (!ok) failedPlanes |= 1u << (block / blocksPerPlane % planes);
    }
    eraseCount = 0;
}

bool MdocH1::Timed(uint32_t offset, unsigned size, bool write) const {
    const uint32_t timed = write ? flashCommand : flashStatus;
    return offset < timed + 2 && timed < offset + size && (write || readyAt);
}

void MdocH1::Busy(uint64_t ns) {
    if (clock) readyAt = arrayDoneAt = std::max(clock(), arrayDoneAt) + ns;
}

void MdocH1::BusyCached(uint64_t ns) {
    if (!clock) return;
    readyAt = std::max(clock(), arrayDoneAt);
    arrayDoneAt = readyAt + ns;
}

void MdocH1::Command(uint8_t value) {
    const auto previous = std::exchange(command, value);
    if (value != 0xff && !SequenceFits(value, uint8_t(Register(sequence))))
        Unsupported("command with an unknown sequence number", sequence, uint16_t(Register(sequence) << 8 | value), true);
    switch (value) {
        case 0xff:
            addressCount = eraseCount = failedPlanes = 0;
            programming = sequenceError = false;
            loadedPage = noPage;
            readyAt = arrayDoneAt = 0;
            break;
        case 0x90:
            idByte = 0;
            [[fallthrough]];
        case 0x00:
        case 0x05: addressCount = 0; break;
        case 0x30:
            Busy(loadNs);
            if (previous != 0x00 || addressCount != address.size()) {
                loadedPage = noPage;
                break;
            }
            LoadPage(row);
            nextRow = std::min<uint32_t>(row, pagesPerDie);
            column = std::min<unsigned>(address[0] | address[1] << 8, pageBytes);
            break;
        case 0x31:  // The page 0x30 loaded comes first, then the ones after it.
        case 0x3f:
            BusyCached(value == 0x31 ? loadNs : 0);
            LoadPage(nextRow);
            if (nextRow < pagesPerDie) ++nextRow;
            break;
        case 0xe0:
            if (previous == 0x05 && addressCount == 2) column = std::min<unsigned>(address[0] | address[1] << 8, pageBytes);
            break;
        case 0x80:
            if (previous != 0x11 && previous != 0x15) failedPlanes = 0;
            addressCount = 0;
            pending.fill(erased);
            programming = true;
            break;
        // 0x11 only takes the first plane's data. The program after it does both planes at once.
        case 0x10: Busy(programNs); Program(); break;
        case 0x11: Program(); break;
        case 0x15: BusyCached(programNs); Program(); break;
        case 0x60:
            if (previous != 0x60) eraseCount = failedPlanes = 0;
            addressCount = 0;
            break;
        case 0xd0: Busy(eraseNs); Erase(); break;
        case 0x70:
        case 0x71: break;
        default:
            sequenceError = true;
            Unsupported("unknown flash command", flashCommand, value, true);
    }
}

void MdocH1::AddressByte(uint8_t value) {
    const unsigned wanted = command == 0x90 ? 1 : command == 0x05 ? 2 : command == 0x60 ? 3
                            : command == 0x00 || command == 0x80 ? 5 : 0;
    if (addressCount >= wanted) {
        Unsupported("address byte the command doesn't take", flashAddress, value, true);
        return;
    }
    address[addressCount++] = value;
    if (addressCount < wanted) return;
    if (command == 0x90) {
        if (value) Unsupported("die ID address", flashAddress, value, true);
    } else if (command == 0x60) {
        if (eraseCount == maxEraseBlocks) Unsupported("more erase blocks than the chip takes", flashAddress, value, true);
        else eraseRows[eraseCount++] = address[0] | address[1] << 8 | address[2] << 16;
    } else if (wanted == 5) {
        row = address[2] | address[3] << 8 | address[4] << 16;
        if (command == 0x80) column = std::min<unsigned>(address[0] | address[1] << 8, pageBytes);
    }
}

uint8_t MdocH1::ReadData() {
    if (DieBase() == noPage) return 0xff;
    if (command == 0x90) {
        const auto index = idByte;
        if (idByte < 2) ++idByte;
        return index == 0 ? toshiba : index == 1 ? die4Gb : 0xff;
    }
    // Bit 0 says something failed, bits 1 and 2 on which plane.
    if (command == 0x70) return dieReady | (failedPlanes != 0);
    if (command == 0x71) return dieReady | (failedPlanes != 0) | failedPlanes << 1;
    if (column >= pageBytes || !Cache()) return 0xff;
    return cache[column++];
}

void MdocH1::WriteData(uint8_t value) {
    if (programming && addressCount == address.size() && column < pageBytes) pending[column++] = value;
    else Unsupported("data outside a page program", byteData, value, true);
}

// Programmed sectors always read back clean. While programming, the parity is zeros, which also marks a
// sector of nothing but 0xff as programmed.
uint16_t MdocH1::EccRegister(uint32_t offset) {
    const auto config = Register(eccControl);
    if (!(config & eccRead) || loadedPage == noPage) return offset == eccStatus ? Register(eccStatus) & eccSettings : 0;
    const bool programmed = SectorProgrammed(eccSector), badBch = !programmed && (config & eccBch);
    if (offset == eccStatus)
        return (Register(eccStatus) & eccSettings) | (programmed ? pageWritten : 0) | (badBch ? bchError : 0);
    if (offset == hamming) return programmed ? 0 : 0xff;
    return badBch ? erasedSyndrome[(offset - bch) / 2] : 0;
}

uint16_t MdocH1::ReadRegister(uint32_t offset) {
    switch (offset) {
        case chipId: return 0xaa;
        case chipIdInverse: return 0x55;
        case nop: return 0;
        case marker: case endian: case floorSelect: case interruptControl: case outputControl:
        case driverScratch: case sequence: case dieSelect: case eccControl: return Register(offset);
        case control: return (Register(control) & (bootDetect | resetLatch)) | mode;
        case configuration: return configured;
        case downloadStatus: return downloaded;
        // The driver polls for ready up to 400,000 times.
        case flashStatus:
            if (readyAt && (!clock || clock() >= readyAt)) readyAt = 0;
            return (readyAt ? 0 : flashReady) | (sequenceError ? sequenceErrorBit : 0);
        case byteData: return ReadData();
        case eccStatus: case hamming: return EccRegister(offset);
        case badBlockPage: return factoryBadBlockPage;
        case reservedUnits: return 3;  // and two more
        case downloadErrors: return 0;
        default: break;
    }
    if (offset >= bch && offset < bchEnd) return EccRegister(offset);
    if (offset >= protectionStart && offset < protectionEnd) {
        // Nothing is protected. The driver's own writes are only kept for the report.
        Unsupported("protection register", offset, 0, false);
        return 0;
    }
    const uint16_t value = offset == otpStatus ? 0 : Register(offset);
    Unsupported(offset >= bchEnd && offset <= otpStatus ? "one-time area register" : "unknown register", offset, value, false);
    return value;
}

void MdocH1::WriteRegister(uint32_t offset, uint16_t value) {
    switch (offset) {
        case nop: return;
        case marker: case sequence: case driverScratch: case eccStatus: break;
        case endian: if (value) Unsupported("byte swapping", offset, value, true); break;
        case interruptControl:
            if (value & 0x80) Unsupported("interrupt enable", offset, value, true);
            value &= 0x8f;  // Bits 4 to 6 are requests, cleared by writing 1.
            break;
        case outputControl: value |= Register(offset) & stickyLock; break;
        case flashCommand:
            Register(offset) = uint8_t(value);
            Command(uint8_t(value));
            return;
        case flashAddress: AddressByte(uint8_t(value)); return;
        case dieSelect:
            // 0 and 4 come just before power down.
            if ((value & 0xf3) != 0x50 && value != 0 && value != 4) Unsupported("die select", offset, value, true);
            break;
        case byteData: WriteData(uint8_t(value)); return;
        case eccControl: eccSector = std::min<unsigned>(column / sectorBytes, sectorsPerPage - 1); break;
        default:
            Unsupported(offset >= protectionStart && offset < protectionEnd ? "protection register"
                        : offset >= bchEnd && offset <= otpStatus           ? "one-time area register"
                                                                            : "unknown register",
                        offset, value, true);
    }
    Register(offset) = value;
}

bool MdocH1::Access(uint32_t offset, uint_fast8_t size, bool write, void* data) {
    if ((size != 1 && size != 2 && size != 4) || offset % size || offset >= windowBytes) return false;
    auto* bytes = static_cast<uint8_t*>(data);
    if (size == 4 && (offset < dataStart || offset >= registerStart)) {
        // The bus makes two halfword cycles of it.
        return Access(offset, 2, write, bytes) && Access(offset + 2, 2, write, bytes + 2);
    }
    const uint32_t even = offset & ~1u;
    uint16_t value = bytes[0];
    if (write && size == 2) value |= bytes[1] << 8;
    const auto answer = [&](uint8_t byte) {
        if (!write) std::fill_n(bytes, size, byte);
        return true;
    };

    if (mode == powerDownMode) {
        // A write to the NOP register wakes the chip with its registers as they were.
        if (write && even == nop) mode = normalMode;
        return answer(0xff);
    }
    if (offset < dataStart || offset >= bootBlockAlias) {
        if (write) Unsupported("boot block", offset, value, true);
        return answer(0xff);
    }
    // The control pair reaches every floor and is all that takes writes in reset mode.
    if (write && even == control) {
        pendingControl = uint8_t(value);
        return true;
    }
    if (write && even == controlConfirm) {
        ConfirmControl(uint8_t(value));
        return true;
    }
    if (mode == resetMode) return answer(0);
    if (write && even == floorSelect) {
        Register(floorSelect) = value & 3;
        return true;
    }
    if (!FloorPresent()) return answer(0xff);

    if (offset < registerStart) {
        if (!write && command != 0x90 && command != 0x70 && command != 0x71 && column + size <= pageBytes &&
            DieBase() != noPage && Cache()) {
            std::memcpy(bytes, cache.data() + column, size);
            column += size;
            return true;
        }
        for (unsigned i = 0; i < size; ++i)
            if (write) WriteData(bytes[i]);
            else bytes[i] = ReadData();
        return true;
    }
    if (offset >= registerEnd) {
        Unsupported("unknown register", offset, write ? value : 0, write);
        return answer(0);
    }
    if (write) {
        // The registers are 8 bits wide, on the low half of the bus.
        if (offset & 1) Unsupported("high byte of a register", offset, value, true);
        else WriteRegister(offset, value);
        return true;
    }
    value = ReadRegister(even);
    bytes[0] = uint8_t(value >> (offset & 1) * 8);
    if (size == 2) bytes[1] = uint8_t(value >> 8);
    return true;
}
