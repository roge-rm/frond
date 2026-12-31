#include "sa1110_dma.h"

#include "soc_SA11x0.h"

bool Sa1110Dma::access(uint32_t (&channel)[8], unsigned reg, bool write, uint32_t& value) {
    auto& status = channel[3];
    if (reg == 1 || reg == 2) {
        if (!write) return false;
        if (reg == 1) {
            if (value & startA) status &= ~doneA;
            if (value & startB) status &= ~doneB;
            status |= value & (run | irqEnable | startA | startB);
            const unsigned started = status & (startA | startB);
            if (started == startB) status |= bufferInUse;
            else if (started == startA) status &= ~bufferInUse;
        } else status &= ~(value & 0x7f);
        return true;
    }
    if (!write) {
        value = channel[reg];
        return true;
    }
    if (reg == 3) return false;
    if (reg == 0 && (status & run)) return true;
    if (reg >= 4 && (status & (reg >= 6 ? startB : startA))) return true;
    if (reg == 0) value &= ~2u;  // The B4 stepping dropped big-endian DMA.
    channel[reg] = (reg == 5 || reg == 7) ? value & 0x1fff : value;
    return true;
}

bool Sa1110Dma::transfer(uint32_t (&channel)[8], const Memory& memory, const Ready& ready,
                         const Device& device) {
    auto& status = channel[3];
    const auto oldStatus = status;
    const unsigned request = (channel[0] >> 4) & 15;
    const bool receive = channel[0] & 1;
    const unsigned width = (channel[0] & 8) ? 2 : 1;
    while ((status & run) && (status & (startA | startB))) {
        const bool b = (status & startB) && ((status & bufferInUse) || !(status & startA));
        auto& address = channel[b ? 6 : 4];
        auto& remaining = channel[b ? 7 : 5];
        if (remaining) {
            if (!ready(request, receive)) break;
            uint32_t data = 0;
            if (receive) device(request, true, data);
            if (remaining < width || (address % width) || !memory(address, width, receive, data)) {
                status = (status & ~run) | error;
                break;
            }
            if (!receive) device(request, false, data);
            address += width;
            remaining -= width;
        }
        if (!remaining) {
            status &= ~(b ? startB | bufferInUse : startA);
            status |= b ? doneB : doneA | bufferInUse;
        }
    }
    return oldStatus != status;
}

bool Sa11x0::dmaRequestLive(unsigned request) const {
    return liveDmaUsb || (jornadaSerial && request >= 6 && request <= 9) ||
           (mcpAudioTransfer && (request == 10 || request == 11));
}

bool Sa11x0::dmaChannelLive(const uint32_t (&channel)[8]) const {
    return dmaRequestLive((channel[0] >> 4) & 15);
}

uint32_t Sa11x0::dmaInterrupts() const {
    if (!liveDmaUsb && !jornadaSerial && !mcpAudioTransfer) return 0;
    uint32_t mask = 0;
    for (unsigned n = 0; n < 6; ++n) {
        if (!dmaChannelLive(dma[n])) continue;
        const uint32_t status = dma[n][3];
        if ((status & Sa1110Dma::irqEnable) && (status & (Sa1110Dma::error | Sa1110Dma::doneA | Sa1110Dma::doneB)))
            mask |= 1u << (20 + n);
    }
    return mask;
}

namespace {
bool dmaChannelArmed(const uint32_t (&channel)[8]) {
    const uint32_t state = channel[3];
    return (state & Sa1110Dma::run) && (state & (Sa1110Dma::startA | Sa1110Dma::startB));
}
}

bool Sa11x0::dmaArmed() const {
    if ((!liveDmaUsb && !jornadaSerial && !mcpAudioTransfer) || !dmaMemory || sleep) return false;
    for (const auto& channel : dma)
        if (dmaChannelLive(channel) && dmaChannelArmed(channel)) return true;
    return false;
}

bool Sa11x0::dmaNeedsStep() const {
    if (liveDmaUsb || !jornadaSerial) return dmaArmed();
    if (!dmaMemory || sleep) return false;
    for (const auto& channel : dma) {
        if (!dmaChannelLive(channel) || !dmaChannelArmed(channel)) continue;
        const uint32_t state = channel[3];
        const bool b = (state & Sa1110Dma::startB) &&
                       ((state & Sa1110Dma::bufferInUse) || !(state & Sa1110Dma::startA));
        if (!channel[b ? 7 : 5]) return true;

        // The FIFO can change at the next serial or audio event, or on MMIO.
        const unsigned request = (channel[0] >> 4) & 15;
        if (request == 10 || request == 11) {
            const auto bit = request == 11 ? Sa11x0McpAudio::receiveRequest : Sa11x0McpAudio::transmitRequest;
            if (mcpAudio.status(mcp[0] & Sa11x0McpAudio::enabledBit) & bit) return true;
        } else {
            const auto& uart = uarts[(request - 4) / 2];
            if ((request & 1) ? uart.rx.size() >= 8 : uart.tx.size() <= 4) return true;
        }
    }
    return false;
}

bool Sa11x0::serviceDma() {
    if (!dmaArmed()) return false;

    // UART DMA starts at the FIFO service threshold and moves up to four bytes.
    // Leave the receive tail for the guest's receiver-idle interrupt.
    std::array<unsigned, 3> uartReceive{}, uartTransmit{};
    for (unsigned i = 0; i < uartReceive.size(); ++i) {
        uartReceive[i] = uarts[i].rx.size() >= 8 ? 4 : 0;
        uartTransmit[i] = uarts[i].tx.size() <= 4 ? 4 : 0;
    }
    const auto ready = [this, &uartReceive, &uartTransmit](unsigned request, bool receive) {
        if ((request & 1) != unsigned(receive)) return false;
        if (request == 10 || request == 11) {
            const auto bit = receive ? Sa11x0McpAudio::receiveRequest : Sa11x0McpAudio::transmitRequest;
            return mcpAudioTransfer && (mcpAudio.status(mcp[0] & Sa11x0McpAudio::enabledBit) & bit);
        }
        if (!dmaRequestLive(request)) return false;
        if (request == 14)
            return sspExternalWordRate && sspExternalWordRate() && (sspControl[0] & 0x80) && sspTx.size() <= 4;
        if (request <= 1) return udc.dmaReady(receive);
        if (request < 4 || request > 9) return false;
        const unsigned port = (request - 2) / 2;
        return receive ? uartReceive[port - 1] && uartRxEnabled(port) :
                         uartTransmit[port - 1] && uartTxEnabled(port);
    };
    const auto device = [this, &uartReceive, &uartTransmit](unsigned request, bool receive, uint32_t& value) {
        if (request == 10 || request == 11) {
            if (receive) value = mcpAudio.read();
            else mcpAudio.write(value);
        } else if (request == 14) accessSerial(0x8007006c, true, value);
        else if (request <= 1) udc.access(0x28, !receive, value);
        else {
            const unsigned uart = (request - 4) / 2;
            --(receive ? uartReceive[uart] : uartTransmit[uart]);
            uarts[uart].access(0x14, !receive, value);
        }
    };
    bool changed = false;
    for (auto& channel : dma)
        if (dmaChannelLive(channel) && dmaChannelArmed(channel))
            changed |= Sa1110Dma::transfer(channel, dmaMemory, ready, device);
    return changed;
}
