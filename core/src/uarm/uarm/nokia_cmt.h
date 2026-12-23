#ifndef FROND_NOKIA_CMT_H
#define FROND_NOKIA_CMT_H

#include <cstddef>
#include <cstdint>

#include "nokia_xbus.h"

// A stand-in for the phone processor (CMT) of Nokia's two-processor phones. It has no radio, only the
// answers the computer needs, in ISI messages over the Xbus link.
class NokiaCmt {
   public:
    // Sees every message: from the computer, or to it.
    using Trace = void (*)(void* context, bool fromComputer, const uint8_t* message, size_t size);

    explicit NokiaCmt(uint64_t clockHz);
    NokiaCmt(const NokiaCmt&) = delete;
    NokiaCmt& operator=(const NokiaCmt&) = delete;

    NokiaXbus& link() { return xbus; }
    void setTrace(Trace callback, void* context);

   private:
    static void received(void* context, const uint8_t* message, size_t size, uint64_t now);
    void answer(const uint8_t* message, size_t size, uint64_t now);
    void send(std::vector<uint8_t> message, uint64_t now);

    NokiaXbus xbus;
    Trace trace = nullptr;
    void* traceContext = nullptr;
};

#endif
