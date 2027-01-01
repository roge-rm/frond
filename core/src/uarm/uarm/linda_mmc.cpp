#include "linda_mmc.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <utility>

#include "LegacyCardGeometry.h"
#include "sdcard.h"
#include "vSD.h"

namespace {
constexpr uint32_t start = 1, stopClock = 2, dataBusy = 4, commandBusy = 8;
constexpr uint32_t responseReady = 0x100, commandTimeout = 2, dataTimeout = 0x40;
constexpr uint32_t startupClocks = 0x40;
constexpr uint64_t never = std::numeric_limits<uint64_t>::max();
constexpr unsigned lidOpenIrq = 11, lidClosedIrq = 12, dataIrq = 27, dataIdleIrq = 28;
constexpr unsigned responseIrq = 29, commandIdleIrq = 30;
}  // namespace

LindaMmc::LindaMmc(uint32_t cpuHz, Interrupt signal) : cpuHz(cpuHz), interrupt(std::move(signal)) {}

LindaMmc::~LindaMmc() { std::free(card); }

bool LindaMmc::mount(bool locked) {
    const auto sectors = sdCardSectorCount();
    uint32_t multiplier, size;
    if (!legacyCardLayout(sectors, multiplier, size, true)) return false;
    auto* inserted = vsdInit(sdCardRead, sdCardWrite, uint32_t(sectors), true);
    if (!inserted) return false;
    unmount();
    card = inserted;
    writeProtected = locked;
    epoch = sdCardEpoch();
    // Stock moves on to CMD2 after the first valid voltage request.
    vsdSetInitializationPolls(card, 0);
    vsdSetLegacyMmc(card, true);
    vsdSetWriteProtect(card, locked);
    return true;
}

void LindaMmc::unmount() {
    resetCard();
    std::free(card);
    card = nullptr;
    updateInterrupts();
}

void LindaMmc::resetCard() {
    if ((status & dataBusy) || multi) finishData(dataTimeout);
    if (status & commandBusy) status |= commandTimeout;
    status &= ~(commandBusy | responseReady);
    commandAt = powerOffAt = never;
    responseSize = responseCursor = 0;
    if (card) vsdPowerOff(card);
}

void LindaMmc::power(bool on) {
    if (powered == on) return;
    powered = on;
    // EpBus clears and sets the pin group two CPU cycles apart. Sample it on the card clock.
    powerOffAt = on ? never : afterBits(1);
    updateInterrupts();
}

void LindaMmc::setDoorOpen(bool opened) {
    if (open == opened) return;
    open = opened;
    if (open) resetCard();
    updateInterrupts();
}

bool LindaMmc::present() const { return !open && card && epoch == sdCardEpoch(); }

uint64_t LindaMmc::afterBits(uint32_t bits) const {
    // CPU at 52 MHz and the board's peripheral source at 13 MHz.
    const uint64_t ticks = uint64_t(bits) * std::max(1u, (divider & 0xffff) >> 4);
    const uint64_t delta = (ticks * cpuHz + 12'999'999) / 13'000'000;
    return delta < never - clocks ? clocks + delta : never;
}

void LindaMmc::startCommand(uint32_t value) {
    if ((status & commandBusy) && !(value & stopClock)) return;
    control = value;
    if ((value & stopClock) && !(value & start)) {
        commandAt = never;
        status &= ~(commandBusy | responseReady);
        responseSize = responseCursor = 0;
        if ((status & dataBusy) || multi) finishData(0);
        return;
    }
    if (!(value & (start | startupClocks))) return;
    responseSize = responseCursor = 0;
    status = (status & dataBusy) | commandBusy;
    sentNumber = number;
    sentArgument = argument;
    // Stock sets the startup clock bit along with Start when first polling CMD1.
    startupOnly = !(value & start);
    control &= ~start;
    // A long response starts with an 8-bit header and the first 32 bits of the register.
    uint32_t replyBits = (value & 0x3c) ? 48 : 0;
    if ((value & 0x3c) == 0x0c) replyBits = 40;
    commandAt = afterBits(startupOnly ? 80 : 48 + replyBits);
}

void LindaMmc::finishCommand() {
    commandAt = never;
    // EpBus reads three words on MediaResponse, then waits for MediaCmdIdle for the last.
    if (responseCursor < responseSize) {
        status |= responseReady;
        if (responseCursor + 4 == responseSize) status &= ~commandBusy;
        return;
    }
    status &= ~commandBusy;
    if (startupOnly) return;
    const unsigned opcode = sentNumber & 63;
    const unsigned mode = control & 0x3c;
    // EpBus starts each subsequent block separately and arms CMD12 with the last one.
    if (multi && (mode == 0x24 || mode == 0x18 || mode == 0x28 || mode == 0x1c)) {
        status |= dataBusy;
        wordAt = afterBits(8);
        return;
    }
    if (opcode == 0) finishData(0);
    const bool expectsReply = control & 0x3c;
    if (!present() || !powered) {
        if (expectsReply) status |= commandTimeout;
        return;
    }
    std::array<uint8_t, 17> reply{};
    const auto responseType = vsdCommand(card, opcode, sentArgument, reply.data());
    // CMD12 ends the card transfer itself, so only release the controller here.
    if (opcode == 12) {
        multi = false;
        status &= ~dataBusy;
        wordAt = never;
        cursor = 0;
    }
    if (responseType == SdReplyNone) {
        if (expectsReply) status |= commandTimeout;
        return;
    }
    if (expectsReply) {
        responseSize = responseType == SdReply136bits ? 16 : 4;
        std::copy_n(reply.begin() + 1, responseSize, response.begin());
        if (responseType == SdReply136bits) {
            status |= commandBusy;
            // The last word omits the stop bit. EpBus shifts it back in.
            for (unsigned i = 15; i > 12; --i)
                response[i] = uint8_t((response[i] >> 1) | (response[i - 1] << 7));
            response[12] >>= 1;
        }
        status |= responseReady;
    }
    if (!(control & 0x30) || vsdWriteRejected(opcode, reply.data())) return;
    if (opcode != 17 && opcode != 18 && opcode != 24 && opcode != 25) return;
    // The card has started the transfer even if the controller rejects its length.
    status |= dataBusy;
    activeLength = blockLength;
    if (!activeLength || activeLength > block.size()) {
        finishData(dataTimeout);
        return;
    }
    multi = opcode == 18 || opcode == 25;
    writing = opcode == 24 || opcode == 25;
    cursor = 0;
    wordAt = afterBits(8);
}

void LindaMmc::finishData(uint32_t error) {
    if (((status & dataBusy) || multi) && card && present()) vsdStopTransfer(card);
    multi = false;
    status = (status & ~dataBusy) | error;
    wordAt = never;
    cursor = 0;
}

bool LindaMmc::dmaReady(bool write) const {
    return (status & dataBusy) && writing == write && powered && present() &&
           wordAt != never && clocks >= wordAt;
}

bool LindaMmc::dataAccess(unsigned size, bool write, uint32_t& value) {
    if (!dmaReady(write)) return false;
    if (!cursor && !write && vsdDataXferBlockFromCard(card, block.data(), activeLength) != SdDataOk) {
        finishData(dataTimeout);
        return false;
    }
    if (!write) value = 0;
    for (unsigned i = 0; i < size && cursor < activeLength; ++i) {
        if (write) block[cursor] = uint8_t(value >> (8 * i));
        else value |= uint32_t(block[cursor]) << (8 * i);
        ++cursor;
    }
    if (cursor == activeLength) {
        if (write && vsdDataXferBlockToCard(card, block.data(), activeLength) != SdDataOk) {
            finishData(dataTimeout);
            return false;
        }
        cursor = 0;
        if (multi) {
            status &= ~dataBusy;
            wordAt = never;
            if ((control & 0x3c) == 0x28 || (control & 0x3c) == 0x1c) {
                std::array<uint8_t, 17> reply{};
                if (vsdCommand(card, 12, 0, reply.data()) == SdReplyNone) {
                    status |= commandTimeout;
                } else {
                    std::copy_n(reply.begin() + 1, 4, response.begin());
                    responseSize = 4;
                    responseCursor = 0;
                    status |= responseReady;
                }
                multi = false;
            }
        } else {
            finishData(0);
        }
        return true;
    }
    wordAt = afterBits(size * 8);
    return true;
}

uint32_t LindaMmc::readResponse() {
    if (!(status & responseReady)) return 0;
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) {
        value <<= 8;
        if (responseCursor < responseSize) value |= response[responseCursor++];
    }
    status &= ~responseReady;
    if (responseCursor < responseSize) commandAt = afterBits(32);
    return value;
}

bool LindaMmc::access(unsigned offset, unsigned size, bool write, uint32_t& value) {
    if ((size != 1 && size != 2 && size != 4) || offset & 3 || offset > 0x24) return false;
    switch (offset) {
        case 0:
            if (write) return false;
            value = readResponse();
            break;
        case 0x04:
            if (write) startCommand(value);
            else value = control;
            break;
        case 0x08:
            if (write) blockLength = value;
            else value = blockLength;
            break;
        case 0x0c:
            if (write) readTimeout = value;
            else value = readTimeout;
            break;
        case 0x10:
            if (write) writeTimeout = value;
            else value = writeTimeout;
            break;
        case 0x14:
            if (write) divider = value;
            else value = divider;
            break;
        case 0x18:
            if (!write) value = status;
            break;
        case 0x1c:
            if (write) number = value;
            else value = number;
            break;
        case 0x20:
            if (write) argument = value;
            else value = status & responseReady ? readResponse() : argument;
            break;
        case 0x24:
            if (!dataAccess(size, write, value) && !write) value = 0;
            break;
    }
    updateInterrupts();
    return true;
}

void LindaMmc::advance(uint64_t now) {
    clocks = now;
    if (powerOffAt != never && now >= powerOffAt) resetCard();
    if (commandAt != never && now >= commandAt) finishCommand();
    if ((status & dataBusy) && !present()) finishData(dataTimeout);
    updateInterrupts();
}

uint64_t LindaMmc::nextEvent() const {
    return std::min({powerOffAt, commandAt, wordAt > clocks ? wordAt : never});
}

void LindaMmc::updateInterrupts() {
    interrupt(lidOpenIrq, open);
    interrupt(lidClosedIrq, !open);
    interrupt(dataIrq, dmaReady(writing));
    interrupt(dataIdleIrq, !(status & dataBusy));
    interrupt(responseIrq, status & responseReady);
    interrupt(commandIdleIrq, !(status & commandBusy));
}

bool LindaMmc::transferDma(bool write, uint8_t& byte) {
    uint32_t value = write ? byte : 0;
    const bool moved = dataAccess(1, write, value);
    if (moved && !write) byte = uint8_t(value);
    updateInterrupts();
    return moved;
}
