#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <cstdint>

namespace be300 {
// A connection owns its queues. Unplug closes it, a new plug gets a fresh link.
class DockLink {
    std::mutex mutex;
    std::condition_variable event;
    std::deque<uint8_t> toGuest, fromGuest;
    bool closed{}, wake{};
    unsigned baud{115200};
    uint8_t modem{};

    long transfer(uint8_t* dst, const uint8_t* src, size_t n, int ms) {
        std::unique_lock<std::mutex> lock(mutex);
        auto& q = src ? toGuest : fromGuest;
        event.wait_for(lock, std::chrono::milliseconds(ms), [&] {
            return closed || wake || !n || (src ? q.size() < 4096 : !q.empty());
        });
        if (closed) return -1;
        if (wake) { wake = false; return 0; }
        size_t i = 0;
        if (src) while (i < n && q.size() < 4096) q.push_back(src[i++]);
        else while (i < n && !q.empty()) { dst[i++] = q.front(); q.pop_front(); }
        return i;
    }
   public:
    long read(uint8_t* data, size_t n, int ms) { return transfer(data,nullptr,n,ms); }
    long write(const uint8_t* data, size_t n, int ms) { return transfer(nullptr,data,n,ms); }
    void stop(bool unplug) {
        std::lock_guard<std::mutex> lock(mutex);
        closed |= unplug;
        wake = true;
        event.notify_all();
    }
    bool isClosed() {
        std::lock_guard<std::mutex> lock(mutex);
        return closed;
    }
    bool configure(unsigned speed, bool dtr, bool rts) {
        std::lock_guard<std::mutex> lock(mutex);
        if (closed) return false;
        baud = speed;
        modem = (dtr ? 0xa0 : 0) | (rts ? 0x10 : 0);
        return true;
    }
    // Called by the emulation thread.
    uint8_t status(unsigned& speed, bool& ready) {
        std::lock_guard<std::mutex> lock(mutex);
        speed = baud;
        ready = !closed && !toGuest.empty();
        return closed ? 0 : modem;
    }
    bool byte(uint8_t& value, bool send) {
        std::lock_guard<std::mutex> lock(mutex);
        if (closed) return false;
        if (send) {
            if (fromGuest.size() == 4096) return false;
            fromGuest.push_back(value);
        } else {
            if (toGuest.empty()) return false;
            value = toGuest.front();
            toGuest.pop_front();
        }
        event.notify_all();
        return true;
    }
};
}

namespace be300 {
struct Uart {
    uint8_t ier{}, lcr{}, mcr{}, msr{}, scratch{}, dll{1}, dlm{};
    bool ready{}, empty{};
    unsigned peerSpeed{};

    void poll(DockLink& link) {
        uint8_t lines = link.status(peerSpeed,ready);
        msr = lines | (msr & 15) | (((lines ^ msr) >> 4) & 11);
    }
    uint8_t reason() const {
        if (ready && (ier & 1)) return 4;
        if (empty && (ier & 2)) return 2;
        if ((msr & 15) && (ier & 8)) return 0;
        return 1;
    }
    uint8_t io(DockLink& link, unsigned reg, bool write, uint8_t value) {
        poll(link);
        auto access = [&](uint8_t& v) { if (write) v = value; return v; };
        if ((lcr & 128) && reg < 2) return access(reg ? dlm : dll);
        switch (reg) {
            case 0:
                link.byte(value,write);
                if (write) empty = true;
                poll(link);
                return value;
            case 1:
                if (write && !(ier & 2) && (value & 2)) empty = true;
                return access(ier);
            case 2: {
                auto id = reason();
                if (!write && id == 2) empty = false;
                return id;
            }
            case 3: return access(lcr);
            case 4: return access(mcr);
            case 5: return 0x60 | ready;
            case 6: {
                auto flags = msr;
                if (!write) msr &= 0xf0;
                return flags;
            }
            case 7: return access(scratch);
        }
        return 0;
    }
};
}
