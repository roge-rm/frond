#ifndef FROND_JORNADA_LINK_H
#define FROND_JORNADA_LINK_H

#include <memory>

#include "HostUartPort.h"

class Sa1110WinCeMachine;

// The cable on Ser3 and optical SIR transceiver on Ser2. The machine outlives the link.
class JornadaLink {
   public:
    JornadaLink(Sa1110WinCeMachine& machine, bool jornada820, bool collie = false);
    ~JornadaLink();

    HostUartPort* serialPort();
    HostInfraredPort* infraredPort();
    void transmit(unsigned port, uint8_t byte, uint64_t remainingNs);
    // Notify after UART mode, GPIO, peripheral-pin or sleep changes.
    void linesChanged();
    void replaced();

   private:
    struct Ports;
    std::unique_ptr<Ports> ports;
};

#endif
