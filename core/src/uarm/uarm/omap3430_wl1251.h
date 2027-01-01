#ifndef FROND_OMAP3430_WL1251_H
#define FROND_OMAP3430_WL1251_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <vector>

#include "net/WifiRouter.h"
#include "wifi_access_point.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {

class Wl1251 {
public:
    Wl1251() {
        ap.linkLost = [this] { loseLink(); };
        ap.toStation = [this](const uint8_t* bytes, size_t length, unsigned ch, uint64_t now) {
            return !linkLossPending && receive(bytes, length, ch, now);
        };
        ap.ethernetOut = [this](const uint8_t* bytes, size_t length) {
            if (router) router->Input(bytes, length, nowNs);
        };
    }

    bool setNetwork(bool enabled) {
        if (enabled && !router) {
            auto candidate = std::make_unique<frondNet::WifiRouter>();
            candidate->Wireless();
            if (!candidate->Valid()) return false;
            router = std::move(candidate);
            pollAt = nowNs;
        } else if (!enabled && router) {
            if (ap.associated()) loseLink();
            router.reset();
            pollAt = never;
            ap.reset();
        }
        return true;
    }

    void setPower(bool enabled) {
        if (powered == enabled) return;
        powered = enabled;
        selected = false;
        memory.fill(0);
        registers.fill(0);
        partitions = {};
        interrupt = elp = commandLength = 0;
        mask = UINT32_MAX;
        eventMask = UINT32_MAX;
        registers[0x804 / 4] = 0x101;  // ECPU halted.
        scanAt = never;
        pollAt = router ? nowNs : never;
        rxCounter = rxPending = txCounter = txResult = 0;
        channel = 1;
        running = rxEnabled = scanning = linkLossPending = false;
        ap.reset();
        elements.clear();
    }

    void select(bool active) {
        selected = active && powered;
        header = false;
        position = 0;
    }

    uint32_t exchange(uint32_t word, unsigned bits, bool read, uint64_t ns) {
        nowNs = ns;
        if (!selected || bits != 32) return UINT32_MAX;
        if (!header) {
            header = true;
            reading = word & 0x40000000;
            fixed = word & 0x20000000;
            address = word & 0x1ffff;
            commandLength = (word >> 17) & 0xfff;
            return 0;
        }
        if (reading) {
            if (!read) return 0;
            if (position < 8) {
                position += 4;
                return position == 8 ? 1 : 0;
            }
            if (position - 8 >= commandLength) return 0;
            const unsigned at = address + (fixed ? 0 : position - 8);
            position += 4;
            return readWord(at);
        }
        if (!read && position < commandLength) {
            writeWord(address + (fixed ? 0 : position), word);
            position += 4;
        }
        return 0;
    }

    bool irq() const { return powered && (interrupt & ~mask); }

    uint64_t deadlineNs() const {
        const bool listen = listening();
        return std::min({scanAt, listen ? pollAt : never, ap.nextEvent(listen)});
    }

    void advance(uint64_t ns) {
        nowNs = ns;
        const bool listen = listening();
        if (listen && ns >= pollAt) {
            router->Poll(ns);
            std::vector<uint8_t> frame;
            while (router->Receive(frame)) ap.ethernetIn(frame.data(), frame.size(), ns);
            pollAt = ns + 1000000;
        }
        ap.advance(ns, listen);
        if (scanAt <= ns) {
            scanAt = never;
            scanning = false;
            event(1 << 3);
        }
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    static constexpr uint64_t never = std::numeric_limits<uint64_t>::max();
    static constexpr unsigned registerBase = 0x300000, partBase = 0x1ffc0;
    static constexpr unsigned commandBox = 0x28000, eventBox = 0x28400, rxControl = 0x28600,
                              txControl = 0x28604, resultBox = 0x28700, rxRing = 0x29000, txRing = 0x2b000;
    static constexpr unsigned ringChunk = 4096, txHeader = 16, rxHeader = 36, resultSize = 20;

    bool listening() const { return powered && running && (rxEnabled || scanning) && router; }

    unsigned physical(unsigned spi) const {
        if (spi < partitions[0]) return partitions[1] + spi;
        if (spi - partitions[0] < partitions[2]) return partitions[3] + (spi - partitions[0]);
        return UINT32_MAX;
    }

    static unsigned load16(const uint8_t* p) { return p[0] | unsigned(p[1]) << 8; }

    static uint32_t load32(const uint8_t* p) { return load16(p) | load16(p + 2) << 16; }

    static void store16(uint8_t* p, unsigned value) {
        p[0] = value;
        p[1] = value >> 8;
    }

    static void store32(uint8_t* p, uint32_t value) {
        store16(p, value);
        store16(p + 2, value >> 16);
    }

    uint32_t readWord(unsigned spi) {
        if (spi == 0x1fffc) return elp;
        if (spi >= partBase && spi - partBase < 16) return partitions[(spi - partBase) / 4];
        const unsigned at = physical(spi);
        if (at <= memory.size() - 4) return load32(memory.data() + at);
        if (at - registerBase >= sizeof(registers)) return 0;
        const unsigned reg = at - registerBase;
        switch (reg) {
            case 0x4a0: return interrupt & ~mask;
            case 0x4a4: {
                const uint32_t result = interrupt;
                interrupt &= 1 << 9;  // Polled command completion is cleared by ACK.
                return result;
            }
            case 0x4b0: return interrupt;
            case 0x5608: return commandBox;
            case 0x560c: return eventBox;
            case 0x5674: return 0x07030101;  // WL1251 PG12.
            default: return registers[reg / 4];
        }
    }

    void writeWord(unsigned spi, uint32_t word) {
        if (spi == 0x1fffc) {
            elp = word ? word | 2 : 0;
            return;
        }
        if (spi >= partBase && spi - partBase < 16) {
            // Ignore malformed partitions rather than wrap address translation.
            partitions[(spi - partBase) / 4] = std::min(word, 0x30ffffu);
            return;
        }
        const unsigned at = physical(spi);
        if (at <= memory.size() - 4) {
            store32(memory.data() + at, word);
            return;
        }
        if (at - registerBase >= sizeof(registers)) return;
        const unsigned reg = at - registerBase;
        switch (reg) {
            case 0x000: word &= ~2u; break;  // Soft reset completed.
            case 0x474:
                if (word & 1) command();
                if (word & 2) store32(memory.data() + eventBox, 0);
                if (word & 4) transmit(0);
                if (word & 8) acknowledgeRx();
                break;
            case 0x478:
                if (word & (1u << 18)) transmit(1);
                if (word & (1u << 17)) acknowledgeRx();
                break;
            case 0x494: mask = word; break;
            case 0x498: mask |= word; break;
            case 0x49c: mask &= ~word; break;
            case 0x4a8: interrupt &= ~word; break;
            case 0x804:
                if ((registers[reg / 4] & 0x101) && !(word & 0x101)) {
                    running = true;
                    interrupt |= 1 << 14;
                }
                break;
        }
        registers[reg / 4] = word;
    }

    void command() {
        auto* box = memory.data() + commandBox;
        const unsigned op = load16(box), element = load16(box + 4);
        frondNet::WifiLab::Current().Trace("WL1251 command",op);
        unsigned status = 1;
        switch (op) {
            case 1: interrogate(box, element); break;
            case 2: {
                const unsigned length = std::min(load16(box + 6), 512u);
                elements[element] = {box + 8, box + 8 + length};
                if (element == 0x26) eventMask = load32(box + 8);
                break;
            }
            case 3:
                rxEnabled = true;
                channel = box[4];
                notifyLinkLoss();
                break;
            case 5: rxEnabled = false; break;
            case 8: {
                scanAt = nowNs + 15000000;
                scanning = true;
                const unsigned channels = std::min(unsigned(box[14]), 16u);
                for (unsigned i = 0; i < channels; ++i)
                    if (box[52 + 20 * i + 16] == WifiAccessPoint::channelNumber() && router)
                        ap.tuned(WifiAccessPoint::channelNumber(), nowNs);
                break;
            }
            case 9:
                scanAt = never;
                scanning = false;
                event(1 << 3);
                break;
            case 11: channel = box[26]; break;
            case 36: ap.reset(); break;
            case 37:
                memory[eventBox + 17] = box[4] ? 1 : 2;
                event(1 << 6);
                break;
            case 4: case 6: case 10: case 12: case 19: case 20: case 21:
            case 22: case 23: case 29: case 30: case 31: case 33: case 45: case 47:
                break;
            default: status = 2; break;
        }
        store16(box + 2, status);
        frondNet::WifiLab::Current().Trace("WL1251 IRQ", 1 << 9);
        interrupt |= 1 << 9;
    }

    void interrogate(uint8_t* box, unsigned element) {
        const unsigned length = std::min(load16(box + 6), 512u);
        auto* payload = box + 8;
        std::fill_n(payload, length, 0);
        if (const auto it = elements.find(element); it != elements.end())
            std::copy_n(it->second.begin(), std::min<size_t>(length, it->second.size()), payload);
        switch (element) {
            case 0x0d: {
                constexpr char version[] = "Frond WL1251";
                std::copy_n(version, std::min<size_t>(sizeof(version), length), payload);
                break;
            }
            case 0x24:
                if (length < 28) break;
                store16(payload, ringChunk);
                store16(payload + 2, ringChunk);
                payload[4] = payload[5] = 2;
                store32(payload + 8, rxRing);
                store32(payload + 12, txRing);
                store32(payload + 16, rxControl);
                store32(payload + 20, txControl);
                store32(payload + 24, resultBox);
                break;
        }
    }

    void event(uint32_t flags) {
        if (!(flags & ~eventMask)) return;
        auto* box = memory.data() + eventBox;
        store32(box, load32(box) | flags);
        store32(box + 4, eventMask);
        interrupt |= 1 << 4;
    }

    void acknowledgeRx() {
        if (rxPending) --rxPending;
        notifyLinkLoss();
    }

    void loseLink() {
        // The stock driver filters beacons. Notify it before dropping the AP state.
        event(1 << 7);
        std::copy_n(ap.stationAddress(), 6, linkLoss.begin() + 4);
        std::copy_n(ap.associatedAddress(), 6, linkLoss.begin() + 10);
        std::copy_n(ap.associatedAddress(), 6, linkLoss.begin() + 16);
        linkLoss[24] = 3;  // The station is leaving the virtual BSS.
        linkLossPending = true;
        notifyLinkLoss();
    }

    void notifyLinkLoss() {
        if (linkLossPending && receive(linkLoss.data(), linkLoss.size(), channel, nowNs))
            linkLossPending = false;
    }

    bool receive(const uint8_t* bytes, size_t length, unsigned ch, uint64_t ns) {
        if ((!rxEnabled && !scanning) || (ch != channel && !scanning) ||
            rxPending == 2 || length > ringChunk - rxHeader)
            return false;
        auto* packet = memory.data() + rxRing + (rxCounter & 1) * ringChunk;
        std::fill_n(packet, rxHeader, 0);
        store32(packet, ns / 1000);
        store16(packet + 4, length + 8);
        store16(packet + 6, 1 | (((rxCounter + 1) & 3) << 11));
        packet[9] = 0x0a;
        packet[11] = ch;
        packet[13] = uint8_t(frondNet::WifiLab::Current().signal - 6);
        packet[14] = 72;
        packet[15] = 46;
        std::copy_n(bytes, length, packet + rxHeader);
        interrupt |= (rxCounter & 1) ? 1 << 3 : 1;
        ++rxPending;
        store32(memory.data() + rxControl, ++rxCounter);
        return true;
    }

    void transmit(unsigned slot) {
        auto* packet = memory.data() + txRing + slot * ringChunk;
        const unsigned length = load16(packet);
        if (length >= 10 && length <= ringChunk - txHeader && router)
            ap.stationFrame(packet + txHeader, length, channel, nowNs);
        auto* result = memory.data() + resultBox + (txResult++ & 15u) * resultSize;
        std::fill_n(result, resultSize, 0);
        result[0] = result[19] = 1;
        result[1] = packet[9];
        store16(result + 14, load16(packet + 2));
        store32(memory.data() + txControl, ++txCounter & 15);
        interrupt |= 1 << 1;
    }

    std::array<uint8_t, 0x3c000> memory{};
    std::array<uint32_t, 0x9000 / 4> registers{};
    std::array<uint32_t, 4> partitions{};
    std::map<unsigned, std::vector<uint8_t>> elements;
    std::array<uint8_t, 26> linkLoss{0xc0};  // 802.11 deauthentication frame.
    bool linkLossPending = false;
    WifiAccessPoint ap;
    std::unique_ptr<frondNet::WifiRouter> router;
    uint64_t nowNs = 0, scanAt = never, pollAt = never;
    uint32_t interrupt = 0, mask = UINT32_MAX, eventMask = UINT32_MAX, elp = 0;
    unsigned address = 0, position = 0, commandLength = 0;
    unsigned channel = 1, rxCounter = 0, rxPending = 0, txCounter = 0, txResult = 0;
    bool powered = false, running = false, selected = false, header = false;
    bool reading = false, fixed = false, rxEnabled = false, scanning = false;
};

}  // namespace omap3430

#endif
