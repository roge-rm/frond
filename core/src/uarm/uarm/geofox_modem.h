#ifndef FROND_GEOFOX_MODEM_H
#define FROND_GEOFOX_MODEM_H

#include <cstring>

#include "SerialModem.h"
#include "geofox_pccard.h"
#include "hplx_pc_uart.h"

class GeofoxModem {
   public:
    GeofoxModem(void* clock, uint64_t (*time)(void*)) : uart(clock, time) {}
    ~GeofoxModem() { modem.Stop(); }

    bool start(std::string& error, frondModem::PipeLine* sync = nullptr) {
        return modem.Start(&uart, error, sync);
    }
    std::string describe() const {
        auto state = modem.Describe();
        if (const auto* ppp = modem.Ppp(); ppp && ppp->IpcpOpen()) state += " ppp";
        return state;
    }

    void reset() {
        setPins({});
        option = control = 0;
    }

    void setPins(GeofoxPcCard::Pins value) {
        if ((pins.powerEnabled && !value.powerEnabled) || (!pins.resetAsserted && value.resetAsserted)) {
            option = control = 0;
            uart.Reset();
            nextPoll = 0;
        }
        pins = value;
    }

    // Only the Geofox socket has these test controls. Series 7 drives setPins directly.
    void setGeofoxPins(GeofoxPcCard::Pins value) {
        const auto& lab = frondLab::Current();
        if (generation != lab.cardGeneration) {
            generation = lab.cardGeneration;
            reset();
        }
        detected = lab.cardOnline;
        irqEnabled = lab.cardIrq;
        value.powerEnabled = value.powerEnabled && detected && lab.cardPower;
        setPins(value);
    }
    bool present() const { return detected; }
    bool interrupt() const { return irqEnabled && ioEnabled() && uart.Irq(); }
    bool ready() const { return pins.powerEnabled && !pins.resetAsserted && !(option & 0x80); }
    uint8_t status() const {
        if (!detected) return 0x06;
        return 0x18 | (pins.powerEnabled ? 0x60 : 0) |
               ((option & 0x3f) ? (pins.powerEnabled && !interrupt() ? 0x80 : 0) : (ready() ? 0x80 : 0));
    }

    uint64_t nextEvent() const { return ioEnabled() ? nextPoll : UINT64_MAX; }
    void service(uint64_t now) {
        nextPoll = now + 100000;
        modem.Service();
        uart.Poll();
    }

    bool access(uint32_t offset, unsigned bytes, bool write, uint8_t* data) {
        using Socket = GeofoxPcCard;
        if (offset >= Socket::size || bytes > Socket::windowSize - offset % Socket::windowSize) return false;
        const unsigned window = offset / Socket::windowSize;
        return accessWindow(window == 0, window == 2, offset % Socket::windowSize, bytes, write, data);
    }

    bool accessWindow(bool attribute, bool io, uint32_t address, unsigned bytes, bool write, uint8_t* data) {
        if (!write) std::memset(data, 0xff, bytes);
        if (!pins.powerEnabled || pins.resetAsserted) return true;
        if (attribute) {
            for (unsigned i = 0; i < bytes; ++i) {
                const uint32_t attr = address + i;
                if (attr == configBase) {
                    if (write) {
                        if ((data[i] & 0x80) && !(option & 0x80)) {
                            control = 0;
                            uart.Reset();
                        }
                        option = data[i];
                    } else data[i] = option;
                } else if (attr == configBase + 2) {
                    if (write) control = data[i] & 0x7c;
                    else data[i] = control | (interrupt() ? 2 : 0);
                } else if (!write && ready() && !(attr & 1)) {
                    data[i] = attr / 2 < sizeof(cis) ? cis[attr / 2] : 0xff;
                }
            }
        } else if (io && ioEnabled()) {
            for (unsigned i = 0; i < bytes; ++i) {
                const uint32_t port = address + i;
                if (port < ioBase || port >= ioBase + 8) continue;
                if (write) uart.WriteRegister(port - ioBase, data[i]);
                else data[i] = uart.ReadRegister(port - ioBase);
            }
        }
        return true;
    }

    GeofoxPcCard::Pins socketPins() const { return pins; }
    template <class A> void cfState(A& a) {
        state(a);
        uart.ModemStatus(a);
    }

    template <class A> void state(A& a) {
        a.DoBool(pins.powerEnabled).DoBool(pins.resetAsserted).Do8(option).Do8(control);
        a.Require(!(control & ~0x7c), "Geofox modem control");
        uart.SaveLoad(a);
    }

   private:
    static constexpr uint32_t configBase = 0x200, ioBase = 0x3f8;
    static constexpr uint8_t cis[] = {
        0x01, 3, 0xdb, 0x01, 0xff,
        0x15, 23, 4, 1, 'F','r','o','n','d',0, 'P','C',' ','C','a','r','d',' ','M','o','d','e','m',0,0xff,
        0x21, 2, 2, 0,                         // Serial function
        0x22, 4, 0, 2, 0x0f, 0x1f,               // 16550 serial interface
        0x22, 3, 2, 0x06, 0,               // Data modem
        0x1a, 5, 1, 1, 0, 2, 3,               // COR and CCSR at 0x200
        0x1b, 11, 0xc1, 0x41, 0x19, 1, 0x55, 0xa3, 0x60, 0xf8, 0x03, 7, 0x20, // 5 V, 0x3f8, level IREQ
        0x14, 0, 0xff,
    };

    // This card uses the byte-wide I/O window and level-triggered IREQ.
    bool ioEnabled() const { return ready() && (option & 0x3f) == 1; }

    HpLx::PcUart uart;
    SerialModem modem;
    GeofoxPcCard::Pins pins{};
    bool detected = true, irqEnabled = true;
    uint64_t generation = 0;
    uint64_t nextPoll = 0;
    uint8_t option = 0, control = 0;
};

#endif
