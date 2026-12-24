#ifndef FROND_GUEST_CLOCK_H
#define FROND_GUEST_CLOCK_H

// Time for waits on a handheld, which can run slower than real time on a busy computer. It goes at the
// guest's speed, never faster than real time, and at an eighth of real time at the slowest, so a guest
// that stands still still runs out of time. Real time until the first Update. Thread-safe.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace frondSync {

class GuestClock {
   public:
    using Host = std::chrono::steady_clock;
    static constexpr int slowest = 8;
    static constexpr Host::duration most = std::chrono::seconds(1);  // the furthest ahead that counts

    // The emulation thread, with the guest's time.
    void Update(uint64_t guestNs, Host::time_point now = Host::now()) {
        std::lock_guard lock(mutex);
        if (started) {
            const auto passed = std::max(now - host, Host::duration{});
            const std::chrono::nanoseconds ran(guestNs > guest ? guestNs - guest : 0);
            // The guest runs a slice in a burst and then idles, so what it is ahead counts in the next steps.
            ahead += std::chrono::duration_cast<Host::duration>(ran);
            const auto step = std::clamp(ahead, passed / slowest, passed);
            time += step;
            ahead = std::clamp(ahead - step, Host::duration{}, most);
        } else {
            time = now;
        }
        started = true;
        host = now;
        guest = guestNs;
    }
    Host::time_point Now(Host::time_point now = Host::now()) const {
        std::lock_guard lock(mutex);
        return started ? time + std::max(now - host, Host::duration{}) / slowest : now;
    }

   private:
    mutable std::mutex mutex;
    Host::time_point host{}, time{};
    Host::duration ahead{};
    uint64_t guest{0};
    bool started{false};
};

}  // namespace frondSync

#endif
