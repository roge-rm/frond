#pragma once

#include <cstdint>
#include <string>

#include "HostSerial.h"
#include "modem/HayesModem.h"

class NokiaTerminalLine final : public frondModem::ModemLine {
public:
    bool Open(const std::string& endpoint, std::string& error) {
        HostSerial::Config config;
        if (!HostSerial::Parse(endpoint, config) ||
            (config.kind != HostSerial::Kind::tcp && config.kind != HostSerial::Kind::unixSocket)) {
            error = "Use tcp:PORT or unix:PATH.";
            return false;
        }
        if (!link.Open(config, error, true, HostByteLink::DisconnectInput::drain)) return false;
        link.SetReceiveWindow(false, 0);
        return true;
    }

    std::string Endpoint() const { return link.Endpoint(); }

    bool Route(const std::string&) override {
        peer = link.PeerGeneration();
        return link.PeerActive(peer);
    }

    void Answer(uint64_t now) override {
        link.Clear();
        active = link.PeerActive(peer);
        drainMark = now;
        link.SetReceiveWindow(active, ++call);
    }

    void HangUp() override {
        active = false;
        link.SetReceiveWindow(false, call);
        link.Clear();
    }

    void FromModem(const uint8_t* data, size_t size, uint64_t) override {
        if (!ConnectedPeer()) return;
        // A full host queue ends the call instead of losing terminal bytes.
        if (link.SendForPeer(data, size, peer) != size) HangUp();
    }

    size_t ToModem(uint8_t* data, size_t size, uint64_t now) override {
        if (!active) return 0;
        const auto received = link.ReceiveForPeer(data, size, peer);
        if (received) drainMark = now;
        return received;
    }

    void Service(uint64_t now) override {
        if (ConnectedPeer()) drainMark = now;
    }

    bool Carrier(uint64_t now) const override {
        return active && link.PeerActive(peer, now - drainMark < drainStallNs);
    }

private:
    bool ConnectedPeer() const {
        return active && link.PeerActive(peer);
    }

    static constexpr uint64_t drainStallNs = 1'000'000'000;
    HostByteLink link;
    uint64_t peer = 0, call = 0, drainMark = 0;
    bool active = false;
};
