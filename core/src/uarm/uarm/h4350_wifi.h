#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "acx100.h"
#include "reschedule.h"
#include "wifi_access_point.h"

struct ArmMem;
struct PxaGpio;
class SoC;
namespace frondNet { class WifiRouter; }

class H4350Wifi {
   public:
    H4350Wifi();
    ~H4350Wifi();
    bool Attach(ArmMem*, PxaGpio*, SoC&, Reschedule);
    void Reset();
    void SetLines(bool power, bool reset);
    void Service(uint64_t now);
    uint64_t NextEvent() const;
    void SyncNetworkMode();
    void DropHost();
    std::function<void()> CaptureHostState();
    template <typename H> void Save(H&);
    template <typename H> bool Load(H&, bool present, bool power, bool reset);

   private:
    static bool Access(void*, uint32_t, uint_fast8_t, bool, void*);
    bool Live() const { return powered && !resetHeld && !(option & 0x80); }
    void ResetCard();
    void UpdatePins();

    PxaGpio* gpio{};
    SoC* soc{};
    Reschedule reschedule{};
    Acx100 chip{Acx100::Board::h4350};
    WifiAccessPoint ap;
    std::unique_ptr<frondNet::WifiRouter> router;
    uint64_t pollAt{UINT64_MAX};
    uint8_t option{};
    bool powered{}, resetHeld{}, apEnabled{}, hostDropPending{}, traceBus{};
};
