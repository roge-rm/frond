#ifndef FROND_NOKIA_E90_IO_H
#define FROND_NOKIA_E90_IO_H

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

#include "HostUartPort.h"
#include "ir/Sir.h"
#include "machine_state_archive.h"
#include "mem.h"
#include "nokia_e90_cover_panel.h"
#include "nokia_e90_tone.h"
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
        display.modelDispcResetBusy();
        display.attachCover();
        display.connectRfbiCs1(NokiaE90CoverPanel::cycle, &coverPanel);
        phone.enablePacketData();
        phone.setSeries60();
        // A made-up, locally administered address. The phone side keeps it and WLAN starts with it.
        phone.setWlanAddress({0x02, 0x46, 0x72, 0x45, 0x39, 0x30});
        phone.setSender(sendPacket, this);
        i2c.attachE90Keyboard(&keyboard);
        i2c.power().startE90CardPins(gpio, cardSwitchHigh);
        refresh();
    }

    void setSim(bool inserted) { phone.setSim(inserted); }

    void setLidOpen(bool open) {
        cover.setLidOpen(open);
        refresh();
    }
    bool lidOpen() const { return cover.lidOpen(); }

    // For a restart: what the phone side remembers, the lid and the card stay.
    void keepFrom(NokiaE90Io& last, uint64_t now) {
        last.phone.restart(now);
        std::vector<uint8_t> memory;
        StateWriter writer(memory);
        last.phone.archive(writer);
        StateReader reader(memory.data(), memory.size());
        phone.archive(reader);
        cover.setLidOpen(last.cover.lidOpen());
        setCard(last.card, last.cardSwitchHigh);
    }

    bool setCoverKey(unsigned row, unsigned column, bool pressed) {
        if (!cover.setKey(row, column, pressed)) return false;
        refresh();
        return true;
    }

    bool innerKeyRoom() const { return keyboard.inReset || keyboard.count < keyboard.bytes.size() / 2; }

    bool setInnerKey(unsigned number, bool pressed) {
        if (number >= 0x70 || keyboard.inReset || keyboard.count == keyboard.bytes.size()) return false;
        keyboard.push((number << 1) | !pressed);
        refresh();
        return true;
    }

    // The caller owns the card until it is detached. The switch is high with a card in, which is when the guest
    // powers the slot.
    void setCard(VSD* next, bool switchHigh) {
        if (next != card) mmc.power(false);
        card = next;
        cardSwitchHigh = switchHigh;
        if (!cycle) i2c.power().startE90CardPins(gpio, cardSwitchHigh);
        mmc.selectCard(card, i2c.power().slotPowered(0));
        refresh();
    }

    NokiaIsi& phoneSide() { return phone; }
    Omap1710Mmc& cardHost() { return mmc; }

    // The guest asks the phone side for the time as it starts.
    void setClock(uint32_t secondsSince2000, uint64_t now) { phone.setClock(secondsSince2000, now); }
    void forwardClock(uint64_t seconds, uint64_t now) { phone.forwardClock(seconds, now); }

    void setModemPower(bool on, uint64_t now) {
        ssi.modemPins(on, on, false, now);
        refresh();
    }

    const Omap2420Display& screen() const { return display; }
    bool coverVisible() const { return coverPanel.visible(); }
    Omap2420Display& innerPanel() { return display; }
    omap2420::Interrupts& interrupts() { return intc; }
    void setFlashIrq(bool high) {
        gpio[0].set(26, high);
        intc.set(29, gpio[0].irq());
    }

    bool irq() const { return !claimed[0] && intc.signal(0); }
    bool fiq() const { return !claimed[1] && intc.signal(1); }
    uint64_t deadline() const {
        return std::min({phone.radioDeadline(), display.deadline(), ssi.deadline(), wifi.deadline(), uart.deadline(), bluetooth.deadline(),
                         tone.deadline(), keyboard.ready() && keyLineAt > cycle ? keyLineAt : UINT64_MAX});
    }

    void advance(uint64_t now) {
        cycle = now;
        if (now >= phone.radioDeadline()) phone.pollRadio(now);
        if (now >= tone.deadline()) sendPacket(this, tone.finish(), now);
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
    friend struct Omap2420SnapshotCodec;
    void tracePacket(const char* direction, const std::vector<uint8_t>& packet) const {
        if (!trace || packet.size() < NokiaIsi::header) return;
        std::fprintf(stderr, "E90 ISI %s resource=%02x id=%02x length=%02x%02x bytes=%zu\n",
                     direction, packet[3], packet[9], packet[5], packet[4], packet.size());
        for (const uint8_t byte : packet) std::fprintf(stderr, "%02x", byte);
        std::fputc('\n', stderr);
    }

    static void receivePacket(void* context, const std::vector<uint8_t>& packet, uint64_t now) {
        static_cast<NokiaE90Io*>(context)->tracePacket("request", packet);
        if (packet.size() < NokiaIsi::header) return;
        const unsigned length = packet[NokiaIsi::length] | (unsigned(packet[NokiaIsi::length + 1]) << 8);
        const size_t size = NokiaIsi::toObject + length;
        if (size < NokiaIsi::header || (size + 3) / 4 != packet.size() / 4) return;
        if (packet[NokiaIsi::resource] == 0 && packet[NokiaIsi::messageId] == 5 && size == 10) {
            // ISC negotiates a 2048-byte frame and the multiplexer object number.
            sendPacket(context, {0, 0, 0, 0, 10, 0, 0, 0, packet[8], 6, 8, 0, 0, 76, 1, 0}, now);
            return;
        }
        if (packet[3] == 0x15 && packet[9] == 0x16) {
            // NOKIATSY asks the modem for its radio state.
            sendPacket(context, {0, packet[2], packet[1], 0x15, 6, 0, packet[7], packet[6],
                                 packet[8], 0x79, 1, 1}, now);
            return;
        }
        if (packet[3] == 0x3a && packet[9] >= 0x20 && packet[9] <= 0x28 && !(packet[9] & 1)) {
            if (packet[9] == 0x22) lightChannels(context, packet, size, now);
            // Fades, settings and patterns of those channels. Taken as done, the screen and keys always look lit.
            else if (packet[9] != 0x26)
                sendPacket(context, {0, packet[2], packet[1], 0x3a, 6, 0, packet[7], packet[6],
                                     packet[8], uint8_t(packet[9] + 1), 0, 0}, now);
            return;
        }
        if (packet[3] == 0x35 && (packet[9] == 0 || packet[9] == 2)) {
            // Startup self-tests and the self-test state change. The phone side always passes.
            sendPacket(context, {0, packet[2], packet[1], 0x35, 6, 0, packet[7], packet[6],
                                 packet[8], uint8_t(packet[9] + 1), 0, 0}, now);
            return;
        }
        if (packet[3] == 0x59 && packet[9] == 0x42) {
            // Last step of the phone's startup checks, zero is done.
            sendPacket(context, {0, packet[2], packet[1], 0x59, 6, 0, packet[7], packet[6],
                                 packet[8], 0x43, 0, 0}, now);
            return;
        }
        if (packet[3] == NokiaE90Tone::resource) {
            for (auto& answer : static_cast<NokiaE90Io*>(context)->tone.receive(packet, size, now))
                sendPacket(context, std::move(answer), now);
            return;
        }
        if (packet[3] == 0xd7 && packet[9] == 9 && size == 12) {
            // USB accessory query. No cable is connected.
            sendPacket(context, {0, packet[2], packet[1], 0xd7, 8, 0, packet[7], packet[6],
                                 packet[8], 10, packet[10], 0, 0, 0}, now);
            return;
        }
        if (packet[3] == 0 && packet[6] == 76 && size == 12 &&
            (packet[9] == 1 || packet[9] == 7) && packet[10] <= 75) {
            // Assign each ISC channel a distinct object outside the multiplexer.
            sendPacket(context, {0, 0, 0, 0, 7, 0, 0, 76, packet[8], 2, packet[10],
                                 uint8_t(0x80 + packet[10]), 0}, now);
            return;
        }
        static_cast<NokiaE90Io*>(context)->phone.receive(packet.data(), size, now);
    }

    // The phone numbers its light channels and the computer asks for them by name. Each block asked for comes
    // back with its channel number, and a light the E90 doesn't have is left out.
    static void lightChannels(void* context, const std::vector<uint8_t>& packet, size_t size, uint64_t now) {
        constexpr std::array<std::string_view, 4> lights{"KBD", "DISPLAY", "KBD2", "DISPLAY2"};
        constexpr size_t blocks = NokiaIsi::header + 2, name = 4;
        constexpr uint8_t lightBlock = 0x16;
        std::vector<uint8_t> found;
        uint8_t count = 0;
        for (size_t at = blocks; at + name < size && packet[at + 1] > name && at + packet[at + 1] <= size;
             at += packet[at + 1]) {
            if (packet[at] != lightBlock) continue;
            const auto first = packet.begin() + at, last = first + packet[at + 1];
            const std::string_view asked(reinterpret_cast<const char*>(&*first) + name,
                                         size_t(std::find(first + name, last, 0) - first) - name);
            const auto light = std::find(lights.begin(), lights.end(), asked);
            if (light == lights.end()) continue;
            found.insert(found.end(), first, last);
            found[found.size() - packet[at + 1] + 2] = uint8_t(light - lights.begin() + 1);
            ++count;
        }
        const size_t length = 6 + found.size();
        found.insert(found.begin(), {0, packet[2], packet[1], 0x3a, uint8_t(length), uint8_t(length >> 8),
                                     packet[7], packet[6], packet[8], 0x23, 0, count});
        sendPacket(context, std::move(found), now);
    }

    static void sendPacket(void* context, std::vector<uint8_t> packet, uint64_t) {
        // NOKIATSY reads four status bytes on a successful SIM service 0x35 reply.
        if (packet.size() == 12 && packet[3] == 9 && packet[9] == 0x2a &&
            packet[10] == 0x35 && packet[11] == 1) {
            packet.resize(16, 0);
            packet[4] = 10;
        }
        static_cast<NokiaE90Io*>(context)->tracePacket("reply", packet);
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
        // GPIO1 pulses high for reset. The controller reports its status on release.
        const bool resetting = keyboard.inReset;
        keyboard.setReset(gpio[0].output & ~gpio[0].oe & 2);
        if (resetting && !keyboard.inReset) keyboard.push(0xf1);
        // The guest waits for the line to rise for each byte, so it drops for 2 ms once one is read.
        if (keyboard.count < keysWaiting) keyLineAt = cycle + Omap2420::cpuHz / 500;
        keysWaiting = keyboard.count;
        gpio[1].set(35 - 32, keyboard.ready() && cycle >= keyLineAt);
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
        if (address - intcBase < 0x1000 && size == 4 && !(address & 3)) {
            // Hold the selected source until NEWIRQAGR, without re-entering its handler.
            const unsigned offset = address - intcBase;
            if (!write && (offset == 0x40 || offset == 0x44)) {
                const unsigned line = (offset - 0x40) / 4;
                claimed[line] = intc.active[line] >= 0;
            }
            if (write && offset == 0x48) {
                if (value & 1) claimed[0] = false;
                if (value & 2) claimed[1] = false;
            }
            if (write && offset == 0x10 && (value & 2)) claimed = {};
            return intc.access(offset, write, value);
        }
        if (address - NokiaE90Wifi::base < NokiaE90Wifi::aperture) {
            wifi.update(gpio, now);
            return wifi.access(address, size, write, value);
        }
        constexpr uint32_t uartBase = 0x4806a000;
        if (address - uartBase < 0x60) {
            const auto offset = address - uartBase;
            if (size != 1 && size != 2 && size != 4) return false;
            if (offset == 0x54 && write && (value & 2)) {
                // MDR1 resets to mode 7, UART off. The Bluetooth driver waits for it.
                uart = nokiaE90::OmapUart{Omap2420::cpuHz};
                uart.registers[8] = 7;
            } else if (!uart.access(offset, size, write, value, now, true)) return false;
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
    const bool trace = std::getenv("FROND_E90_ISI") != nullptr;  // Logs the messages to and from the phone side.
    omap2420::Interrupts intc;
    std::array<bool, 2> claimed{};
    std::array<omap2420::Gpio, 4> gpio{};
    NokiaE90CoverInput cover;
    HelenKeyboard keyboard{HelenKeyboard::LidSignal::gpio};
    uint64_t keyLineAt = 0;
    unsigned keysWaiting = 0;
    Omap2420I2c i2c{true};
    Omap2420Display display{Omap2420Display::Panel::e90Inner};
    NokiaE90CoverPanel coverPanel;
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
    NokiaE90Tone tone{Omap2420::cpuHz};
    omap3430::Ssi ssi;
    Omap1710Mmc mmc;
    VSD* card = nullptr;
    bool cardSwitchHigh = false;
};

#endif
