#ifndef FROND_HHE_BCM_CF_H
#define FROND_HHE_BCM_CF_H

#include <array>
#include <deque>
#include <utility>

#include "hhe_wifi_cf.h"
#include "wifi_access_point.h"

class HheBcmCf final : public HheWifiCf {
   public:
    HheBcmCf();
    void setTxSink(TxSink sink) override { transmit = std::move(sink); }
    void setNetworkAvailable(bool on) override;
    void setPowered(bool on) override;
    void reset() override;
    bool advance(uint64_t elapsedNs) override;
    uint64_t idleAdvanceLimitNs() const override;
    bool linkUp() const override { return powered && networkAvailable && ap.associated(); }
    bool irq() const override;
    bool attribute(uint32_t offset, unsigned width, bool write, uint32_t& value) override;
    bool access(uint32_t offset, unsigned width, bool write, uint32_t& value) override;
    bool receive(const Frame& ethernet) override;
    std::vector<uint8_t> save() override;
    bool load(const uint8_t* bytes, size_t size) override;

   private:
    static constexpr unsigned configStart = 0x1c0, configEnd = 0x400;
    static constexpr unsigned coreBytes = 4096;
    static constexpr unsigned coreCount = 4;
    uint8_t readAttribute(uint32_t offset) const;
    void writeAttribute(uint32_t offset, uint8_t value);
    unsigned selectedCore() const;
    uint32_t readCore(unsigned core, unsigned offset, unsigned width);
    void writeCore(unsigned core, unsigned offset, unsigned width, uint32_t value);
    uint32_t* objectWord();
    bool receiving() const;
    bool queueRx(const uint8_t* frame, size_t size, unsigned channel);
    void markRx();
    void tune(uint16_t code);
    uint16_t readPio(unsigned fifo, unsigned reg);
    void writePio(unsigned fifo, unsigned reg, uint16_t value);
    void transmitPacket(const Frame& packet);
    void bindAccessPoint();
    template <class State> void state(State& archive);

    bool powered = false;
    bool networkAvailable = false;
    TxSink transmit;
    std::array<uint8_t, configEnd - configStart> configuration{};
    std::array<std::array<uint32_t, coreBytes / 4>, coreCount> cores{};
    std::array<std::array<uint32_t, 8192>, 4> objectRam{};
    std::array<uint16_t, 4096> phy{};
    std::array<uint16_t, 256> radio{};
    bool psmStarted = false;
    // The interrupt mask's low half is written and its high half isn't yet.
    bool maskHalfWritten = false;
    uint64_t now = 0;
    uint8_t channel = 0;
    WifiAccessPoint ap;
    std::array<Frame, 4> txFifos;
    std::deque<Frame> rxFifo;
    std::deque<uint16_t> txStatus;
    uint16_t rxPosition = 0;
    bool rxReady = false;
};

#endif
