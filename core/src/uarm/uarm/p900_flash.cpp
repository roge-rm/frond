#include "p900_flash.h"

#include <algorithm>
#include <cstring>
#include <utility>

P900Flash::P900Flash(std::vector<uint8_t> bytes, Geometry geometry)
    : bytes(std::move(bytes)), geometry(geometry) {}

bool P900Flash::validBuffer(uint32_t address, unsigned count) const {
    return !(address & 3) && count && !(count & 1) &&
           address < bytes.size() && count <= bytes.size() - address &&
           count <= buffer.size() - address % buffer.size();
}

bool P900Flash::bufferAccess(uint32_t offset, unsigned size, const void* data) {
    if (bufferUsed < bufferCount) {
        if (offset != bufferAddress + bufferUsed || (size != 2 && size != 4) ||
            size > unsigned(bufferCount - bufferUsed)) return false;
        std::memcpy(buffer.data() + bufferUsed, data, size);
        bufferUsed += uint8_t(size);
        return true;
    }
    uint16_t confirm;
    if (size != sizeof(confirm) || offset != bufferAddress) return false;
    std::memcpy(&confirm, data, sizeof(confirm));
    if (confirm != 0xd0) return false;
    for (unsigned i = 0; i < bufferCount; ++i) bytes[bufferAddress + i] &= buffer[i];
    mode = Mode::status;
    return true;
}

bool P900Flash::access(uint32_t offset, unsigned size, bool write, void* data, Event* event) {
    if (event) *event = Event::none;
    if (offset >= bytes.size() || size > bytes.size() - offset) return false;
    if (!write && mode == Mode::array) {
        std::memcpy(data, bytes.data() + offset, size);
        return true;
    }
    const bool drive = geometry == Geometry::uniformDrive;
    if (write && mode == Mode::buffered) {
        const bool accepted = bufferAccess(offset, size, data);
        if (event && accepted && mode == Mode::status) *event = Event::finishedWrite;
        return accepted;
    }
    const bool byteRead = drive && !write && size == 1;
    const bool pairedCommand = drive && write && size == 4 && !(offset & 3);
    if ((!byteRead && !pairedCommand && size != 2) || (!byteRead && (offset & 1))) return false;
    const uint32_t word = offset >> 1;
    if (pairedCommand) {
        uint32_t pair;
        std::memcpy(&pair, data, sizeof(pair));
        if ((pair & 0xffff) == 0xe8) {
            const unsigned count = ((pair >> 16) + 1) * 2;
            if (!validBuffer(offset, count)) return false;
            bufferAddress = offset;
            bufferCount = uint8_t(count);
            bufferUsed = 0;
            mode = Mode::buffered;
            return true;
        }
        if (pair != 0x00d00060 && pair != 0x00010060) return false;
        mode = Mode::status;
        return true;
    }
    uint16_t value;
    if (!write) {
        value = status;
        if (mode == Mode::id || mode == Mode::query) {
            switch (word & 0xff) {
                case 0: value = 0x89; break;
                case 1: value = 0x8813; break;
                case 5: value = configuration; break;
                case 0x10: value = 'Q'; break;
                case 0x11: value = 'R'; break;
                case 0x12: value = 'Y'; break;
                case 0x27: value = drive ? 25 : 0; break;
                case 0x2a: value = drive ? 5 : 0; break;
                case 0x2c: value = drive ? 1 : 0; break;
                case 0x2d: value = drive ? 255 : 0; break;
                case 0x30: value = drive ? 2 : 0; break;
                default: value = 0; break;
            }
        }
        if (byteRead) *static_cast<uint8_t*>(data) = (offset & 1) ? uint8_t(value >> 8) : uint8_t(value);
        else std::memcpy(data, &value, sizeof(value));
        return true;
    }
    std::memcpy(&value, data, sizeof(value));
    switch (mode) {
        case Mode::program:
            bytes[offset] &= uint8_t(value);
            bytes[offset + 1] &= uint8_t(value >> 8);
            if (event) *event = Event::finishedWrite;
            mode = Mode::status;
            return true;
        case Mode::erase: {
            // The top of each 64 Mbit W18 die has four 32 KiB parameter blocks.
            const uint32_t dieOffset = eraseAddress & 0x7fffff;
            const uint32_t blockSize = !drive && dieOffset >= 0x7e0000 ? 0x8000 : 0x20000;
            const uint32_t start = eraseAddress & ~(blockSize - 1);
            if (value == 0xd0 && (offset & ~(blockSize - 1)) == start &&
                blockSize <= bytes.size() - start) {
                std::fill_n(bytes.begin() + start, blockSize, uint8_t{0xff});
                if (event) *event = Event::finishedWrite;
            } else
                status |= 0x30;
            mode = Mode::status;
            return true;
        }
        case Mode::configure:
            if (value == 3) configuration = uint16_t(word);
            else if (value != 0xd0 && !(drive && (value == 0 || value == 1))) return false;
            mode = Mode::status;
            return true;
        default: break;
    }
    switch (value) {
        case 0xff: mode = Mode::array; break;
        case 0x90: mode = Mode::id; break;
        case 0x98: mode = Mode::query; break;
        case 0x70: mode = Mode::status; break;
        case 0x50:
            status = 0x80;
            mode = Mode::status;
            if (event) *event = Event::clearedStatus;
            break;
        case 0x10:
        case 0x40: mode = Mode::program; break;
        case 0x20: eraseAddress = offset; mode = Mode::erase; break;
        case 0xb8:
            if (!drive) return false;
            [[fallthrough]];
        case 0x60: mode = Mode::configure; break;
        default: return false;
    }
    return true;
}
