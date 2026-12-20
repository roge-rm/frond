#include "magiccap_ir.h"

#include <algorithm>

namespace MagicCap {
namespace {

constexpr uint8_t escape = 0xff;
constexpr uint8_t literal = 0;
constexpr uint8_t end = 1;

}  // namespace

uint16_t Infrared::status() const {
    return control | (wireActive ? 0x0420 : 0);
}

void Infrared::writeControl(uint16_t value) {
    const bool wasReceiving = receiving();
    const bool wasPowered = powered();
    control = value & ~0x0020;  // The receive activity bit is an input.
    if ((wasReceiving != receiving() || wasPowered != powered()) && hooks && hooks->modeChanged)
        hooks->modeChanged(hooks->context);
    if (!transmitting() && !remote()) txTrailer = false;
}

void Infrared::writeData(uint16_t value) {
    txWord = value;
    txPending = true;
}

uint16_t Infrared::readData() {
    return rxWord;
}

void Infrared::attach(const SerialHostHooks* peer) {
    hooks = peer;
    frameSize = frameRead = 0;
    frameReady = frameOverflow = completePending = wireEscape = wireActive = false;
}

void Infrared::reset() {
    const auto* peer = hooks;
    attach(peer);
    if (peer && peer->replaced) peer->replaced(peer->context);
    control = txWord = rxWord = 0;
    txPending = txTrailer = false;
    countdown = 0;
}

void Infrared::send(uint16_t value) {
    if (!hooks || !hooks->write) return;
    if (value == 0x100) {
        if (!txTrailer) {
            hooks->write(escape, hooks->context);
            hooks->write(end, hooks->context);
        }
        txTrailer = true;
        return;
    }
    txTrailer = false;
    if (value == escape) hooks->write(escape, hooks->context);
    hooks->write(value == escape ? literal : uint8_t(value), hooks->context);
}

bool Infrared::receiveFrame() {
    if (!hooks || !hooks->pending || !hooks->read || frameReady) return false;
    // Framing on the host byte link preserves the ASIC's out-of-band end marker.
    for (unsigned budget = 0; budget < 32 && hooks->pending(hooks->context); ++budget) {
        auto value = hooks->read(hooks->context);
        if (value > 0xff) break;
        if (wireEscape) {
            wireEscape = false;
            if (value == end) {
                frameReady = frameSize && !frameOverflow;
                if (!frameReady) frameSize = 0;
                frameOverflow = false;
                return frameReady;
            }
            if (value != literal) {
                frameOverflow = true;
                continue;
            }
            value = escape;
        } else if (value == escape) {
            wireEscape = true;
            continue;
        }
        if (frameSize < frame.size()) frame[frameSize++] = value;
        else frameOverflow = true;
    }
    return false;
}

uint16_t Infrared::advance(uint32_t cycles, uint32_t clockHz, uint16_t pending) {
    if (!txPending && !hooks) return 0;
    if (cycles < countdown) {
        countdown -= cycles;
        return 0;
    }
    const unsigned period = unsigned(uint64_t{clockHz} * 10 / baud);
    const unsigned overrun = cycles - countdown;
    countdown = period - overrun % period;
    if (txPending && (control & 0x8000) && (transmitting() || remote())) {
        txPending = false;
        if (remote()) {
            if (remoteLogger) remoteLogger(remoteContext, txWord);
            return remoteReady;
        }
        send(txWord);
        return transmitReady;
    }
    if (!receiving()) return 0;

    if (completePending && !(pending & receiveReady)) {
        completePending = false;
        return receiveComplete;
    }
    uint16_t interrupts = 0;
    if (receiveFrame()) interrupts = (control & 0x0200) ? receiveStart : receiveDetected;
    wireActive = frameReady;
    if (!frameReady || !(control & 0x8000) || (pending & receiveReady)) return interrupts;

    rxWord = uint16_t(frame[frameRead++]) << 8;
    if (frameRead < frameSize) rxWord |= frame[frameRead++];
    if (frameRead == frameSize) {
        wireActive = frameReady = false;
        frameRead = frameSize = 0;
        interrupts |= receiveEnd;
        completePending = true;
    }
    return interrupts | receiveReady;
}

unsigned Infrared::idleClocks(unsigned grant) const {
    if (!powered() || (!txPending && !hooks)) return grant;
    return std::min(grant, std::max(4u, (countdown + 3) & ~3u));
}

}  // namespace MagicCap
