#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include "../../common/UsbPacketResult.h"

// A Cypress CY7C68001 (EZ-USB SX2), a USB device controller on the bus: registers behind a command port, four data
// FIFOs and an interrupt line on the guest's side, a full-speed UsbDevicePort on the other. The chip answers the
// standard requests itself from the descriptors the guest loads and passes on the rest.
class CypressSx2 {
public:
    static constexpr uint8_t ready = 0x01, busActivity = 0x02, enumerated = 0x04, flagsChanged = 0x20, ep0Ready = 0x40,
                             setupReceived = 0x80;
    static constexpr uint8_t readBit = 0x40, addressBit = 0x80;
    static constexpr unsigned packetBytes = 64, fifos = 4;

    CypressSx2() { Reset(); }

    // The chip reports READY once its clock runs after a reset.
    void Reset() {
        registers = {};
        registers[ifConfig] = 0xc9;
        registers[0x05] = 0x02;
        registers[0x06] = 0xa2;
        registers[0x07] = 0xa0;
        registers[0x08] = 0xe2;
        registers[0x09] = 0xe0;
        registers[0x0a] = registers[0x0c] = registers[0x0e] = registers[0x10] = 0x02;
        registers[flags24] = 0x22;
        registers[flags68] = 0x66;
        registers[interruptEnable] = 0xff;
        interrupts = ready;
        address = value = 0;
        nibbles = 0;
        reading = false;
        link = {};
        Notify();
    }

    // INT# is low while an interrupt or the value of a register waits to be read.
    bool InterruptPending() const { return reading || (interrupts & registers[interruptEnable]); }

    uint8_t ReadCommand() {
        if (reading) {
            reading = false;
            return ReadRegister();
        }
        for (uint8_t bit = 0x80; bit; bit >>= 1)
            if (interrupts & registers[interruptEnable] & bit) {
                interrupts &= uint8_t(~bit);
                return bit;
            }
        return 0;
    }

    // An address byte, then for a write the value's high and low nibbles. The descriptor RAM and the endpoint 0
    // buffer take more bytes than one.
    void WriteCommand(uint8_t byte) {
        if (byte & addressBit) {
            address = byte & 0x3f;
            reading = byte & readBit;
            nibbles = 0;
            if (address == descriptorRam && !reading) link.descriptorCount = 0;
            return;
        }
        value = uint8_t(value << 4 | (byte & 0x0f));
        if (++nibbles != 2) return;
        nibbles = 0;
        WriteRegister();
    }

    // The FIFO of endpoint 2, 4, 6 or 8 (index 0 to 3). It moves one byte unless the endpoint is set to words.
    uint16_t ReadFifo(unsigned index) {
        const unsigned size = Wide(index) ? 2 : 1;
        uint16_t data = 0;
        auto& out = link.out[index];
        if (!out.full) return data;
        for (unsigned i = 0; i < size && out.at < out.size; ++i) data |= uint16_t(out.data[out.at++] << (8 * i));
        if (out.at >= out.size) {
            out.full = false;
            Notify();
        }
        return data;
    }
    void WriteFifo(unsigned index, uint16_t data) {
        for (unsigned i = 0; i < (Wide(index) ? 2u : 1u); ++i) {
            auto& in = link.in[index];
            if (in.committed == 2 || !Input(index)) return;
            auto& packet = in.packet[in.committed];
            packet.data[packet.size++] = uint8_t(data >> (8 * i));
            if (packet.size >= CommitSize(index)) Commit(index);
        }
    }
    bool OutEmpty(unsigned index) const { return !link.out[index].full; }
    bool InFull(unsigned index) const { return link.in[index].committed == 2; }

    // The cable or the host is gone.
    void Disconnected() {
        SetBusActive(false);
        ResetBus();
    }

    // The host's side, as UsbDevicePort has it.
    bool Listening() const { return link.connected; }
    uint32_t Connections() const { return connections; }
    uint8_t Address() const { return link.address; }
    void SetNotify(void (*callback)(void*), void* context) {
        notify = callback;
        notifyContext = context;
    }
    bool HostReset() {
        if (!link.connected) return false;
        ResetBus();
        SetBusActive(true);
        return true;
    }
    UsbPacketResult HostSetup(const uint8_t* packet) {
        if (!link.connected) return UsbPacketResult::Timeout;
        std::copy_n(packet, link.setup.size(), link.setup.begin());
        link.setupRead = 0;
        link.ep0 = {};
        interrupts &= uint8_t(~(setupReceived | ep0Ready));
        if (!Standard()) {
            link.ep0.guest = true;
            interrupts |= setupReceived;
        }
        return UsbPacketResult::Ack;
    }
    UsbPacketResult HostIn(uint8_t* data, unsigned* size) {
        const auto result = PeekEp0(size);
        if (result != UsbPacketResult::Ack) return result;
        auto& ep0 = link.ep0;
        if (ep0.guest) {
            std::copy_n(ep0.data.begin(), *size, data);
            ep0.armed = false;
            ep0.size = 0;
            if (DeviceToHost()) interrupts |= ep0Ready;
        } else {
            std::copy_n(reply.begin() + ep0.at, *size, data);
            ep0.at = uint16_t(ep0.at + *size);
        }
        if (link.newAddress) {
            link.address = link.newAddress;
            link.newAddress = 0;
        }
        return result;
    }
    UsbPacketResult HostOut(const uint8_t* data, unsigned size) {
        auto& ep0 = link.ep0;
        if (ep0.stalled) return UsbPacketResult::Stall;
        if (!size || DeviceToHost()) return UsbPacketResult::Ack;
        if (!ep0.guest || size > packetBytes) return UsbPacketResult::Stall;
        if (ep0.size) return UsbPacketResult::Nak;
        std::copy_n(data, size, ep0.data.begin());
        ep0.size = uint8_t(size);
        ep0.at = 0;
        registers[ep0Count] = uint8_t(size);
        interrupts |= ep0Ready;
        return UsbPacketResult::Ack;
    }
    UsbPacketResult PeekIn(uint8_t endpoint, unsigned* size) {
        if (!link.connected) return UsbPacketResult::Timeout;
        if (!(endpoint & 15)) return PeekEp0(size);
        const int index = Index(endpoint);
        if (index < 0 || !Input(unsigned(index))) return UsbPacketResult::Timeout;
        if (Stalled(unsigned(index))) return UsbPacketResult::Stall;
        const auto& in = link.in[index];
        if (!in.committed) return UsbPacketResult::Nak;
        *size = in.packet[0].size;
        return UsbPacketResult::Ack;
    }
    UsbPacketResult HostEpIn(uint8_t endpoint, uint8_t* data, unsigned* size) {
        const auto result = PeekIn(endpoint, size);
        if (result != UsbPacketResult::Ack) return result;
        auto& in = link.in[Index(endpoint)];
        std::copy_n(in.packet[0].data.begin(), *size, data);
        in.packet[0] = in.packet[1];
        in.packet[1] = in.packet[2];
        in.packet[2].size = 0;
        --in.committed;
        return result;
    }
    UsbPacketResult HostEpOut(uint8_t endpoint, const uint8_t* data, unsigned size) {
        const int index = Index(endpoint);
        if (!link.connected || index < 0 || Input(unsigned(index)) || size > packetBytes) return UsbPacketResult::Timeout;
        if (Stalled(unsigned(index))) return UsbPacketResult::Stall;
        auto& out = link.out[index];
        if (out.full) return UsbPacketResult::Nak;
        if (!size) return UsbPacketResult::Ack;
        std::copy_n(data, size, out.data.begin());
        out.size = uint8_t(size);
        out.at = 0;
        out.full = true;
        interrupts |= flagsChanged;
        return UsbPacketResult::Ack;
    }

    template <typename T>
    void SaveLoad(T& helper) {
        helper.DoBuffer(registers.data(), registers.size());
        helper.Do8(interrupts).Do8(address).Do8(value).Do8(nibbles).DoBool(reading);
    }
    // The bus side, which sessions from before it was modelled don't have.
    template <typename T>
    void SaveLoadLink(T& helper) {
        helper.DoBuffer(link.descriptors.data(), link.descriptors.size());
        helper.Do16(link.descriptorCount).Do16(link.descriptorBytes).DoBool(link.connected).DoBool(link.active)
            .Do8(link.address).Do8(link.newAddress).Do8(link.configuration).Do8(link.wakeup).Do8(link.setupRead);
        helper.DoBuffer(link.setup.data(), link.setup.size());
        auto& ep0 = link.ep0;
        helper.DoBuffer(ep0.data.data(), ep0.data.size());
        helper.Do8(ep0.size).Do16(ep0.at).DoBool(ep0.guest).DoBool(ep0.armed).DoBool(ep0.stalled);
        for (auto& out : link.out) {
            helper.DoBuffer(out.data.data(), out.data.size());
            helper.Do8(out.size).Do8(out.at).DoBool(out.full);
        }
        for (auto& in : link.in) {
            for (auto& packet : in.packet) {
                helper.DoBuffer(packet.data.data(), packet.data.size());
                helper.Do8(packet.size);
            }
            helper.Do8(in.committed);
        }
    }
    // After a load without the bus side: the guest's driver sees nothing on the bus.
    void ClearLink() { link = {}; }
    // A loaded session's host starts over, so what the chip was answering itself doesn't matter.
    void Loaded() {
        reply = {};
        replySize = 0;
        ++connections;
    }

    bool StateValid() const {
        if (address >= registers.size() || nibbles >= 2) return false;
        if (link.descriptorCount > link.descriptors.size() + 2 || link.descriptorBytes > link.descriptors.size() ||
            link.setupRead > link.setup.size() || link.ep0.size > packetBytes) return false;
        for (const auto& out : link.out)
            if (out.size > packetBytes || out.at > out.size) return false;
        for (const auto& in : link.in) {
            if (in.committed > 2) return false;
            for (const auto& packet : in.packet)
                if (packet.size > packetBytes) return false;
            if (in.packet[in.committed].size >= packetBytes) return false;
        }
        return true;
    }

private:
    enum : uint8_t { ifConfig = 0x01, epConfig = 0x06, epPacketHigh = 0x0a, flags24 = 0x1e, flags68 = 0x1f, packetEnd = 0x20,
                     functionAddress = 0x2d, interruptEnable = 0x2e, descriptorRam = 0x30, ep0Buffer = 0x31,
                     setupRegister = 0x32, ep0Count = 0x33, indexLow = 0x3a, indexHigh = 0x3b, indexData = 0x3c };

    static constexpr uint8_t disconnect = 0x01, standby = 0x04;  // in ifConfig

    static bool Writable(uint8_t reg) {
        switch (reg) {
            case 0x05: case flags24: case flags68: case packetEnd: case 0x2a: case 0x2b: case 0x2c: case functionAddress:
            case descriptorRam: case ep0Buffer: case setupRegister: return false;
            default: return true;
        }
    }
    static int Index(uint8_t endpoint) {
        const unsigned number = endpoint & 15;
        return number && !(number & 1) && number <= 8 ? int(number / 2 - 1) : -1;
    }
    uint8_t Config(unsigned index) const { return registers[epConfig + index]; }
    bool Input(unsigned index) const { return Config(index) & 0x40; }
    bool Stalled(unsigned index) const { return Config(index) & 0x04; }
    bool Wide(unsigned index) const { return registers[epPacketHigh + 2 * index] & 0x10; }
    unsigned CommitSize(unsigned index) const {
        const unsigned size = (registers[epPacketHigh + 2 * index] & 7u) << 8 | registers[epPacketHigh + 2 * index + 1];
        return size && size < packetBytes ? size : packetBytes;
    }
    bool DeviceToHost() const { return (link.setup[0] & 0x80) && (link.setup[6] | link.setup[7]); }
    bool WakeupIndexed() const { return registers[indexHigh] == 0xe6 && registers[indexLow] == 0x82; }

    uint8_t ReadRegister() {
        switch (address) {
            case flags24: return Flags(0);
            case flags68: return Flags(2);
            case functionAddress: return link.address;
            case indexData: return WakeupIndexed() ? link.wakeup : registers[indexData];
            case ep0Buffer: {
                auto& ep0 = link.ep0;
                if (ep0.at >= ep0.size) return 0;
                const uint8_t byte = ep0.data[ep0.at++];
                if (ep0.at == ep0.size) {
                    ep0.size = 0;
                    Notify();
                }
                return byte;
            }
            case setupRegister: {
                if (link.setupRead >= link.setup.size()) return 0;
                const uint8_t byte = link.setup[link.setupRead++];
                // The buffer is free for the guest's answer.
                if (link.setupRead == link.setup.size() && link.ep0.guest && DeviceToHost()) interrupts |= ep0Ready;
                return byte;
            }
            default: return registers[address];
        }
    }

    void WriteRegister() {
        switch (address) {
            case ifConfig:
                registers[ifConfig] = value;
                return UpdateConnection();
            case packetEnd:
                for (unsigned i = 0; i < fifos; ++i)
                    if (value & (0x10 << i)) {
                        link.out[i] = {};
                        link.in[i] = {};
                    }
                if (const int index = Index(value & 15); index >= 0 && Input(unsigned(index)) && !InFull(unsigned(index)))
                    Commit(unsigned(index));
                return Notify();
            case descriptorRam: {
                const unsigned at = link.descriptorCount;
                if (at >= link.descriptors.size() + 2) return;
                ++link.descriptorCount;
                if (!at) link.descriptorBytes = value;
                else if (at == 1) {
                    link.descriptorBytes = std::min<uint16_t>(uint16_t(link.descriptorBytes | value << 8),
                                                              uint16_t(link.descriptors.size()));
                } else {
                    link.descriptors[at - 2] = value;
                    // The chip goes on the bus by itself once the last descriptor byte is in.
                    if (link.descriptorCount == link.descriptorBytes + 2) {
                        registers[ifConfig] &= uint8_t(~disconnect);
                        UpdateConnection();
                    }
                }
                return;
            }
            case ep0Buffer:
                if (link.ep0.size < packetBytes) link.ep0.data[link.ep0.size++] = value;
                return;
            case ep0Count: {
                // Sends that much of the buffer, or with 0 accepts a request without data.
                auto& ep0 = link.ep0;
                registers[ep0Count] = value;
                if (!ep0.guest) return;
                ep0.size = std::min<uint8_t>(value, packetBytes);
                ep0.armed = true;
                return Notify();
            }
            case setupRegister:
                if (value && link.ep0.guest) link.ep0.stalled = true;
                return Notify();
            case indexData:
                if (WakeupIndexed()) link.wakeup = value;
                registers[indexData] = value;
                return;
            default:
                if (Writable(address)) registers[address] = value;
                if (address >= epConfig && address < epConfig + fifos) Notify();
        }
    }

    // Full and empty of two endpoints. The programmable flags read as they do after a reset.
    uint8_t Flags(unsigned first) const {
        uint8_t flags = 0;
        for (unsigned i = 0; i < 2; ++i) {
            const unsigned index = first + i;
            const bool input = Input(index);
            const auto& in = link.in[index];
            const bool empty = input ? !in.committed && !in.packet[0].size : OutEmpty(index);
            const bool full = input ? InFull(index) : !OutEmpty(index);
            flags |= uint8_t(((input && empty ? 4 : 0) | (empty ? 2 : 0) | (full ? 1 : 0)) << (4 * i));
        }
        return flags;
    }

    void Commit(unsigned index) {
        ++link.in[index].committed;
        Notify();
    }

    // The pull-up is on with descriptors loaded, until the guest sets DISCON or standby.
    void UpdateConnection() {
        const bool connect = link.descriptorBytes > 18 && link.descriptorCount == link.descriptorBytes + 2 &&
                             !(registers[ifConfig] & (standby | disconnect));
        if (connect == link.connected) return;
        link.connected = connect;
        if (connect) ++connections;
        else Disconnected();
        Notify();
    }
    void ResetBus() {
        link.address = link.newAddress = link.configuration = 0;
        link.ep0 = {};
        link.out = {};
        link.in = {};
    }
    void SetBusActive(bool active) {
        if (link.active == active) return;
        link.active = active;
        interrupts |= busActivity;
    }
    void Notify() const {
        if (notify) notify(notifyContext);
    }

    UsbPacketResult PeekEp0(unsigned* size) const {
        const auto& ep0 = link.ep0;
        if (ep0.stalled) return UsbPacketResult::Stall;
        if (ep0.guest) {
            if (!ep0.armed) return UsbPacketResult::Nak;
            *size = DeviceToHost() ? ep0.size : 0;
        } else {
            *size = std::min<unsigned>(packetBytes, replySize - std::min<unsigned>(replySize, ep0.at));
        }
        return UsbPacketResult::Ack;
    }

    // Requests the chip answers. False passes it to the guest.
    bool Standard() {
        const auto& s = link.setup;
        const unsigned length = s[6] | s[7] << 8;
        replySize = 0;
        if (s[0] & 0x60) return false;
        switch (s[1]) {
            case 0: replySize = 2; reply[0] = (s[0] & 15) == 2 && Index(s[4]) >= 0 && Stalled(unsigned(Index(s[4]))); reply[1] = 0; break;
            case 5: link.newAddress = s[2] & 0x7f; break;
            case 6: if (!Descriptor(s[3], s[2])) return false; break;
            case 8: replySize = 1; reply[0] = link.configuration; break;
            case 9:
                link.configuration = s[2];
                if (s[2]) interrupts |= enumerated;
                break;
            case 10: replySize = 1; reply[0] = 0; break;
            case 11: break;
            default: return false;
        }
        replySize = std::min(replySize, length);
        return true;
    }
    // The RAM holds the device descriptor, its qualifier, the high-speed configuration, the full-speed one and the
    // strings. The host here is a full-speed one.
    bool Descriptor(uint8_t type, uint8_t which) {
        const auto& ram = link.descriptors;
        unsigned configurations = 0, strings = 0;
        for (unsigned at = 0; at + 4 <= link.descriptorBytes && ram[at] >= 2;) {
            const uint8_t found = ram[at + 1];
            const unsigned size = found == 2 ? ram[at + 2] | ram[at + 3] << 8 : ram[at];
            if (size < 2 || size > link.descriptorBytes - at) break;
            const bool match = found == type && (type == 3 ? strings == which : type != 2 || configurations);
            if (found == 2) ++configurations;
            if (found == 3) ++strings;
            if (match) {
                replySize = std::min<unsigned>(size, reply.size());
                std::copy_n(ram.begin() + at, replySize, reply.begin());
                return true;
            }
            at += size;
        }
        return false;
    }

    struct Packet {
        std::array<uint8_t, packetBytes> data{};
        uint8_t size = 0;
    };
    struct Out {
        std::array<uint8_t, packetBytes> data{};
        uint8_t size = 0, at = 0;
        bool full = false;
    };
    // Two packets for the host, then the one being written.
    struct In {
        std::array<Packet, 3> packet{};
        uint8_t committed = 0;
    };
    struct Ep0 {
        std::array<uint8_t, packetBytes> data{};
        uint8_t size = 0;
        uint16_t at = 0;
        bool guest = false, armed = false, stalled = false;
    };
    struct Link {
        std::array<uint8_t, 500> descriptors{};
        uint16_t descriptorCount = 0, descriptorBytes = 0;
        bool connected = false, active = false;
        uint8_t address = 0, newAddress = 0, configuration = 0, wakeup = 0x05, setupRead = 0;
        std::array<uint8_t, 8> setup{};
        Ep0 ep0;
        std::array<Out, fifos> out{};
        std::array<In, fifos> in{};
    } link;

    std::array<uint8_t, 64> registers{};
    uint8_t interrupts = 0, address = 0, value = 0, nibbles = 0;
    bool reading = false;
    std::array<uint8_t, 512> reply{};
    unsigned replySize = 0;
    uint32_t connections = 0;
    void (*notify)(void*) = nullptr;
    void* notifyContext = nullptr;
};
