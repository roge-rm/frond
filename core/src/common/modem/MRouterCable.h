#ifndef FROND_MROUTER_CABLE_H
#define FROND_MROUTER_CABLE_H

#include <cstddef>
#include <cstdint>

#include "PppServer.h"

namespace frondModem {

class MRouterCable {
   public:
    explicit MRouterCable(frondNet::IpNetwork& network);
    void Receive(uint8_t value, uint64_t now);
    size_t Send(uint8_t* data, size_t capacity, uint64_t now);
    bool PppStarted() const { return ppp.GetPhase() != PppServer::Phase::Idle; }
    bool IpOpen() const { return ppp.IpcpOpen(); }
    // Ends PPP with the phone. PppStarted() is false once that's done, a second later at most.
    void HangUp(uint64_t now);
    // Forgets the connection without telling the phone.
    void Close();

   private:
    bool Queried(uint8_t value);

    PppServer ppp;
    size_t queryBytes = 0;
    size_t replyBytes = 0;
    bool greeted = false;
    bool sawFlag = false;
    bool hangingUp = false;
};

}  // namespace frondModem
#endif
