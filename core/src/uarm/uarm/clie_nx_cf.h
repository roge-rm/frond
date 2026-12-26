#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "hhe_prism_cf.h"
#include "pxa_socket_wifi.h"
#include "reschedule.h"
#include "sdcard.h"
#include "sony_cf_storage.h"

struct ArmMem;
struct PxaGpio;
class SoC;
namespace frondNet { class WifiRouter; }

// The CLIE NX's CF slot: Sony's controller on CS4 with byte registers four bytes apart, and the card in the
// PXA's first PC Card socket. It takes a storage card or Sony's PEGA-WL110 Wi-Fi card.
class ClieNxCf final : public PxaSocketWifi {
   public:
    enum class Card : uint8_t { none, storage, wifi };

    ClieNxCf(ArmMem*, PxaGpio*, SoC&, Reschedule);
    ~ClieNxCf() override;

    bool InsertStorage(bool writeProtected);
    bool StorageInserted() const;
    void EjectStorage();
    void SetWriteProtect(bool);
    void SetSwapOnLoad(bool allow) { swapOnLoad = allow; }
    bool InsertWifi();
    void EjectWifi();
    bool WifiInserted() const { return card == Card::wifi; }
    std::string WifiState() const;

    // A reset of the machine: the card stays in the slot without power.
    void Reset();

    void Service(uint64_t now) override;
    uint64_t NextEvent() const override;
    void SyncNetworkMode() override;
    void DropHost() override;
    std::function<void()> CaptureHostState() override;

    template <typename S> void Save(S&);
    // False when the saved state is no good for the card in the slot.
    template <typename L> bool Load(L&);

   private:
    using CardId = std::array<char, SD_CARD_ID_MAX_LEN>;
    static bool ControllerAccess(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool WindowAccess(void*, uint32_t, uint_fast8_t, bool, void*);

    static CardId StoreId();
    CfAta::Bus StorageBus();
    bool AttachStorage();
    bool Powered() const;
    bool WindowsOpen() const;
    bool Ready() const;
    void Write(unsigned index, uint8_t value);
    void DetectChanged(bool inserted);
    void SetCard(Card);
    void ResetCard();
    void UpdateLines();
    void Advance(uint64_t now);
    void Wake();

    ArmMem* mem;
    PxaGpio* gpio;
    SoC& soc;
    Reschedule reschedule;

    Card card = Card::none;
    std::array<uint8_t, 18> regs{};
    bool readyLine = false;  // the card's RDY/IREQ# pin as the controller last saw it
    SonyCfStorage storage;
    CardId cardId{};
    uint64_t cardEpoch = 0;
    bool writeProtected = false;
    bool swapOnLoad = false;

    HhePrismCf wifi{HhePrismCf::Board::wl110};
    uint64_t wifiTime = 0;
    std::unique_ptr<frondNet::WifiRouter> router;
    uint64_t pollAt = UINT64_MAX;
    uint64_t sent = 0, received = 0;
    bool hostDropPending = false;
    bool trace;
};
