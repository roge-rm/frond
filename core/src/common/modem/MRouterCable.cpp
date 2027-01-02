#include "MRouterCable.h"

#include <algorithm>
#include <string_view>

namespace frondModem {
namespace {
constexpr std::string_view query = "~mRouter - Are you there?~";
constexpr std::string_view reply = "~mRouter - I'm here~";
constexpr uint8_t pppFlag = 0x7e;
}

MRouterCable::MRouterCable(frondNet::IpNetwork& network)
    : ppp(network, PppServer::Options{false}) {}

void MRouterCable::Receive(uint8_t value, uint64_t now) {
    if (PppStarted() && !ppp.Carrier(now)) Close();
    if (PppStarted()) {
        ppp.FromModem(&value, 1, now);
        // The phone has ended PPP and wants to start again.
        if (hangingUp && Queried(value)) Close();
        return;
    }
    // A repeated textual query and the first PPP frame both start with a flag.
    if (sawFlag && value != query[1] && value != pppFlag) {
        const uint8_t start[]{pppFlag, value};
        ppp.Answer(now);
        ppp.FromModem(start, sizeof(start), now);
        return;
    }
    sawFlag = greeted && value == pppFlag;
    if (Queried(value)) {
        sawFlag = false;
        greeted = true;
        if (replyBytes == 0) replyBytes = reply.size();
    }
}

// Whether this byte ends the phone's query.
bool MRouterCable::Queried(uint8_t value) {
    if (value == query[queryBytes]) ++queryBytes;
    else queryBytes = value == query.front() ? 1 : 0;
    if (queryBytes < query.size()) return false;
    queryBytes = 0;
    return true;
}

void MRouterCable::HangUp(uint64_t now) {
    ppp.Terminate(now);
    hangingUp = true;
    queryBytes = 0;
}

size_t MRouterCable::Send(uint8_t* data, size_t capacity, uint64_t now) {
    size_t sent = std::min(capacity, replyBytes);
    if (sent != 0) {
        std::copy_n(reply.begin() + (reply.size() - replyBytes), sent, data);
        replyBytes -= sent;
    }
    ppp.Service(now);
    if (PppStarted() && !ppp.Carrier(now)) Close();
    if (sent < capacity && PppStarted()) sent += ppp.ToModem(data + sent, capacity - sent, now);
    return sent;
}

void MRouterCable::Close() {
    ppp.HangUp();
    queryBytes = replyBytes = 0;
    greeted = sawFlag = hangingUp = false;
}

}  // namespace frondModem
