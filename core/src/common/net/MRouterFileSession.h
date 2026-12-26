#pragma once

#include <chrono>

#include "MRouterFiles.h"
#include "MRouterStream.h"
#include "SlirpIp.h"

namespace frondNet::mRouterFiles {

// Pumps the guest on the emulation thread while a desktop job waits for data.
class Session : public Stream {
   public:
    Session(SlirpIp& network, std::function<void()> pump) : Session(network, network.MRouterFiles(), "file", std::move(pump)) {}

    // service names the phone's service in errors, and patience is how long it may take to answer.
    Session(SlirpIp& network, std::weak_ptr<MRouterStream> stream, const char* service, std::function<void()> pump,
            std::chrono::seconds patience = std::chrono::seconds(12))
        : socket(std::move(stream)), service(service), pump(std::move(pump)), patience(patience) {
        if (!network.MRouterRegistered())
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
    using Clock = std::chrono::steady_clock;
    Clock::time_point Deadline() const { return Clock::now() + patience; }
    std::shared_ptr<MRouterStream> Socket() {
        auto stream = socket.lock();
        if (!stream) throw std::runtime_error("The phone's " + service + " connection closed.");
        return stream;
    }

    void Close() {
        if (auto stream = socket.lock()) stream->Close();
    }

    void Wait(Clock::time_point deadline) {
        if (Clock::now() >= deadline)
            throw std::runtime_error("The phone's " + service + " service did not respond.");
        pump();
    }

    void CheckOpen() {
        if (Socket()->Status() != MRouterStream::State::open)
            throw std::runtime_error("The phone's " + service + " connection closed.");
    }

    std::weak_ptr<MRouterStream> socket;
    const std::string service;
    std::function<void()> pump;
    const std::chrono::seconds patience;
};

}  // namespace frondNet::mRouterFiles
