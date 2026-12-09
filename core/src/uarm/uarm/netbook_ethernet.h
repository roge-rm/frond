#ifndef FROND_NETBOOK_ETHERNET_H
#define FROND_NETBOOK_ETHERNET_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "net/WifiRouter.h"
#include "soc_SA11x0.h"

// The Psion Dacom card uses the LAN91C9x banked registers and packet RAM.
class NetBookEthernet {
   public:
    bool valid() const { return router.Valid(); }
    bool ready() const { return powered && !heldReset && !(option & 0x80); }
    bool interrupt() const { return ioEnabled() && (status() & regs[2][13]); }
    uint64_t nextEvent() const { return ioEnabled() ? pollAt : UINT64_MAX; }

    void setPins(bool power, bool reset) {
        if ((powered && !power) || (!heldReset && reset)) {
            option = 0;
            resetController();
        }
        powered = power;
        heldReset = reset;
    }

    void service(uint64_t now) {
        pollAt = now + 1'000'000;
        router.Poll(now);
        std::vector<uint8_t> frame;
        for (unsigned i = 0; i < 64 && router.Receive(frame); ++i)
            receive(frame.data(), frame.size());
    }

    void access(Sa11x0::CardSpace space, uint32_t offset, unsigned size, bool write, uint32_t& word, uint64_t now) {
        if (!write) word = UINT32_MAX;
        if (!powered || heldReset) return;
        uint8_t bytes[4];
        std::memcpy(bytes, &word, size);
        if (space == Sa11x0::CardSpace::attribute) {
            for (unsigned i = 0; i < size; ++i) {
                const uint32_t attr = offset + i;
                if (attr == configBase) {
                    if (write) {
                        option = bytes[i];
                        if (option & 0x80) resetController();
                    } else bytes[i] = option;
                } else if (attr == configBase + 2 && !write) {
                    bytes[i] = interrupt() ? 2 : 0;
                } else if (!write && (attr == configBase + 10 || attr == configBase + 12 || attr == configBase + 14)) {
                    bytes[i] = 0;
                } else if (!write && ready() && !(attr & 1) && attr / 2 < sizeof(cis)) {
                    bytes[i] = cis[attr / 2];
                }
            }
        } else if (space == Sa11x0::CardSpace::io && ioEnabled() && offset < 32) {
            for (unsigned i = 0; i < size && offset + i < 32; ++i) {
                const auto reg = (offset + i) & 15;
                if (bank == 2 && reg >= 8 && reg <= 11) {
                    auto& data = bytes[i];
                    const unsigned packet = pointer & 0x8000 ? rxHead() : regs[2][2] & 0x7f;
                    unsigned index = pointer & 0x07ff;
                    if (!(pointer & 0x4000)) index += reg & 3;
                    if (packet < packets.size() && packets[packet].allocated && index < packetBytes) {
                        if (write) packets[packet].bytes[index] = data;
                        else data = packets[packet].bytes[index];
                    }
                    if (pointer & 0x4000) pointer = (pointer & ~0x07ff) | ((index + 1) & 0x07ff);
                } else if (write) {
                    store(reg, bytes[i], now);
                } else {
                    bytes[i] = read(reg);
                }
            }
        }
        if (!write) std::memcpy(&word, bytes, size);
    }

    template <class A> void state(A& a) {
        a.DoBool(powered).DoBool(heldReset).Do8(option).Do8(bank).Do8(pending).Do8(allocation)
            .Do8(txPacket).Do16(pointer).Do64(pollAt).Do8(rxCount).DoBuffer(rx.data(), rx.size());
        for (auto& bytes : regs) a.DoBuffer(bytes.data(), bytes.size());
        for (auto& packet : packets)
            a.DoBool(packet.allocated).DoBuffer(packet.bytes.data(), packet.bytes.size());
        a.Require(bank < regs.size() && rxCount <= rx.size() && !(pending & ~0x3e) &&
                      (allocation == 0x80 || allocation < packets.size()) &&
                      (txPacket == 0x80 || txPacket < packets.size()), "netBook Ethernet registers");
        uint8_t queued = 0;
        for (unsigned i = 0; i < std::min<size_t>(rxCount, rx.size()); ++i) {
            const auto n = rx[i];
            a.Require(n < packets.size() && packets[n].allocated && !(queued & (1u << n)),
                      "netBook Ethernet receive queue");
            if (n < packets.size()) queued |= 1u << n;
        }
    }

   private:
    static constexpr uint32_t configBase = 0x200;
    static constexpr unsigned packetBytes = 1536;
    static constexpr uint8_t receiveIrq = 0x01, transmitIrq = 0x02, transmitEmpty = 0x04,
                             allocIrq = 0x08, overrun = 0x10, ephIrq = 0x20;
    inline static constexpr std::array<uint8_t, 6> mac{0x02, 0x46, 0x52, 0x4f, 0x4e, 0x07};
    inline static constexpr uint8_t cis[] = {
        0x01, 3, 0xdb, 0x01, 0xff, // DEVICE
        0x15, 34, 4, 1, 'P','s','i','o','n',' ','D','a','c','o','m',0,
                        'G','o','l','d',' ','C','a','r','d',' ','E','t','h','e','r','n','e','t',0,0xff,
        0x20, 4, 0x6c, 0x01, 0x01, 0x00, // MANFID
        0x21, 2, 6, 0, // Network function
        0x90, 8, 0, 0, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        0x1a, 5, 1, 1, 0, 2, 0xe3, // COR, CCSR and I/O window registers
        0x1b, 11, 0xc1, 0x41, 0x19, 1, 0x55, 0xe5, 0x60, 0, 0, 31, 0x20,
        0x14, 0, 0xff,
    };
    struct Packet {
        bool allocated = false;
        std::array<uint8_t, packetBytes> bytes{};
    };

    frondNet::WifiRouter router;
    bool powered = false, heldReset = false;
    uint8_t option = 0, bank = 0, pending = transmitEmpty, allocation = 0x80, txPacket = 0x80;
    uint16_t pointer = 0;
    uint64_t pollAt = 0;
    uint8_t rxCount = 0;
    std::array<uint8_t, 4> rx{};
    std::array<Packet, 4> packets{};
    std::array<std::array<uint8_t, 14>, 4> regs{};

    bool ioEnabled() const {
        // EPOC configures index 1. ELANE then enables function, address decode and IREQ.
        const auto enable = option & 0x3f;
        return ready() && (enable == 1 || enable == 7);
    }
    uint8_t rxHead() const { return rxCount ? rx[0] : 0x80; }
    uint8_t status() const { return pending | (rxCount ? receiveIrq : 0); }

    void resetMmu() {
        for (auto& packet : packets) packet = {};
        rx = {};
        rxCount = 0;
        pending = transmitEmpty;
        allocation = txPacket = 0x80;
        pointer = 0;
    }

    void resetController() {
        resetMmu();
        bank = 0;
        regs = {};
        pollAt = 0;
    }

    uint8_t allocate() {
        for (unsigned i = 0; i < packets.size(); ++i) {
            if (packets[i].allocated) continue;
            packets[i] = {};
            packets[i].allocated = true;
            return uint8_t(i);
        }
        return 0x80;
    }

    void release(unsigned n) {
        const auto end = rx.begin() + rxCount;
        if (n < packets.size() && std::find(rx.begin(), end, n) == end) packets[n].allocated = false;
    }

    uint8_t read(unsigned reg) {
        if (reg == 14) return bank;
        if (reg == 15) return 0x33;
        if (bank == 0) {
            if (reg == 3) return 0x40; // Link OK
            if (reg == 8) return 0x18; // 6 KiB packet memory, units of 256 bytes
            if (reg == 9) return uint8_t(std::count_if(packets.begin(), packets.end(),
                                                      [](const auto& p) { return !p.allocated; }) * 6);
        }
        if (bank == 1 && reg == 2) return 0x00;
        if (bank == 1 && reg == 3) return 0x00;
        if (bank == 2) {
            switch (reg) {
                case 0: return 0; // MMU commands complete during the write.
                case 3:
                    pending &= ~allocIrq;
                    return allocation;
                case 4: return txPacket;
                case 5: return rxHead();
                case 6: return uint8_t(pointer);
                case 7: return uint8_t(pointer >> 8);
                case 12: return status();
            }
        }
        if (bank == 3 && reg == 10) return 0x49; // LAN91C96 revision
        return regs[bank][reg];
    }

    void store(unsigned reg, uint8_t value, uint64_t now) {
        if (reg >= 14) {
            if (reg == 14) bank = value & 3;
            return;
        }
        if (bank == 0 && reg == 5 && (value & 0x80)) {
            resetController();
            return;
        }
        if (bank == 2) {
            switch (reg) {
                case 0: command(value, now); return;
                case 6: pointer = (pointer & 0xff00) | value; return;
                case 7: pointer = (pointer & 0x00ff) | (uint16_t(value) << 8); return;
                case 12:
                    pending &= ~(value & (transmitIrq | transmitEmpty | overrun | ephIrq));
                    if (value & transmitIrq) txPacket = 0x80;
                    return;
            }
        }
        regs[bank][reg] = value;
    }

    void command(uint8_t value, uint64_t now) {
        const auto selected = regs[2][2] & 0x7f;
        switch (value >> 5) {
            case 1:
                allocation = allocate();
                pending |= allocIrq;
                break;
            case 2: resetMmu(); break;
            case 3:
            case 4:
                if (rxCount) {
                    const auto n = rx[0];
                    --rxCount;
                    std::move(rx.begin() + 1, rx.end(), rx.begin());
                    if ((value >> 5) == 4) release(n);
                }
                break;
            case 5: release(selected); break;
            case 6: transmit(selected, now); break;
            case 7: txPacket = 0x80; pending &= ~transmitIrq; break;
        }
    }

    void transmit(unsigned n, uint64_t now) {
        if (n >= packets.size() || !packets[n].allocated || !(regs[0][0] & 1)) return;
        auto& bytes = packets[n].bytes;
        const unsigned count = (bytes[2] | unsigned(bytes[3]) << 8) & 0x07fe;
        if (count >= 20 && count <= bytes.size()) {
            const size_t length = count - 6 + bool(bytes[count - 1] & 0x20);
            if (length <= 1518) router.Input(bytes.data() + 4, length, now);
        }
        bytes[0] = 1;
        bytes[1] = 0;
        pending |= transmitEmpty;
        if (regs[1][13] & 0x08) {
            release(n);
        } else {
            txPacket = uint8_t(n);
            pending |= transmitIrq;
        }
    }

    void receive(const uint8_t* frame, size_t size) {
        if (!(regs[0][5] & 1)) return; // RXEN is bit 8
        if (size < 14 || size > 1518) return;
        const bool broadcast = std::all_of(frame, frame + 6, [](uint8_t b) { return b == 0xff; });
        const bool multicast = (frame[0] & 1) && (regs[0][4] & 4);
        const bool promiscuous = regs[0][4] & 2;
        if (!broadcast && !multicast && !promiscuous && !std::equal(frame, frame + 6, regs[1].begin() + 4))
            return;
        const auto n = allocate();
        if (n == 0x80) {
            pending |= overrun;
            return;
        }
        auto& bytes = packets[n].bytes;
        const bool odd = size & 1;
        const unsigned count = (size & ~1u) + 6;
        bytes[1] = (broadcast ? 0x40 : 0) | (odd ? 0x10 : 0);
        bytes[2] = uint8_t(count);
        bytes[3] = uint8_t(count >> 8);
        std::copy_n(frame, size, bytes.begin() + 4);
        bytes[count - 1] = odd ? 0x20 : 0;
        rx[rxCount++] = n;
    }
};

#endif
