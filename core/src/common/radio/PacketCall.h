#ifndef FROND_PACKET_CALL_H
#define FROND_PACKET_CALL_H

#include <functional>
#include <memory>

#include "modem/PppServer.h"

namespace frondRadio {

// A phone's packet data connection: PPP from the phone, answered here, and its packets on a host network.
// Time is guest nanoseconds. A saved session doesn't keep the connection.
class PacketCall {
   public:
    using MakeNetwork = std::function<std::unique_ptr<frondNet::IpNetwork>()>;
    explicit PacketCall(MakeNetwork make) : make(std::move(make)) {}
    // Another network is used from the next connection on.
    void SetNetwork(MakeNetwork value) { Close(); network.reset(); ppp.reset(); make = std::move(value); }

    void Open(uint64_t now) {
        if (open || !make) return;
        if (!network) network = make();
        if (!network) return;
        if (!ppp) ppp = std::make_unique<frondModem::PppServer>(*network, frondModem::PppServer::Options{.loginPrompt = false});
        ppp->Answer(now);
        open = true;
    }
    void Close() {
        if (open) ppp->HangUp();
        open = false;
    }
    bool IsOpen() const { return open; }
    // False once the far end has ended the connection.
    bool Carrier(uint64_t now) const { return open && ppp->Carrier(now); }
    void Send(const uint8_t* data, size_t size, uint64_t now) { if (open) ppp->FromModem(data, size, now); }
    size_t Receive(uint8_t* data, size_t max, uint64_t now) { return open ? ppp->ToModem(data, max, now) : 0; }
    void Service(uint64_t now) { if (open) ppp->Service(now); }

   private:
    MakeNetwork make;
    std::unique_ptr<frondNet::IpNetwork> network;
    std::unique_ptr<frondModem::PppServer> ppp;
    bool open = false;
};

}  // namespace frondRadio

#endif
