#ifndef FROND_NATIVE_IR_PLP_H
#define FROND_NATIVE_IR_PLP_H

#include "HostUartPort.h"
#include "ir/IrComm.h"
#include "plp/PlpServices.h"

namespace frondNative {

// The stock Remote Link opens IrCOMM and runs the same PLP byte protocol as on the cable.
class IrPlp final : private frondIr::IrCommPort {
   public:
    explicit IrPlp(HostInfraredPort& port)
        : port(port), host([&port] { return port.Time(); }), lmp(lap), lap(lmp, Options()),
          ias(lmp), comm(lmp, ias, *this, "Frond") {}

    bool Attach() {
        const SerialHostHooks hooks{this, Read, Write, Pending, Replaced, nullptr};
        attached = port.SetHooks(&hooks);
        return attached;
    }

    void Service() {
        const uint64_t now = port.Time();
        const bool powered = port.PowerEnabled();
        if (wasPowered && !powered) lap.Drop(now);
        wasPowered = powered;
        lap.Service(now);
        host.Service();
        if (powered && lap.Available(now)) port.Kick();
    }

    ~IrPlp() { if (attached) port.SetHooks(nullptr); }

    frondPlp::Host& Plp() { return host; }
    uint64_t BytesMoved() const { return moved; }
    bool WasReplaced() const { return replaced; }

   private:
    static frondIr::IrLap::Options Options() {
        frondIr::IrLap::Options options;
        options.hints = {{0x84, 0x04}};
        options.nickname = "Frond";
        return options;
    }

    static uint_fast16_t Read(void* context) {
        auto& peer = *static_cast<IrPlp*>(context);
        uint8_t byte;
        return peer.lap.Read(&byte, 1, peer.port.Time()) == 1 ? byte : 0x100;
    }

    static void Write(uint_fast16_t value, void* context) {
        auto& peer = *static_cast<IrPlp*>(context);
        const uint8_t byte = uint8_t(value);
        peer.lap.Receive(&byte, 1, peer.port.Time());
    }

    static bool Pending(void* context) {
        auto& peer = *static_cast<IrPlp*>(context);
        return peer.lap.Available(peer.port.Time()) != 0;
    }

    static void Replaced(void* context) { static_cast<IrPlp*>(context)->replaced = true; }

    void Opened(uint64_t) override { host.Start(); }

    void Closed(uint64_t) override { host.link.Stop(); }

    void FromGuest(const uint8_t* data, size_t size, uint64_t now) override {
        moved += size;
        for (size_t i = 0; i < size; ++i) host.link.Receive(data[i], now);
    }

    size_t ToGuest(uint8_t* data, size_t max, uint64_t) override {
        size_t count = 0;
        while (count < max && host.link.NextByte(data[count])) ++count;
        moved += count;
        return count;
    }

    uint8_t Lines(uint64_t) override { return cts | dsr | cd; }

    HostInfraredPort& port;
    frondPlp::Host host;
    uint64_t moved = 0;
    bool replaced = false;
    frondIr::IrLmp lmp;
    frondIr::IrLap lap;
    frondIr::IasServer ias;
    frondIr::IrComm comm;
    bool attached = false, wasPowered = false;
};

}  // namespace frondNative

#endif
