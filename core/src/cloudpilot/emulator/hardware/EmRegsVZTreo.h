#ifndef EM_REGS_VZ_TREO_H
#define EM_REGS_VZ_TREO_H

#include <array>

#include "EmPalmVZWithSD.h"
#include "EmRegsVZ.h"

class EmRegsFrameBuffer;
class TreoGsmSerial;
class TreoCdmaSerial;
class TreoFuelGauge;

class EmRegsVZTreo : public EMPalmVZWithSD<EmRegsVZ> {
   public:
    enum class Model { treo90, treo180, treo180g, treo270, treo300 };
    explicit EmRegsVZTreo(Model model = Model::treo90);
    ~EmRegsVZTreo() override;
    void Initialize() override;
    void Dispose() override;
    uint32 CyclesToNextInterrupt(uint64 cycles) override;
    void Reset(Bool hardwareReset) override;
    void Save(Savestate<ChunkType>& state) override;
    void Save(SavestateProbe<ChunkType>& state) override;
    void Load(SavestateLoader<ChunkType>& state) override;
    void SetUsbCradle(bool attached) { usbAttached = attached; }
    uint8 ReadKeyboardColumns();
    bool SetLidOpen(bool open);
    bool LidOpen() const { return lidOpen; }
    // The radio's analogue call path, outside the DragonBall: true while a voice call is up.
    bool CallVoiceActive() const;
    // The Treo 300's 1x packet data or the GSM radio's data call is up through PPP.
    bool PacketDataConnected() const;
    // One 8 kHz sample each way: mic goes up the radio's uplink, the downlink sample comes back.
    int16 ExchangeCallVoice(int16 mic);
    bool KeyboardLight();
    bool SetKeyboardKey(char key, bool down);
    void ReleaseKeyboard();
    void SetSerialCradle(bool attached) { serialAttached = attached; }

    Bool GetLCDScreenOn() override;
    Bool GetLCDBacklightOn() override;
    Bool GetLCDHasFrame() override;
    uint16 GetLEDState() override;
    Bool GetVibrateOn() override;
    bool CopyLCDFrame(Frame& frame, bool fullRefresh) override;
    Bool GetLineDriverState(EmUARTDeviceType type) override;
    EmUARTDeviceType GetUARTDevice(int uart) override;
    uint8 GetPortInputValue(int port) override;
    uint8 GetPortInternalValue(int port) override;
    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override;
    void GetKeyInfo(int* rows, int* cols, uint16* keyMap, Bool* active) override;
    void DispatchButtonEvent(ButtonEvent event) override;
    void Mount(EmHAL::Slot slot, CardImage& cardImage) override;
    void Unmount(EmHAL::Slot slot) override;

   protected:
    EmSPISlave* GetSPI1Slave() override;
    bool Spi1SlaveReady(uint16 control, uint16 word) override;
    EmSPISlave* GetSPI2Slave() override;
    bool SupportsImageInSlot(EmHAL::Slot slot, uint32 blocksTotal) override;
    uint8 GetKeyBits() override;
    bool PortDPolarityInverts() const override { return true; }
    bool HandspringBoard() const override { return true; }

   private:
    template <typename T> void SaveRadio(T& state);
    const Model model;
    std::unique_ptr<TreoGsmSerial> radio;
    std::unique_ptr<TreoCdmaSerial> cdma;
    std::unique_ptr<TreoFuelGauge> gauge;
    static void GaugeCycle(void* context, uint64 cycles, bool sleeping);
    void ServiceTreo300();
    void UpdateIrq6(bool previousHigh);
    bool lidOpen{false};
    std::array<uint8, 6> keyboardRows{};
    bool KeyboardHeld() const;
    uint8 KeyColumns();
    bool usbAttached{false}, serialAttached{false};
};

class EmRegsTreoKeyboard : public EmRegs {
   public:
    explicit EmRegsTreoKeyboard(EmRegsVZTreo& board) : board(board) {}
    void SetSubBankHandlers() override;
    emuptr GetAddressStart() override;
    uint32 GetAddressRange() override;
    uint8* GetRealAddress(emuptr address) override;

   private:
    uint32 ReadColumns(emuptr address, int size);
    EmRegsVZTreo& board;
    std::array<uint8, 2> pins{0xff, 0xff};
};

class EmRegsTreoDisplay : public EmRegs, public EmHALHandler {
   public:
    static constexpr emuptr VideoBase = 0x08040000;
    static constexpr uint32 VideoSize = 112 * 1024;

    explicit EmRegsTreoDisplay(EmRegsFrameBuffer& framebuffer);
    void Reset(Bool hardwareReset) override;
    void Save(Savestate<ChunkType>& state) override;
    void Save(SavestateProbe<ChunkType>& state) override;
    void Load(SavestateLoader<ChunkType>& state) override;
    void SetSubBankHandlers() override;
    emuptr GetAddressStart() override;
    uint32 GetAddressRange() override;
    uint8* GetRealAddress(emuptr address) override;

    Bool GetLCDScreenOn() override;
    Bool GetLCDHasFrame() override;
    bool CopyLCDFrame(Frame& frame, bool fullRefresh) override;

   private:
    template <typename T> void SaveRegisters(T& state);
    uint32 ReadRegister(emuptr address, int size);
    void WriteRegister(emuptr address, int size, uint32 value);

    std::array<uint32, 256> palette{};
    EmRegsFrameBuffer& framebuffer;
    std::array<uint8, 0x78> registers{};
};

#endif
