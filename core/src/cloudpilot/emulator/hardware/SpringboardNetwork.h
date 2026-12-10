#ifndef SpringboardNetwork_h
#define SpringboardNetwork_h

#include <memory>

#include "EmTransportSerialNull.h"
#include "modem/HayesModem.h"
#include "modem/PppServer.h"
#include "net/SlirpIp.h"
#include "radio/GsmModem.h"

class SpringboardNetwork : public EmTransportSerialNull {
   public:
    enum class Kind : uint16_t { phone = 0x4650, wireless = 0x4657 };
    explicit SpringboardNetwork(Kind kind);
    void Reset();
    void Service(uint64_t now);
    uint16_t ReadRegister(unsigned offset);
    void WriteRegister(unsigned offset, uint16_t value);
    bool Online() const { return selected && ppp.IpcpOpen(); }
    bool Selected() const { return selected; }

    template <typename T>
    void Save(T& chunk) {
        chunk.PutBool(selected);
        chunk.PutString(modem.SavedCall(), 1024);
    }
    template <typename T>
    bool Load(T& chunk, bool fitted) {
        const bool enabled = chunk.GetBool();
        const auto savedCall = chunk.GetString(1024);
        if ((!enabled && !savedCall.empty()) || (enabled && !fitted)) return false;
        Select(enabled);
        return savedCall.empty() || modem.LineDropped(savedCall, now);
    }

    bool Read(long& size, void* data) override;
    bool Write(long& size, const void* data) override;
    size_t BytesPending() override;
    bool CanRead() override { return BytesPending() != 0; }
    bool CanWrite() override { return selected; }

   private:
    void Select(bool enabled);

    const Kind kind;
    frondNet::SlirpIp network;
    frondModem::PppServer ppp{network, {true, false}};
    frondModem::HayesModem modem{ppp};
    std::unique_ptr<frondRadio::GsmModem> radio;
    uint64_t now = 0;
    bool selected = false;
};

#endif
