#ifndef FROND_OMAP3430_FM_H
#define FROND_OMAP3430_FM_H

#include <array>
#include <cstdint>
#include <map>

#include "omap3430_i2c.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {

class Bcm2048Fm final : public I2cTarget {
public:
    explicit Bcm2048Fm(uint32_t clockHz) : hz(clockHz) {}

    bool select(unsigned address, bool write) override {
        if (address != 0x22) return false;
        first = write;
        if (!write) rdsByte = 0;
        return true;
    }

    void setStation(unsigned khz) { station = khz; }
    unsigned frequency() const { return 64000 + regs[0x0a] + (unsigned(regs[0x0b]) << 8); }
    bool audible() const { return (regs[0] & 1) && (regs[5] & 0x10) && !(regs[5] & 3) && tuned(); }
    uint32_t dacMask() const {
        return (regs[5] & 4 ? 0xffffu : 0) | (regs[5] & 8 ? 0xffff0000u : 0);
    }
    bool irq() const { return (regs[0x10] & regs[0x12]) || (regs[0x11] & regs[0x13]); }
    uint64_t deadline() const { return tuneAt; }

    void advance(uint64_t now) {
        if (now < tuneAt) return;
        tuneAt = UINT64_MAX;
        const unsigned mode = regs[9] & 3;
        bool found = mode != 2;
        if (mode == 2) {
            const bool japan = regs[1] & 1;
            found = station >= (japan ? 76000u : 87500u) && station <= (japan ? 90000u : 108000u);
            if (found) setFrequency(station);
        } else if (mode == 3) {
            const unsigned alternate = 64000 + regs[0x0c] + (unsigned(regs[0x0d]) << 8);
            setFrequency(alternate);
        }
        regs[0x12] |= found ? 1 : 2;
    }

    bool send(uint8_t value, uint64_t now) override {
        advance(now);
        if (first) {
            pointer = value;
            first = false;
            return true;
        }
        const uint8_t reg = pointer++;
        if (reg == 0x12 || reg == 0x13) return true;
        regs[reg] = value;
        if (reg == 9 && (regs[0] & 1))
            tuneAt = now + hz / 100;
        if (reg == 0 && !(value & 1)) {
            tuneAt = UINT64_MAX;
            regs[0x12] = regs[0x13] = 0;
        }
        return true;
    }

    uint8_t receive(uint64_t now) override {
        advance(now);
        if (pointer == 0x80) return rdsByte++ % 3 == 0 ? 0x7c : 0xff;
        const uint8_t reg = pointer++;
        switch (reg) {
            case 0x0f: return tuned() ? uint8_t(-55) : uint8_t(-105);
            case 0x12: {
                const uint8_t value = regs[reg] | (tuned() ? 0x60 : 0);
                regs[reg] = 0;
                return value;
            }
            case 0x13: {
                const uint8_t value = regs[reg];
                regs[reg] = 0;
                return value;
            }
            default: return regs[reg];
        }
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    void setFrequency(unsigned khz) {
        const unsigned offset = khz - 64000;
        regs[0x0a] = offset;
        regs[0x0b] = offset >> 8;
    }
    bool tuned() const { return station && station == frequency(); }

    const uint32_t hz;
    std::array<uint8_t, 256> regs{};
    uint64_t tuneAt = UINT64_MAX;
    unsigned station = 0, rdsByte = 0;
    uint8_t pointer = 0;
    bool first = false;
};

class Si4713 final : public I2cTarget {
public:
    explicit Si4713(uint32_t clockHz) : hz(clockHz) {}

    void setReset(bool released) {
        if (released == enabled) return;
        enabled = released;
        if (enabled) return;
        powered = stc = false;
        power = antenna = 0;
        frequency = 0;
        status.fill(0);
        property.clear();
        ps.fill({});
        count = cursor = 0;
        commandAt = tuneAt = UINT64_MAX;
        interrupt = false;
    }

    bool select(unsigned address, bool write) override {
        if (address != 0x63 || !enabled) return false;
        if (write) count = 0;
        else cursor = 0;
        return true;
    }

    bool send(uint8_t byte, uint64_t now) override {
        advance(now);
        if (count == packet.size()) return false;
        packet[count++] = byte;
        if (count == commandLength(packet[0])) {
            status.fill(0);
            commandAt = now + hz / 10000;
        }
        return true;
    }

    uint8_t receive(uint64_t now) override {
        advance(now);
        if (cursor == 0) interrupt = false;
        return cursor < status.size() ? status[cursor++] : 0;
    }

    bool irq() const { return interrupt; }
    uint64_t deadline() const { return std::min(commandAt, tuneAt); }
    unsigned frequencyKhz() const { return frequency * 10; }
    bool transmitting() const { return powered && power && frequency; }
    uint32_t lineMask() const {
        const auto it = property.find(0x2105);
        const unsigned mute = it == property.end() ? 0 : it->second;
        return (mute & 1 ? 0 : 0xffffu) | (mute & 2 ? 0 : 0xffff0000u);
    }

    void advance(uint64_t now) {
        if (now >= commandAt) {
            const uint64_t completed = commandAt;
            commandAt = UINT64_MAX;
            command(completed);
            interrupt = true;
        }
        if (now >= tuneAt) {
            tuneAt = UINT64_MAX;
            stc = true;
            interrupt = true;
        }
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    static unsigned commandLength(unsigned op) {
        switch (op) {
            case 0x01: return 3;
            case 0x12: case 0x36: return 6;
            case 0x13: case 0x30: return 4;
            case 0x31: case 0x32: return 5;
            case 0x33: case 0x34: case 0x80: case 0x81: return 2;
            case 0x35: return 8;
            default: return 1;
        }
    }

    unsigned arg16(unsigned begin) const { return (unsigned(packet[begin]) << 8) | packet[begin + 1]; }

    void command(uint64_t now) {
        const unsigned op = packet[0];
        status[0] = 0x80;
        if (!powered && op != 0x01) {
            status[0] |= 0x40;
            return;
        }
        switch (op) {
            case 0x01:
                powered = true;
                break;
            case 0x10:
                status = {0x80, 0x0d, 1, 0, 0, 0, 1, 0, 0x41};
                break;
            case 0x11:
                powered = false;
                power = 0;
                break;
            case 0x12:
                property[arg16(2)] = arg16(4);
                break;
            case 0x13: {
                const auto found = property.find(arg16(2));
                const unsigned value = found != property.end() ? found->second : 0;
                status[2] = value >> 8;
                status[3] = value;
                break;
            }
            case 0x14:
                status[0] |= stc;
                stc = false;
                break;
            case 0x30: case 0x32:
                frequency = std::clamp(arg16(2), 7600u, 10800u);
                if (op == 0x32) antenna = packet[4];
                stc = false;
                tuneAt = now + hz / 1000;
                break;
            case 0x31:
                power = packet[3];
                antenna = packet[4];
                stc = false;
                tuneAt = now + hz / 1000;
                break;
            case 0x33:
                status[0] |= stc;
                status[2] = frequency >> 8;
                status[3] = frequency;
                status[5] = power;
                status[6] = antenna;
                status[7] = 0xff;
                if (packet[1] & 1) stc = false;
                break;
            case 0x34:
                break;
            case 0x35:
                status[2] = 20;
                status[4] = 20;
                break;
            case 0x36:
                std::copy_n(packet.begin() + 2, 4, ps[packet[1] & 31].begin());
                break;
            case 0x80: case 0x81:
                break;
            default:
                status[0] |= 0x40;
                break;
        }
    }

    const uint32_t hz;
    std::array<uint8_t, 8> packet{};
    std::array<uint8_t, 9> status{};
    std::array<std::array<uint8_t, 4>, 32> ps{};
    std::map<unsigned, unsigned> property;
    uint64_t commandAt = UINT64_MAX, tuneAt = UINT64_MAX;
    unsigned count = 0, cursor = 0, frequency = 0;
    uint8_t power = 0, antenna = 0;
    bool enabled = false, powered = false, stc = false, interrupt = false;
};

}  // namespace omap3430

#endif
