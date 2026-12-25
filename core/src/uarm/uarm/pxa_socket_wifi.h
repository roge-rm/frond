#pragma once

#include <cstdint>
#include <functional>

// A Wi-Fi card on a PXA PC Card socket. SocPXA runs it from the device tasks.
class PxaSocketWifi {
   public:
    virtual ~PxaSocketWifi() = default;
    virtual void Service(uint64_t now) = 0;
    virtual uint64_t NextEvent() const = 0;
    virtual void SyncNetworkMode() = 0;
    virtual void DropHost() = 0;
    // The returned call puts back what a checkpoint's guest work changed on the host side.
    virtual std::function<void()> CaptureHostState() = 0;
};
