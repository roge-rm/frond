#ifndef FROND_NOKIA_E90_IO_H
#define FROND_NOKIA_E90_IO_H

#include "HostUartPort.h"
#include "ir/Sir.h"
#include "mem.h"
#include "nokia_e90_wifi.h"
#include "omap1710_bluetooth.h"
#include "nokia_isi.h"
#include "omap1710_mmc.h"
#include "omap2420_display.h"
#include "omap2420_power.h"
#include "omap3430_ssi.h"
#include "soc_OMAP2420.h"

namespace nokiaE90 {
using omap1::readWrite;
#include "soc_OMAP1510_uart.ipp"
}  // namespace nokiaE90

class NokiaE90Io {
   public:
    NokiaE90Io(ArmMem& memory, uint32_t linkUpWord)
        : memory(memory), ssi(Omap2420::cpuHz / 1000, {linkUpWord, receivePacket, this}) {
        phone.setSender(sendPacket, this);
        i2c.attachE90Keyboard(&keyboard);
        refresh();
    }

    void setLidOpen(bool open) {
        cover.setLidOpen(open);
        refresh();
    }

    bool setCoverKey(unsigned row, unsigned column, bool pressed) {
        if (!cover.setKey(row, column, pressed)) return false;
        refresh();
        return true;
    }

    bool setInnerKey(unsigned number, bool pressed) {
        if (number >= 0x70 || keyboard.inReset || keyboard.count == keyboard.bytes.size()) return false;
        keyboard.push((number << 1) | !pressed);
        refresh();
        return true;
    }

    // The caller owns the card until it is detached.
    void setCard(VSD* next, bool switchHigh) {
        if (next != card) mmc.power(false);
        card = next;
        cardSwitchHigh = switchHigh;
        mmc.selectCard(card, i2c.power().slotPowered(0));
        refresh();
    }

    void setClock(uint32_t secondsSince2000, uint64_t now) { phone.setClock(secondsSince2000, now); }

    void setModemPower(bool on, uint64_t now) {
        ssi.modemPins(on, on, false, now);
        refresh();
    }

    bool irq() const { return intc.signal(0); }
    bool fiq() const { return intc.signal(1); }
    uint64_t deadline() const {
        return std::min({display.deadline(), ssi.deadline(), wifi.deadline(), uart.deadline(), bluetooth.deadline()});
    }

    void advance(uint64_t now) {
        cycle = now;
        bluetooth.poll(now);
        uart.tick(now, true, &bluetoothPeer);
        display.tick(now);
        ssi.advance(now);
        refresh();
    }

    bool access(uint32_t address, unsigned size, bool write, uint32_t& value, uint64_t now) {
        cycle = now;
        if (!dispatch(address, size, write, value, now)) return false;
        refresh();
        return true;
    }

   private:
    static void receivePacket(void* context, const std::vector<uint8_t>& packet, uint64_t now) {
        if (packet.size() < NokiaIsi::header) return;
        const unsigned length = packet[NokiaIsi::length] | (unsigned(packet[NokiaIsi::length + 1]) << 8);
        const size_t size = NokiaIsi::toObject + length;
        if (size < NokiaIsi::header || (size + 3) / 4 != packet.size() / 4) return;
        // Only the clock resource has been checked through the E90 transport.
        if (packet[NokiaIsi::resource] == 0x19)
            static_cast<NokiaE90Io*>(context)->phone.receive(packet.data(), size, now);
    }

    static void sendPacket(void* context, std::vector<uint8_t> packet, uint64_t) {
        static_cast<NokiaE90Io*>(context)->ssi.queueE90(std::move(packet));
    }

    void refresh() {
        cover.updateGpio(gpio);
        wifi.update(gpio, cycle);
        const uint32_t outputs = gpio[3].output & ~gpio[3].oe;
        bluetooth.setReset(outputs & (1u << (113 - 96)));
        const bool awake = outputs & (1u << (118 - 96));
        uart.setModem(bluetooth.clearToSend(uart.rts(), awake) ? hostUartCts : 0);
        gpio[3].set(98 - 96, bluetooth.pending());
        uart.arm(cycle, true, bluetooth.pending());
        // Assume the same active-low reset and data-ready lines as the Series 80 keyboard.
        keyboard.setReset(!gpio[0].out(1));
        gpio[1].set(35 - 32, !keyboard.ready());
        gpio[1].set(62 - 32, ssi.cawake());
        i2c.power().updateE90CardPins(gpio, cardSwitchHigh);
        mmc.power(i2c.power().slotPowered(0));
        for (unsigned bank = 0; bank < gpio.size(); ++bank) intc.set(29 + bank, gpio[bank].irq());
        intc.set(25, display.irq());
        intc.set(56, i2c.irq());
        intc.set(66, wifi.irq());
        intc.set(72, uart.irq());
        intc.set(67, ssi.portIrq());
        intc.set(68, ssi.port1Irq1());
        intc.set(71, ssi.dmaIrq());
        intc.set(83, mmc.irqPending());
        intc.select();
    }

    bool dispatch(uint32_t address, unsigned size, bool write, uint32_t& value, uint64_t now) {
        constexpr uint32_t gpioBase = 0x48018000, intcBase = 0x480fe000;
        constexpr uint32_t i2cBase = 0x48070000, mmcBase = 0x4809c000;
        if (address - gpioBase < 0x8000 && size == 4)
            return gpio[(address - gpioBase) / 0x2000].access((address - gpioBase) % 0x2000, write, value);
        if (address - intcBase < 0x1000 && size == 4 && !(address & 3))
            return intc.access(address - intcBase, write, value);
        if (address - NokiaE90Wifi::base < NokiaE90Wifi::aperture) {
            wifi.update(gpio, now);
            return wifi.access(address, size, write, value);
        }
        constexpr uint32_t uartBase = 0x4806a000;
        if (address - uartBase < 0x60) {
            const auto offset = address - uartBase;
            if (size != 1 && size != 2 && size != 4) return false;
            if (offset == 0x54 && write && (value & 2)) uart = nokiaE90::OmapUart{Omap2420::cpuHz};
            else if (!uart.access(offset, size, write, value, now, true)) return false;
            if (write && offset == 0x20 && (value & 7) != 7) bluetooth.speedChanged();
            return true;
        }
        if (address - i2cBase < 0x40) return i2c.access(address - i2cBase, size, write, value);
        if (address - mmcBase <= 0x68) return mmc.access(address - mmcBase, size, write, value);
        if (address - Omap2420Display::base < Omap2420Display::aperture)
            return display.access(address, size, write, value, now, &memory);
        if (address - omap3430::Ssi::base < omap3430::Ssi::size)
            return ssi.access(address - omap3430::Ssi::base, size, write, value, now,
                [this](uint32_t physical, bool store, uint32_t& word) {
                    return !(physical & 3) && physical - Omap2420::ramBase <= Omap2420::ramSize - 4 &&
                           memAccess(&memory, physical, 4, store, &word);
                });
        return false;
    }

    ArmMem& memory;
    omap2420::Interrupts intc;
    std::array<omap2420::Gpio, 4> gpio{};
    NokiaE90CoverInput cover;
    HelenKeyboard keyboard{HelenKeyboard::LidSignal::gpio};
    Omap2420I2c i2c{true};
    Omap2420Display display{Omap2420Display::Panel::e90Inner};
    uint64_t cycle = 0;
    NokiaE90Wifi wifi;
    nokiaE90::OmapUart uart{Omap2420::cpuHz};
    NokiaH4Radio bluetooth{Omap2420::cpuHz, "Nokia E90", {0x90, 0x0e, 0, 0, 0, 0x02}, NokiaH4Radio::Firmware::csr};
    SerialHostHooks bluetoothPeer{this,
        [](void* context) { return static_cast<NokiaE90Io*>(context)->bluetooth.read(); },
        [](uint_fast16_t byte, void* context) {
            auto& self = *static_cast<NokiaE90Io*>(context);
            self.bluetooth.write(byte, self.cycle);
        },
        [](void* context) { return static_cast<NokiaE90Io*>(context)->bluetooth.pending(); }};
    NokiaIsi phone{Omap2420::cpuHz};
    omap3430::Ssi ssi;
    Omap1710Mmc mmc;
    VSD* card = nullptr;
    bool cardSwitchHigh = true;
};

#endif
