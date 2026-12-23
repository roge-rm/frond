#ifndef FROND_NOKIA_CMT_H
#define FROND_NOKIA_CMT_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "nokia_isi.h"
#include "nokia_xbus.h"

// A stand-in for the phone processor (CMT) of Nokia's two-processor phones: ISI answers over the Xbus link.
class NokiaCmt {
   public:
    // Sees every message: from the computer, or to it.
    using Trace = void (*)(void* context, bool fromComputer, const uint8_t* message, size_t size);

    explicit NokiaCmt(uint64_t clockHz);
    NokiaCmt(const NokiaCmt&) = delete;
    NokiaCmt& operator=(const NokiaCmt&) = delete;

    NokiaXbus& link() { return xbus; }
    NokiaIsi& services() { return isi; }
    void setTrace(Trace callback, void* context);

   private:
    static void received(void* context, const uint8_t* message, size_t size, uint64_t now);
    static void answered(void* context, std::vector<uint8_t> message, uint64_t now);

    NokiaXbus xbus;
    NokiaIsi isi;
    Trace trace = nullptr;
    void* traceContext = nullptr;
};

#endif
