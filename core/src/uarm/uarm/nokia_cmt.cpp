#include "nokia_cmt.h"

#include <utility>

namespace {
// Where an ISI message keeps its fields. The length is low byte first and counts from toObject.
constexpr size_t media = 0, toDevice = 1, fromDevice = 2, resource = 3, length = 4, toObject = 6, fromObject = 7,
                 transaction = 8, messageId = 9, header = 10;
constexpr uint8_t interfaceCheck = 0x00, checkObject = 0x1f, checkRequest = 1, checkReply = 2, checksumGood = 0xa7;

// An answer to a message with room for data, all zero.
std::vector<uint8_t> replyTo(const uint8_t* message, uint8_t id, size_t dataSize) {
    std::vector<uint8_t> reply(header + dataSize);
    const size_t counted = reply.size() - toObject;
    reply[media] = message[media];
    reply[toDevice] = message[fromDevice];
    reply[fromDevice] = message[toDevice];
    reply[resource] = message[resource];
    reply[length] = counted;
    reply[length + 1] = counted >> 8;
    reply[toObject] = message[fromObject];
    reply[fromObject] = message[toObject];
    reply[transaction] = message[transaction];
    reply[messageId] = id;
    return reply;
}
}  // namespace

NokiaCmt::NokiaCmt(uint64_t clockHz) : xbus(clockHz) { xbus.setReceiver(received, this); }

void NokiaCmt::setTrace(Trace callback, void* context) {
    trace = callback;
    traceContext = context;
}

void NokiaCmt::received(void* context, const uint8_t* message, size_t size, uint64_t now) {
    auto& self = *static_cast<NokiaCmt*>(context);
    if (self.trace) self.trace(self.traceContext, true, message, size);
    self.answer(message, size, now);
}

void NokiaCmt::send(std::vector<uint8_t> message, uint64_t now) {
    if (trace) trace(traceContext, false, message.data(), message.size());
    xbus.send(std::move(message), now);
}

void NokiaCmt::answer(const uint8_t* message, size_t size, uint64_t now) {
    if (size < header) return;
    // The interface check EStart makes at every start. It takes the reply by its last byte.
    if (message[resource] == interfaceCheck && message[toObject] == checkObject && message[messageId] == checkRequest) {
        auto reply = replyTo(message, checkReply, 2);
        reply[header + 1] = checksumGood;
        send(std::move(reply), now);
    }
}
