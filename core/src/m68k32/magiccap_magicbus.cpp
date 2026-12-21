#include "magiccap_magicbus.h"

#include <algorithm>

namespace MagicCap {
namespace {

constexpr std::array<uint8_t, 4> keyboardId{'A', 'T', 'K', 'B'};

constexpr auto keyboardInfo() {
    std::array<uint8_t, 84> info{};
    info[1] = info.size() - 2;
    for (unsigned i = 0; i < keyboardId.size(); ++i) info[2 + i] = keyboardId[i];
    info[6] = info[7] = info[8] = 1;
    info[9] = 0x80;  // Bus-powered.
    for (unsigned i : {0x0a, 0x12, 0x1a}) {
        // Command, transfer and reply clocks in the peripheral information block.
        info[i + 1] = 1;
        info[i + 2] = 0x86;
        info[i + 3] = 0xa0;
    }
    unsigned checksum = 1;
    for (uint8_t value : info) checksum += value;
    info[info.size() - 2] = checksum >> 8;
    info.back() = checksum;
    return info;
}

constexpr uint16_t scanCode(uint8_t usage) {
    // USB HID keyboard usages, translated to AT set 2.
    constexpr uint16_t keys[]{
        0x1c, 0x32, 0x21, 0x23, 0x24, 0x2b, 0x34, 0x33, // A–H
        0x43, 0x3b, 0x42, 0x4b, 0x3a, 0x31, 0x44, 0x4d, // I–P
        0x15, 0x2d, 0x1b, 0x2c, 0x3c, 0x2a, 0x1d, 0x22, // Q–X
        0x35, 0x1a, 0x16, 0x1e, 0x26, 0x25, 0x2e, 0x36, // Y, Z, 1–6
        0x3d, 0x3e, 0x46, 0x45, 0x5a, 0x76, 0x66, 0x0d, // 7–0, Enter, Esc, Backspace, Tab
        0x29, 0x4e, 0x55, 0x54, 0x5b, 0x5d, 0x61, 0x4c, // Space, - = [ ] \ ISO-# ;
        0x52, 0x0e, 0x41, 0x49, 0x4a, 0x58,             // ' ` , . / Caps Lock
        0x05, 0x06, 0x04, 0x0c, 0x03, 0x0b, 0x83, 0x0a, // F1–F8
        0x01, 0x09, 0x78, 0x07, 0, 0x7e, 0,              // F9–F12, Print, Scroll, Pause
        0xe070, 0xe06c, 0xe07d, 0xe071, 0xe069, 0xe07a,  // Insert, Home, PgUp, Delete, End, PgDn
        0xe074, 0xe06b, 0xe072, 0xe075,                  // Right, Left, Down, Up
        0x77, 0xe04a, 0x7c, 0x7b, 0x79, 0xe05a,          // Num Lock, / * - + Enter
        0x69, 0x72, 0x7a, 0x6b, 0x73, 0x74, 0x6c, 0x75, 0x7d, 0x70, 0x71,
    };
    constexpr uint16_t modifiers[]{0x14, 0x12, 0x11, 0xe01f, 0xe014, 0x59, 0xe011, 0xe027};
    if (usage >= 4 && usage - 4u < std::size(keys)) return keys[usage - 4];
    if (usage >= 0xe0 && usage - 0xe0u < std::size(modifiers)) return modifiers[usage - 0xe0];
    return 0;
}

bool evenParity(uint16_t bits) {
    bits ^= bits >> 8;
    bits ^= bits >> 4;
    bits ^= bits >> 2;
    bits ^= bits >> 1;
    return !(bits & 1);
}

}  // namespace

void MagicBusKeyboard::reset() {
    const auto wasConnected = connected;
    *this = {};
    connected = wasConnected;
}

void MagicBusKeyboard::setAttached(bool value) {
    if (connected == value) return;
    const auto busStarted = started;
    reset();
    connected = value;
    started = busStarted;
    irq = connected && started;
}

bool MagicBusKeyboard::key(uint8_t usage, bool down) {
    const auto code = scanCode(usage);
    if (!connected || !code) return false;
    const unsigned size = 1 + bool(code >> 8) + !down;
    if (size > keys.size() - keySize) return false;
    const auto push = [&](uint8_t byte) {
        keys[(keyHead + keySize) % keys.size()] = byte;
        ++keySize;
    };
    if (code >> 8) push(0xe0);
    if (!down) push(0xf0);
    push(code);
    if (powered) irq = true;
    return true;
}

void MagicBusKeyboard::writeControl(uint16_t value) {
    if (!(control & 1) && (value & 1)) hasHeader = false;
    control = value;
}

void MagicBusKeyboard::writeCommandHigh(uint8_t value) {
    header = value;
    hasHeader = true;
}

void MagicBusKeyboard::writeCommand(uint8_t value) {
    if (!hasHeader) {
        if ((value & 0xe1) == 0xc0) writeCommandHigh(value);
        return;
    }
    hasHeader = false;
    if ((header & 0xe1) == 0xc0 && evenParity(uint16_t(header) << 8 | value)) execute(value);
}

void MagicBusKeyboard::queueReply(const uint8_t* data, unsigned size) {
    keyPacket = false;
    std::copy_n(data, size, reply.begin());
    replyRead = 0;
    replySize = size;
    finishClocks = 0;
}

void MagicBusKeyboard::queueKeys() {
    keyPacket = true;
    // The driver's sixteen-byte buffer includes a byte count and any padding.
    const uint8_t size = std::min<unsigned>(keySize, 14);
    reply[0] = size;
    for (unsigned i = 0; i < size; ++i) reply[1 + i] = keys[(keyHead + i) % keys.size()];
    keyHead = (keyHead + size) % keys.size();
    keySize -= size;
    replyRead = 0;
    replySize = 1 + size;
    if (replySize & 1) reply[replySize++] = 0;
    finishClocks = 0;
}

void MagicBusKeyboard::execute(uint8_t command) {
    const unsigned target = (header >> 1) & 7;
    const unsigned operation = command >> 3;
    if (header & 0x10) {
        if (operation == 0x1e) { // Start of transmission.
            started = true;
            irq = connected && (!address || keySize);
        } else if (connected && operation == 0x15 && !address && target < 7) {
            address = target;
            irq = false;
        } else if (connected && address && target == address && operation == 0x1c) {
            powered = true;
            irq = keySize;
        } else if (target == address && operation == 0x1d) {
            powered = false;
            irq = false;
        }
        return;
    }
    if (!powered || target != address) return;
    switch (operation) {
        case 0x03: {
            const uint8_t status[]{0, uint8_t(keySize ? 0x0e : 0)};
            queueReply(status, sizeof(status));
            irq = false;
            break;
        }
        case 0x04: case 0x05: case 0x06:
            switch (selected) {
                case Reply::keys: queueKeys(); break;
                case Reply::id: queueReply(keyboardId.data(), keyboardId.size()); break;
                case Reply::info: {
                    constexpr auto info = keyboardInfo();
                    queueReply(info.data(), info.size());
                    break;
                }
            }
            selected = Reply::keys;
            break;
        case 0x0b: selected = Reply::id; break;
        case 0x0c: selected = Reply::info; break;
    }
}

uint16_t MagicBusKeyboard::readData(uint16_t divider) {
    if (replyRead + 1 >= replySize) return 0;
    const auto value = uint16_t(reply[replyRead] << 8) | reply[replyRead + 1];
    replyRead += 2;
    if (replyRead == replySize) finishClocks = 8u * (divider + 1u);
    return value;
}

unsigned MagicBusKeyboard::idleClocks(unsigned grant) const {
    return finishClocks ? std::min(grant, (finishClocks + 3u) & ~3u) : grant;
}

bool MagicBusKeyboard::advance(unsigned clocks) {
    if (!finishClocks) return false;
    finishClocks -= std::min(clocks, finishClocks);
    if (finishClocks) return false;
    if (keyPacket && keySize) irq = true;
    keyPacket = false;
    return true;
}

}  // namespace MagicCap
