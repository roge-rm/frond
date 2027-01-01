#ifndef FROND_TREO_CELLULAR_NETWORK_H
#define FROND_TREO_CELLULAR_NETWORK_H

#include "net/SlirpIp.h"

class TreoCellularNetwork final : public frondNet::SlirpIp {
public:
    void Input(const uint8_t* packet, size_t size, uint64_t now) override {
        // The virtual operator routes only to the simulated host gateway.
        constexpr auto host = frondNet::hostAddress;
        if (IsMmsPacket(packet, size) ||
            (size >= 20 && packet[16] == (host >> 24) && packet[17] == ((host >> 16) & 0xff) &&
             packet[18] == ((host >> 8) & 0xff) && packet[19] == (host & 0xff)))
            SlirpIp::Input(packet, size, now);
    }
};

#endif
