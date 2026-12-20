#include "h4350_doc.h"
#include "machine_state_archive.h"

#include <algorithm>
#include <type_traits>

#include "nand.h"
#include "savestate/savestateAll.h"

namespace H4350Doc {
namespace {
constexpr unsigned flashEnable = 0x80;
constexpr unsigned writeProtect = 0x40;
constexpr unsigned eccEnable = 0x08;
constexpr unsigned eccWrite = 0x20;
constexpr unsigned eccError = 0x80;

// Translate the Millennium Plus serial stream to data followed by spare in the session NAND.
unsigned pageOffset(unsigned column) {
    if (column < 512) return column;
    if (column < 520) return 1024 + column - 512;
    if (column < 522) return 1046 + column - 520;
    if (column < 1034) return 512 + column - 522;
    if (column < 1040) return 1040 + column - 1034;
    if (column < 1048) return 1032 + column - 1040;
    return column;
}

bool dataPort(unsigned offset) {
    return (offset >= 0x800 && offset < 0x1000) || offset == 0x1028 || offset == 0x1029 ||
           offset == 0x102c || offset == 0x102d;
}
}

NAND* InitNand(uint8_t* raw, size_t size, const MemoryBuffer* pageBuffer, Reschedule reschedule, Geometry geometry) {
    const bool dualFloor = geometry != Geometry::h4350;
    const NandSpecs specs{pageBytes, dualFloor ? clieUnits : units, 5, 0, 2, {0x98, 0x73}};
    return nandInit(raw, pageBuffer, reschedule, size, &specs, nullptr, nullptr);
}

bool UpgradeClieImage(NAND* nand) {
    if (nandRawBytes(nand) != clieRawBytes || nandPageBytes(nand) != pageBytes) return false;
    const auto expectedHeader = ClieMediaHeader();
    using Page = std::array<uint8_t, pageBytes>;
    constexpr unsigned devices = clieUnits / units;
    std::array<Page, devices> bbt{};
    std::array<bool, devices> missing{};
    for (unsigned device = 0; device < devices; ++device) {
        const unsigned firstPage = device * units * pagesPerUnit;
        Page header{};
        if (!nandReadRawPage(nand, firstPage + mediaUnit * pagesPerUnit, header.data()) ||
            !nandReadRawPage(nand, firstPage + earlyBbtPage, bbt[device].data())) return false;
        if (!std::equal(expectedHeader.begin(), expectedHeader.end(), header.begin())) return true;
        const auto erased = [](uint8_t byte) { return byte == 0xff; };
        missing[device] = std::all_of(bbt[device].begin(), bbt[device].begin() + sectorBytes, erased) &&
                          std::all_of(bbt[device].begin() + 2 * sectorBytes,
                                      bbt[device].begin() + 2 * sectorBytes + 8, erased);
    }
    for (unsigned device = 0; device < devices; ++device) {
        if (!missing[device]) continue;
        auto& page = bbt[device];
        WriteSectorEcc(page.data(), page.data() + 2 * sectorBytes);
        if (!nandProgramRawPage(nand, device * units * pagesPerUnit + earlyBbtPage, page.data())) return false;
    }
    return true;
}

Controller::Controller(NAND* flash, Geometry geometry) : flash(flash), geometry(geometry) {
    Reset();
}

void Controller::Reset() {
    Page firstPage;
    ipl.fill(0xff);
    if (nandReadRawPage(flash, 0, firstPage.data()))
        std::copy_n(firstPage.begin(), ipl.size(), ipl.begin());
    page.fill(0xff);
    address.fill(0);
    addressBytes = row = column = area = lastReadPrime = eccBytes = wakeReads = 0;
    command = 0xff;
    control = pendingControl = confirmation = flashControl = flashSelect = idSelect = alias = 0;
    configuration = eccControl = 0;
    eccInput.fill(0);
    ecc.fill(0);
    toggle = failed = pageStarted = false;
}

template <typename H> void Controller::State(H& helper) {
    constexpr bool packed = !std::is_same_v<H, StateReader> && !std::is_same_v<H, StateWriter>;
    helper.DoBuffer(ipl.data(), ipl.size()).DoBuffer(page.data(), page.size())
        .DoBuffer(address.data(), address.size())
        .Do32(addressBytes).Do32(row).Do32(column).Do32(area).Do32(lastReadPrime).Do32(wakeReads);
    if constexpr (packed) {
        helper.Do(typename H::Pack8() << command << control << pendingControl << confirmation)
            .Do(typename H::Pack8() << flashControl << flashSelect << idSelect << configuration)
            .Do(typename H::Pack8() << alias << eccControl);
    } else {
        helper.Do8(command).Do8(control).Do8(pendingControl).Do8(confirmation)
            .Do8(flashControl).Do8(flashSelect).Do8(idSelect).Do8(configuration).Do8(alias).Do8(eccControl);
    }
    helper.Do32(eccBytes).DoBuffer(eccInput.data(), eccInput.size()).DoBuffer(ecc.data(), ecc.size());
    if constexpr (packed) helper.Do(typename H::BoolPack() << toggle << failed << pageStarted);
    else helper.DoBool(toggle).DoBool(failed).DoBool(pageStarted);
}

unsigned Controller::pageCount() const {
    return (geometry != Geometry::h4350 ? clieUnits : units) * pagesPerUnit;
}

bool Controller::devicePresent() const {
    return idSelect < (geometry != Geometry::h4350 ? 2u : 1u);
}

unsigned Controller::selectedPage(unsigned localPage) const {
    constexpr unsigned pagesPerDevice = units * pagesPerUnit;
    if (localPage >= pagesPerDevice || !devicePresent()) return pageCount();
    return idSelect * pagesPerDevice + localPage;
}

bool Controller::StateValid() const {
    const unsigned maxColumn = pageStarted ? page.size() : area + 2 * UINT8_MAX;
    return addressBytes <= address.size() && column <= maxColumn && eccBytes <= eccInput.size() &&
           (!pageStarted || row < pageCount()) && lastReadPrime <= 2 && wakeReads <= 4 &&
           (area == 0 || area == 512 || area == 1024);
}

template void Controller::State(StateReader&);
template void Controller::State(StateWriter&);
template void Controller::State(SaveChunkHelper<Chunk>&);
template void Controller::State(SaveChunkHelper<ChunkProbe>&);
template void Controller::State(LoadChunkHelper<Chunk>&);

bool Controller::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer) {
    auto& device = *static_cast<Controller*>(context);
    auto* bytes = static_cast<uint8_t*>(buffer);
    const unsigned offset = address & (windowBytes - 1);
    if (!size || offset + size > windowBytes) return false;
    if (device.wakeReads) {
        if (!write) {
            std::fill_n(bytes, size, 0xff);
            // A 16-bit read at 0x1ffe selects the wake address in its high byte.
            if (offset + size == windowBytes) --device.wakeReads;
        }
        return true;
    }
    if (offset + size <= 0x800 || offset >= 0x1800) {
        if (!write)
            for (unsigned i = 0; i < size; ++i) bytes[i] = device.ipl[(offset + i) & (iplBytes - 1)];
        return true;
    }
    if (size != 1 && size != 2 && size != 4) return false;
    if ((device.control & 3) == 1 && dataPort(offset)) {
        device.pendingControl = 0;
        // The 16-bit last-data port has two priming cycles when it starts a page read.
        if (!write && offset >= 0x102c && offset < 0x102e && !device.pageStarted &&
            device.addressBytes == 3 && device.lastReadPrime < 2 &&
            (device.command == 0 || device.command == 1 || device.command == 0x50)) {
            ++device.lastReadPrime;
            std::fill_n(bytes, size, 0xff);
            return true;
        }
        for (unsigned i = 0; i < size; ++i) {
            if (write) device.WriteData(bytes[i]);
            else bytes[i] = device.ReadData();
        }
        return true;
    }
    if (write) {
        device.WriteRegister(offset, bytes[0]);
    } else {
        bytes[0] = device.ReadRegister(offset);
        // A word access to an 8-bit register only drives the low byte. The ECC signature
        // is a packed array, so its following byte lanes are also available to wider reads.
        for (unsigned i = 1; i < size; ++i)
            bytes[i] = offset >= 0x1040 && offset + i < 0x1046
                           ? device.ReadRegister(offset + i) : 0;
    }
    return true;
}

bool Controller::AccessClie(void* context, uint32_t offset, uint_fast8_t size, bool write, void* buffer) {
    if (!size || offset >= windowBytes || size > windowBytes - offset) return false;
    if (offset >= 0x1000 || !context) {
        // The DAL tries a separate DiskOnChip 2000 MTD at +0x1000.
        if (!write) std::fill_n(static_cast<uint8_t*>(buffer), size, 0xff);
        return true;
    }
    if ((offset & 0x7ff) + size > 0x800) return false;
    offset &= 0x7ff;
    if (offset >= 0x400 && offset < 0x480) {
        if (size > 0x480 - offset) return false;
        return Access(context, offset + 0xc00, size, write, buffer);
    }
    if (offset >= 0x7fc) return Access(context, offset + 0x1800, size, write, buffer);
    if (offset < 0x400 && size <= 0x400 - offset) return Access(context, offset, size, write, buffer);
    if (offset < 0x400) return false;
    if (!write) std::fill_n(static_cast<uint8_t*>(buffer), size, 0xff);
    return true;
}

void Controller::WriteRegister(unsigned offset, uint8_t value) {
    if (offset == 0x1006) {
        pendingControl = value;
        return;
    }
    if (offset == 0x1076) {
        if (value == uint8_t(~pendingControl) && (pendingControl & 4)) {
            const unsigned mode = pendingControl & 3;
            if (mode == 2) {
                // Four reads at 0x1fff wake the chip, with all registers preserved.
                if ((control & 3) == 1) wakeReads = 4;
            } else if (mode < 2) {
                if ((control & 3) != mode) {
                    Command(0xff);
                    flashSelect = 0;
                }
                control = pendingControl & 7;
                confirmation = value;
            }
        }
        pendingControl = 0;
        return;
    }
    pendingControl = 0;
    if ((control & 3) != 1) return;

    switch (offset) {
        case 0x1004: alias = value; break;
        case 0x1008: idSelect = value & 3; break;
        case 0x100a: configuration = value & 0x30; break;
        case 0x1020: flashControl = value & 0x3f; break;
        case 0x1022: flashSelect = value; break;
        case 0x1024:
            if (devicePresent() && (flashSelect & flashEnable)) Command(value);
            break;
        case 0x1026:
            if (devicePresent() && (flashSelect & flashEnable) && addressBytes < address.size())
                address[addressBytes++] = value;
            break;
        case 0x1046:
            eccControl = value & 0x2b;
            eccBytes = 0;
            ecc.fill(0);
            break;
    }
}

uint8_t Controller::ReadRegister(unsigned offset) {
    pendingControl = 0;
    if ((control & 3) != 1) return 0;
    if (offset >= 0x1040 && offset < 0x1046) return ecc[offset - 0x1040];

    switch (offset) {
        case 0x1000: return devicePresent() ? 0x40 : 0xff;
        case 0x1004: return alias;
        case 0x1006: return control;
        case 0x1008: return idSelect;
        case 0x100a: return 0x86 | configuration;  // The two 16 MiB banks are interleaved.
        case 0x1020: return 0xc0 | flashControl;
        case 0x1022: return flashSelect;
        case 0x1046:
            toggle = !toggle;
            // An erased sector's syndrome is nonzero. The driver checks the signature.
            return eccControl | (toggle ? 4 : 0) |
                   (!(eccControl & eccWrite) && eccBytes == eccInput.size() &&
                            std::any_of(ecc.begin(), ecc.end(), [](uint8_t value) { return value; })
                        ? eccError : 0);
        case 0x1076: return confirmation;
        case 0x1078: return 0;  // The h4350 IPL checks bit 7 before trying the read pipe.
        default: return 0;
    }
}

void Controller::Command(uint8_t value) {
    switch (value) {
        case 0x30:  // Read confirmation leaves the latched address in place.
            return;
        case 0x10:
            failed = command != 0x80 || !pageStarted || (flashSelect & writeProtect) ||
                     !nandProgramRawPage(flash, row, page.data());
            break;
        case 0xd0: {
            const unsigned erasePage = selectedPage(address[0] | (unsigned(address[1]) << 8));
            failed = command != 0x60 || addressBytes != 2 || (flashSelect & writeProtect) ||
                     !nandEraseRawBlock(flash, erasePage);
            break;
        }
        case 0x00: area = 0; break;
        case 0x01: area = 512; break;
        case 0x50: area = 1024; break;
        case 0xff:
            area = 0;
            failed = false;
            break;
    }

    command = value;
    addressBytes = column = lastReadPrime = 0;
    pageStarted = false;
}

void Controller::StartPage(bool program) {
    column = area + 2 * unsigned(address[0]);
    row = selectedPage(address[1] | (unsigned(address[2]) << 8));
    page.fill(0xff);
    pageStarted = row < pageCount() && column < page.size() &&
                  (program || nandReadRawPage(flash, row, page.data()));
}

void Controller::FeedEcc(uint8_t value, bool write) {
    if (!(eccControl & eccEnable) || write != bool(eccControl & eccWrite) ||
        eccBytes >= eccInput.size())
        return;
    eccInput[eccBytes++] = value;
    if (write && eccBytes == sectorBytes) {
        ecc = EncodeEcc(eccInput.data());
    } else if (!write && eccBytes == eccInput.size()) {
        ecc = ReadSyndrome(eccInput.data(), eccInput.data() + sectorBytes);
    }
}

uint8_t Controller::ReadData() {
    if (!devicePresent() || !(flashSelect & flashEnable)) return 0xff;
    if (command == 0x70)
        return 0x40 | ((flashSelect & writeProtect) ? 0 : 0x80) | (failed ? 1 : 0);
    if (command == 0x90 && addressBytes == 1) {
        constexpr uint8_t id[]{0x98, 0x98, 0x73, 0x73};
        return address[0] == 0 && column < sizeof(id) ? id[column++] : 0xff;
    }
    if ((command != 0 && command != 1 && command != 0x50) || addressBytes != 3) return 0xff;
    if (!pageStarted) StartPage(false);
    if (!pageStarted || column >= page.size()) return 0xff;
    const uint8_t value = page[pageOffset(column++)];
    FeedEcc(value, false);
    return value;
}

void Controller::WriteData(uint8_t value) {
    if (!devicePresent() || !(flashSelect & flashEnable) || command != 0x80 || addressBytes != 3)
        return;
    if (!pageStarted) StartPage(true);
    if (!pageStarted || column >= page.size()) return;
    page[pageOffset(column++)] = value;
    FeedEcc(value, true);
}
}
