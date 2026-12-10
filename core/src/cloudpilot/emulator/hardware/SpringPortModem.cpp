#include "SpringPortModem.h"

void SpringPortModem::Reset() {
    Power(false);
    divisor = 0;
    ier = lcr = mcr = scratch = fcr = efr = status = delta = 0;
    txInterrupt = true;
}

void SpringPortModem::Power(bool on) {
    if (powered == on) return;
    powered = on;
    modem.SetPower(on, now);
    modem.SetDTR(mcr & 1, now);
    Service(now);
}

uint8_t SpringPortModem::ModemStatus() const {
    if (!powered) return 0;
    const auto state = modem.GetState();
    const bool carrier = state == frondModem::HayesModem::State::Online ||
                         state == frondModem::HayesModem::State::OnlineCommand;
    return 0x30 | (carrier ? 0x80 : 0);
}

void SpringPortModem::Service(uint64_t time) {
    now = time;
    modem.Service(now);
    const uint8_t next = ModemStatus();
    delta |= ((status ^ next) >> 4) & 0x0b;
    status = next;
}

uint8_t SpringPortModem::Interrupt() const {
    if ((ier & 1) && modem.Available()) return 4;
    if ((ier & 2) && txInterrupt) return 2;
    if ((ier & 8) && delta) return 0;
    return 1;
}

uint8_t SpringPortModem::Read(unsigned reg) {
    switch (reg) {
        case 0: {
            if (lcr & 0x80) return divisor;
            uint8_t byte = 0;
            modem.Read(&byte, 1);
            return byte;
        }
        case 1: return lcr & 0x80 ? divisor >> 8 : ier;
        case 2: {
            if (lcr == 0xbf) return efr;
            const auto reason = Interrupt();
            if (reason == 2) txInterrupt = false;
            return reason | (fcr & 1 ? 0xc0 : 0);
        }
        case 3: return lcr;
        case 4: return mcr;
        case 5: return 0x60 | (modem.Available() ? 1 : 0);
        case 6: {
            const uint8_t value = status | delta;
            delta = 0;
            return value;
        }
        case 7: return scratch;
    }
    return 0xff;
}

void SpringPortModem::Write(unsigned reg, uint8_t value) {
    switch (reg) {
        case 0:
            if (lcr & 0x80) divisor = (divisor & 0xff00) | value;
            else {
                modem.Write(&value, 1, now);
                txInterrupt = true;
            }
            break;
        case 1:
            if (lcr & 0x80) divisor = (divisor & 0xff) | (uint16_t(value) << 8);
            else {
                if ((value & ~ier) & 2) txInterrupt = true;
                ier = value & 0x0f;
            }
            break;
        case 2:
            if (lcr == 0xbf) efr = value;
            else {
                fcr = value;
                if (value & 2) {
                    uint8_t byte;
                    while (modem.Read(&byte, 1)) {}
                }
            }
            break;
        case 3: lcr = value; break;
        case 4:
            mcr = value;
            modem.SetDTR(value & 1, now);
            break;
        case 7: scratch = value; break;
    }
}
