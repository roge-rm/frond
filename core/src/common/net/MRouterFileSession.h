#pragma once

#include <chrono>

#include "MRouterFiles.h"
#include "MRouterStream.h"
#include "MRouterNetwork.h"

namespace frondNet::mRouterFiles {

struct NoAnswer : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// One connection to a phone's service. Calls pump while it waits, which has to run the phone's link.
class Session : public Stream {
   public:
    Session(MRouterNetwork& network, std::function<void()> pump) : Session(network, network.Files(), "file", std::move(pump)) {}

    // service names the phone's service in errors, and patience is how long it may take to answer,
    // on clock in nanoseconds if given.
    Session(MRouterNetwork& network, std::weak_ptr<MRouterStream> stream, const char* service, std::function<void()> pump,
            std::chrono::seconds patience = std::chrono::seconds(12), std::function<uint64_t()> clock = {})
        : socket(std::move(stream)), service(service), pump(std::move(pump)),
          patience(uint64_t(std::chrono::nanoseconds(patience).count())), clock(std::move(clock)) {
        if (!network.Registered())
            throw std::runtime_error("Connect the phone in PC connect mode.");
        auto deadline = Deadline();
        while (!Socket()->Start()) Wait(deadline);
        try {
            while (Socket()->Status() == MRouterStream::State::connecting) Wait(deadline);
            CheckOpen();
        } catch (...) {
            Close();
            throw;
        }
    }

    ~Session() override { Close(); }

    void Send(const uint8_t* data, size_t count) override {
        const auto deadline = Deadline();
        while (count) {
            const auto chunk = std::min(count, MRouterStream::segmentBytes);
            CheckOpen();
            if (!Socket()->Write(data, chunk)) {
                Wait(deadline);
                continue;
            }
            data += chunk;
            count -= chunk;
        }
    }

    void Receive(uint8_t* data, size_t count) override {
        const auto deadline = Deadline();
        while (count) {
            const auto chunk = Socket()->Read(data, count);
            if (chunk == 0) {
                CheckOpen();
                Wait(deadline);
                continue;
            }
            data += chunk;
            count -= chunk;
        }
    }

   private:
    uint64_t Now() const {
        if (clock) return clock();
        return uint64_t(std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    uint64_t Deadline() const { return Now() + patience; }
    std::shared_ptr<MRouterStream> Socket() {
        auto stream = socket.lock();
        if (!stream) throw std::runtime_error("The phone's " + service + " connection closed.");
        return stream;
    }

    void Close() {
        if (auto stream = socket.lock()) stream->Close();
    }

    void Wait(uint64_t deadline) {
        if (Now() >= deadline)
            throw NoAnswer("The phone's " + service + " service did not respond.");
        pump();
    }

    void CheckOpen() {
        if (Socket()->Status() != MRouterStream::State::open)
            throw std::runtime_error("The phone's " + service + " connection closed.");
    }

    std::weak_ptr<MRouterStream> socket;
    const std::string service;
    std::function<void()> pump;
    const uint64_t patience;
    const std::function<uint64_t()> clock;
};

}  // namespace frondNet::mRouterFiles
