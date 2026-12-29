#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "UsbPrism2Adapter.h"
#include "get_emu_time.h"
#include "pxa270_OHCI.h"
#include "savestate/ChunkTypeUarm.h"

class NetworkSimulation;
namespace frondNet { class WifiRouter; }

class TosaWifi final : public Pxa270Ohci::Device {
   public:
    TosaWifi(NetworkSimulation&, GetEmuTime, std::function<void()> reschedule);
    ~TosaWifi() override;

    int Packet(unsigned address, unsigned endpoint, unsigned pid, uint8_t* data,
               unsigned length) override;
    int PacketWithToggle(unsigned address, unsigned endpoint, unsigned pid, bool toggle,
                         uint8_t* data, unsigned length) override;
    void Reset() override;
    void SyncNetworkMode();
    void Service(uint64_t now);
    uint64_t Wake() const;
    void DropHost();
    std::function<void()> CaptureHostState();

    template <typename T> void Save(T&);
    void Load(SavestateLoader<ChunkType>&);

   private:
    NetworkSimulation& network;
    GetEmuTime time;
    std::function<void()> reschedule;
    UsbPrism2Adapter adapter{UsbPrism2Adapter::Model::tosa};
    std::unique_ptr<frondNet::WifiRouter> router;
    uint64_t pollAt{UINT64_MAX};
    bool hostDropPending{};
};
