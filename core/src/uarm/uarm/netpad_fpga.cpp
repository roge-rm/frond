#include "netpad_fpga.h"

void NetPadFpga::program(bool high) {
    if (!high && phase != Phase::program) {
        phase = Phase::program;
        bytes = 0;
        crc = UINT32_MAX;
        pending = 0;
        registers = {};
    } else if (high && phase == Phase::program) {
        phase = Phase::loading;
    }
}

void NetPadFpga::setKey(unsigned bit, bool down) {
    if (bit >= keyCount) return;
    if (down) pressed |= 1u << bit;
    else pressed &= ~(1u << bit);
}

void NetPadFpga::setPicIrq(bool level) {
    if (level && !picIrq) pending |= 1u << 11;
    picIrq = level;
}

void NetPadFpga::setModemPins(uint8_t pins) {
    if (done()) pending |= uint16_t(pins ^ modemPins) << 8;
    modemPins = pins;
}

bool NetPadFpga::access(uint32_t offset, unsigned size, bool write, uint32_t& value, bool mmcPresent,
                        bool internalCard, bool internalReady) {
    if (size != 2 || (offset & 1)) return false;
    if (phase != Phase::ready) {
        if (offset != 0) return false;
        if (!write) {
            value = phase == Phase::loading ? 0x80 : 0;
        } else if (phase == Phase::loading) {
            crc ^= value & 0xff;
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
            if (++bytes == stockBytes) phase = (crc ^ UINT32_MAX) == expectedCrc ? Phase::ready : Phase::failed;
        }
        return true;
    }
    const auto storage = [&](uint16_t& reg) {
        if (write) reg = value;
        else value = reg;
        return true;
    };
    switch (offset) {
        case 0x00: case 0x06: case 0x08: case 0x0a: case 0x0c: case 0x0e:
        case 0x12: case 0x14: case 0x1e: case 0x22: case 0x30:
            return storage(registers[offset / 2]);
        case 0x20:
            if (write && ((value ^ powerConfig()) & 0x80)) pending |= 1u << 15;
            return storage(registers[offset / 2]);
        case 0x02:
            if (!write) value = mains ? 0 : 8;
            return !write;
        case 0x04:
            if (!write) value = 0;
            return !write;
        case 0x10:
            if (write) pending &= ~value;
            else value = pending;
            return true;
        case 0x16:
            if (!write) value = 0x7f ^ (pressed | (powerKey ? 0x80 : 0));
            return true;
        case 0x18:
            // Socket 1 detect is active high.
            if (!write) {
                value = 0xf7ff;
                if (internalCard) value = internalReady ? value | 0x0800 : (value | 0x0800) & ~0x0400;
            }
            return !write;
        case 0x1a:
            // D: uses the active-low CF/MMC detect.
            if (!write) value = (scannerPresent() ? 0xff78 : 0xfff8) | modemPins;
            if (!write && mmcPresent) value &= ~0x40u;
            return !write;
        case 0x1c:
            if (!write) value = scannerPresent() ? 0x40 : 0;
            return !write;
        default:
            return false;
    }
}
