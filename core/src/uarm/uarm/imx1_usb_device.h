#ifndef FROND_IMX1_USB_DEVICE_H
#define FROND_IMX1_USB_DEVICE_H

#include <algorithm>
#include <array>
#include <cstdint>

#include "../../common/UsbPacketResult.h"

// The i.MX1's USB device controller at 0x00212000 (chapter 28), as the CLIÉ TJ's two USB libraries drive it. It
// answers the standard requests itself and hands the software GET_DESCRIPTOR, SET_DESCRIPTOR, SYNCH_FRAME and the
// class and vendor ones. Endpoint n of the bus is FIFO n: the ROM sets it up that way.
// ASSUMPTION "i.MX1 USB timing": a packet moves at once, between guest slices, and a reset ends at once.
class Imx1UsbDevice {
   public:
    static constexpr unsigned endpoints = 6, firstInterrupt = 47, firstDmaRequest = 21;
    static bool owns(uint32_t address) { return (address & 0xfffff000) == 0x00212000; }
    static uint32_t fifoAddress(unsigned n) { return 0x0021203c + 0x30 * n; }
    // Endpoints 1 to 5 ask for DMA with requests 21 to 25. 0 for any other.
    static unsigned dmaEndpoint(uint32_t request) {
        return request >= firstDmaRequest && request < firstDmaRequest + endpoints - 1 ? request - firstDmaRequest + 1 : 0;
    }

    enum class Access { ok, unmapped, width, sideEffect };

    Access access(uint32_t offset, uint32_t size, bool write, uint32_t& value) {
        if (offset >= 0x30 && offset < 0x30 + 0x30 * endpoints) return endpointAccess((offset - 0x30) / 0x30, (offset - 0x30) % 0x30, size, write, value);
        if (offset & 3 || size != 4) return Access::width;
        if (offset > 0x2c) return Access::unmapped;
        if (!write) {
            switch (offset) {
                case 0x00: value = frame; break;
                case 0x04: value = 0x110; break;
                case 0x08: value = status(); break;
                case 0x0c: value = control; break;
                // Never busy. The configuration bit stays up until the 55 bytes are in.
                case 0x10: value = configurationLeft ? 0x80000000 : 0; break;
                case 0x18: value = interrupts; break;
                case 0x1c: value = mask; break;
                case 0x24: value = enable; break;
                default: value = 0;
            }
            return Access::ok;
        }
        switch (offset) {
            case 0x0c:
                control = value & 0x7f & ~resumeBit;
                break;
            case 0x14:
                if (configurationLeft) --configurationLeft;
                break;
            case 0x18: interrupts &= ~value; break;
            case 0x1c: mask = value & 0x800000ff; break;
            case 0x24:
                if (value & 0x80000000) reset();
                enable = value & 0x7fffffff;
                break;
            default: break;
        }
        return Access::ok;
    }

    // The controller as after its reset bit. The pull-up and the clock are outside it.
    void reset() {
        const bool up = pullUp, clocked = clock;
        const uint32_t count = enables;
        const bool was = wasListening;
        *this = {};
        pullUp = up;
        clock = clocked;
        enables = count;
        wasListening = was;
    }
    // The bits of interrupt sources 47 to 53: endpoints 0 to 5, then the device.
    uint32_t interruptLines() const {
        uint32_t lines = interrupts & ~mask ? 1u << endpoints : 0;
        for (unsigned n = 0; n < endpoints; ++n)
            if (ep[n].interrupts & ~ep[n].mask) lines |= 1u << n;
        return lines;
    }

    // The board's side: the pull-up on D+, which the cable's power reaches, and GCCR's clock.
    void setConnection(bool pulledUp, bool clocked) {
        pullUp = pulledUp;
        clock = clocked;
        const bool now = listening();
        if (now && !wasListening) ++enables;
        if (!now && wasListening) dropBus();
        wasListening = now;
    }

    // The host's side, between guest slices.
    bool listening() const { return pullUp && clock && (enable & 0x40000000) && (control & 8); }
    uint32_t enableCount() const { return enables; }
    uint8_t address() const { return busAddress; }
    void busFrame() { frame = (frame + 1) & 0x7ff; }
    bool busReset() {
        if (!listening()) return false;
        dropBus();
        interrupts |= resetStart | resetStop;
        return true;
    }
    UsbPacketResult setup(const uint8_t* data) {
        if (!listening()) return UsbPacketResult::Timeout;
        auto& zero = ep[0];
        zero.flush();
        zero.status &= ~(stallBit | zeroLengthBit);
        control &= ~(commandOver | commandError);
        requestIn = data[0] & 0x80;
        reply = replySent = requestLeft = 0;
        hardware = standardRequest(data);
        earlyStatus = false;
        if (hardware == Hardware::none) {
            for (unsigned n = 0; n < 8; ++n) zero.push(data[n]);
            requestLeft = 8;
            zero.endFrame();
            zero.interrupts |= deviceRequest | endOfFrame | (data[6] | data[7] ? 0u : endOfTransfer);
        }
        return UsbPacketResult::Ack;
    }
    UsbPacketResult controlOut(const uint8_t* data, unsigned size) {
        if (!listening()) return UsbPacketResult::Timeout;
        if (hardware == Hardware::stall || stalled(0)) return UsbPacketResult::Stall;
        if (requestIn) {
            // The status stage of a read. A host may stop before it has all the software has queued.
            if (size) return UsbPacketResult::Unsupported;
            if (hardware == Hardware::done || (control & commandOver)) {
                endControl();
                return UsbPacketResult::Ack;
            }
            if (!earlyStatus) {
                earlyStatus = true;
                ep[0].flush();
                ep[0].interrupts |= endOfTransfer;
            }
            return UsbPacketResult::Nak;
        }
        if (hardware == Hardware::done) return UsbPacketResult::Stall;
        return take(0, data, size);
    }
    UsbPacketResult controlIn(uint8_t* data, unsigned* size, bool consume) {
        if (!listening()) return UsbPacketResult::Timeout;
        if (hardware == Hardware::stall || stalled(0)) return UsbPacketResult::Stall;
        if (hardware == Hardware::done) {
            const unsigned length = requestIn ? reply - replySent : 0;
            *size = length;
            if (!consume) return UsbPacketResult::Ack;
            for (unsigned n = 0; n < length; ++n) data[n] = replyBytes[replySent + n];
            replySent = reply;
            if (!requestIn) {
                busAddress = nextAddress;
                endControl();
            }
            return UsbPacketResult::Ack;
        }
        // The request itself is still in the FIFO until the software has read it.
        if (requestLeft) return UsbPacketResult::Nak;
        if (!requestIn) {
            // The status stage of a write, once the software has ended the request.
            if (!(control & commandOver) && !(ep[0].status & zeroLengthBit)) return UsbPacketResult::Nak;
            *size = 0;
            if (consume) endControl();
            return UsbPacketResult::Ack;
        }
        return give(0, data, size, consume);
    }
    UsbPacketResult endpointOut(unsigned n, const uint8_t* data, unsigned size) {
        if (!listening()) return UsbPacketResult::Timeout;
        if (!n || n >= endpoints || in(n) || size > packet(n)) return UsbPacketResult::Unsupported;
        return stalled(n) ? UsbPacketResult::Stall : take(n, data, size);
    }
    bool outReady(unsigned n, unsigned size) const {
        return n && n < endpoints && !in(n) && ep[n].count + size <= fifoSize(n);
    }
    UsbPacketResult endpointIn(unsigned n, uint8_t* data, unsigned* size, bool consume) {
        if (!listening()) return UsbPacketResult::Timeout;
        if (!n || n >= endpoints || !in(n)) return UsbPacketResult::Unsupported;
        return stalled(n) ? UsbPacketResult::Stall : give(n, data, size, consume);
    }

    // An IN endpoint has a whole packet waiting.
    bool packetReady() const {
        for (unsigned n = 1; n < endpoints; ++n)
            if (in(n) && (ep[n].ends || ep[n].count >= packet(n))) return true;
        return false;
    }

    // DMA on endpoint n's FIFO. Bytes are in memory order with ENDIAN set, else each word's top byte goes first.
    bool dmaDirection(unsigned n, bool toFifo) const { return n && n < endpoints && in(n) == toFifo; }
    uint32_t dmaBytes(unsigned n, bool toFifo) const { return toFifo ? (fifoSize(n) - ep[n].count) & ~3u : ep[n].count; }
    bool dmaLittleEndian() const { return enable & 0x10000000; }
    void dmaPush(unsigned n, uint8_t byte) { ep[n].push(byte); }
    uint8_t dmaPop(unsigned n) { return ep[n].pop(); }
    // The last byte of a transfer into a FIFO in the DMA's end-of-burst mode ends a frame.
    void dmaEnd(unsigned n, bool toFifo) { if (toFifo) ep[n].endFrame(); }

    template <class A> void state(A& a) {
        a.Do32(frame).Do32(control).Do32(interrupts).Do32(mask).Do32(enable).Do32(configurationLeft).Do32(configuration).Do32(enables);
        a.Do8(busAddress).Do8(nextAddress).Do8(reply).Do8(replySent).Do8(requestLeft).DoBuffer(replyBytes, 2).DoBuffer(alternate, 4);
        a.DoBool(requestIn).DoBool(earlyStatus).DoBool(wasListening).DoBool(pullUp).DoBool(clock);
        uint8_t mode = uint8_t(hardware);
        a.Do8(mode);
        hardware = Hardware(mode);
        for (auto& e : ep) {
            a.Do32(e.status).Do32(e.interrupts).Do32(e.mask).Do32(e.fifoControl).DoBuffer32(e.other, 5).Do32(e.count);
            a.Do64(e.ends).DoBuffer(e.bytes, 64);
            a.Require(e.count <= 64, "usb fifo");
        }
        a.Require(configurationLeft <= 55 && mode <= 2 && reply <= 2 && replySent <= reply && requestLeft <= 8 && !(configuration & ~3u), "usb device");
    }

   private:
    static constexpr uint32_t commandOver = 0x40, commandError = 0x20, resumeBit = 1;
    static constexpr uint32_t resetStop = 1u << 5, resetStart = 1u << 4, configurationChanged = 1;
    static constexpr uint32_t endOfFrame = 1, deviceRequest = 2, endOfTransfer = 4;
    static constexpr uint32_t stallBit = 1, flushBit = 2, zeroLengthBit = 4;
    // Bit 29 of a FIFO's control: the next byte written ends a frame.
    static constexpr uint32_t lastByte = 1u << 29;
    enum class Hardware : uint8_t { none, done, stall };

    struct Endpoint {
        // Type, size and direction with the stall and zero length bits.
        uint32_t status = 0, interrupts = 0, mask = 0x1ff, fifoControl = 0x01000000;
        // Last read and write frame pointers, alarm, read and write pointers: kept and read back.
        uint32_t other[5] = {};
        uint8_t bytes[64] = {};
        uint32_t count = 0;
        // Bit n is set where byte n ends a frame.
        uint64_t ends = 0;

        void flush() { count = 0; ends = 0; }
        void push(uint8_t byte) {
            if (count == 64) return;
            bytes[count++] = byte;
        }
        void endFrame() { if (count) ends |= uint64_t(1) << (count - 1); }
        uint8_t pop() {
            if (!count) return 0;
            const uint8_t byte = bytes[0];
            drop(1);
            return byte;
        }
        void drop(uint32_t n) {
            std::copy(bytes + n, bytes + count, bytes);
            count -= n;
            ends = n >= 64 ? 0 : ends >> n;
        }
    };

    static uint32_t fifoSize(unsigned n) { return n == 1 || n == 2 ? 64 : 32; }
    uint32_t packet(unsigned n) const { return 8u << ((ep[n].status >> 5) & 3); }
    bool in(unsigned n) const { return ep[n].status & 0x80; }
    bool stalled(unsigned n) const { return ep[n].status & stallBit; }
    // STAT: the configuration, interface 0 and its alternate setting.
    uint32_t status() const { return (configuration << 5) | (alternate[0] & 7); }

    Access endpointAccess(unsigned n, uint32_t offset, uint32_t size, bool write, uint32_t& value) {
        auto& e = ep[n];
        if ((offset & ~3u) == 0x0c) {
            if (size == 4 ? offset != 0x0c : size == 2 ? offset & 1 : size != 1) return Access::width;
            if (!write) value = 0;
            const bool little = dmaLittleEndian();
            for (uint32_t i = 0; i < size; ++i) {
                const unsigned shift = 8 * (little ? i : size - 1 - i);
                if (!write) {
                    value |= uint32_t(e.pop()) << shift;
                    if (!n && requestLeft) --requestLeft;
                    continue;
                }
                if (e.count >= fifoSize(n)) { e.fifoControl |= overflow; break; }
                e.push(uint8_t(value >> shift));
            }
            if (write && (e.fifoControl & lastByte)) {
                e.endFrame();
                e.fifoControl &= ~lastByte;
            }
            return Access::ok;
        }
        if (size != 4 || (offset & 3)) return Access::width;
        switch (offset) {
            case 0x00:
                if (write) {
                    e.status = value & 0xfd;
                    if (value & flushBit) {
                        e.flush();
                        if (!n) requestLeft = 0;
                    }
                } else value = e.status | (e.count << 16);
                break;
            case 0x04:
                if (write) e.interrupts &= ~value;
                else value = e.interrupts;
                break;
            case 0x08:
                if (write) e.mask = value & 0x1ff;
                else value = e.mask;
                break;
            case 0x10: {
                // Writing the error bits clears them.
                if (write) { if (value & 0x00700000) e.fifoControl &= ~overflow; break; }
                const uint32_t space = fifoSize(n) - e.count;
                value = (e.fifoControl & overflow ? 1u << 20 | 1u << 22 : 0) | (e.ends ? 1u << 19 : 0) | (!space ? 1u << 18 : 0) |
                        ((in(n) ? e.count : space) <= (e.other[2] & 63) ? 1u << 17 : 0) | (!e.count ? 1u << 16 : 0);
                break;
            }
            case 0x14:
                if (write) e.fifoControl = (value & 0x2f000000) | (e.fifoControl & overflow);
                else value = e.fifoControl & ~overflow;
                break;
            case 0x18: case 0x1c: case 0x20: case 0x24: case 0x28: {
                uint32_t& word = e.other[(offset - 0x18) / 4];
                if (write) word = value & 0x3f;
                else value = word;
                break;
            }
            default: return Access::unmapped;
        }
        return Access::ok;
    }

    // A packet from the host into FIFO n.
    UsbPacketResult take(unsigned n, const uint8_t* data, unsigned size) {
        auto& e = ep[n];
        if (size > fifoSize(n)) return UsbPacketResult::Unsupported;
        if (e.count + size > fifoSize(n)) return UsbPacketResult::Nak;
        for (unsigned i = 0; i < size; ++i) e.push(data[i]);
        if (size) e.endFrame();
        e.interrupts |= endOfFrame | (size < packet(n) ? endOfTransfer : 0);
        return UsbPacketResult::Ack;
    }
    // The packet FIFO n has ready: up to the end of a frame, or a full one.
    UsbPacketResult give(unsigned n, uint8_t* data, unsigned* size, bool consume) {
        auto& e = ep[n];
        const uint32_t most = packet(n);
        uint32_t length = 0;
        while (length < e.count && length < most && !(length && (e.ends >> (length - 1) & 1))) ++length;
        const bool ended = length && (e.ends >> (length - 1) & 1);
        if (length < most && !ended && (e.count || !(e.status & zeroLengthBit))) return UsbPacketResult::Nak;
        *size = length;
        if (!consume) return UsbPacketResult::Ack;
        std::copy(e.bytes, e.bytes + length, data);
        e.drop(length);
        if (!length) e.status &= ~zeroLengthBit;
        e.interrupts |= endOfFrame | (length < most ? endOfTransfer : 0);
        return UsbPacketResult::Ack;
    }
    void endControl() {
        ep[0].flush();
        ep[0].status &= ~zeroLengthBit;
        control &= ~(commandOver | commandError);
        hardware = Hardware::none;
        earlyStatus = false;
    }
    void dropBus() {
        for (auto& e : ep) e.flush();
        endControl();
        busAddress = nextAddress = 0;
        configuration = 0;
        std::fill(std::begin(alternate), std::end(alternate), uint8_t(0));
        requestIn = false;
    }
    // The requests the controller answers without the software.
    Hardware standardRequest(const uint8_t* data) {
        if (data[0] & 0x60) return Hardware::none;
        const unsigned recipient = data[0] & 31, target = data[4] & 15;
        const auto answer = [this](uint8_t first, uint8_t length) {
            replyBytes[0] = first;
            replyBytes[1] = 0;
            reply = length;
            return Hardware::done;
        };
        nextAddress = busAddress;
        switch (data[1]) {
            case 0:
                return answer(recipient == 2 && target < endpoints && stalled(target) ? 1 : 0, 2);
            case 1:
            case 3:
                if (recipient == 2 && !data[2]) {
                    if (target >= endpoints) return Hardware::stall;
                    ep[target].status = (ep[target].status & ~stallBit) | (data[1] == 3 ? stallBit : 0);
                }
                return Hardware::done;
            case 5:
                nextAddress = data[2] & 0x7f;
                return Hardware::done;
            case 8: return answer(uint8_t(configuration), 1);
            case 9:
                configuration = data[2] & 3;
                interrupts |= configurationChanged;
                return Hardware::done;
            case 10: return answer(alternate[data[4] & 3], 1);
            case 11:
                alternate[data[4] & 3] = data[2] & 7;
                interrupts |= configurationChanged;
                return Hardware::done;
            default: return Hardware::none;
        }
    }

    static constexpr uint32_t overflow = 1;
    uint32_t frame = 0, control = 0, interrupts = 0, mask = 0x800000ff, enable = 0, configurationLeft = 55, configuration = 0;
    uint32_t enables = 0;
    uint8_t busAddress = 0, nextAddress = 0, reply = 0, replySent = 0, requestLeft = 0, replyBytes[2] = {}, alternate[4] = {};
    bool requestIn = false, earlyStatus = false, wasListening = false, pullUp = false, clock = false;
    Hardware hardware = Hardware::none;
    std::array<Endpoint, endpoints> ep{};
};

#endif
