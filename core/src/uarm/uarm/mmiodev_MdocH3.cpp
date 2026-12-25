#include "mmiodev_MdocH3.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "nand.h"

namespace {
constexpr uint32_t taskStart = 0x0800, dataStart = 0x1000, registerStart = 0x1400, registerEnd = 0x1440;
constexpr uint16_t chipId = 0x4833;
constexpr uint32_t identifyMagic = 0x1f2e3d4c;
constexpr uint8_t statusReady = 0x40, statusData = 0x08, statusError = 0x01, aborted = 0x04;
constexpr unsigned feature = 1, count = 2, head = 6, command = 7;
constexpr uint8_t secondDevice = 0x10;
constexpr uint32_t control = 0x1c;

void Put(uint8_t* at, uint32_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) at[i] = value >> (i * 8);
}
}

void MdocH3::Reset() {
    MdocH3 fresh(storage, firstRow, sectors + firstSector);
    fresh.trace = trace;
    *this = fresh;
}

bool MdocH3::ReadRow(uint32_t row) {
    std::array<uint8_t, rowSize> raw;
    if (!nandReadRawPage(storage, firstRow + row, raw.data())) return false;
    std::copy_n(raw.begin(), sectorBytes, buffer.begin());
    return true;
}

bool MdocH3::WriteRow(uint32_t row) {
    std::array<uint8_t, rowSize> raw;
    raw.fill(0xff);
    std::copy(buffer.begin(), buffer.end(), raw.begin());
    return nandWriteRawPage(storage, firstRow + row, raw.data());
}

void MdocH3::Fail() {
    transfer = none;
    remaining = 0;
    error = aborted;
}

void MdocH3::Fill() {
    if (!ReadRow(sector)) Fail();
}

void MdocH3::Store() {
    if (!WriteRow(sector)) Fail();
}

void MdocH3::Start(uint8_t direction, uint32_t first, uint16_t sectorCount) {
    transfer = direction;
    sector = first;
    position = 0;
    remaining = sectorCount;
}

void MdocH3::Identify() {
    buffer.fill(0);
    if (task[command] == 0xec) {
        Put(&buffer[0], 0x0040, 2);
        Put(&buffer[2 * 49], 0x0200, 2);
        Put(&buffer[2 * 60], sectors, 4);
        return;
    }
    Put(&buffer[0x7c], partitions, 2);
    Put(&buffer[0x80], sectors, 4);
    Put(&buffer[0x84], identifyMagic, 4);
    Put(&buffer[0xa8], sectors / 512, 4);  // in units of 256 KB
}

void MdocH3::Command(uint8_t value) {
    task[command] = value;
    error = 0;
    transfer = none;
    remaining = 0;
    const uint8_t sub = task[feature];
    const uint16_t sectorCount = task[count] ? task[count] : 256;
    const uint32_t lba = task[3] | task[4] << 8 | task[5] << 16 | (task[head] & 15) << 24;
    if (trace) std::fprintf(stderr, "mdoc-h3 cmd=%02x feature=%02x count=%02x lba=%x\n", value, sub, task[count], lba);
    switch (value) {
        case 0x82: case 0x83:           // read and write, the partition is in the feature register
            if (sub >= partitions || lba >= PartitionSectors(sub) || sectorCount > PartitionSectors(sub) - lba) return Fail();
            Start(value == 0x82 ? in : out, PartitionStart(sub) + lba, sectorCount);
            if (transfer == in) Fill();
            return;
        case 0x86: case 0x88:           // sectors about to be written, or free
            return;
        case 0xec:
            Start(in, 0, 1);
            return Identify();
        case 0xfa:
            if (task[count] >= partitions) return Fail();
            if (sub == 0x00 || sub == 0x70) {
                Start(in, partitionAttributes + task[count], 1);
                Fill();
                // The size is the chip's.
                return Put(&buffer[0x10], PartitionSectors(task[count]), 4);
            }
            if (sub == 0x71) return Start(out, partitionAttributes + task[count], 1);
            if (sub == 0x11) return;    // the default partition
            break;
        case 0xfc:
            switch (sub) {
                case 0x00:
                    Start(in, 0, 1);
                    return Identify();
                case 0x70:
                    Start(in, diskAttributes, 1);
                    return Fill();
                case 0x71:
                    return Start(out, diskAttributes, 1);
                case 0x61:
                    powerMode = task[count];
                    return;
                case 0x60:
                    task[count] = powerMode;
                    task[3] = task[4] = task[5] = 0;
                    return;
                case 0x40: case 0x80:   // a parameter and the reset status, both zero
                    task[count] = task[3] = task[4] = task[5] = 0;
                    return;
                case 0x10: case 0x20: case 0x30: case 0x41: case 0x8e: case 0x8f:
                    return;
                default: break;
            }
            break;
        default: break;
    }
    std::fprintf(stderr, "mdoc-h3 unknown command %02x feature %02x\n", value, sub);
    Fail();
}

uint8_t MdocH3::DataIn() {
    if (transfer != in) return 0xff;
    const uint8_t value = buffer[position++];
    if (position == sectorBytes) {
        position = 0;
        ++sector;
        if (--remaining == 0) transfer = none;
        else Fill();
    }
    return value;
}

void MdocH3::DataOut(uint8_t value) {
    if (transfer != out) return;
    buffer[position++] = value;
    if (position < sectorBytes) return;
    position = 0;
    Store();
    if (transfer != out) return;
    ++sector;
    if (--remaining == 0) transfer = none;
}

uint16_t MdocH3::ReadTask(uint32_t offset) const {
    if (task[head] & secondDevice) return 0xff;
    const uint32_t index = offset / 2;
    if (index == command || offset == control)
        return statusReady | (transfer != none ? statusData : 0) | (error ? statusError : 0);
    return index == feature ? error : index < task.size() ? task[index] : 0;
}

void MdocH3::WriteTask(uint32_t offset, uint8_t value) {
    if (offset == control) {
        if (value & 4) {
            const auto kept = registers;
            const auto mode = powerMode;
            Reset();
            registers = kept;
            powerMode = mode;
        }
        return;
    }
    const uint32_t index = offset / 2;
    if (index >= task.size()) return;
    if (index != command) task[index] = value;
    else if (!(task[head] & secondDevice)) Command(value);
}

bool MdocH3::Access(uint32_t offset, uint_fast8_t size, bool write, void* data) {
    auto* bytes = static_cast<uint8_t*>(data);
    if ((size != 1 && size != 2 && size != 4) || (offset & (size - 1))) return false;
    if (offset >= dataStart && offset < registerStart) {
        for (unsigned i = 0; i < size; ++i) {
            if (write) DataOut(bytes[i]);
            else bytes[i] = DataIn();
        }
        return true;
    }
    if (size == 4) return Access(offset, 2, write, bytes) && Access(offset + 2, 2, write, bytes + 2);
    uint16_t value = 0;
    if (write) {
        value = bytes[0] | (size == 2 ? bytes[1] << 8 : 0);
        if (offset & 1) return true;
        if (offset >= taskStart && offset < taskStart + 0x20) WriteTask(offset - taskStart, value);
        else if (offset >= registerStart && offset < registerEnd) registers[(offset - registerStart) / 2] = value;
        return true;
    }
    const uint32_t even = offset & ~1u;
    if (even >= taskStart && even < taskStart + 0x20) {
        value = ReadTask(even - taskStart);
    } else if (even >= registerStart && even < registerEnd) {
        const bool present = !(task[head] & secondDevice);
        if (even == registerStart) value = present ? chipId : 0xffff;
        else if (even == idComplement) value = present ? uint16_t(~chipId) : 0xffff;
        else value = registers[(even - registerStart) / 2];
    }
    bytes[0] = value >> (offset & 1) * 8;
    if (size == 2) bytes[1] = value >> 8;
    return true;
}
