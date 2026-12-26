#include "mmiodev_DiskOnChipG4.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "nand.h"

namespace {
constexpr uint32_t dataStart = 0x0800;
constexpr uint32_t registerStart = 0x1000, registerEnd = 0x1080;
constexpr uint16_t chipId = 0x0400;
constexpr uint16_t readEcc = 0x8000, checkEcc = 0x3000;  // ECC control: direction, codes in use
constexpr uint8_t pageWritten = 0x20, bchError = 0x80;
// What the BCH engine gives for a sector of 0xff, the same as on the G3.
constexpr std::array<uint16_t, 4> erasedSyndrome{0x72cf, 0x1bfc, 0xc7a9, 0x00b9};
}

void DiskOnChipG4::Reset() {
    DiskOnChipG4 fresh(storage);
    fresh.bootBlock = bootBlock;
    fresh.trace = trace;
    *this = fresh;
}

const uint8_t* DiskOnChipG4::Row(uint32_t row) {
    if (cachedRow != row) {
        if (row >= rowCount || !nandReadRawPage(storage, row, cache.data())) {
            cache.fill(0xff);
            cachedRow = UINT32_MAX;
            return cache.data();
        }
        cachedRow = row;
    }
    return cache.data();
}

bool DiskOnChipG4::SectorProgrammed() {
    // The column is already past the bytes the driver read.
    const unsigned sector = column ? (column - 1) / rowSize : 0;
    const auto* row = Row(page * rowsPerPage + sector);
    return std::any_of(row, row + rowSize, [](uint8_t value) { return value != 0xff; });
}

uint16_t DiskOnChipG4::NextWord() {
    if (command == 0x70) return failed ? 1 : 0;
    // A read in the middle of writing a page can come after an odd byte.
    const unsigned even = column & ~1u;
    if (even >= pageBytes) return 0xffff;
    const auto* row = Row(page * rowsPerPage + even / rowSize) + even % rowSize;
    column = even + 2;
    return row[0] | row[1] << 8;
}

uint16_t DiskOnChipG4::DataPort() {
    // Reads run one word behind the flash.
    const auto value = latch;
    latch = NextWord();
    return value;
}

void DiskOnChipG4::Append(uint8_t value) {
    if (programming && column < pageBytes) pending[column++] = value;
}

void DiskOnChipG4::StopProgramming() {
    if (programming) column &= ~1u;  // reads are by the word
    programming = false;
}

void DiskOnChipG4::Program() {
    if (!programming) return;
    StopProgramming();
    failed = page >= rowCount / rowsPerPage;
    std::array<uint8_t, rowSize> row;
    for (unsigned sector = 0; sector < rowsPerPage && !failed; ++sector) {
        const auto* source = pending.data() + sector * rowSize;
        if (std::all_of(source, source + rowSize, [](uint8_t value) { return value == 0xff; })) continue;
        const uint32_t index = page * rowsPerPage + sector;
        failed = !nandReadRawPage(storage, index, row.data());
        for (size_t i = 0; i < rowSize; ++i) row[i] &= source[i];
        failed = failed || !nandWriteRawPage(storage, index, row.data());
    }
    InvalidateReads();
}

void DiskOnChipG4::Erase() {
    const uint32_t block = (address[0] | address[1] << 8) / pagesPerBlock;
    failed = block >= blockCount;
    std::array<uint8_t, rowSize> erased;
    erased.fill(0xff);
    for (unsigned row = 0; row < rowsPerBlock && !failed; ++row)
        failed = !nandWriteRawPage(storage, block * rowsPerBlock + row, erased.data());
    InvalidateReads();
}

bool DiskOnChipG4::Command(uint8_t value) {
    command = value;
    switch (value) {
        case 0xff:
            StopProgramming();
            reliable = failed = false;
            addressCount = 0;
            return true;
        case 0xa3: case 0xa4:
            reliable = true;
            return true;
        case 0x22:
            return true;
        case 0x00: case 0x05: case 0x60: case 0x85:
            addressCount = 0;
            return true;
        case 0x80:
            addressCount = 0;
            pending.fill(0xff);
            programming = true;
            return true;
        case 0x30:
            nextPage = page;
            return true;
        case 0x31: case 0x3f:
            page = nextPage;
            nextPage += reliable ? 2 : 1;
            return true;
        case 0x10: case 0x15:
            Program();
            return true;
        case 0xd0:
            Erase();
            return true;
        case 0x70: case 0xe0:
            return true;
        default:
            return false;
    }
}

void DiskOnChipG4::AddressByte(uint8_t value) {
    if (addressCount >= address.size()) return;
    address[addressCount++] = value;
    if (command == 0x60) return;
    // Columns count 16-bit words.
    if (addressCount == 2) column = std::min<unsigned>(2 * (address[0] | address[1] << 8), pageBytes);
    if (addressCount == 4) page = address[2] | address[3] << 8;
}

uint16_t DiskOnChipG4::ReadRegister(uint32_t offset) {
    const auto stored = registers[(offset - registerStart) / 2];
    const auto ecc = registers[(0x1040 - registerStart) / 2];
    const bool floorPresent = !(registers[(0x100a - registerStart) / 2] & 3);
    switch (offset) {
        // One floor: the others leave the bus high.
        case 0x1000: return floorPresent ? chipId : 0xffff;
        case 0x1074: return floorPresent ? uint16_t(~chipId) : 0xffff;
        case 0x100e: return 0x80;                  // one chip on a 16-bit bus
        case 0x1038: return (stored & 0x58) | 1;   // always ready
        case 0x1042:
            if (!(ecc & readEcc)) return 0;
            if (SectorProgrammed()) return pageWritten;
            return ecc & checkEcc ? bchError : 0;
        case 0x1046: return (ecc & readEcc) && !SectorProgrammed() ? 0xff : 0;
        case 0x1048: case 0x104a: case 0x104c: case 0x104e:
            return (ecc & readEcc) && !SectorProgrammed() ? erasedSyndrome[(offset - 0x1048) / 2] : 0;
        case 0x106c: case 0x106e: return 0x80;     // the protection key is accepted
        case 0x107c: return stored | 0x80;         // out of deep power-down
        default: return stored;
    }
}

void DiskOnChipG4::WriteRegister(uint32_t offset, uint16_t value) {
    registers[(offset - registerStart) / 2] = value;
    if (offset == 0x1036) {
        AddressByte(value);
    } else if (offset == 0x1034) {
        const bool known = Command(value);
        if (trace || !known)
            std::fprintf(stderr, "doc-g4 seq=%02x cmd=%02x page=%04x column=%03x%s\n",
                         registers[(0x1032 - registerStart) / 2] & 0xff, value & 0xff, page, column,
                         known ? "" : " unknown");
    } else if (offset == 0x1072) {
        // The mode takes effect once its complement is in the confirm register.
        const uint8_t mode = registers[(0x100c - registerStart) / 2];
        if (uint8_t(value) == uint8_t(~mode) && (mode & 7) == 4) {
            registers.fill(0);
            Command(0xff);
        }
    }
}

bool DiskOnChipG4::Access(uint32_t offset, uint_fast8_t size, bool write, void* data) {
    auto* bytes = static_cast<uint8_t*>(data);
    if ((size != 1 && size != 2 && size != 4) || (offset & (size - 1))) return false;
    if (offset >= dataStart && offset < registerStart) {
        if (write) {
            for (unsigned i = 0; i < size; ++i) Append(bytes[i]);
        } else {
            for (unsigned i = 0; i < size; i += 2) {
                const auto value = DataPort();
                bytes[i] = value;
                if (size > 1) bytes[i + 1] = value >> 8;
            }
        }
        return true;
    }
    if (offset < registerStart || offset >= registerEnd) {
        if (trace) std::fprintf(stderr, "doc-g4 %s offset=%04x\n", write ? "write" : "read", offset);
        if (write) return true;
        if (offset < bootBytes) std::memcpy(data, bootBlock.data() + offset, size);
        else std::memset(data, 0, size);
        return true;
    }
    if (size == 4) return Access(offset, 2, write, bytes) && Access(offset + 2, 2, write, bytes + 2);
    const auto even = offset & ~1u;
    if (even == 0x103c || even == 0x1050 || even == 0x1052) {
        if (write) {
            // 0x1052 takes one byte for each write, whatever its size.
            for (unsigned i = 0; i < (even == 0x1052 ? 1u : size); ++i) Append(bytes[i]);
            return true;
        }
        // 0x103c is a second data port, the other two give the last word without fetching more.
        const auto value = even == 0x103c ? DataPort() : latch;
        bytes[0] = value >> (offset & 1) * 8;
        if (size == 2) bytes[1] = value >> 8;
        return true;
    }
    if (write) {
        uint16_t value = bytes[0];
        if (size == 2) value |= bytes[1] << 8;
        else if (offset & 1) value = (registers[(even - registerStart) / 2] & 0xff) | value << 8;
        WriteRegister(even, value);
        return true;
    }
    latch = ReadRegister(even);
    bytes[0] = latch >> (offset & 1) * 8;
    if (size == 2) bytes[1] = latch >> 8;
    return true;
}
