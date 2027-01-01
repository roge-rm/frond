#pragma once
#include "be300_communications.h"
#include "../uarm/uarm/SerialModem.h"
#include "../common/net/WifiRouter.h"

// Only create a host endpoint after the user connects the card.
struct Be300Network {
    Be300Communications card;
    std::unique_ptr<frondNet::WifiRouter> router;
    SerialModem modem;
    uint64_t next{};

    explicit Be300Network(Be300Communications::Kind kind) : card(kind) {}
    ~Be300Network() { stop(); }
    void stop() {
        modem.Stop();
        router.reset();
        card.transmit = nullptr;
        card.service = card.disconnect = nullptr;
    }
    bool start(std::string& error) {
        stop();
        if (card.kind == Be300Communications::Modem) {
            if (!modem.Start(&card.uart,error)) return false;
        } else {
            router = std::make_unique<frondNet::WifiRouter>();
            if (!router->Valid()) {
                error = "Could not start the network.";
                router.reset();
                return false;
            }
            card.transmit = [](void* p,const uint8_t* data,size_t n) {
                auto& host = *static_cast<Be300Network*>(p);
                host.router->Input(data,n,host.card.ns);
            };
        }
        card.context = this;
        next = 0;
        card.disconnect = [](void* p){static_cast<Be300Network*>(p)->stop();};
        card.service = [](void* p) {
            auto& host = *static_cast<Be300Network*>(p);
            if (!host.router) host.modem.Service();
            else if (host.card.ns >= host.next) {
                host.next = host.card.ns + 1000000;
                host.router->Poll(host.card.ns);
                std::vector<uint8_t> packet;
                while (host.router->Receive(packet)) host.card.nic.Receive(packet.data(),packet.size());
            }
        };
        return true;
    }
};
