#ifndef EmRegsSpringboard_h
#define EmRegsSpringboard_h

#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "Am29Lv160.h"
#include "EmMemory.h"
#include "EmRegs.h"
#include "SpringPortModem.h"
#include "SpringboardGps.h"
#include "SpringboardCamera.h"
#include "SpringboardMiniJam.h"
#include "SpringboardNetwork.h"

class EmRegsSpringboard : public EmRegs {
   public:
    static constexpr emuptr Base = 0x28000000;
    static constexpr unsigned MaxSelectSize = 16u << 20;
    static constexpr unsigned FlashSize = 8u << 20;

    bool AttachImage(const std::vector<uint8>& image, bool replace = false);
    void Service(uint64_t now);
    SpringboardGps* Gps() const { return Inserted() ? gps.get() : nullptr; }
    void SetCameraSource(SpringboardCamera::Capture capture, SpringboardCamera::Encode encode);
    SpringboardCamera* Camera() const { return CardDetected() && !reset ? camera.get() : nullptr; }
    SpringboardMiniJam* MiniJam() const { return CardDetected() && !reset ? miniJam.get() : nullptr; }
    SpringboardMiniJam* MiniJamForExport() const { return miniJam.get(); }
    bool Vibrating() const { return CardDetected() && !reset && innoPakMotor; }
    bool ModemOnline() const {
        return CardDetected() && !reset && ((modem && modem->Online()) || (network && network->Online()));
    }
    EmTransportSerial* SerialBridge() const {
        return CardDetected() && !reset && network && network->Selected() ? network.get() : nullptr;
    }
    void SetInserted(bool value);
    bool HasCard() const { return !words.empty(); }
    bool Inserted() const { return inserted; }
    bool CardDetected() const { return inserted && !lowBattery; }
    bool Irq() const { return CardDetected() && irq && !reset; }
    void SetIrq(bool asserted);
    void SetReset(bool asserted);
    void SetLowBattery(bool asserted);
    std::vector<uint8> ExportFlash() const;

    std::function<void()> onPinsChanging, onPinsChanged;
    std::function<unsigned()> selectSize;

    void SetBankHandlers(EmAddressBank& handlers) override;
    void SetBusWait(EmBusWait wait);
    void SetSubBankHandlers() override {}
    emuptr GetAddressStart() override { return Base; }
    uint32 GetAddressRange() override { return 2 * MaxSelectSize; }
    uint8* GetRealAddress(emuptr address) override;
    int ValidAddress(emuptr address, uint32 size) override;
    uint32 GetByte(emuptr address) override;
    uint32 GetWord(emuptr address) override;
    uint32 GetLong(emuptr address) override;
    void SetByte(emuptr address, uint32 value) override;
    void SetWord(emuptr address, uint32 value) override;
    void SetLong(emuptr address, uint32 value) override;
    void Reset(Bool hardwareReset) override;
    void Save(Savestate<ChunkType>& state) override;
    void Save(SavestateProbe<ChunkType>& state) override;
    void Load(SavestateLoader<ChunkType>& state) override;

   private:
    template <typename T> void SaveCard(T& state);
    void ResetCard();
    struct CardParts {
        std::unique_ptr<SpringPortModem> modem;
        std::unique_ptr<SpringboardNetwork> network;
        std::unique_ptr<SpringboardGps> gps;
        std::unique_ptr<SpringboardCamera> camera;
        std::unique_ptr<SpringboardMiniJam> miniJam;
        bool innoPak{false};
    };
    CardParts IdentifyWords(const std::vector<uint16>& image) const;
    void ApplyParts(CardParts parts);
    void IdentifyCard();
    unsigned CardCapacity() const;
    unsigned InnoPakOffset(emuptr address) const;
    unsigned MiniJamOffset(emuptr address) const;
    unsigned CameraOffset(emuptr address) const;
    unsigned GpsOffset(emuptr address) const;
    unsigned ModemOffset(emuptr address) const;
    unsigned NetworkOffset(emuptr address) const;
    void UpdateModemIrq();

    EmAddressBank bank{};
    EmBusWait busWait{6, 6, 0, 0};
    std::vector<uint16> words;
    std::array<Am29Lv160, FlashSize / Am29Lv160::kSize> chips;
    std::unique_ptr<SpringPortModem> modem;
    std::unique_ptr<SpringboardNetwork> network;
    std::unique_ptr<SpringboardGps> gps;
    std::unique_ptr<SpringboardCamera> camera;
    std::unique_ptr<SpringboardMiniJam> miniJam;
    SpringboardCamera::Capture capture;
    SpringboardCamera::Encode encode;
    bool innoPak{false}, innoPakMotor{false};
    bool inserted{false}, irq{false}, reset{false}, lowBattery{false};
};

#endif
