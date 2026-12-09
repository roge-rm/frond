#include "netpad_mmc.h"

#include <algorithm>
#include <cassert>

#include "vSD.h"

namespace {
constexpr uint16_t spiEnabled = 1, byteMode = 8, chipSelect = 0x20;
constexpr uint32_t clocks[] = {400'000, 1'250'000, 2'500'000, 5'000'000, 10'000'000, 20'000'000};

unsigned capacityMultiplier(uint32_t sectors) {
    for (unsigned multiplier = 0; multiplier <= 7; ++multiplier) {
        const unsigned unit = 4u << multiplier;
        if (!(sectors % unit) && sectors / unit <= 4096) return multiplier;
    }
    return 8;
}

uint16_t crc16(const uint8_t* data, unsigned bytes) {
    uint16_t crc = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        crc ^= uint16_t(data[i]) << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc;
}
}

bool NetPadMmc::suitableSize(uint32_t sectors) {
    return sectors >= 8 * 2048 && sectors <= 64 * 2048 && capacityMultiplier(sectors) <= 7;
}

bool NetPadMmc::present() const {
    return store && store->epoch() == epoch;
}

bool NetPadMmc::mount(SdCardStore& card, bool writeProtected) {
    if (present()) {
        locked = writeProtected;
        return true;
    }
    const auto sectors = card.sectorCount();
    if (sectors > UINT32_MAX || !suitableSize(sectors)) return false;
    store = &card;
    epoch = card.epoch();
    sectorCount = sectors;
    locked = writeProtected;
    idle = true;
    busyUntil = 0;
    eraseFirst = eraseLast = UINT32_MAX;
    clearTransaction();
    clearFifos();
    return true;
}

void NetPadMmc::eject() {
    if (!store) return;
    store = nullptr;
    sectorCount = 0;
    locked = false;
    idle = true;
    busyUntil = 0;
    eraseFirst = eraseLast = UINT32_MAX;
    clearTransaction();
    clearFifos();
}

void NetPadMmc::clearTransaction() {
    commandSize = 0;
    writePhase = WritePhase::none;
    writeBytes = replyHead = replySize = 0;
}

void NetPadMmc::power(bool on) {
    if (powered == on) return;
    powered = on;
    idle = true;
    busyUntil = 0;
    eraseFirst = eraseLast = UINT32_MAX;
    clearTransaction();
}

void NetPadMmc::clearFifos() {
    txHead = txCount = rxHead = rxCount = 0;
    shiftOut = UINT16_MAX;
    transferAt = UINT64_MAX;
}

void NetPadMmc::startTransfer(uint64_t ns) {
    const uint64_t hz = clocks[std::min<unsigned>(divider, 5)];
    transferAt = ns + (uint64_t(txBytes[txHead]) * 8 * 1'000'000'000 + hz - 1) / hz;
}

void NetPadMmc::resetInterface() {
    control = divider = 0;
    clearFifos();
    busyUntil = 0;
    idle = true;
    powered = false;
    eraseFirst = eraseLast = UINT32_MAX;
    clearTransaction();
}

bool NetPadMmc::access(unsigned offset, unsigned width, bool write, uint32_t& value, uint64_t ns) {
    if (width != 2 && (width != 4 || offset != 0 || write)) return false;
    advance(ns);
    const uint16_t status = (control & spiEnabled) ?
        (txCount ? 1 : 0) | (txCount == fifoDepth ? 2 : 4) | (rxCount ? 8 : 0) : 0;
    switch (offset) {
        case 0:
            if (!write) value = control | (width == 4 ? uint32_t(status) << 16 : 0);
            else {
                if ((control & chipSelect) && !(value & chipSelect)) clearTransaction();
                if (!(value & spiEnabled)) clearFifos();
                control = value;
            }
            return true;
        case 2:
            if (write) return false;
            value = status;
            return true;
        case 4:
            if (write) divider = value;
            else value = divider;
            return true;
        case 6:
        case 8:
            if (!write) {
                if (rxCount) {
                    shiftOut = rx[rxHead];
                    rxHead = (rxHead + 1) % fifoDepth;
                    --rxCount;
                }
                value = offset == 8 ? uint8_t(shiftOut) : shiftOut;
            } else if ((control & spiEnabled) && txCount < fifoDepth) {
                const unsigned tail = (txHead + txCount) % fifoDepth;
                tx[tail] = value;
                txBytes[tail] = offset == 8 || (control & byteMode) ? 1 : 2;
                if (++txCount == 1) startTransfer(ns);
            }
            return true;
        default:
            return false;
    }
}

void NetPadMmc::advance(uint64_t ns) {
    while (txCount && transferAt <= ns) {
        const auto at = transferAt;
        const auto word = tx[txHead];
        uint16_t incoming = exchange(uint8_t(word), at);
        incoming |= uint16_t(txBytes[txHead] == 2 ? exchange(word >> 8, at) : 0xff) << 8;
        if (rxCount < fifoDepth) {
            rx[(rxHead + rxCount) % fifoDepth] = incoming;
            ++rxCount;
        }
        txHead = (txHead + 1) % fifoDepth;
        if (--txCount) startTransfer(at);
        else transferAt = UINT64_MAX;
    }
}

uint8_t NetPadMmc::exchange(uint8_t byte, uint64_t ns) {
    if (!present() || !powered || !(control & chipSelect)) return 0xff;
    if (replySize) {
        --replySize;
        const uint8_t value = reply[replyHead++];
        if (!replySize) replyHead = 0;
        return value;
    }
    if (ns < busyUntil) return 0;
    if (writePhase == WritePhase::token) {
        if (byte == 0xfe) writePhase = WritePhase::data;
        return 0xff;
    }
    if (writePhase == WritePhase::data) {
        block[writeBytes++] = byte;
        if (writeBytes == block.size()) {
            const bool okay = !locked && store->write(sector, block.data());
            push(okay ? 5 : 0x0d);
            if (okay) busyUntil = ns + 200'000;
            writeBytes = 0;
            writePhase = WritePhase::none;
        }
        return 0xff;
    }
    if (!commandSize && (byte & 0xc0) != 0x40) return 0xff;
    cmd[commandSize++] = byte;
    if (commandSize == cmd.size()) {
        handleCommand();
        commandSize = 0;
    }
    return 0xff;
}

void NetPadMmc::push(uint8_t value) {
    const unsigned tail = replyHead + replySize;
    assert(tail < reply.size());
    reply[tail] = value;
    ++replySize;
}

void NetPadMmc::queueData(const uint8_t* data, unsigned bytes) {
    push(0xff);
    push(0xfe);
    const unsigned tail = replyHead + replySize;
    assert(tail + bytes + 2 <= reply.size());
    std::copy_n(data, bytes, reply.data() + tail);
    replySize += bytes;
    const auto crc = crc16(data, bytes);
    push(crc >> 8);
    push(crc);
}

void NetPadMmc::readRegister(bool csd) {
    std::array<uint8_t, 16> reg{};
    if (csd) {
        const unsigned multiplier = capacityMultiplier(sectorCount);
        const uint32_t size = (sectorCount >> (multiplier + 2)) - 1;
        reg = {0x4c, 0x0e, 0, 0x2a, 0x5b, 0x59, uint8_t(size >> 10), uint8_t(size >> 2),
               uint8_t((size << 6) | 0x2d), uint8_t(0xd8 | (multiplier >> 1)),
               uint8_t(multiplier << 7), 0, 0x0a, 0x40, uint8_t(locked ? 0x10 : 0), 0};
    } else {
        reg = {0x1b, 0x46, 0x52, 'F', 'R', 'O', 'N', 'D', ' ', 0x10, 0, 0, 0, 0, 0x61, 0};
        uint32_t serial = 2166136261u;
        for (const char* id = store->getId(); *id; ++id) serial = (serial ^ uint8_t(*id)) * 16777619u;
        for (unsigned i = 0; i < 4; ++i) reg[10 + i] = serial >> (24 - i * 8);
    }
    reg.back() = vsdCRC7(reg.data(), reg.size() - 1);
    queueData(reg.data(), reg.size());
}

void NetPadMmc::handleCommand() {
    push(0xff);
    const unsigned op = cmd.front() & 0x3f;
    const uint32_t arg = uint32_t(cmd[1]) << 24 | uint32_t(cmd[2]) << 16 | uint32_t(cmd[3]) << 8 | cmd[4];
    if (op == 0) {
        idle = true;
        eraseFirst = eraseLast = UINT32_MAX;
        push(1);
        return;
    }
    if (op == 1) {
        idle = false;
        push(0);
        return;
    }
    const uint8_t status = idle ? 1 : 0;
    if (op == 58) {
        push(status);
        push(idle ? 0 : 0x80);
        push(0xff);
        push(0x80);
        push(0);
        return;
    }
    if (idle) {
        push(status | 4);
        return;
    }
    switch (op) {
        case 9:
        case 10:
            push(0);
            readRegister(op == 9);
            break;
        case 13:
            push(0);
            push(0);
            break;
        case 16:
            push(arg == blockBytes ? 0 : 0x40);
            break;
        case 32:
        case 33:
        case 35:
        case 36:
            if (arg % blockBytes || arg / blockBytes >= sectorCount) push(0x20);
            else {
                (op == 32 || op == 35 ? eraseFirst : eraseLast) = arg / blockBytes;
                push(0);
            }
            break;
        case 38: {
            if (eraseLast == UINT32_MAX || eraseFirst > eraseLast) {
                push(0x10);
                break;
            }
            bool done = !locked;
            const std::array<uint8_t, 16 * 1024> empty{};
            for (uint32_t sec = eraseFirst; done && sec <= eraseLast;) {
                const auto count = std::min<uint32_t>(empty.size() / blockBytes, eraseLast - sec + 1);
                done = store->writeBytes(uint64_t(sec) * blockBytes, count * blockBytes, empty.data());
                sec += count;
            }
            eraseFirst = eraseLast = UINT32_MAX;
            push(done ? 0 : 0x40);
            break;
        }
        case 17:
        case 24:
            if (arg % blockBytes || arg / blockBytes >= sectorCount) push(0x20);
            else if (op == 17) {
                if (store->read(arg / blockBytes, block.data())) {
                    push(0);
                    queueData(block.data(), blockBytes);
                } else push(0x40);
            } else {
                push(0);
                sector = arg / blockBytes;
                writePhase = WritePhase::token;
            }
            break;
        default:
            push(4);
            break;
    }
}
