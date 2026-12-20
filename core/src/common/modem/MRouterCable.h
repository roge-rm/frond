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
    void Close();

   private:
    PppServer ppp;
    size_t queryBytes = 0;
    size_t replyBytes = 0;
    bool greeted = false;
    bool sawFlag = false;
};

}  // namespace frondModem
#endif
