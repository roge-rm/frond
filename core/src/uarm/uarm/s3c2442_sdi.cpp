#include <algorithm>
#include <cstring>

#include "s3c2442_blocks.h"

namespace {
    enum { sdicon = 0, sdipre, sdicarg, sdiccon, sdicsta, sdirsp0, sdirsp1, sdirsp2, sdirsp3, sdidtimer, sdibsize,
           sdidcon, sdidcnt, sdidsta, sdifsta, sdiimsk, sdidat };
    // SDICON
    constexpr uint32_t conByteOrder = 1u << 4, conReset = 1u << 8;
    // SDICCON
    constexpr uint32_t cmdStart = 1u << 8, cmdWaitRsp = 1u << 9;
    // SDICSTA
    constexpr uint32_t cstaOn = 1u << 8, cstaRspFin = 1u << 9, cstaTimeout = 1u << 10, cstaSent = 1u << 11,
                       cstaCrc = 1u << 12;
    // SDIDCON
    constexpr uint32_t dconDmaEn = 1u << 15, dconWide = 1u << 16, dconBusyAfterCmd = 1u << 18, dconRxAfterCmd = 1u << 19,
                       dconTxAfterRsp = 1u << 20;
    // A change in these (re)starts a transfer: BACMD, RACMD, TARSP, DTST, DatMode and BlkNum.
    constexpr uint32_t dconStartBits = 0x1c7fff;
    // SDIDSTA
    constexpr uint32_t dstaRxOn = 1u << 0, dstaTxOn = 1u << 1, dstaBusyFin = 1u << 3, dstaFin = 1u << 4,
                       dstaTimeout = 1u << 5, dstaCrcSta = 1u << 7;
    // SDIFSTA
    constexpr uint32_t fstaRfHalf = 1u << 7, fstaRfFull = 1u << 8, fstaRfLast = 1u << 9, fstaTfEmpty = 1u << 10,
                       fstaTfHalf = 1u << 11, fstaRfDet = 1u << 12, fstaTfDet = 1u << 13;
    constexpr uint32_t fifoBytes = 64;
    // Card clocks (SD physical layer): a command, the controller's wait for a response, a block's start and end bits
    // with its CRC, and the gap and CRC status after a written one. ASSUMPTION "SD response gap": 8 clocks between
    // a command and its response, where a card may take 2 to 64, and between a response and written data.
    constexpr uint32_t commandClocks = 48, timeoutClocks = 64, gapClocks = 8, frameClocks = 18, crcStatusClocks = 7;
    // The slowest card clock a guest can set, in Hz: a 12 MHz crystal, the PLL, HCLK and PCLK at their lowest and
    // SDIPRE 255.
    constexpr uint64_t slowestHz = 90;
}

bool S3cSdi::transferFits() const {
    if (!active) return step == stepNone || step == stepBusyCheck;
    if (((regs[sdidcon] >> 12) & 3) < 2 || (!blocksLeft && step != stepProgram)) return false;
    if (step == stepSend || step == stepProgram) return !receiving() && blockSize && position == blockSize;
    return position < blockSize && (step == stepNone || (step == stepReceive && receiving()));
}

bool S3cSdi::timesFit(uint64_t savedNs) const {
    auto within = [&](uint64_t ns, uint64_t most) { return ns <= savedNs || ns - savedNs <= most; };
    auto slowest = [](uint64_t n) { return (n * 1000000000 + slowestHz - 1) / slowestHz; };
    constexpr uint64_t program = S3cSdCardTiming::pageProgramNs;
    if (lineFree > savedNs || !within(busyUntil, program)) return false;
    // The longest command has a 136-bit response.
    if (commandDue != UINT64_MAX && !within(commandDue, slowest(commandClocks + gapClocks + 136))) return false;
    if (step == stepNone) return true;
    if (step == stepProgram || step == stepBusyCheck) return within(dataDue, program);
    // A block waits for the card's last programming first.
    return within(dataDue, program + S3cSdCardTiming::pageReadNs +
                               slowest(gapClocks + uint64_t(blockSize) * 8 + frameClocks + crcStatusClocks));
}

// Guest time n card clocks take.
uint64_t S3cSdi::clocks(uint64_t n) const {
    const uint64_t hz = std::max<uint64_t>(1, busHz / ((regs[sdipre] & 0xff) + 1));
    return (n * 1000000000 + hz - 1) / hz;
}

uint64_t S3cSdi::blockClocks() const { return blockSize * 8 / (regs[sdidcon] & dconWide ? 4 : 1) + frameClocks; }

void S3cSdi::stopData() {
    dataDue = UINT64_MAX;
    step = stepNone;
    polls = 0;
}

void S3cSdi::wait(uint8_t what, uint64_t ns) {
    step = what;
    dataDue = ns;
    polls = 0;
}

void S3cSdi::reset() {
    for (auto& r : regs) r = 0;
    regs[sdipre] = 1;
    regs[sdidtimer] = 0x10000;
    clearRun();
    std::memset(block, 0, sizeof block);
}

void S3cSdi::cardRemoved() {
    busyUntil = 0;
    // A command under way gets no response now, unless it wanted none.
    if (commandFlags & cstaRspFin) commandFlags = cstaSent | cstaTimeout;
    if (!active && !armed && step == stepNone) return;
    // The card stopped answering: the data never comes or goes.
    active = armed = loaded = false;
    stopData();
    regs[sdidsta] = (regs[sdidsta] & ~(dstaRxOn | dstaTxOn)) | dstaTimeout;
}

bool S3cSdi::receiving() const { return ((regs[sdidcon] >> 12) & 3) == 2; }

uint32_t S3cSdi::available() const {
    if (!active || position >= blockSize || (receiving() ? !loaded : step != stepNone)) return 0;
    return std::min(fifoBytes, blockSize - position);
}

// The FIFO flags show only during a transfer.
uint32_t S3cSdi::fifoStatus() const {
    const uint32_t unit = 1u << std::min(2u, (regs[sdidcon] >> 22) & 3);
    if (!active) return 0;
    const uint32_t n = available();
    if (receiving()) {
        uint32_t v = n;
        if (n >= fifoBytes / 2) v |= fstaRfHalf;
        if (n == fifoBytes) v |= fstaRfFull;
        if (n && blocksLeft == 1 && n == blockSize - position) v |= fstaRfLast;
        if (n >= unit) v |= fstaRfDet;
        return v;
    }
    // The transmit FIFO is empty with room for what's left of the block, or full while the block goes to the card.
    if (!n) return fifoBytes;
    return fstaTfEmpty | fstaTfHalf | (n >= unit ? fstaTfDet : 0);
}

bool S3cSdi::irq() const {
    const uint32_t mask = regs[sdiimsk], c = regs[sdicsta], d = regs[sdidsta], f = fifoStatus();
    const struct { unsigned bit; uint32_t reg, status; } sources[] = {
        {17, c, cstaCrc}, {16, c, cstaSent}, {15, c, cstaTimeout}, {14, c, cstaRspFin}, {13, d, 1u << 10},
        {12, d, 1u << 9}, {10, d, dstaCrcSta}, {9, d, 1u << 6}, {8, d, dstaTimeout}, {7, d, dstaFin},
        {6, d, dstaBusyFin}, {4, f, fstaTfHalf}, {3, f, fstaTfEmpty}, {2, f, fstaRfLast}, {1, f, fstaRfFull},
        {0, f, fstaRfHalf},
    };
    for (const auto& s : sources)
        if ((mask & (1u << s.bit)) && (s.reg & s.status)) return true;
    return false;
}

bool S3cSdi::dmaWants(unsigned bytes) const {
    return active && (regs[sdidcon] & dconDmaEn) && bytes && available() >= bytes;
}

void S3cSdi::finish() {
    active = armed = loaded = false;
    stopData();
    position = 0;
    regs[sdidsta] = (regs[sdidsta] & ~(dstaRxOn | dstaTxOn)) | dstaFin;
}

// The next block to read: after the last one on the line, once the card has it ready. A register's bytes (blocks under
// 512) aren't in its flash.
void S3cSdi::receiveBlock() {
    uint64_t due = std::max(lineFree, busyUntil) + clocks(blockClocks());
    if (blockSize >= 512) {
        if (!pageBlock) due += S3cSdCardTiming::pageReadNs;
        pageBlock = (pageBlock + blockSize / 512) % S3cSdCardTiming::pageBlocks;
    }
    loaded = false;
    position = 0;
    wait(stepReceive, std::max(now, due));
}

void S3cSdi::sendBlock() {
    wait(stepSend, std::max({now, lineFree, busyUntil}) + clocks(gapClocks + blockClocks() + crcStatusClocks));
}

void S3cSdi::advance() {
    if (commandDue <= dataDue) {
        if (commandDue == UINT64_MAX) return;
        now = commandDue;
        finishCommand();
        return;
    }
    now = dataDue;
    const uint8_t what = step;
    stopData();
    if (what == stepReceive) {
        lineFree = now;
        loadBlock();
        return;
    }
    if (what == stepSend) {
        lineFree = now;
        if (!card || !card->writeBlock(block, blockSize)) {
            ++cardErrors;
            active = false;
            regs[sdidsta] = (regs[sdidsta] & ~dstaTxOn) | dstaCrcSta;
            return;
        }
        ++blocksWritten;
        --blocksLeft;
        // The card programs each page it has all of, and what it has of the last one.
        pageBlock += std::max(1u, blockSize / 512);
        if (!blocksLeft || pageBlock >= S3cSdCardTiming::pageBlocks) {
            pageBlock = 0;
            busyUntil = now + S3cSdCardTiming::pageProgramNs;
            wait(stepProgram, busyUntil);
            return;
        }
    }
    if (what == stepBusyCheck) {
        // ASSUMPTION "SDI busy finish sets DatFin": the driver waits for DatFin after CMD12 and CMD38 and then clears
        // BusyFin.
        regs[sdidsta] |= dstaBusyFin | dstaFin;
        return;
    }
    position = 0;
    if (!blocksLeft) finish();
}

void S3cSdi::loadBlock() {
    if (card && card->readBlock(block, blockSize)) {
        loaded = true;
        ++blocksRead;
        return;
    }
    ++cardErrors;
    active = false;
    regs[sdidsta] = (regs[sdidsta] & ~dstaRxOn) | dstaTimeout;
}

void S3cSdi::start() {
    armed = false;
    const uint32_t dcon = regs[sdidcon], mode = (dcon >> 12) & 3;
    blocksLeft = dcon & 0xfff;
    blockSize = regs[sdibsize] & 0xfff;
    position = pageBlock = 0;
    loaded = false;
    stopData();
    if (mode == 1) {
        wait(stepBusyCheck, std::max(now, busyUntil));
        return;
    }
    if (!blocksLeft || !blockSize) {
        regs[sdidsta] |= dstaFin;
        return;
    }
    active = true;
    lineFree = now;
    if (mode == 2) {
        regs[sdidsta] |= dstaRxOn;
        receiveBlock();
    } else {
        regs[sdidsta] |= dstaTxOn;
    }
}

uint32_t S3cSdi::pop(unsigned bytes) {
    uint32_t value = 0;
    const bool typeB = regs[sdicon] & conByteOrder;
    for (unsigned i = 0; i < bytes; ++i) {
        if (!active || !receiving() || !loaded || position >= blockSize) break;
        const uint32_t b = block[position++];
        // Type A puts the first byte in bits 7:0, type B in the access's top byte.
        value |= typeB ? b << (8 * (bytes - 1 - i)) : b << (8 * i);
        if (position < blockSize) continue;
        if (--blocksLeft) receiveBlock();
        else finish();
    }
    return value;
}

void S3cSdi::push(unsigned bytes, uint32_t value) {
    const bool typeB = regs[sdicon] & conByteOrder;
    for (unsigned i = 0; i < bytes; ++i) {
        if (!active || receiving() || step != stepNone || position >= blockSize) break;
        block[position++] = uint8_t(typeB ? value >> (8 * (bytes - 1 - i)) : value >> (8 * i));
        if (position >= blockSize) sendBlock();
    }
}

uint32_t S3cSdi::fifoRead(unsigned bytes) { return pop(bytes); }

void S3cSdi::fifoWrite(unsigned bytes, uint32_t value) { push(bytes, value); }

void S3cSdi::command(uint32_t value) {
    regs[sdiccon] = value;
    if (!(value & cmdStart)) return;
    ++commands;
    regs[sdiccon] &= ~cmdStart;
    uint8_t reply[17] = {};
    bool busy = false;
    const unsigned bits = card ? card->command(uint8_t(value & 0x3f), regs[sdicarg], reply, busy) : 0;
    // The card has the command and the registers its response from here on, and SDICSTA says so when it ends.
    regs[sdicsta] = (regs[sdicsta] & ~0x1ffu) | cstaOn;
    commandFlags = cstaSent;
    uint64_t length = commandClocks;
    if (value & cmdWaitRsp) {
        if (!bits) {
            commandFlags |= cstaTimeout;
            length += timeoutClocks;
        } else {
            length += gapClocks + bits;
            auto word = [&](unsigned at) {
                return uint32_t(reply[at]) << 24 | uint32_t(reply[at + 1]) << 16 | uint32_t(reply[at + 2]) << 8 | reply[at + 3];
            };
            if (bits == 136) {
                // RSP0 to RSP3 hold bits 127:0, the CRC and end bit in RSP3's low byte.
                for (unsigned i = 0; i < 4; ++i) regs[sdirsp0 + i] = word(1 + 4 * i);
            } else {
                // RSP0 holds bits 39:8 (the card status or OCR), RSP1's top byte the CRC and end bit.
                regs[sdirsp0] = word(1);
                regs[sdirsp1] = uint32_t(reply[5]) << 24;
                regs[sdirsp2] = regs[sdirsp3] = 0;
            }
            // RspIndex: the response's command index, 0x3f for a long one.
            commandFlags |= cstaRspFin | (bits == 136 ? 0x3fu : reply[0] & 0x3fu);
        }
    }
    commandDue = now + clocks(length);
}

void S3cSdi::finishCommand() {
    commandDue = UINT64_MAX;
    regs[sdicsta] = (regs[sdicsta] & ~cstaOn) | commandFlags;
    // A transfer waiting on the command starts now, unless the response didn't come.
    if (armed && !(commandFlags & cstaTimeout)) start();
    commandFlags = 0;
}

S3cAccess S3cSdi::read(uint32_t offset, unsigned size, uint32_t& value) {
    if (offset >= 0x40 && offset < 0x44) {
        value = pop(size);
        return S3cAccess::ok;
    }
    if (offset & 3 || offset > 0x40) return S3cAccess::unknown;
    switch (offset / 4) {
        case sdidcnt: value = ((active ? blockSize - position : 0) << 12) | (active ? blocksLeft : 0); break;
        case sdifsta: value = fifoStatus(); break;
        default: value = regs[offset / 4]; break;
    }
    return S3cAccess::ok;
}

S3cAccess S3cSdi::write(uint32_t offset, uint32_t value, unsigned size) {
    if (offset >= 0x40 && offset < 0x44) {
        push(size, value);
        return S3cAccess::ok;
    }
    if (offset & 3 || offset > 0x40) return S3cAccess::unknown;
    if (size != 4) return S3cAccess::unsupported;
    polls = 0;
    const unsigned r = offset / 4;
    switch (r) {
        case sdicon:
            if (value & conReset) {
                // SDRESET clears the command and data state and then itself.
                for (unsigned i = sdiccon; i <= sdidsta; ++i) regs[i] = 0;
                regs[sdidtimer] = 0x10000;
                active = armed = loaded = false;
                commandDue = UINT64_MAX;
                commandFlags = 0;
                stopData();
                value &= ~conReset;
            }
            regs[r] = value;
            break;
        case sdicsta:
            regs[r] &= ~(value & 0x1e00);  // status bits clear by writing one
            break;
        case sdidsta:
            regs[r] &= ~(value & 0x7fc);
            break;
        case sdirsp0: case sdirsp1: case sdirsp2: case sdirsp3: case sdidcnt:
            break;  // read only
        case sdifsta:
            break;  // FRST and the FIFO fail bits: the FIFO never fails, and a new transfer empties it
        case sdiccon:
            command(value);
            break;
        case sdidcon: {
            const uint32_t old = regs[r];
            regs[r] = value;
            // ASSUMPTION "SDI start on write": a write starts a transfer when it changes the start bits, turns
            // DMAEn on, or writes the same value again with no transfer running (the next transfer of the same
            // size). A write that only turns DMAEn off (the driver's read-modify-write after a DMA transfer) or
            // repeats the value mid-transfer doesn't.
            const bool idle = !active && !armed;
            const bool dmaOn = !(old & dconDmaEn) && (value & dconDmaEn);
            if (!((old ^ value) & dconStartBits) && !dmaOn && !(idle && old == value)) break;
            active = armed = loaded = false;
            stopData();
            regs[sdidsta] &= ~(dstaRxOn | dstaTxOn);
            const uint32_t mode = (value >> 12) & 3;
            if (!mode) break;
            if ((mode == 1 && (value & dconBusyAfterCmd)) || (mode == 2 && (value & dconRxAfterCmd)) ||
                (mode == 3 && (value & dconTxAfterRsp)))
                armed = true;
            else
                start();
            break;
        }
        default:
            regs[r] = value;
            break;
    }
    return S3cAccess::ok;
}
