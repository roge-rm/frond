#pragma once

#include <cstdint>
#include <memory>

#include "hhe_prism_cf.h"
#include "pxa_socket_wifi.h"
#include "reschedule.h"

struct ArmMem;
struct PxaGpio;
class SoC;
namespace frondNet { class WifiRouter; }

// A Prism CF card on PXA socket 0 with its supply, bus buffer, reset and interrupt on GPIOs.
class PxaPrismSocket final : public PxaSocketWifi {
   public:
    struct Pins {
        uint8_t power[2];    // both high for card power
        uint8_t busEnable;   // low connects the bus
        uint8_t reset;       // high resets the card
        uint8_t irq;         // low while the card interrupts
    };

    explicit PxaPrismSocket(const Pins& pins, HhePrismCf::Board board);
    ~PxaPrismSocket() override;
    bool Attach(ArmMem*, PxaGpio*, SoC&, Reschedule);

    void Service(uint64_t now) override;
    uint64_t NextEvent() const override;
    void SyncNetworkMode() override;
    void DropHost() override;
    std::function<void()> CaptureHostState() override;

    template <typename S> void Save(S& state);
    template <typename S> void Load(S& loader);

   private:
    static bool Access(void*, uint32_t, uint_fast8_t, bool, void*);
    static void PinChanged(void*, uint32_t, bool, bool);
    bool Wireless() const;
    void Advance(uint64_t now);
    void UpdateIrq();
    void Wake();

    const Pins pins;
    HhePrismCf card;
    PxaGpio* gpio{};
    SoC* soc{};
    Reschedule reschedule{};
    std::unique_ptr<frondNet::WifiRouter> router;
    uint64_t cardTime{}, pollAt{UINT64_MAX};
    // Levels of power[0], power[1], busEnable and reset, from bit 0 up.
    uint8_t levels{};
    bool irqDirty{}, hostDropPending{};
    const bool trace;
};
