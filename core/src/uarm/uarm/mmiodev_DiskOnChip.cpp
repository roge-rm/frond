#include "mmiodev_DiskOnChip.h"

#include <algorithm>
#include <cstdio>
#include "nand.h"

namespace {
constexpr uint32_t dataStart = 0x0800;
constexpr uint32_t registerStart = 0x1000;
constexpr uint16_t chipId = 0x0200;
constexpr uint8_t ready = 1;
constexpr uint16_t fullPageBchRead = 0x8a0f;
constexpr uint8_t pageWritten = 0x20;
constexpr uint8_t bchSyndromeError = 0x80;
// BCH(14, 4), polynomial 0x4443, over 520 erased bytes and seven erased
// parity bytes. Each byte uses the chip's least-significant-bit-first order.
constexpr std::array<uint16_t, 4> erasedBchSyndrome{0x72cf, 0x1bfc, 0xc7a9, 0x00b9};
}

DiskOnChip::DiskOnChip(NAND* storage)
    : DiskOnChip(storage, storage ? nandRawBytes(storage) / imageSize : 0) {}

DiskOnChip::DiskOnChip(NAND* storage, unsigned floors)
    : storage(storage), floorCount(storage && nandPageBytes(storage) == rowSize &&
                                   floors <= 8 && floors <= nandRawBytes(storage) / imageSize
                                       ? floors
                                       : 0) {}

void DiskOnChip::Reset() {
    const bool tracing = trace;
    *this = DiskOnChip(storage, floorCount);
    trace = tracing;
}

uint8_t DiskOnChip::ReadByte(uint32_t row, size_t offset) {
    // Reliable mode interleaves reads from the even and odd copies.
    const auto rawRow = RawRow(row);
    const unsigned slot = row & 1;
    if (cachedRows[slot] != rawRow) {
        if (!nandReadRawPage(storage, rawRow, cachedPages[slot].data())) {
            failed = true;
            return 0xff;
        }
        cachedRows[slot] = rawRow;
    }
    return cachedPages[slot][offset];
}

bool DiskOnChip::Command(uint8_t value) {
    const auto previous = command;
    command = value;
    switch (value) {
        case 0xff:
            target = 0;
            upperWindow = reliable = failed = programming = false;
            addressCount = 0;
            cachedRead = false;
            return true;
        case 0xb3:
            cachedRead = registers[(0x1032 - registerStart) / 2] == 0x0c;
            return cachedRead;
        case 0x00:
        case 0x50:
            target = 0;
            upperWindow = value == 0x50;
            return true;
        case 0x05:
            return true;
        case 0x60:
            if (previous == 0x60 && addressCount == 3) target = 1;
            addressCount = 0;
            return true;
        case 0x22:
            reliable = true;
            return true;
        case 0xa2:
            reliable = false;
            return true;
        case 0x80:
            addressCount = 0;
            if (!programming) {
                target = 0;
                pending.fill(0xff);
                programming = true;
            }
            return true;
        case 0x10:
            FinishProgram();
            return true;
        case 0x11:
            target = 1;
            return true;
        case 0xd0: {
            const auto first = rows[0] / rowsPerBlockPair * rowsPerBlockPair;
            failed = !FloorPresent() || first >= rowCount;
            if (!failed) {
                std::array<uint8_t, rowSize> erased;
                erased.fill(0xff);
                for (uint32_t row = first; row < first + rowsPerBlockPair; ++row)
                    if (!nandWriteRawPage(storage, RawRow(row), erased.data())) {
                        failed = true;
                        break;
                    }
                InvalidateReads();
            }
            return true;
        }
        case 0x30:
        case 0x3c:
        case 0x70:
        case 0x71:
        case 0x90:
            return true;
        case 0xe0:
            if (trace) std::fprintf(stderr, "doc floor=%u rows=%05x,%05x column=%03x reliable=%u upper=%u\n",
                                    floor, rows[0], rows[1], column, reliable, upperWindow);
            return true;
        default:
            return false;
    }
}

void DiskOnChip::SetAddress(uint8_t value) {
    if (command == 0x05) {
        column = value * 4;
        return;
    }
    const unsigned rowStart = command == 0x80;
    if (addressCount < rowStart) {
        column = value * 4;
        ++addressCount;
        return;
    }
    const unsigned index = addressCount - rowStart;
    if (index >= address.size()) return;
    address[index] = value;
    ++addressCount;
    if (index + 1 == address.size()) {
        rows[target] = uint32_t(address[0]) | (uint32_t(address[1]) << 8) |
                       (uint32_t(address[2]) << 16);
        if (command == 0x60 && !target) rows[1] = rows[0] ^ 0x40;
    }
}

uint8_t DiskOnChip::ReadData() {
    if (command == 0x70 || command == 0x71) return failed ? 1 : 0;
    if (!FloorPresent() || command == 0x90) return 0xff;
    // Command 0x50 selects columns 1024 and above. The tail of plane 1's
    // data and spare bytes precedes the two planes' eight wear bytes here.
    const size_t position = column + (upperWindow ? 2 * pageSize : 0);
    if (position <= 2 * rowSize + 7) ++column;
    if (position >= 2 * rowSize)
        return position == 2 * rowSize || position == 2 * rowSize + 2 ? 0xaa : 0xff;
    const auto row = rows[position / rowSize];
    const auto byte = position % rowSize;
    if (row >= rowCount) return 0xff;
    if (reliable) return ReadByte(row & ~1u, byte) & ReadByte(row | 1u, byte);
    return ReadByte(row, byte);
}

void DiskOnChip::WriteData(uint8_t value) {
    if (programming && column < pending.size()) pending[column++] = value;
}

void DiskOnChip::FinishProgram() {
    if (!programming) return;
    programming = false;
    failed = !FloorPresent() || rows[0] >= rowCount || (target && rows[1] >= rowCount);
    if (failed) return;
    InvalidateReads();
    std::array<uint8_t, rowSize> dest;
    const unsigned copies = reliable ? 2 : 1;
    for (unsigned plane = 0; plane <= target; ++plane) {
        auto row = rows[plane] & ~uint32_t(reliable);
        for (unsigned copy = 0; copy < copies; ++copy, ++row) {
            if (!nandReadRawPage(storage, RawRow(row), dest.data())) {
                failed = true;
                return;
            }
            const auto source = pending.begin() + plane * rowSize;
            for (size_t i = 0; i < rowSize; ++i) dest[i] &= source[i];
            if (!nandWriteRawPage(storage, RawRow(row), dest.data())) {
                failed = true;
                return;
            }
        }
    }
}

bool DiskOnChip::PageProgrammed(uint32_t row) const {
    const unsigned copies = reliable ? 2 : 1;
    row &= ~uint32_t(reliable);
    for (unsigned copy = 0; copy < copies; ++copy, ++row) {
        std::array<uint8_t, rowSize> page;
        if (!nandReadRawPage(storage, RawRow(row), page.data())) return false;
        if (std::any_of(page.begin(), page.end(), [](uint8_t b) { return b != 0xff; })) return true;
    }
    return false;
}

uint16_t DiskOnChip::ReadRegister(uint32_t offset) const {
    switch (offset) {
        case 0x1000: return FloorPresent() ? chipId : 0xffff;
        case 0x100e: return 0x80 | (floorCount ? (floorCount - 1) << 4 : 0);  // 16-bit bus
        case 0x1074: return FloorPresent() ? uint16_t(~chipId) : 0xffff;
        case 0x1038: return (registers[(offset - registerStart) / 2] & 0x18) | ready;
        case 0x1042:
        case 0x1046:
        case 0x1048: case 0x104a: case 0x104c: case 0x104e: {
            const auto row = rows[column + (upperWindow ? 2 * pageSize : 0) > rowSize];
            if (!FloorPresent() || row >= rowCount) return 0;
            const auto eccConfig = registers[(0x1040 - registerStart) / 2];
            const bool programmed = PageProgrammed(row);
            const bool erasedBch = !programmed && (eccConfig & 0x8fff) == fullPageBchRead;
            if (offset == 0x1042) return programmed ? pageWritten : (erasedBch ? bchSyndromeError : 0);
            if (offset == 0x1046) return programmed ? 0 : 0xff;
            if (erasedBch) return erasedBchSyndrome[(offset - 0x1048) / 2];
            return registers[(offset - registerStart) / 2];
        }
        case 0x107c: return 0x80;
        default: return registers[(offset - registerStart) / 2];
    }
}

bool DiskOnChip::WriteRegister(uint32_t offset, uint16_t value) {
    switch (offset) {
        case 0x101a: {
            // Cached reads return the next plane pair when the data port is selected again.
            const auto ecc = registers[(0x1040 - registerStart) / 2];
            if (cachedRead && command == 0xe0 && value == dataStart &&
                (ecc == 0x9a0f || ecc == 0x820f) && column == 2 * rowSize) {
                rows[0] += reliable ? 2 : 1;
                rows[1] += reliable ? 2 : 1;
                column = 0;
            }
            break;
        }
        case 0x100a: floor = value; break;
        case 0x1032: if (value == 0x12 || value == 0x27) target = 0; break;
        case 0x1034: return Command(value);
        case 0x1072: {
            const uint8_t mode = registers[(0x100c - registerStart) / 2];
            // The mode write takes effect after its complement reaches the confirm register.
            if (uint8_t(value) == uint8_t(~mode) && (mode & 7) == 4) {
                registers.fill(0);
                floor = 0;
                Command(0xff);
            }
            break;
        }
        case 0x1036: SetAddress(value); return true;
        default: break;
    }
    registers[(offset - registerStart) / 2] = value;
    return true;
}

bool DiskOnChip::Access(uint32_t offset, uint_fast8_t size, bool write, void* data) {
    if (size != 1 && size != 2 && size != 4) return false;
    auto* bytes = static_cast<uint8_t*>(data);
    if (offset >= dataStart && offset < registerStart) {
        // The data-address selector can restrict a 16-bit bus beat to its low byte.
        const bool oneByte = registers[(0x101a - registerStart) / 2] & 0x4000;
        for (unsigned i = 0; i < size; ++i) {
            if (oneByte && (i & 1)) {
                if (!write) bytes[i] = 0;
            } else if (write) {
                WriteData(bytes[i]);
            } else {
                bytes[i] = ReadData();
            }
        }
        return true;
    }
    if (size > 2 || offset < registerStart || offset + size > 0x1080 ||
        (size == 2 && (offset & 1))) return false;
    const auto even = offset & ~uint32_t(1);
    if (write) {
        uint16_t value = bytes[0];
        if (size == 2) value |= uint16_t(bytes[1]) << 8;
        else if (offset & 1) value = (ReadRegister(even) & 0xff) | (value << 8);
        return WriteRegister(even, value);
    }
    const auto value = ReadRegister(even);
    bytes[0] = value >> ((offset & 1) * 8);
    if (size == 2) bytes[1] = value >> 8;
    return true;
}

bool DiskOnChip::AccessVz90(uint32_t offset, uint_fast8_t size, bool write, void* data) {
    constexpr uint32_t vz90Registers = 0x600;
    constexpr uint32_t vz90Data = 0x63c;
    if (offset == vz90Data)
        return Access(dataStart, size, write, data);
    if (offset >= vz90Registers && offset < vz90Registers + 0x80)
        return Access(registerStart + offset - vz90Registers, size, write, data);
    if (offset >= vz90Registers || (size != 1 && size != 2 && size != 4) ||
        size > vz90Registers - offset)
        return false;
    if (!write) std::fill_n(static_cast<uint8_t*>(data), size, 0xff);
    return true;
}
