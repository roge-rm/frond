#include "h4350_sd.h"

#include "vSD.h"

namespace {
// TMIO halfwords are four bytes apart on CS4.
constexpr unsigned commandReg = 0x000, argument = 0x008, stop = 0x010, blockCount = 0x014;
constexpr unsigned responseReg = 0x018, statusLow = 0x038, statusHigh = 0x03c;
constexpr unsigned maskLow = 0x040, maskHigh = 0x044, transferLength = 0x04c, cardOption = 0x050;
constexpr unsigned dataPort = 0x060, transaction = 0x068, ioStatus = 0x06c, ioMask = 0x070;
constexpr unsigned reset = 0x1c0, resetSdio = 0x3c0;
constexpr unsigned cardPower = 0x090;
constexpr uint16_t powerOn = 0x0200;

constexpr uint32_t commandEnd = 1u << 0, dataEnd = 1u << 2;
constexpr uint32_t removed = 1u << 3, inserted = 1u << 4, present = 1u << 5, protectedCard = 1u << 7;
constexpr uint32_t dataTimeout = 1u << 19, commandTimeout = 1u << 22;
constexpr uint32_t receiveReady = 1u << 24, transmitReady = 1u << 25, commandBusy = 1u << 30;
constexpr uint32_t irqSources = 0x837f031d;

constexpr uint16_t responseNone = 0x0300, responseMask = 0x0700;
constexpr uint16_t hasData = 0x0800, readData = 0x1000, multipleBlocks = 0x2000;
constexpr uint16_t stopNow = 1, stopAfterCount = 0x0100;

unsigned controlOffset(unsigned offset) {
    // The stock driver switches to the second TMIO register window for SDIO.
    if (offset >= 0x200 && offset <= 0x270) return offset - 0x200;
    return offset;
}

void merge(uint16_t& reg, uint16_t value, uint16_t mask) { reg = (reg & ~mask) | value; }
}

void H4350Sd::Reset() {
    config = {};
    ResetControl();
    if (card) vsdPowerOff(card);
}

void H4350Sd::ResetControl() {
    control = {};
    response = {};
    fifo = {};
    status = 0;
    irqMask = irqSources;
    blocks = blockSize = position = sdioStatus = 0;
    reading = autoStop = false;
    control[cardOption / 4] = 0x40ee;
    control[reset / 4] = control[resetSdio / 4] = 1;
    control[ioMask / 4] = 0xffff;
}

void H4350Sd::SetCard(VSD* next, bool signalChange) {
    if (card == next) return;
    card = next;
    if (!signalChange) return;
    StopTransfer();
    status &= ~(commandEnd | commandTimeout | dataEnd | dataTimeout | inserted | removed);
    status |= card ? inserted : removed;
}

void H4350Sd::SetSuspended(bool suspended) {
    if (!suspended) return;
    StopTransfer();
    if (card) vsdPowerOff(card);
}

bool H4350Sd::Powered() const { return config[cardPower / 4] & powerOn; }

bool H4350Sd::Irq() const {
    return (status & irqSources & ~irqMask) ||
           ((control[transaction / 4] & 1) && (sdioStatus & ~control[ioMask / 4]));
}

uint16_t H4350Sd::ReadConfig(unsigned offset) const {
    // The IPL probes the unconnected ID halfword at the start of SD_CONFIG.
    return offset == 0 ? 0xffff : config[offset / 4];
}

void H4350Sd::WriteConfig(unsigned offset, uint16_t value, uint16_t mask) {
    if (offset == 0) return;
    const bool wasPowered = Powered();
    merge(config[offset / 4], value, mask);
    if (offset == cardPower && wasPowered && !Powered()) SetSuspended(true);
}

uint16_t H4350Sd::ReadControl(unsigned offset) {
    offset = controlOffset(offset);
    if (offset >= responseReg && offset < responseReg + response.size() * 4)
        return response[(offset - responseReg) / 4];
    switch (offset) {
        case statusLow: return status | (card ? present : 0) | (writeProtected ? protectedCard : 0);
        case statusHigh: return (status | (blocks ? commandBusy : 0)) >> 16;
        case maskLow: return irqMask;
        case maskHigh: return irqMask >> 16;
        case dataPort: return ReadFifo();
        case ioStatus: return sdioStatus;
        default: return control[offset / 4];
    }
}

void H4350Sd::WriteControl(unsigned offset, uint16_t value, uint16_t mask) {
    offset = controlOffset(offset);
    switch (offset) {
        case statusLow:
            status &= uint32_t(value | uint16_t(~mask)) | 0xffff0000;
            return;
        case statusHigh:
            status &= (uint32_t(value | uint16_t(~mask)) << 16) | 0xffff;
            return;
        case maskLow:
            irqMask = (irqMask & ~uint32_t(mask)) | value;
            return;
        case maskHigh:
            irqMask = (irqMask & ~(uint32_t(mask) << 16)) | (uint32_t(value) << 16);
            return;
        case dataPort:
            WriteFifo(value);
            return;
        case ioStatus:
            sdioStatus &= value | ~mask;
            return;
    }
    if (offset >= responseReg && offset < responseReg + response.size() * 4) return;
    auto& reg = control[offset / 4];
    merge(reg, value, mask);
    switch (offset) {
        case commandReg: RunCommand(reg); break;
        case stop:
            if (value & stopNow) {
                if (card) vsdStopTransfer(card);
                StopTransfer();
                status |= dataEnd;
            }
            break;
        case reset:
            if (!(reg & 1)) {
                ResetControl();
                control[reset / 4] = 0;
            }
            break;
        case resetSdio:
            if (!(reg & 1)) sdioStatus = 0;
            break;
    }
}

void H4350Sd::RunCommand(uint16_t command) {
    StopTransfer();
    status &= ~(commandEnd | commandTimeout | dataEnd | dataTimeout);
    const uint8_t index = command & 0x3f;
    const uint32_t parameter = control[argument / 4] | (uint32_t(control[argument / 4 + 1]) << 16);
    uint8_t reply[17]{};
    const auto type = card && Powered() ? vsdCommand(card, index, parameter, reply) : SdReplyNone;
    response = {};
    // The command-end bit also ends a polled command with a response timeout.
    status |= commandEnd;
    if (type == SdReplyNone) {
        if ((command & responseMask) != responseNone && index != 0) status |= commandTimeout;
        return;
    }
    const unsigned size = type == SdReply136bits ? 16 : 4;
    const unsigned start = type == SdReply136bits ? 0 : 1;
    for (unsigned i = 0; i < size; ++i)
        response[i / 2] |= uint16_t(reply[start + size - 1 - i]) << ((i & 1) * 8);
    if (!(command & hasData) || vsdWriteRejected(index, reply)) return;
    blockSize = control[transferLength / 4];
    blocks = command & multipleBlocks ? control[blockCount / 4] : 1;
    reading = command & readData;
    autoStop = (command & multipleBlocks) && (control[stop / 4] & stopAfterCount);
    if (!blocks || !blockSize || blockSize > fifo.size()) FailTransfer();
    else StartBlock();
}

void H4350Sd::StopTransfer() {
    blocks = blockSize = position = 0;
    reading = autoStop = false;
    status &= ~(receiveReady | transmitReady);
}

void H4350Sd::StartBlock() {
    position = 0;
    if (reading && vsdDataXferBlockFromCard(card, fifo.data(), blockSize) != SdDataOk) {
        FailTransfer();
        return;
    }
    status |= reading ? receiveReady : transmitReady;
}

void H4350Sd::FinishBlock() {
    status &= ~(receiveReady | transmitReady);
    if (--blocks) {
        StartBlock();
        return;
    }
    if (autoStop) vsdStopTransfer(card);
    StopTransfer();
    status |= dataEnd;
}

void H4350Sd::FailTransfer() {
    if (card) vsdStopTransfer(card);
    StopTransfer();
    status |= dataTimeout | dataEnd;
}

uint16_t H4350Sd::ReadFifo() {
    if (!blocks || !reading || !card) return 0;
    uint16_t value = fifo[position++];
    if (position < blockSize) value |= uint16_t(fifo[position++]) << 8;
    if (position == blockSize) FinishBlock();
    return value;
}

void H4350Sd::WriteFifo(uint16_t value) {
    if (!blocks || reading || !card) return;
    fifo[position++] = value;
    if (position < blockSize) fifo[position++] = value >> 8;
    if (position != blockSize) return;
    if (vsdDataXferBlockToCard(card, fifo.data(), blockSize) != SdDataOk) FailTransfer();
    else FinishBlock();
}

bool H4350Sd::StateValid() const {
    if (!blocks) return !blockSize && !position && !reading && !autoStop;
    return blockSize <= fifo.size() && position < blockSize;
}
