#ifndef FROND_CLIE_TJ_WIFI_H
#define FROND_CLIE_TJ_WIFI_H

#include <memory>
#include <vector>

#include "net/WifiRouter.h"
#include "hhe_bcm_cf.h"
#include "imx1_clie_board.h"

// The TJ37's wireless LAN: the Broadcom card the TH55 has, on Frond's emulated access point and router. The router
// starts again with a loaded state. Used on the emulator thread only.
class ClieTjWifi : public Imx1CardPort {
   public:
    // Whether the machine's network is wireless, which decides whether there is an access point. Saved.
    bool wireless = false;

    bool linked() const { return card.linkUp(); }
    uint64_t sent() const { return framesSent; }
    uint64_t received() const { return framesReceived; }

    // Runs the network up to now, in guest nanoseconds. The card's interrupt can change.
    void service(uint64_t now) {
        time = now;
        if (!wireless) {
            stop();
            return;
        }
        if (!router || (wasLinked && !card.linkUp())) {
            router = std::make_unique<frondNet::WifiRouter>();
            router->Wireless();
            if (!router->Valid()) {
                stop();
                return;
            }
            card.setNetworkAvailable(true);
            card.setTxSink([this](const std::vector<uint8_t>& frame) {
                ++framesSent;
                router->Input(frame.data(), frame.size(), time);
            });
        }
        wasLinked = card.linkUp();
        router->Poll(now);
        std::vector<uint8_t> frame;
        while (router->Receive(frame)) framesReceived += card.receive(frame);
    }

    void setPowered(bool on) override { card.setPowered(on); }
    void reset() override { card.reset(); }
    bool attribute(uint32_t offset, unsigned size, bool write, uint32_t& value) override {
        return card.attribute(offset, size, write, value);
    }
    bool access(uint32_t offset, unsigned size, bool write, uint32_t& value) override {
        return card.access(offset, size, write, value);
    }
    bool irq() const override { return card.irq(); }
    bool advance(uint64_t ns) override { return card.advance(ns); }
    uint64_t quietNs() const override { return card.idleAdvanceLimitNs(); }
    std::vector<uint8_t> save() override {
        auto bytes = card.save();
        bytes.insert(bytes.begin(), wireless);
        return bytes;
    }
    bool load(const uint8_t* bytes, size_t size, bool apply) override {
        if (!size || bytes[0] > 1) return false;
        if (!apply) return std::make_unique<HheBcmCf>()->load(bytes + 1, size - 1);
        stop();
        wireless = bytes[0];
        return card.load(bytes + 1, size - 1);
    }

   private:
    void stop() {
        if (!router) return;
        card.setTxSink({});
        card.setNetworkAvailable(false);
        router.reset();
        wasLinked = false;
    }

    HheBcmCf card;
    std::unique_ptr<frondNet::WifiRouter> router;
    bool wasLinked = false;
    uint64_t time = 0, framesSent = 0, framesReceived = 0;
};

#endif
