#pragma once

#include <atomic>
#include <functional>

#include "LindaSoc.h"
#include "HostUartPort.h"
#include "device/Nokia9210Session.h"

// Keep the UART and its host callbacks together for one blocking file command.
// Outside a command the machine can be saved or reset with the cable unplugged.
class LindaFiles final : public frondDevice::PsionLine {
   public:
    LindaFiles(LindaSoc& soc, frondDevice::Access access, uint64_t& unplugged)
        : soc(soc), port(*soc.SerialHostPort()), unplugged(unplugged), session(soc.GetDeviceType(), access, *this) {}
    ~LindaFiles() override {
        if (attached) {
            port.SetInputs(0);
            port.Detach();
            unplugged = NowNs();
        }
    }

    frondDevice::Error Open() {
        using namespace frondDevice;
        using frondPlp::Host;
        // Let the phone see DSR low before another PC Suite connection.
        while (unplugged && NowNs() - unplugged < 3'500'000'000ULL) {
            if (!Wait(1)) return {ErrorCode::disconnected, {}, 0, true, "The phone stopped."};
            if (cancelled) return {ErrorCode::cancelled, {}, 0, true, "Cancelled."};
        }
        attached = port.Attach(Host::ReadByte, Host::WriteByte, Host::HasBytes, [](void*) {}, &session.Cable());
        if (!attached || !port.SetInputs(hostUartDsr | hostUartCts | hostUartDcd))
            return {ErrorCode::busy, {}, 0, true, "The serial port is in use."};
        return session.Open();
    }

    uint64_t NowNs() const override { return soc.GetTime(); }
    void Close() override { closed = true; }
    void Wake() override { wake = true; }
    bool Wait(int ms) override {
        if (closed) return false;
        if (!cancelled && poll && poll()) {
            cancelled = true;
            session.Cancel();
        }
        if (wake.exchange(false)) return true;
        if (attached) port.Kick();
        return soc.Run(uint64_t(ms) * soc.CoreHz() / 1000, 0) > 0;
    }

   private:
    LindaSoc& soc;
    HostUartPort& port;
    uint64_t& unplugged;
    std::atomic<bool> closed{}, wake{};
    bool attached = false, cancelled = false;

   public:
    std::function<bool()> poll;
    frondDevice::Nokia9210Session session;
};
