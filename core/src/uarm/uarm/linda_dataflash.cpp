#include "linda_dataflash.h"

#include <algorithm>
#include <utility>

namespace {
constexpr uint8_t pageRead = 0x52;
constexpr uint8_t bufferOneRead = 0x54;
constexpr uint8_t bufferTwoRead = 0x56;
constexpr uint8_t statusRead = 0x57;
constexpr uint8_t pageToBufferOne = 0x53;
constexpr uint8_t pageToBufferTwo = 0x55;
constexpr uint8_t compareOne = 0x60;
constexpr uint8_t compareTwo = 0x61;
constexpr uint8_t writeBufferOne = 0x84;
constexpr uint8_t writeBufferTwo = 0x87;
constexpr uint8_t programBufferOne = 0x83;
constexpr uint8_t programBufferTwo = 0x86;
constexpr uint8_t eraseBlock = 0x50;
constexpr size_t pagesPerBlock = 8;
}

LindaDataFlash::LindaDataFlash(uint32_t clockHz, ReadyInterrupt signal)
    : clockHz(clockHz), interrupt(std::move(signal)), flash(imageSize, 0xff) {
    for (auto& entry : buffers) entry.fill(0xff);
}

bool LindaDataFlash::loadRaw(const std::vector<uint8_t>& image) {
    if (selected || !ready() || image.size() != imageSize) return false;
    flash = image;
    return true;
}

void LindaDataFlash::select(bool asserted, uint64_t now) {
    advance(now);
    if (selected == asserted) return;
    selected = asserted;
    receivedCount = 0;
    if (asserted) {
        address = addressBytes = dummyBytes = 0;
        hasOpcode = false;
        return;
    }
    if (addressBytes != 3 || !ready()) return;

    // Mutating array commands take effect after chip select rises.
    switch (opcode) {
        case pageToBufferOne: case pageToBufferTwo: schedule(Operation::copyToBuffer, 120, now); break;
        case compareOne: case compareTwo: schedule(Operation::compare, 120, now); break;
        case programBufferOne: case programBufferTwo: schedule(Operation::programErase, 20'000, now); break;
        case eraseBlock: schedule(Operation::eraseBlock, 15'000, now); break;
        default: break;
    }
}

uint8_t LindaDataFlash::transfer(uint8_t input, uint64_t now) {
    advance(now);
    if (!selected) return 0xff;
    if (!hasOpcode) {
        hasOpcode = true;
        opcode = input;
        buffer = input == bufferTwoRead || input == pageToBufferTwo || input == compareTwo ||
                 input == writeBufferTwo || input == programBufferTwo;
        return 0xff;
    }
    if (opcode == statusRead) return status();
    if (addressBytes < 3) {
        address = address << 8 | input;
        if (++addressBytes == 3) {
            column = address & 0x3ff;
            dummyBytes = opcode == pageRead ? 4 : unsigned(opcode == bufferOneRead || opcode == bufferTwoRead);
        }
        return 0xff;
    }
    if (dummyBytes) {
        --dummyBytes;
        return 0xff;
    }

    switch (opcode) {
        case pageRead:
            if (ready() && column < pageSize)
                return flash[((address >> 10) & (pageCount - 1)) * pageSize + nextColumn()];
            break;
        case bufferOneRead: case bufferTwoRead:
            if ((ready() || buffer != pendingBuffer) && column < pageSize)
                return buffers[buffer][nextColumn()];
            break;
        case writeBufferOne: case writeBufferTwo:
            if ((ready() || buffer != pendingBuffer) && column < pageSize)
                buffers[buffer][nextColumn()] = input;
            break;
        default: break;
    }
    return 0xff;
}

// The SPI controller retains the last two replies while sending a command.
void LindaDataFlash::spiWrite(uint8_t value, uint64_t now) {
    const uint8_t response = transfer(value, now);
    if (!selected) return;
    if (receivedCount == received.size()) received.front() = received.back();
    else ++receivedCount;
    received[receivedCount - 1] = response;
}

uint8_t LindaDataFlash::spiRead(uint64_t now) {
    const uint8_t response = transfer(0, now);
    if (!receivedCount) return response;
    const uint8_t previous = received.front();
    if (receivedCount == received.size()) received.front() = received.back();
    received[receivedCount - 1] = response;
    return previous;
}

void LindaDataFlash::schedule(Operation operation, uint32_t microseconds, uint64_t now) {
    pending = operation;
    pendingPage = (address >> 10) & (pageCount - 1);
    pendingBuffer = buffer;
    const uint64_t delay = (uint64_t(clockHz) * microseconds + 999'999) / 1'000'000;
    completion = now + std::min(std::max<uint64_t>(delay, 1), UINT64_MAX - now);
    if (interrupt) interrupt(false);
}

void LindaDataFlash::advance(uint64_t now) {
    if (ready() || now < completion) return;
    const auto page = flash.begin() + pendingPage * pageSize;
    auto& activeBuffer = buffers[pendingBuffer];
    switch (pending) {
        case Operation::copyToBuffer: std::copy_n(page, pageSize, activeBuffer.begin()); break;
        case Operation::compare: mismatch = !std::equal(activeBuffer.begin(), activeBuffer.end(), page); break;
        case Operation::programErase: std::copy(activeBuffer.begin(), activeBuffer.end(), page); break;
        case Operation::eraseBlock:
            std::fill_n(flash.begin() + (pendingPage & ~(pagesPerBlock - 1)) * pageSize,
                        pagesPerBlock * pageSize, 0xff);
            break;
        case Operation::none: break;
    }
    pending = Operation::none;
    completion = UINT64_MAX;
    if (interrupt) interrupt(true);
}

size_t LindaDataFlash::nextColumn() {
    const size_t result = column;
    column = (column + 1) % pageSize;
    return result;
}

uint8_t LindaDataFlash::status() const {
    return uint8_t(0x30 | (ready() ? 0x80 : 0) | (mismatch ? 0x40 : 0));
}
