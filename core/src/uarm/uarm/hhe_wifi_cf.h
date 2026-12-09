#ifndef FROND_HHE_WIFI_CF_H
#define FROND_HHE_WIFI_CF_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

class HheWifiCf {
   public:
    using Frame = std::vector<uint8_t>;
    using TxSink = std::function<void(const Frame&)>;
    static constexpr size_t maxSnapshotBytes = 700 * 1024;

    virtual ~HheWifiCf() = default;
    virtual void setTxSink(TxSink sink) = 0;
    virtual void setNetworkAvailable(bool on) = 0;
    virtual void setPowered(bool on) = 0;
    virtual void reset() = 0;
    virtual bool advance(uint64_t elapsedNs) = 0;
    virtual uint64_t idleAdvanceLimitNs() const = 0;
    virtual bool linkUp() const = 0;
    virtual bool irq() const = 0;
    virtual bool attribute(uint32_t offset, unsigned width, bool write, uint32_t& value) = 0;
    virtual bool access(uint32_t offset, unsigned width, bool write, uint32_t& value) = 0;
    virtual bool receive(const Frame& ethernet) = 0;
    virtual std::vector<uint8_t> save() = 0;
    virtual bool load(const uint8_t* bytes, size_t size) = 0;
};

#endif
