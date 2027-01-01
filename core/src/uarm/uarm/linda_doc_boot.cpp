#include "linda_doc_boot.h"

#include <utility>

#include "nand.h"

namespace {
constexpr uint32_t aperture = 0x4000;
constexpr uint32_t chipId = 0x1000;
constexpr uint32_t noOperation = 0x1002;
constexpr uint32_t testRegister = 0x1004;
constexpr uint32_t control = 0x1006;
constexpr uint32_t output = 0x100c;
constexpr uint32_t confirm = 0x1076;
constexpr uint32_t wakeAddress = 0x1fff;
constexpr uint8_t normal = 1;
constexpr uint8_t deepPowerDown = 2;
constexpr uint8_t modeWriteEnable = 4;
constexpr uint8_t selfTestOutput = 6;

bool bootBlock(uint32_t address) {
    return address < 0x800 || address >= 0x1800;
}
}

LindaDocBoot::LindaDocBoot() {
    ipl.fill(0xff);
}

std::optional<uint8_t> LindaDocBoot::ReadByte(uint32_t offset) {
    if (offset >= aperture || (offset & 1)) return {};
    const uint32_t address = offset / 2;
    if (wakeReads) {
        if (address == wakeAddress && --wakeReads == 0) mode = normal;
        return 0xff;
    }
    if (bootBlock(address)) return ipl[address % ipl.size()];
    pendingControl.reset();
    if (mode != normal) return 0;
    switch (address) {
        case chipId: return 0x41;
        case testRegister: return test;
        case control:
        case confirm: return mode;
        case output: return outputControl;
        default: return {};
    }
}

bool LindaDocBoot::WriteByte(uint32_t offset, uint8_t data) {
    if (offset >= aperture || (offset & 1)) return false;
    const uint32_t address = offset / 2;
    const auto pending = std::exchange(pendingControl, {});
    if (wakeReads) return true;
    if (bootBlock(address)) {
        // This enables writes to the volatile SRAM during the stock memory test.
        if (mode == normal && (outputControl & selfTestOutput) == selfTestOutput)
            ipl[address % ipl.size()] = data;
        return true;
    }
    switch (address) {
        case control:
            pendingControl = data;
            return true;
        case confirm:
            if (pending && uint8_t(~*pending) == data && (*pending & modeWriteEnable)) {
                const uint8_t next = *pending & 3;
                if (next == deepPowerDown && mode == normal) wakeReads = 4;
                if (next < deepPowerDown) mode = next;
            }
            return true;
        case noOperation:
            return true;
        case testRegister:
            if (mode == normal) test = data;
            return true;
        case output:
            if (mode == normal) outputControl = data & 7;
            return true;
        default: return false;
    }
}


namespace {
constexpr uint32_t milMode = 0x2004;
constexpr uint32_t milFloor = 0x2006;
constexpr uint32_t milControl = 0x2008;
constexpr uint32_t milDevice = 0x200a;
constexpr uint32_t milEcc = 0x200c;
constexpr uint32_t milSlowIo = 0x201a;
constexpr uint32_t milReadPipe = 0x203a;
constexpr uint32_t milWritePipe = 0x203c;
constexpr uint32_t milLastData = 0x203e;
constexpr uint8_t milReady = 0x80;
constexpr uint8_t milFlashIo = 0x10;
constexpr uint8_t milWriteProtect = 8;
constexpr uint8_t milAle = 4;
constexpr uint8_t milCle = 2;
constexpr uint8_t milCe = 1;

bool millenniumData(uint32_t offset) {
    return offset >= 0x1000 && offset < 0x2000;
}
}

std::optional<uint8_t> LindaDocMillennium::ReadByte(uint32_t offset, NAND* nand) {
    if (!nand || (mode & 3) != normal) return {};
    if (millenniumData(offset) || offset == milLastData || offset == milSlowIo) return readNand(nand);

    switch (offset) {
        case milMode: return mode;
        case milFloor: return floor;
        case milControl: return control | (nandIsReady(nand) ? milReady : 0);
        case milDevice: return device;
        case milEcc:
            toggle = !toggle;
            return ecc | (toggle ? 4 : 0);
        case milReadPipe: return 0xff;
        default: return {};
    }
}

bool LindaDocMillennium::WriteByte(uint32_t offset, uint8_t data, NAND* nand) {
    if (!nand) return false;
    if (offset == milMode) {
        if (data & modeWriteEnable) {
            mode = data & 3;
            if (!mode) {
                pendingByte.reset();
                nandWrite(nand, true, false, 0xff);
            }
        }
        return true;
    }
    if ((mode & 3) != normal) return false;

    if (millenniumData(offset)) {
        const auto previous = std::exchange(pendingByte, data);
        return !previous || writeNand(nand, *previous);
    }

    switch (offset) {
        case milFloor: floor = data; break;
        case milControl: control = data & 0x3f; break;
        case milDevice: device = data; break;
        case milEcc: ecc = data & 0x2b; break;
        case milSlowIo: return writeNand(nand, data);
        case milWritePipe: {
            const auto previous = std::exchange(pendingByte, {});
            return !previous || writeNand(nand, *previous);
        }
        default: return false;
    }
    return true;
}

bool LindaDocMillennium::selected() const {
    return !floor && !device && (control & (milFlashIo | milCe)) == (milFlashIo | milCe);
}

bool LindaDocMillennium::writeNand(NAND* nand, uint8_t data) const {
    if (!selected()) return true;
    const bool cle = control & milCle;
    const bool ale = control & milAle;
    if (cle && !ale) {
        switch (data) {
            case 0x60: case 0xd0: case 0x80: case 0x10:
                if (control & milWriteProtect) {
                    nandSetLastOperationFailed(nand, true);
                    return true;
                }
                break;
            case 0x00: case 0x01: case 0x50: case 0x70: case 0x90: case 0xff: break;
            default:
                nandSetLastOperationFailed(nand, true);
                return true;
        }
    } else if (!cle && !ale && (control & milWriteProtect)) {
        nandSetLastOperationFailed(nand, true);
        return true;
    }
    if (!nandWrite(nand, cle, ale, data))
        nandSetLastOperationFailed(nand, true);
    return true;
}

uint8_t LindaDocMillennium::readNand(NAND* nand) const {
    uint8_t value = 0xff;
    if (selected()) nandRead(nand, false, false, &value);
    return value;
}
