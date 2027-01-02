#pragma once

#include <chrono>

#include "ObexClient.h"

namespace frondSync {

// The serial connection to a Sony Ericsson P800, P900 or P910i, through its desk stand or cable. The caller opens, sets
// up and owns the port, and keeps this alive longer than its MRouterClient. Cancel may come from any thread. Everything
// else is called from the one thread that runs the client.
//
// The port is 8 data bits, no parity and 1 stop bit, with RTS/CTS flow control and DTR on for as long as it's open. The
// caller sets its speed. The one a real phone uses isn't confirmed yet, so let the user change it.
//
// The client calls Open first, then Send and Receive, and Close once for each Open that worked, also after a failure or
// a Cancel. Lengths are bytes and times are milliseconds. A call may take a little longer than its timeoutMs to clean
// up, but always returns. The same Status and Transfer as an ObexLink.
//
// A link moves bytes and never looks at what they are. A failure is final until the next Open.
class MRouterLink {
   public:
    using Status = ObexLink::Status;
    using Transfer = ObexLink::Transfer;
    virtual ~MRouterLink() = default;

    // Opens the port, raises DTR and RTS and discards what was left in it. Sends nothing.
    virtual Transfer Open(unsigned timeoutMs) = 0;

    // Sends up to size bytes, never 0. Less than all of them is fine, also none with timeout. The rest comes again.
    virtual Transfer Send(const uint8_t* data, size_t size, unsigned timeoutMs) = 0;

    // Returns as soon as any bytes are there. Nothing within timeoutMs, which is only a few milliseconds, is timeout or
    // done with 0, and no failure. Keep bytes that don't fit for the next call.
    virtual Transfer Receive(uint8_t* data, size_t capacity, unsigned timeoutMs) = 0;

    // Drops DTR and releases the port. Has to do that after a failure or a Cancel too, whatever it returns.
    virtual Transfer Close(unsigned timeoutMs) = 0;

    // Latched: the running call and all later ones but Close return cancelled. Returns without waiting for that.
    virtual void Cancel() = 0;

    // Nanoseconds on a clock that only goes up. Every time limit is counted on it.
    virtual uint64_t Now() {
        return uint64_t(std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
};

}  // namespace frondSync
