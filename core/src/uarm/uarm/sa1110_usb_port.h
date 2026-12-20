#ifndef FROND_SA1110_USB_PORT_H
#define FROND_SA1110_USB_PORT_H

#include <functional>

#include "UsbDevicePort.h"

class Sa1110Udc;

// Lives beside the UDC. The cable and host token state are replaced when a session loads.
class Sa1110UsbPort {
   public:
    explicit Sa1110UsbPort(Sa1110Udc& udc, std::function<void()> peripheralChanged = {});
    Sa1110UsbPort(const Sa1110UsbPort&) = delete;
    Sa1110UsbPort& operator=(const Sa1110UsbPort&) = delete;

    UsbDevicePort port();
    void setCable(bool attached);
    bool cableAttached() const { return cable; }
    void guestChanged();
    void replaced();

   private:
    bool enabled() const;
    bool listening() const;
    uint8_t address() const;
    bool reset();
    void updateListening();
    void notifyHost();
    UsbPacketResult out(unsigned endpoint, const uint8_t* bytes, unsigned size, bool setup);
    UsbPacketResult peekIn(unsigned endpoint, unsigned* size) const;
    UsbPacketResult in(unsigned endpoint, uint8_t* bytes, unsigned* size);

    Sa1110Udc& udc;
    std::function<void()> peripheralChanged;
    void (*notify)(void*) = nullptr;
    void* notifyContext = nullptr;
    uint32_t enableCount = 0;
    bool cable = false;
    bool wasListening = false;
    bool controlStatusIn = false;
    bool addressStatusPending = false;
    uint8_t addressBeforeStatus = 0;
};

#endif
