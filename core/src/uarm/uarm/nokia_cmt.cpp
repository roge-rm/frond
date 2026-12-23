#include "nokia_cmt.h"

#include <utility>

NokiaCmt::NokiaCmt(uint64_t clockHz) : clockHz(clockHz), xbus(clockHz), isi(clockHz) {
    xbus.setReceiver(received, this);
    isi.setSender(answered, this);
}

void NokiaCmt::restart(uint64_t now) {
    xbus = NokiaXbus(clockHz);
    xbus.setReceiver(received, this);
    isi.restart(now);
}

void NokiaCmt::setTrace(Trace callback, void* context) {
    trace = callback;
    traceContext = context;
}

void NokiaCmt::received(void* context, const uint8_t* message, size_t size, uint64_t now) {
    auto& self = *static_cast<NokiaCmt*>(context);
    if (self.trace) self.trace(self.traceContext, true, message, size);
    self.isi.receive(message, size, now);
}

void NokiaCmt::answered(void* context, std::vector<uint8_t> message, uint64_t now) {
    auto& self = *static_cast<NokiaCmt*>(context);
    if (self.trace) self.trace(self.traceContext, false, message.data(), message.size());
    self.xbus.send(std::move(message), now);
}
