#include "device_emulator_nor.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace {
bool firstUnlockAddress(uint32_t offset) {
    return (offset & 0xffff0) == 0xaaa0 || (offset & 0xfff) == 0xaaa;
}

bool secondUnlockAddress(uint32_t offset) {
    return (offset & 0xffff0) == 0x5550 || (offset & 0xffe) == 0x554;
}
}  // namespace

DeviceEmulatorNor::DeviceEmulatorNor(uint32_t size) : bytes(size, 0xff) {}

bool DeviceEmulatorNor::contains(uint32_t offset, size_t length) const {
    return offset <= bytes.size() && length <= bytes.size() - offset;
}

bool DeviceEmulatorNor::load(uint32_t offset, const uint8_t* data, size_t length) {
    if (!contains(offset, length) || (length && !data)) return false;
    if (length) std::memcpy(bytes.data() + offset, data, length);
    return true;
}

void DeviceEmulatorNor::reset() {
    state = State::array;
}

bool DeviceEmulatorNor::arrayMode() const {
    return state != State::identify && state != State::queryByte && state != State::queryWord &&
           state != State::programFailed;
}

uint8_t DeviceEmulatorNor::cfiByte(uint32_t address) const {
    switch (address) {
        case 0x10: return 'Q';
        case 0x11: return 'R';
        case 0x12: return 'Y';
        case 0x13: return 2;      // AMD/Fujitsu command set.
        case 0x15: return 0x40;   // Primary extended query table.
        case 0x1b: return 0x27;   // Vcc 2.7–3.6 V.
        case 0x1c: return 0x36;
        case 0x1f: return 4;      // Typical word program time, log2 microseconds.
        case 0x21: return 10;     // Typical sector erase time, log2 milliseconds.
        case 0x22: return 13;     // Typical chip erase time, log2 milliseconds.
        case 0x23: return 4;      // Maximum program time multiplier, log2.
        case 0x25: return 4;      // Maximum sector erase time multiplier, log2.
        case 0x26: return 4;      // Maximum chip erase time multiplier, log2.
        case 0x27: {
            unsigned exponent = 0;
            for (uint32_t capacity = size(); capacity > 1; capacity = (capacity + 1) / 2) ++exponent;
            return exponent;
        }
        case 0x28: return 2;      // x8/x16 interface.
        case 0x2c: return size() > largeSector ? 4 : 3;
        case 0x40: return 'P';
        case 0x41: return 'R';
        case 0x42: return 'I';
        case 0x43: return '1';
        case 0x44: return '3';
        case 0x4f: return 2;      // Bottom boot sectors.
    }

    // The exponent rounds up for a 96 MiB image. The region descriptors give its exact size.
    if (address >= 0x2d && address <= 0x3c) {
        const uint32_t largeBlocks = size() / largeSector;
        const uint32_t blocksMinusOne[] = {0, 1, 0, largeBlocks > 1 ? largeBlocks - 2 : 0};
        constexpr uint32_t sectorUnits[] = {0x40, 0x20, 0x80, 0x100};
        const uint32_t region = (address - 0x2d) / 4;
        const uint32_t index = (address - 0x2d) % 4;
        const uint32_t field = index < 2 ? blocksMinusOne[region] : sectorUnits[region];
        return uint8_t(field >> (8 * (index % 2)));
    }
    return 0;
}

bool DeviceEmulatorNor::read(uint32_t offset, unsigned length, void* data) const {
    if (!length || !data || !contains(offset, length)) return false;
    auto* out = static_cast<uint8_t*>(data);
    if (arrayMode()) {
        std::memcpy(out, bytes.data() + offset, length);
        return true;
    }

    constexpr std::array<uint8_t, 6> identification{0x01, 0x00, 0x5b, 0x22, 0x00, 0x00};
    for (unsigned i = 0; i < length; ++i) {
        const uint32_t address = offset + i;
        if (state == State::queryWord) out[i] = (address & 1) ? 0 : cfiByte(address / 2);
        else if (state == State::queryByte) out[i] = cfiByte(address);
        else if (state == State::identify && address < identification.size()) out[i] = identification[address];
        else if (state == State::programFailed && address == failedOffset) out[i] = failedStatus;
        else out[i] = bytes[address];
    }
    return true;
}

void DeviceEmulatorNor::erase(uint32_t start, uint32_t end) {
    std::fill(bytes.begin() + start, bytes.begin() + end, 0xff);
    changedFrom = start;
    changedTo = end;
}

void DeviceEmulatorNor::eraseSector(uint32_t offset) {
    if (offset >= largeSector) {
        const uint32_t start = offset & ~(largeSector - 1);
        erase(start, std::min(start + largeSector, size()));
        return;
    }

    const auto* end = std::upper_bound(std::begin(bootSectorEnds), std::end(bootSectorEnds), offset);
    const uint32_t start = end == std::begin(bootSectorEnds) ? 0 : end[-1];
    erase(start, std::min(*end, size()));
}

bool DeviceEmulatorNor::write(uint32_t offset, unsigned length, const void* data) {
    changedFrom = changedTo = 0;
    if ((length != 1 && length != 2 && length != 4) || !data || !contains(offset, length)) return false;
    const auto* in = static_cast<const uint8_t*>(data);
    const uint8_t command = in[0];

    if (state == State::program) {
        const unsigned count = std::min(length, 2u);
        state = State::array;
        for (unsigned i = 0; i < count; ++i) {
            auto& byte = bytes[offset + i];
            if ((in[i] & byte) != in[i] && state != State::programFailed) {
                state = State::programFailed;
                failedOffset = offset;
                failedStatus = uint8_t(0x20 | ((~in[0]) & 0x80));  // DQ5 failure, inverse DQ7.
            }
            if (byte & ~in[i]) {
                if (changedFrom == changedTo) changedFrom = offset + i;
                changedTo = offset + i + 1;
            }
            byte &= in[i];
        }
        return true;
    }

    if (command == 0xf0) {
        reset();
        return true;
    }

    const bool first = command == 0xaa && firstUnlockAddress(offset);
    const bool second = command == 0x55 && secondUnlockAddress(offset);
    switch (state) {
        case State::array:
            if (command == 0x98 && (offset & 0xfff) == 0xaa) state = State::queryWord;
            else if (command == 0x98 && (offset & 0xfff) == 0x55) state = State::queryByte;
            else if (first) state = State::firstUnlock;
            break;
        case State::firstUnlock:
            state = second ? State::secondUnlock : State::array;
            break;
        case State::secondUnlock:
            reset();
            if (!firstUnlockAddress(offset)) break;
            if (command == 0x90) state = State::identify;
            else if (command == 0xa0) state = State::program;
            else if (command == 0x80) state = State::eraseFirstUnlock;
            break;
        case State::eraseFirstUnlock:
            state = first ? State::eraseSecondUnlock : State::array;
            break;
        case State::eraseSecondUnlock:
            state = second ? State::eraseConfirm : State::array;
            break;
        case State::eraseConfirm:
            reset();
            if (command == 0x30) eraseSector(offset);
            else if (command == 0x10 && firstUnlockAddress(offset)) erase(0, size());
            break;
        default:
            break;
    }
    return true;
}
