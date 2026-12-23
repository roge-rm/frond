#ifndef FROND_IMX1_INFRARED_PORT_H
#define FROND_IMX1_INFRARED_PORT_H

#include "HostUartPort.h"
#include "imx1_boot_probe.h"

// UART2 in IrDA mode for HostInfrared, on the emulator thread. The board's wrapper says where the machine is, what
// time it is, and when the host is held off.
// ASSUMPTION "i.MX1 IR transceiver": powered while UART2 is enabled with IREN set; a board's shutdown pin isn't
// modelled. Asleep is the i.MX1 in stop mode.
class Imx1InfraredPort : public HostInfraredPort {
   public:
    bool SetHooks(const SerialHostHooks* next) override {
        if (!next) {
            hooks = {};
            imx1MachineSetUartPeer(Machine(), 2, nullptr, nullptr, nullptr, nullptr);
            if (!Halted()) imx1MachineSetUartRts(Machine(), 2, false);
            return true;
        }
        if (Halted()) return false;
        hooks = *next;
        return Wire();
    }
    // After a load or reset: the host starts again on the new UART.
    void Replaced() {
        if (!hooks.context) return;
        if (hooks.replaced) hooks.replaced(hooks.context);
        if (Halted() || !Wire()) hooks = {};
    }
    // After a checkpoint restore: the same host on the loaded UART.
    void Rewire() { if (hooks.context && !Wire()) hooks = {}; }

    bool PowerEnabled() override { const auto line = Line(); return line.enabled && line.infrared; }
    bool ReceiveEnabled() override { const auto line = Line(); return line.receiverOn && line.infrared; }
    HostUartMode Mode() override {
        const auto line = Line();
        return {uint32_t(line.bitsPerSecond), line.format, line.receiverOn && line.infrared, line.enabled && line.infrared};
    }
    // The UART takes a character from the host each frame time (Imx1Uart::setSource).
    void Kick() override {}
    bool HostIoPaused() override { return false; }
    bool Sleeping() override { return imx1MachineSystemStopped(Machine()); }
    bool KeyboardAttached() override { return false; }

   protected:
    virtual Imx1Machine* Machine() const = 0;
    virtual bool Halted() const = 0;
    // A guest read that is rolled back after is running, so no byte moves.
    virtual bool Paused() const = 0;

   private:
    Imx1MachineUartLine Line() const { return imx1MachineUartLine(Machine(), 2); }
    // The transceiver has no RTS wire: with a peer the transmitter runs whatever UCR2's IRTS says.
    bool Wire() {
        return imx1MachineSetUartPeer(Machine(), 2, Transmit, Pending, Take, this) == Imx1BootstrapAccess::ok &&
               imx1MachineSetUartRts(Machine(), 2, true) == Imx1BootstrapAccess::ok;
    }
    static void Transmit(void* c, uint8_t character, bool infrared) {
        auto& self = *static_cast<Imx1InfraredPort*>(c);
        if (infrared && self.hooks.write && !self.Paused()) self.hooks.write(character, self.hooks.context);
    }
    static bool Pending(void* c) {
        auto& self = *static_cast<Imx1InfraredPort*>(c);
        return !self.Paused() && self.hooks.pending && self.Line().infrared && self.hooks.pending(self.hooks.context);
    }
    static bool Take(void* c, uint8_t& character) {
        auto& self = *static_cast<Imx1InfraredPort*>(c);
        if (!self.hooks.read) return false;
        const auto value = self.hooks.read(self.hooks.context);
        if (value & ~0xffu) return false;
        character = uint8_t(value);
        return true;
    }

    SerialHostHooks hooks{};
};

#endif
