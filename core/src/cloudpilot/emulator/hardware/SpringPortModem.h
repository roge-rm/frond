#ifndef SpringPortModem_h
#define SpringPortModem_h

#include <cstdint>

#include "modem/HayesModem.h"
#include "modem/PppServer.h"
#include "net/SlirpIp.h"

class SpringPortModem {
   public:
    void Reset();
    void Service(uint64_t now);
    uint8_t Read(unsigned reg);
    void Write(unsigned reg, uint8_t value);
    bool Irq() const { return (mcr & 8) && Interrupt() != 1; }
    bool Online() const { return ppp.IpcpOpen(); }
    void Power(bool on);

    template <typename T>
    void Save(T& chunk) {
        chunk.Put16(divisor);
        chunk.Put8(ier);
        chunk.Put8(lcr);
        chunk.Put8(mcr);
        chunk.Put8(scratch);
        chunk.Put8(fcr);
        chunk.Put8(efr);
        chunk.PutBool(txInterrupt);
        chunk.PutBool(powered);
        chunk.PutString(modem.SavedCall(), 1024);
    }
    template <typename T>
    void Load(T& chunk) {
        divisor = chunk.Get16();
        ier = chunk.Get8();
        lcr = chunk.Get8();
        mcr = chunk.Get8();
        scratch = chunk.Get8();
        fcr = chunk.Get8();
        efr = chunk.Get8();
        txInterrupt = chunk.GetBool();
        const bool on = chunk.GetBool();
        const auto call = chunk.GetString(1024);
        Power(on);
        if (on && !call.empty()) modem.LineDropped(call, now);
        Service(now);
    }

   private:
    uint8_t Interrupt() const;
    uint8_t ModemStatus() const;

    frondNet::SlirpIp network;
    frondModem::PppServer ppp{network, {true, false}};
    frondModem::HayesModem modem{ppp};
    uint64_t now{};
    uint16_t divisor{};
    uint8_t ier{}, lcr{}, mcr{}, scratch{}, fcr{}, efr{};
    uint8_t status{}, delta{};
    bool txInterrupt{true}, powered{false};
};

#endif
