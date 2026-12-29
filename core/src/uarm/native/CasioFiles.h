#pragma once
#include "Be300Soc.h"
#include "device/CasioDevice.h"

// DesktopControl pauses normal execution. Pump the guest on its own thread.
class CasioFiles final : public frondDevice::ByteLink {
    Be300Soc& soc;
    std::shared_ptr<frondDevice::SerialLink> dock;
    bool advance() {
        if (poll && !poll()) return false;
        const auto then = soc.GetTime();
        soc.Run(soc.CoreHz() / 1000, 0);
        return soc.GetTime() > then;
    }
    template <class Transfer> long transfer(int ms, Transfer f) {
        const auto start = NowNs();
        for (;;) {
            long n = f();
            if (n || ms <= 0 || NowNs() - start >= uint64_t(ms) * 1000000) return n;
            if (!advance()) return -1;
        }
    }
   public:
    std::function<bool()> poll;
    explicit CasioFiles(Be300Soc& soc) : soc(soc), dock(soc.OpenDock(true)) {}
    bool Acquired() const { return bool(dock); }
    bool Connect() {
        if (!dock) return false;
        const auto start = NowNs();
        while (NowNs() - start < 1000000000) if (!advance()) return false;
        return dock->Configure({});
    }
    uint64_t NowNs() const override { return soc.GetTime(); }
    void Wake() override { if (dock) dock->Wake(); }
    void Close() override { if (dock) dock->Close(); }
    long Read(uint8_t* p, size_t n, int ms) override {
        return transfer(ms, [&] { return dock->Read(p, n, 0); });
    }
    long Write(const uint8_t* p, size_t n, int ms) override {
        return transfer(ms, [&] { return dock->Write(p, n, 0); });
    }
};
