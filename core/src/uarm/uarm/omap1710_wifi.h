#ifndef FROND_OMAP1710_WIFI_H
#define FROND_OMAP1710_WIFI_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <vector>

#include "net/WifiRouter.h"
#include "wifi_access_point.h"

struct Cx3110x {
    static constexpr unsigned powerGpio = 59, irqGpio = 36, selectGpio = 21;
    static constexpr unsigned mcbsp = 1;
    static constexpr uint32_t rxAddress = 0xfffb1002, txAddress = 0xfffb1006;

    explicit Cx3110x(bool driverAp = false) : driverAp(driverAp) {
        accessPoint.toStation = [this](const uint8_t* bytes, size_t size, unsigned channel, uint64_t now) {
            return receiveFrame(bytes, size, channel, now);
        };
        accessPoint.ethernetOut = [this](const uint8_t* bytes, size_t size) {
            if (router && !hostPaused) router->Input(bytes, size, clockNs);
        };
    }

    bool setNetwork(bool enabled) {
        if (!enabled) {
            router.reset();
            routerPoll = UINT64_MAX;
            accessPoint.reset();
            return true;
        }
        if (router) return true;
        auto network = std::make_unique<frondNet::WifiRouter>();
        network->Wireless();
        if (!network->Valid()) return false;
        router = std::move(network);
        routerPoll = clockNs;
        return true;
    }

    bool isPowered() const { return powered; }
    bool isSelected() const { return selected; }

    void pauseHost(bool paused) { hostPaused = paused; }
    void setClock(uint64_t now) { clockNs = now; }

    template <class A> void state(A& a) {
        accessPoint.state(a);
        stateQueue(a, packets, maxPackets, [&](auto& packet) { a.DoVector(packet, maxTransfer); });
        stateQueue(a, dmaInput, maxTransfer / 2, [&](auto& word) { a.Do16(word); });
        a.DoVector(writeBytes, maxTransfer);
        a.Do64(clockNs).Do64(scanDone).Do32(scanFrequency).Do32(enabledInterrupts).Do32(interrupts)
            .Do32(uploaded).Do32(channel).Do32(address).Do32(position).Do32(rxPosition).Do16(dmaLength)
            .DoBool(powered).DoBool(selected).DoBool(running).DoBool(header).DoBool(directionRead)
            .DoBool(readLength);
        a.Require(address <= 0x7f && position <= maxTransfer &&
                  (packets.empty() ? rxPosition == 0 : rxPosition <= packets.front().size()), "CX3110x transfer");
    }

    void setPins(bool power, bool select, uint64_t now) {
        clockNs = now;
        if (powered != power) {
            powered = power;
            selected = false;
            running = false;
            uploaded = 0;
            enabledInterrupts = interrupts = 0;
            channel = 0;
            routerPoll = UINT64_MAX;
            resetFifos();
            accessPoint.reset();
        }
        select = select && power;
        if (selected == select) return;
        if (!select && header) endTransaction();
        selected = select;
        header = false;
        writeBytes.clear();
        dmaInput.clear();
        position = 0;
    }

    uint16_t transfer(uint16_t word) {
        if (!selected) return 0;
        if (!header) {
            directionRead = word & 0x8000;
            address = (word >> 8) & 0x7f;
            header = true;
            return 0;
        }
        if (directionRead) {
            const auto byte = readByte();
            return byte | (readByte() << 8);
        }
        if (writeBytes.size() < maxTransfer) {
            writeBytes.push_back(uint8_t(word));
            writeBytes.push_back(uint8_t(word >> 8));
        }
        return 0;
    }

    bool dmaSelected() const { return selected && header && address == regDmaData; }
    bool dmaReadsChip() const { return directionRead; }

    void dmaTransmit(uint16_t word) {
        if (!directionRead) {
            transfer(word);
            return;
        }
        if (dmaInput.size() < maxTransfer / 2) dmaInput.push_back(transfer(word));
    }

    uint16_t dmaReceive() {
        if (dmaInput.empty()) return 0;
        const auto word = dmaInput.front();
        dmaInput.pop_front();
        return word;
    }

    bool irq() const { return powered && (interrupts & enabledInterrupts); }

    uint64_t deadlineNs() const {
        return listening() ? std::min({scanDone, hostPaused ? UINT64_MAX : routerPoll,
                                       accessPoint.nextEvent(true)}) : scanDone;
    }

    void tick(uint64_t now) {
        clockNs = now;
        if (now >= scanDone) {
            scanDone = UINT64_MAX;
            std::vector<uint8_t> scanComplete(controlHeader + 4);
            store16(scanComplete, 0, controlPacket | 1);
            store16(scanComplete, 2, 4);
            store16(scanComplete, 8, 2);  // Firmware trap.
            store16(scanComplete, controlHeader + 2, scanFrequency);
            queue(std::move(scanComplete));
        }
        if (!listening()) return;
        if (router && !hostPaused && now >= routerPoll) {
            routerPoll = now + 1000000;
            router->Poll(now);
            std::vector<uint8_t> ethernet;
            while (packets.size() < maxPackets && router->Receive(ethernet))
                accessPoint.ethernetIn(ethernet.data(), ethernet.size(), now);
        }
        accessPoint.advance(now, true);
    }

   private:
    friend struct Omap1710SnapshotCodec;
    friend struct Omap2420SnapshotCodec;

    static constexpr size_t maxTransfer = 32768, maxPackets = 64;
    static constexpr uint32_t ready = 1, writeReady = 2, update = 4, softwareUpdate = 0x10000000;
    static constexpr unsigned regArmInterrupt = 0, regInterrupt = 8, regInterruptEnable = 0x0c,
                              regInterruptAck = 0x10, regReadCount = 0x14, regControl = 0x26,
                              regDmaData = 0x28, regDmaControl = 0x2c, regDmaLength = 0x2e,
                              regDmaAddress = 0x30;
    static constexpr uint16_t controlPacket = 0x8000, paddedPacket = 0x4000;
    static constexpr unsigned controlHeader = 12, txHeader = 56, rxHeader = 20;

    WifiAccessPoint accessPoint;
    std::unique_ptr<frondNet::WifiRouter> router;
    std::deque<std::vector<uint8_t>> packets;
    std::deque<uint16_t> dmaInput;
    std::vector<uint8_t> writeBytes;
    uint64_t clockNs = 0, routerPoll = UINT64_MAX, scanDone = UINT64_MAX;
    unsigned scanFrequency = 0;
    uint32_t enabledInterrupts = 0, interrupts = 0, uploaded = 0;
    unsigned channel = 0, address = 0, position = 0, rxPosition = 0;
    uint16_t dmaLength = 0;
    bool powered = false, selected = false, running = false;
    bool header = false, directionRead = false, readLength = true, hostPaused = false;

    template <class A, class T, class Item>
    static void stateQueue(A& a, std::deque<T>& queue, uint32_t limit, Item item) {
        uint32_t size = queue.size();
        a.Do32(size);
        a.Require(size <= limit, "CX3110x queue length");
        if constexpr (A::loading) queue.resize(a.ok() ? size : 0);
        for (auto& entry : queue) item(entry);
    }

    void resetFifos() {
        packets.clear();
        dmaInput.clear();
        writeBytes.clear();
        dmaLength = 0;
        rxPosition = position = 0;
        header = directionRead = false;
        readLength = true;
        scanDone = UINT64_MAX;
    }

    // The E90 can exercise its driver against the test AP without a host network.
    bool driverAp;
    bool hasAp() const {
        return router || (driverAp && frondNet::WifiLab::Current().mode != "open");
    }
    bool listening() const { return running && hasAp() && channel == WifiAccessPoint::channelNumber(); }

    static uint16_t load16(const uint8_t* data) { return data[0] | (data[1] << 8); }

    static unsigned load(const std::vector<uint8_t>& bytes, size_t offset, size_t length) {
        unsigned value = 0;
        for (size_t i = 0; i < length && offset + i < bytes.size(); ++i)
            value |= unsigned(bytes[offset + i]) << (8 * i);
        return value;
    }

    static void store16(std::vector<uint8_t>& bytes, unsigned offset, unsigned value) {
        bytes[offset] = value & 0xff;
        bytes[offset + 1] = value >> 8;
    }

    uint8_t readByte() {
        if (address != regDmaData) {
            const unsigned shift = (position++ % 4) * 8;
            switch (address) {
                case regInterrupt: return interrupts >> shift;
                case regInterruptEnable: return enabledInterrupts >> shift;
                case regDmaControl: return 0x80u >> shift;  // HOST_ALLOWED
                case regReadCount: return 0;  // Clears the RX FIFO access latch.
                default: return 0;
            }
        }
        if (packets.empty()) return 0;
        const auto& packet = packets.front();
        unsigned offset = position++;
        if (readLength) return packet.size() >> ((offset % 2) * 8);
        offset += rxPosition;
        return offset < packet.size() ? packet[offset] : 0;
    }

    void endTransaction() {
        if (directionRead) {
            if (address != regDmaData || packets.empty()) return;
            if (readLength) readLength = false;
            else {
                rxPosition += position;
                if (rxPosition < packets.front().size()) return;
                packets.pop_front();
                rxPosition = 0;
                readLength = true;
                if (!packets.empty()) interrupts |= update | softwareUpdate;
                else interrupts &= ~(update | softwareUpdate);
            }
            return;
        }
        const auto value = load(writeBytes, 0, 4);
        switch (address) {
            case regArmInterrupt:
                if ((value & 1) && running) interrupts |= ready;
                break;
            case regInterruptEnable: enabledInterrupts = value; break;
            case regInterruptAck:
                interrupts &= ~value;
                break;
            case regControl:
                if (value == 0xa000 && uploaded) {
                    running = true;
                    interrupts |= ready;
                } else if (value == 0xd000) {
                    uploaded = 0;
                    running = false;
                    interrupts = 0;
                    resetFifos();
                    channel = 0;
                    routerPoll = UINT64_MAX;
                    accessPoint.reset();
                }
                break;
            case regDmaControl: dmaLength = load(writeBytes, 2, 2); break;
            case regDmaLength: dmaLength = value; break;
            case regDmaAddress: break;
            case regDmaData:
                if (!running) uploaded += std::min<size_t>(dmaLength, writeBytes.size());
                else {
                    writesForFirmware(writeBytes.data(), std::min<size_t>(dmaLength, writeBytes.size()));
                    interrupts |= writeReady;
                }
                break;
        }
    }

    void queue(std::vector<uint8_t> packet) {
        if (packets.size() >= maxPackets) return;
        if (packets.empty()) {
            interrupts |= update | softwareUpdate;
            frondNet::WifiLab::Current().Trace("CX3110x IRQ", update | softwareUpdate);
        }
        if (packet.size() & 1) packet.push_back(0);
        packets.push_back(std::move(packet));
    }

    bool receiveFrame(const uint8_t* bytes, size_t size, unsigned band, uint64_t now) {
        if (!listening() || band != channel || size < 24 || size > 2304) return false;
        std::vector<uint8_t> packet(rxHeader + size + 4);
        const auto subtype = bytes[0] & 0xfc;
        const bool group = bytes[4] & 1;
        const unsigned flags = 1 | (group ? 4 : 2) | (subtype == 0x80 ? 8 : 0) | 0x10;
        store16(packet, 0, flags);
        store16(packet, 2, size + 4);
        store16(packet, 4, 2407 + 5 * band);
        packet[7] = 0;
        packet[8] = 128 + frondNet::WifiLab::Current().signal;
        const auto tsf = now / 1000;
        for (unsigned i = 0; i < 4; ++i) packet[12 + i] = tsf >> (8 * i);
        std::copy_n(bytes, size, packet.begin() + rxHeader);
        queue(std::move(packet));
        return true;
    }

    void writesForFirmware(const uint8_t* bytes, size_t size) {
        if (size < controlHeader) return;
        const auto flags = load16(bytes);
        const auto bodySize = load16(bytes + 2);
        const auto type = load16(bytes + 8);
        static const bool trace = std::getenv("FROND_MAEMO_RADIO_LOG") != nullptr;
        if (trace && frondNet::WifiLab::Current().mode == "open") {
            std::fprintf(stderr, "CX3110x LMAC flags=%04x type=%u size=%zu body=%u", flags, type, size, bodySize);
            for (size_t i = 0; i < std::min<size_t>(size, 52); ++i) std::fprintf(stderr, " %02x", bytes[i]);
            std::fputc('\n', stderr);
        }
        if (flags & controlPacket) {
            frondNet::WifiLab::Current().Trace("CX3110x command",type);
            if (type == 1 && size >= 38) {
                const auto frequency = load16(bytes + 36);
                const auto mode = load16(bytes + 12);
                const auto dwell = load16(bytes + 14);
                scanFrequency = frequency;
                scanDone = mode & 2 ? clockNs + uint64_t(dwell) * 1024000 : UINT64_MAX;
                if (frequency >= 2412 && frequency <= 2472 && (frequency - 2407) % 5 == 0) {
                    channel = (frequency - 2407) / 5;
                    if (router) routerPoll = clockNs;
                    if (hasAp()) accessPoint.tuned(channel, clockNs);
                }
            }
            if (!(flags & 1)) {
                std::vector<uint8_t> response(controlHeader + (type == 10 ? 0x4c : 0));
                std::copy_n(bytes, controlHeader, response.begin());
                store16(response, 2, response.size() - controlHeader);
                if (type == 10) {
                    // The statistics record carries the low 32 bits of the radio clock in microseconds.
                    const uint32_t tsf = clockNs / 1000;
                    store16(response, controlHeader + 0x18, tsf & 0xffff);
                    store16(response, controlHeader + 0x1a, tsf >> 16);
                }
                queue(std::move(response));
            }
            return;
        }

        if (size <= txHeader || !(flags & paddedPacket)) return;
        const unsigned start = txHeader + bytes[txHeader];
        if (start > size || bodySize < 24 || bodySize > size - start) return;
        if (listening()) accessPoint.stationFrame(bytes + start, bodySize, channel, clockNs);

        std::vector<uint8_t> response(controlHeader + 8);
        std::copy_n(bytes, controlHeader, response.begin());
        store16(response, 0, controlPacket);
        store16(response, 2, 8);
        store16(response, 8, 8);  // Transmit feedback.
        response[13] = 1;        // One attempt.
        queue(std::move(response));
    }
};

#endif
