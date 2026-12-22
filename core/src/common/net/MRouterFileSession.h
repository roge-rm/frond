#pragma once

#include <chrono>

#include "MRouterFiles.h"
#include "MRouterFileStream.h"
#include "SlirpIp.h"

namespace frondNet::mRouterFiles {

// Pumps the guest on the emulation thread while a desktop job waits for data.
class Session : public Stream {
   public:
    Session(SlirpIp& network, std::function<void()> pump)
        : socket(network.MRouterFiles()), pump(std::move(pump)) {
        if (!network.MRouterRegistered())
            throw std::runtime_error("Connect the phone in PC connect mode.");
        auto deadline = Deadline();
        while (!Socket()->Start()) Wait(deadline);
        try {
            while (Socket()->Status() == MRouterFileStream::State::connecting) Wait(deadline);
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
            const auto chunk = std::min(count, MRouterFileStream::segmentBytes);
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
    static Clock::time_point Deadline() { return Clock::now() + std::chrono::seconds(12); }
    std::shared_ptr<MRouterFileStream> Socket() {
        auto stream = socket.lock();
        if (!stream) throw std::runtime_error("The phone's file connection closed.");
        return stream;
    }

    void Close() {
        if (auto stream = socket.lock()) stream->Close();
    }

    void Wait(Clock::time_point deadline) {
        if (Clock::now() >= deadline)
            throw std::runtime_error("The phone's file service did not respond.");
        pump();
    }

    void CheckOpen() {
        if (Socket()->Status() != MRouterFileStream::State::open)
            throw std::runtime_error("The phone's file connection closed.");
    }

    std::weak_ptr<MRouterFileStream> socket;
    std::function<void()> pump;
};

}  // namespace frondNet::mRouterFiles
