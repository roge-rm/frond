#ifndef FROND_SA1110_UDC_H
#define FROND_SA1110_UDC_H

#include <cstdint>
#include <vector>

#include "UsbPacketResult.h"

class Sa1110Udc {
   public:
    bool access(unsigned offset, bool write, uint32_t& value);
    bool interrupt() const;
    void busReset();
    bool hostEnabled() const { return enabled(); }
    uint8_t hostAddress() const { return address; }
    UsbPacketResult hostOutStatus(unsigned endpoint, unsigned size, bool setup) const;
    UsbPacketResult hostInStatus(unsigned endpoint, unsigned& size, bool statusIn = false) const;
    void hostStall(unsigned endpoint);
    bool hostOut(unsigned endpoint, const uint8_t* data, unsigned size, bool setup = false);
    bool hostIn(unsigned endpoint, std::vector<uint8_t>& packet, bool statusIn = false);
    bool dmaReady(bool receive) const;

    template <class A> void state(A& a) {
        a.Do8(control).Do8(address).Do8(outMax).Do8(inMax).Do8(ep0).Do8(ep1).Do8(ep2).Do8(status);
        a.DoVector(controlOut, 8).DoVector(controlIn, 8).DoVector(bulkOut, 256).DoVector(bulkIn, 256);
        a.Do32(controlRead).Do32(bulkRead);
        a.Require(controlRead <= controlOut.size() && bulkRead <= bulkOut.size(), "SA-1110 USB FIFO position");
    }

   private:
    bool enabled() const { return !(control & 1); }
    uint8_t control = 0xfd, address = 0, outMax = 0, inMax = 0;
    uint8_t ep0 = 0, ep1 = 0, ep2 = 0, status = 0;
    std::vector<uint8_t> controlOut, controlIn, bulkOut, bulkIn;
    uint32_t controlRead = 0, bulkRead = 0;
};

#endif
