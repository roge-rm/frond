#ifndef FROND_CLPS6700_H
#define FROND_CLPS6700_H

#include <array>
#include <cstdint>
#include <cstring>

#include "cf_ata.h"

// CL-PS6700 on CS4 of the Osaris, with one CompactFlash card. The card bus
// completes each PIO transaction before the next CPU access.
class ClPs6700 {
   public:
    static constexpr uint32_t cardBase = 0x40000000, windowSize = 0x04000000, size = 4 * windowSize;

    bool present() const { return backend.sectors != 0; }
    bool powered() const { return present() && (power & powerEnable); }
    bool ready() const { return powered() && !resetAsserted() && !config.ResetAsserted(); }
    bool readyPin() const { return ready() && (!ioMode() || !ata.Irq()); }
    bool interrupt(unsigned output = 0) const {
        return (pending & mask & (output ? outputSelect : uint16_t(~outputSelect))) != 0;
    }

    bool attach(const CfAta::Bus& bus) {
        if (present() || !bus.sectors || bus.sectors > CfAta::maxSectors ||
            !bus.read || !bus.write || !bus.flush) return false;
        backend = bus;
        resetCard();
        refreshInputs();
        return true;
    }

    void detach() {
        if (!present()) return;
        backend = {};
        if (power & disableOnRemoval) interface &= ~cardEnable;
        if (power & powerOffOnRemoval) power &= ~powerEnable;
        resetCard();
        refreshInputs();
    }

    void reset() {
        pending = mask = outputSelect = 0;
        reservedWritten = 0;
        system = 0x1f8;
        interface = power = cardPower = dma = 0;
        timing = {0x1f00, 0, 0x1f00, 0};
        resetCard();
        previousInputs = inputs();
    }

    void standby() {
        if (power & powerOffInStandby) setPower(power & ~powerEnable);
    }

    void setWriteProtected(bool locked) {
        backend.writable = !locked;
        if (locked) ata.AbortWrite(cardBus());
        refreshInputs();
    }

    template <typename A>
    void state(A& a, uint32_t& sectors) {
        a.Do32(sectors).Do16(pending).Do16(mask).Do16(outputSelect).Do16(previousInputs)
            .Do16(system).Do16(interface).Do16(power).Do16(cardPower).Do16(dma)
            .DoBuffer16(timing.data(), timing.size()).Do8(reservedWritten);
        config.SaveLoad(a);
        ata.SaveLoad(a);
        a.Require(sectors <= CfAta::maxSectors && ata.ValidTransfer(sectors) &&
                  system <= 0x03ff && interface <= 0x1fff && power <= 0x3fff &&
                  reservedWritten <= 7, "CompactFlash controller");
    }

    uint32_t sectors() const { return backend.sectors; }

    void restoreBus(const ClPs6700* live, bool swapped) {
        backend = live ? live->backend : CfAta::Bus{};
        if (swapped) {
            if (!present()) {
                if (power & disableOnRemoval) interface &= ~cardEnable;
                if (power & powerOffOnRemoval) power &= ~powerEnable;
            }
            resetCard();
        } else if (!cardBus().writable) {
            ata.AbortWrite(cardBus());
        }
        refreshInputs();
    }

    bool access(uint32_t offset, unsigned bytes, bool write, uint8_t* data) {
        if ((bytes != 1 && bytes != 2 && bytes != 4) || offset >= size ||
            bytes > windowSize - offset % windowSize)
            return false;
        const auto window = offset / windowSize;
        const auto address = offset % windowSize;
        if (window == 3) {
            if (bytes != 4 || (address & 3)) return false;
            if (write) {
                if (!writeRegister(address, uint16_t(data[0] | uint16_t(data[1]) << 8))) return false;
            } else {
                uint16_t value;
                if (!readRegister(address, value)) return false;
                data[0] = uint8_t(value);
                data[1] = uint8_t(value >> 8);
                data[2] = data[3] = 0;
            }
        } else {
            accessCard(window, address, bytes, write, data);
        }
        refreshInputs();
        return true;
    }

   private:
    static constexpr uint16_t cardReset = 0x1000, resetOutput = 0x0800, cardEnable = 0x0400;
    static constexpr uint16_t writeProtect = 0x0200, cardIo = 0x0100;
    static constexpr uint16_t powerEnable = 0x20, disableOnRemoval = 0x10;
    static constexpr uint16_t powerOffOnRemoval = 0x08, powerOffInStandby = 0x04, forceIdle = 0x02;
    static constexpr uint16_t batteryGood = 0x0003, detectPins = 0x000c, voltagePins = 0x0030;
    static constexpr uint16_t protectPin = 0x0200, readyLevel = 0x0400, idleLevel = 0x1000;
    static constexpr uint16_t writeFailed = 0x2000, readFailed = 0x4000;

    CfAta::Bus backend{};
    CfAta ata;
    CfConfig config;
    uint16_t pending = 0, mask = 0, outputSelect = 0, previousInputs = idleLevel | detectPins | voltagePins;
    uint16_t system = 0x1f8, interface = 0, power = 0, cardPower = 0, dma = 0;
    std::array<uint16_t, 4> timing{0x1f00, 0, 0x1f00, 0};
    uint8_t reservedWritten = 0;

    bool resetAsserted() const { return (interface & (cardReset | resetOutput)) == (cardReset | resetOutput); }
    bool ioMode() const { return interface & cardIo; }
    uint16_t inputs() const {
        uint16_t value = idleLevel;
        if (!present()) return value | detectPins | voltagePins;
        // The card is 3.3 V. In I/O mode WP is the active-low IOIS16 signal.
        value |= 0x20;
        if (powered()) value |= batteryGood;
        if (!ioMode() && !backend.writable) value |= protectPin;
        if (readyPin()) value |= readyLevel;
        return value;
    }

    void capture(uint16_t changes) {
        if (reservedWritten == 7) pending |= changes;
    }
    void refreshInputs() {
        const auto now = inputs();
        capture(previousInputs ^ now);
        previousInputs = now;
    }
    void resetCard() {
        config = {};
        ata = {};
    }
    void setPower(uint16_t value) {
        const bool wasPowered = powered();
        power = value;
        if (wasPowered && !powered()) resetCard();
        refreshInputs();
    }

    CfAta::Bus cardBus() const {
        auto bus = backend;
        bus.writable = bus.writable && !(interface & writeProtect);
        return bus;
    }

    void accessCard(unsigned window, uint32_t address, unsigned bytes, bool write, uint8_t* data) {
        const auto unavailable = [&] {
            capture(write ? writeFailed : readFailed);
            if (!write) std::memset(data, 0xff, bytes);
        };
        if (!powered() || resetAsserted() || !(interface & cardEnable) || (power & forceIdle)) {
            unavailable();
            return;
        }
        if (window == 0) {
            for (unsigned i = 0; i < bytes; ++i) {
                const auto value = config.Attribute(address + i, write, write ? data[i] : 0, true, ready(),
                                                    ata.PendingIrq());
                if (!write) data[i] = value;
            }
            if (write && config.ResetAsserted()) ata = {};
        } else if (ready() && ((window == 1 && ioMode() && config.IoMode()) ||
                               (window == 2 && !ioMode()))) {
            const unsigned reg = address & 15;
            if (bytes == 4 && !(system & 0x0100)) {
                if (!write) data[2] = data[3] = 0;
                bytes = 2;
            }
            ata.Access(cardBus(), reg, bytes, write, data);
        } else {
            unavailable();
        }
    }

    bool readRegister(uint32_t address, uint16_t& value) const {
        switch (address) {
            case 0x0000: value = pending; break;
            case 0x0400: value = mask; break;
            case 0x0c00: value = outputSelect; break;
            case 0x1c00: value = inputs(); break;
            case 0x2000: value = system; break;
            case 0x2400: value = interface; break;
            case 0x2800: value = power; break;
            case 0x2c00: value = cardPower; break;
            case 0x3000: case 0x3400: case 0x3800: case 0x3c00: value = timing[(address - 0x3000) / 0x400]; break;
            case 0x4000: value = dma; break;
            case 0x4400: value = 0x0040; break;
            default: return false;
        }
        return true;
    }

    bool writeRegister(uint32_t address, uint16_t value) {
        switch (address) {
            case 0x0400: mask = value; break;
            case 0x0800: pending &= ~value; break;
            case 0x0c00: outputSelect = value; break;
            // Cirrus requires these three writes before interrupt capture.
            case 0x1000: case 0x1400: case 0x1800: {
                const unsigned bit = 1u << ((address - 0x1000) / 0x400);
                if (value == 0xffff) reservedWritten |= bit;
                else reservedWritten &= ~bit;
                break;
            }
            case 0x2000: system = value & 0x03ff; break;
            case 0x2400: {
                const bool wasReset = resetAsserted();
                interface = value & 0x1fff;
                if (!wasReset && resetAsserted()) resetCard();
                if (interface & writeProtect) ata.AbortWrite(cardBus());
                break;
            }
            case 0x2800: setPower(value & 0x3fff); break;
            case 0x2c00: cardPower = value; break;
            case 0x3000: case 0x3400: case 0x3800: case 0x3c00: timing[(address - 0x3000) / 0x400] = value; break;
            case 0x4000: dma = value; break;
            default: return false;
        }
        return true;
    }
};

#endif
