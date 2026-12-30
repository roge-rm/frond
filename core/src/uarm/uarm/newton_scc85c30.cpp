#include "newton_scc85c30.h"
#include "HardwareLab.h"

#include <algorithm>

namespace {
constexpr uint32_t cpuHz = 20'000'000;
constexpr uint32_t serialClock = 3'686'400;
// Eight bits on the 230.4 kbit/s LocalTalk link.
constexpr uint64_t localTalkByteClocks = (uint64_t(cpuHz) * 8 + 230399) / 230400;
constexpr uint8_t endOfFrame = 0x80;
constexpr uint8_t residueEightBits = 0x06;
constexpr unsigned rxBits[] = {5, 7, 6, 8};
}

bool NewtonScc85c30::Channel::Attach(Read read, Write write, Active active, Detached detached, void* peer) {
    if (context) return false;
    readPeer = read;
    writePeer = write;
    peerReady = active;
    peerDetached = detached;
    context = peer;
    return true;
}

void NewtonScc85c30::Channel::Detach() {
    readPeer = nullptr;
    writePeer = nullptr;
    peerReady = nullptr;
    peerDetached = nullptr;
    context = nullptr;
    SetInputs(0);
}

void NewtonScc85c30::Channel::detachPeer() {
    const auto notify = peerDetached;
    auto* peer = context;
    Detach();
    if (notify) notify(peer);
}

void NewtonScc85c30::Channel::reset() {
    const auto savedNow = now;
    const auto savedInputs = inputs;
    const auto savedTransmit = externalTransmit;
    const auto read = readPeer;
    const auto write = writePeer;
    const auto active = peerReady;
    const auto detached = peerDetached;
    auto* peer = context;
    const uint32_t disableCount = disabled + unsigned(ReceiverEnabled());
    const auto send = sendFrame;
    auto* frames = frameContext;
    *this = {};
    sendFrame = send;
    frameContext = frames;
    now = savedNow;
    inputs = savedInputs;
    externalTransmit = savedTransmit;
    disabled = disableCount;
    if (peer) Attach(read, write, active, detached, peer);
}

bool NewtonScc85c30::Channel::SetInputs(uint8_t asserted) {
    const uint8_t changes = inputs ^ asserted;
    inputs = asserted;
    if (((changes & hostUartCts) && (wr[15] & 0x20)) ||
        ((changes & hostUartDcd) && (wr[15] & 8))) extPending = true;
    startTransmit(now);
    startReceive(now);
    return true;
}

bool NewtonScc85c30::Channel::ReceiverEnabled() const {
    return async() && (wr[3] & 1) && (!(wr[3] & 0x20) || (inputs & hostUartDcd) || loopback());
}

bool NewtonScc85c30::Channel::WantsInput() const {
    return ReceiverEnabled() && !loopback() && rxCount < rx.size();
}

bool NewtonScc85c30::Channel::canTransmit() const {
    return (async() || sdlc()) && (wr[5] & 8) && (!(wr[3] & 0x20) || (inputs & hostUartCts) || loopback());
}

HostUartMode NewtonScc85c30::Channel::Mode() const {
    constexpr unsigned clocks[] = {1, 16, 32, 64};
    const unsigned divider = clocks[wr[4] >> 6] * (2 * (unsigned(wr[12]) | (unsigned(wr[13]) << 8)) + 4);
    return {std::max(1u, serialClock / divider), unsigned(wr[4] & 15) | (unsigned(wr[5] & 0x60) << 4),
            ReceiverEnabled(), canTransmit()};
}

uint64_t NewtonScc85c30::Channel::frameClocks() const {
    if (sdlc()) return localTalkByteClocks;
    const unsigned stopHalfBits[] = {2, 2, 3, 4};
    const unsigned halfBits = 2 * (1 + rxBits[(wr[5] >> 5) & 3] + (wr[4] & 1)) + stopHalfBits[(wr[4] >> 2) & 3];
    const auto baud = Mode().baud;
    return (uint64_t(cpuHz) * halfBits + 2 * baud - 1) / (2 * baud);
}

void NewtonScc85c30::Channel::startTransmit(uint64_t clocks) {
    if (txAt || !txValid || !canTransmit()) return;
    txByte = txHolding;
    txExternal = externalTransmit;
    txValid = false;
    txAt = clocks + frameClocks();
    txPending = true;
}

void NewtonScc85c30::Channel::startReceive(uint64_t clocks) {
    if (rxAt || !WantsInput() || !peerReady || !peerReady(context)) return;
    const auto value = readPeer(context);
    if (value == hostUartNone) return;
    rxByte = uint8_t(value);
    rxAt = clocks + frameClocks();
}

void NewtonScc85c30::Channel::startFrameReceive(uint64_t clocks) {
    if (!rxAt && inPos < inSize && sdlcReceiveEnabled()) {
        rxByte = inFrame[inPos++];
        rxAt = clocks + localTalkByteClocks;
    }
}

void NewtonScc85c30::Channel::finishFrame() {
    closing = false;
    if (outSize >= 3 && !outOverflow) {
        auto& lab = frondLab::Current();
        if (sendFrame && lab.localTalkOnline) {
            if (outFrame[2] == 0x84 && lab.localTalkNoCts) --lab.localTalkNoCts;
            else if (lab.localTalkDrop) --lab.localTalkDrop;
            else sendFrame(outFrame.data(), outSize, frameContext);
        }
    }
    outSize = 0;
    outOverflow = false;
}

void NewtonScc85c30::Channel::abortFrame() {
    if (sdlc()) {
        txAt = 0;
        txValid = false;
    }
    outSize = 0;
    outOverflow = false;
    closing = false;
    underrun = true;
}

bool NewtonScc85c30::canReceiveLocalTalk() const {
    const auto& channel = channels[0];
    return channel.sdlcReceiveEnabled() && !channel.inSize && !channel.eof;
}

bool NewtonScc85c30::takeLocalTalkDmaByte(unsigned index, uint8_t& value) {
    auto& channel = channels[index];
    if (!channel.sdlcReceiveEnabled() || (channel.wr[1] & 0xe0) != 0xe0 || !channel.rxCount) return false;
    // DMA keeps both FCS bytes. The last byte also stays available to the
    // guest's special receive interrupt until it reads the status.
    if (channel.eof && channel.rxCount == 1) {
        if (channel.eofDmaTransferred) return false;
        channel.eofDmaTransferred = true;
        value = channel.rx[0];
    } else value = channel.readData();
    return true;
}

bool NewtonScc85c30::receiveLocalTalk(const uint8_t* frame, std::size_t size) {
    if (!frondLab::Current().localTalkOnline || size < 3 || size > maxLocalTalkFrame || !canReceiveLocalTalk()) return false;
    auto& channel = channels[0];
    if ((channel.wr[3] & 4) && frame[0] != channel.wr[6] && frame[0] != 0xff) return false;
    std::copy_n(frame, size, channel.inFrame.begin());
    uint16_t fcs = 0xffff;
    for (std::size_t i = 0; i < size; ++i) {
        fcs ^= frame[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            fcs = uint16_t((fcs >> 1) ^ ((fcs & 1) ? 0x8408 : 0));
    }
    fcs ^= 0xffff;
    channel.inFrame[size] = uint8_t(fcs);
    channel.inFrame[size + 1] = uint8_t(fcs >> 8);
    channel.inSize = uint32_t(size + 2);
    channel.inPos = 0;
    channel.startFrameReceive(channel.now);
    return true;
}

void NewtonScc85c30::setLocalTalk(SendFrame send, void* context) {
    channels[0].sendFrame = send;
    channels[0].frameContext = context;
}

void NewtonScc85c30::Channel::receiveByte(uint8_t value) {
    if (!ReceiverEnabled() && !sdlcReceiveEnabled()) return;
    if (rxCount == rx.size()) errors |= 0x20;
    else {
        const unsigned mask = (1u << rxBits[wr[3] >> 6]) - 1;
        rx[rxCount++] = uint8_t(value & mask);
    }
}

void NewtonScc85c30::Channel::advance(uint64_t clocks) {
    for (;;) {
        const auto next = nextEventClock();
        if (next > clocks) break;
        if (rxAt == next) {
            rxAt = 0;
            receiveByte(rxByte);
            if (sdlc()) {
                if (inPos == inSize) {
                    inPos = inSize = 0;
                    eof = true;
                    eofDmaTransferred = false;
                } else startFrameReceive(next);
            } else startReceive(next);
        }
        if (txAt == next) {
            txAt = 0;
            if (sdlc()) {
                if (closing) finishFrame();
                else {
                    if (outSize < outFrame.size()) outFrame[outSize++] = txByte;
                    else outOverflow = true;
                    if (!txValid) {
                        if (!underrun && (wr[5] & 1)) {
                            closing = true;
                            txAt = next + 3 * localTalkByteClocks;
                        } else abortFrame();
                        if (wr[15] & 0x40) extPending = true;
                        underrun = true;
                    }
                }
                startTransmit(next);
                continue;
            }
            const unsigned mask = (1u << rxBits[(wr[5] >> 5) & 3]) - 1;
            const auto value = uint8_t(txByte & mask);
            if (loopback()) receiveByte(value);
            else if (txExternal && writePeer) writePeer(value, context);
            startTransmit(next);
        }
    }
    now = clocks;
}

uint8_t NewtonScc85c30::Channel::status() const {
    return uint8_t((rxCount ? 1 : 0) | (!txValid ? 4 : 0) |
                   ((inputs & hostUartDcd) ? 8 : 0) | ((inputs & hostUartCts) ? 0x20 : 0) |
                   ((sdlc() && !inSize && !eof) ? 0x10 : 0) | ((sdlc() && underrun) ? 0x40 : 0));
}

uint8_t NewtonScc85c30::Channel::pending() const {
    const unsigned rxMode = (wr[1] >> 3) & 3;
    const bool rxIrq = (rxCount && (rxMode == 2 || (rxMode == 1 && firstReceive))) || (rxMode && (errors || eof));
    return uint8_t((rxIrq ? 4 : 0) | ((wr[1] & 2) && txPending ? 2 : 0) |
                   ((wr[1] & 1) && extPending ? 1 : 0));
}

uint8_t NewtonScc85c30::Channel::readData() {
    if (!rxCount) return 0;
    const auto value = rx[0];
    firstReceive = false;
    std::move(rx.begin() + 1, rx.begin() + rxCount, rx.begin());
    --rxCount;
    // The next character starts at this instruction's clock.
    startReceive(now);
    return value;
}

void NewtonScc85c30::Channel::writeData(uint8_t value) {
    if (txValid) return;
    txHolding = value;
    txValid = true;
    txPending = false;
    startTransmit(now);
}

void NewtonScc85c30::Channel::writeRegister(unsigned index, uint8_t value) {
    const bool before = ReceiverEnabled();
    const bool wasSdlc = sdlc();
    const bool wasSdlcReceive = sdlcReceiveEnabled();
    if (index == 4 && wasSdlc && (value & 0x3c) != 0x20) abortFrame();
    wr[index] = value;
    if (wasSdlcReceive && !sdlcReceiveEnabled()) {
        inPos = inSize = 0;
        rxCount = 0;
        rxAt = 0;
        eof = false;
    }
    if (before && !ReceiverEnabled()) {
        ++disabled;
        rxCount = 0;
        rxAt = 0;
    }
    startReceive(now);
    startTransmit(now);
}

uint64_t NewtonScc85c30::Channel::nextEventClock() const {
    return std::min(rxAt ? rxAt : UINT64_MAX, txAt ? txAt : UINT64_MAX);
}

uint8_t NewtonScc85c30::access(unsigned index, bool data, bool write, uint8_t value, uint64_t clocks) {
    auto& channel = channels[index];
    channel.advance(clocks);
    if (data) {
        if (write) channel.writeData(value);
        else return channel.readData();
        return 0;
    }
    const auto selected = channel.selected;
    channel.selected = 0;
    if (!write) {
        switch (selected) {
            case 1: return uint8_t(channel.errors |
                                   (channel.eof && channel.rxCount <= 1 ? endOfFrame | residueEightBits : 0) |
                                   (!channel.txAt && !channel.txValid ? 1 : 0));
            case 2: {
                if (index == 0) return vector;
                unsigned status = 6;
                for (unsigned i = 0; i < channels.size(); ++i) {
                    const auto bits = channels[i].pending();
                    if (!bits) continue;
                    status = (i == 0 ? 8 : 0) | (bits & 4 ? ((channels[i].errors || (channels[i].eof && channels[i].rxCount <= 1)) ? 6 : 4) : bits & 2 ? 0 : 2);
                    break;
                }
                if (master & 0x10)
                    return uint8_t((vector & 0x8f) | ((status & 2) << 5) | ((status & 4) << 3) | ((status & 8) << 1));
                return uint8_t((vector & 0xf1) | status);
            }
            case 3: return index == 0 ? pending() : 0;
            case 8: return channel.readData();
            case 12: case 13: case 15: return channel.wr[selected];
            default: return channel.status();
        }
    }
    switch (selected) {
        case 0:
            channel.selected = uint8_t((value & 7) | ((value & 0x38) == 8 ? 8 : 0));
            if ((value & 0xc0) == 0xc0 && channel.sdlc()) channel.underrun = false;
            switch (value & 0x38) {
                case 0x18: if (channel.sdlc()) channel.abortFrame(); break;
                case 0x10: channel.extPending = false; break;
                case 0x20: channel.firstReceive = true; break;
                case 0x28: channel.txPending = false; break;
                case 0x30: channel.errors = 0; channel.eof = false; break;
            }
            break;
        case 2: vector = value; break;
        case 8: channel.writeData(value); break;
        case 9:
            master = value & 0x3f;
            if (value & 0x80) resetChannel(0);
            if (value & 0x40) resetChannel(1);
            break;
        default: channel.writeRegister(selected, value);
    }
    return 0;
}

void NewtonScc85c30::resetChannel(unsigned channel) { channels[channel].reset(); }

void NewtonScc85c30::advance(uint64_t clocks) {
    for (auto& channel : channels) channel.advance(clocks);
}

uint64_t NewtonScc85c30::nextEventClock() const {
    return std::min(channels[0].nextEventClock(), channels[1].nextEventClock());
}
