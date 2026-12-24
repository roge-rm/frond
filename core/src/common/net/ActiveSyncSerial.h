#ifndef FROND_ACTIVE_SYNC_SERIAL_H
#define FROND_ACTIVE_SYNC_SERIAL_H

// The desktop end of ActiveSync on a USB serial port: CLIENT gets CLIENTSERVER, then PPP to the session's network.
// Runs on the emulator thread, time is guest nanoseconds.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "../modem/PppServer.h"
#include "../sync/ActiveSync.h"
#include "SlirpIp.h"

namespace frondNet {

class ActiveSyncSerial {
   public:
    explicit ActiveSyncSerial(std::shared_ptr<frondSync::ActiveSyncSession> session) : network(std::move(session)) {
        network.AnswerDhcpInform();
    }

    // The port was opened again: the handshake starts over.
    void Restart() {
        matched = 0;
        reply.clear();
        ppp.HangUp();
    }
    void FromDevice(const uint8_t* data, size_t size, uint64_t now) {
        for (size_t i = 0; i < size; ++i) {
            if (matched == request.size()) {
                ppp.FromModem(data + i, size - i, now);
                return;
            }
            matched = data[i] == request[matched] ? matched + 1 : data[i] == request[0];
            if (matched == request.size()) {
                reply = "CLIENTSERVER";
                ppp.Answer(now);
            }
        }
    }
    size_t ToDevice(uint8_t* data, size_t max, uint64_t now) {
        if (!reply.empty()) {
            const size_t n = reply.copy(reinterpret_cast<char*>(data), max);
            reply.erase(0, n);
            return n;
        }
        return matched == request.size() ? ppp.ToModem(data, max, now) : 0;
    }
    size_t Pending() const { return reply.size() + ppp.Available(); }
    void Poll(uint64_t now) {
        if (matched == request.size()) ppp.Service(now);
    }

   private:
    static frondModem::PppServer::Options Options() {
        frondModem::PppServer::Options options;
        options.loginPrompt = false;
        options.netbiosServers = true;
        return options;
    }

    const std::string request = "CLIENT";
    std::string reply;
    size_t matched{0};
    SlirpIp network;
    frondModem::PppServer ppp{network, Options()};
};

}  // namespace frondNet

#endif
