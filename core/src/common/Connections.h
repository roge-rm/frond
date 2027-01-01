#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string_view>
#include <vector>
#include <utility>
#include "Peripherals.h"

namespace frondConnection {

enum class Result { Ready, Busy, Revoked, Unsupported, UnsupportedBaud, LinkLost };
enum class Endpoint { Off, Service, Peer, External, Board };
struct Route {
    Result result;
    Endpoint endpoint = Endpoint::Off;
    const char* command = "";
};

// Pass only the scheme of choices containing an address. The transport holds the address.
class Connections {
public:
    explicit Connections(int device) : ports(device) {}

    Route route(DeviceHardware5 port, std::string_view scheme, bool occupied = false,
                bool boardAvailable = false) const {
        using Port = DeviceHardware5;
        const auto access = ports.port(port, occupied && scheme != "off");
        if (!access)
            return {access.status == frondPeripheral::Availability::Occupied ? Result::Busy : Result::Unsupported};
        const auto ready = [&](Endpoint endpoint) { return Route{Result::Ready, endpoint, access.command}; };
        if (scheme == "off") return ready(Endpoint::Off);
        if (boardAvailable && port == Port::infrared && scheme == "board") return ready(Endpoint::Board);
        if (port == Port::bluetooth) {
            if (scheme == "socket") return ready(Endpoint::External);
            if (scheme == "link" || scheme == "radio" || scheme == "phone" || scheme == "gps")
                return ready(Endpoint::Peer);
        } else {
            if (scheme == "pty" || scheme == "tcp" || scheme == "listen-network" ||
                scheme == "listen-local" || scheme == "listen" || scheme == "connect")
                return ready(Endpoint::External);
            if (scheme == "sync") return ready(Endpoint::Service);
            if (port == Port::usb) {
                if (scheme == "on" || scheme == "storage-probe" || scheme == "pc-link")
                    return ready(Endpoint::Service);
            } else {
                if (scheme == "link") return ready(Endpoint::Peer);
                if (scheme == "unix") return ready(Endpoint::External);
                if (scheme == "printer") return ready(Endpoint::Service);
                if (port == Port::infrared && scheme == "phone") return ready(Endpoint::Service);
                if (port == Port::serial && (scheme == "modem" || scheme == "ppp" || scheme == "keyboard" ||
                                             scheme == "plp-printer" || scheme == "localtalk"))
                    return ready(Endpoint::Service);
            }
        }
        return {Result::Unsupported};
    }

private:
    frondPeripheral::Peripherals ports;
};

using Generation = uint64_t;
struct Claim { Result result; Generation generation = 0; };
enum class Completion { Unknown, LastByteSent, CutShort };
struct Received { Generation generation; uint8_t byte; bool lost; };
struct Sent { Generation generation; Completion completion; uint64_t timeNs; };

// One owner per port. Rates are fixed by the transport, empty accepts any baud.
// Claims may race. The transport can revoke or report loss from any thread.
// The emulator thread checks events when dequeuing, before consuming their payload.
// No method calls out or waits for the peer. Stop producers before destroying the owner.
class PortOwner {
public:
    explicit PortOwner(std::vector<unsigned> rates = {}, bool wireTiming = false)
        : rates(std::move(rates)), wireTiming(wireTiming) {}

    Claim claim(unsigned baud) {
        if (!supports(baud)) return {Result::UnsupportedBaud};
        auto old = state.load();
        if ((old & mask) == active || old >= UINT64_MAX - mask) return {Result::Busy};
        const auto next = (old & ~mask) + 4;
        if (!state.compare_exchange_strong(old, next | active)) return {Result::Busy};
        return {Result::Ready, next};
    }

    Result check(Generation generation) const {
        const auto current = state.load();
        if (!generation || (current & ~mask) != generation) return Result::Revoked;
        if ((current & mask) == lost) return Result::LinkLost;
        return (current & mask) == active ? Result::Ready : Result::Revoked;
    }

    Result changeBaud(Generation generation, unsigned baud) const {
        const auto status = check(generation);
        if (status != Result::Ready) return status;
        return supports(baud) ? Result::Ready : Result::UnsupportedBaud;
    }

    Result receive(const Received& event) const { return check(event.generation); }
    Result complete(const Sent& event) const {
        const auto status = check(event.generation);
        if (status != Result::Ready) return status;
        if (event.completion == Completion::Unknown) return event.timeNs ? Result::Unsupported : status;
        return wireTiming ? status : Result::Unsupported;
    }

    bool release(Generation generation) { return finish(generation, 0); }
    bool revoke(Generation generation) { return finish(generation, revoked); }
    bool linkLost(Generation generation) { return finish(generation, lost); }

private:
    static constexpr uint64_t active = 1, revoked = 2, lost = 3, mask = 3;
    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    std::atomic<uint64_t> state{0};
    const std::vector<unsigned> rates;
    const bool wireTiming;

    bool supports(unsigned baud) const {
        return rates.empty() || std::find(rates.begin(), rates.end(), baud) != rates.end();
    }
    bool finish(Generation generation, uint64_t reason) {
        if (!generation || (generation & mask)) return false;
        auto expected = generation | active;
        return state.compare_exchange_strong(expected, generation | reason);
    }
};

}
