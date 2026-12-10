#ifndef EM_REGS_TREO_USB_H
#define EM_REGS_TREO_USB_H

#include <array>
#include <functional>
#include <vector>

#include "EmRegs.h"
#include "Fifo.h"
#include "UsbDevicePort.h"

class EmRegsTreoUsb : public EmRegs {
   public:
    static constexpr emuptr Base = 0x08004000;

    UsbDevicePort Port();
    void SetCable(bool attached);
    std::function<void(bool)> onInterrupt, onCable;

    void Reset(Bool hardwareReset) override;
    void Save(Savestate<ChunkType>& state) override;
    void Save(SavestateProbe<ChunkType>& state) override;
    void Load(SavestateLoader<ChunkType>& state) override;
    void SetSubBankHandlers() override;
    emuptr GetAddressStart() override;
    uint32 GetAddressRange() override;
    uint8* GetRealAddress(emuptr address) override;

   private:
    template <typename T> void SaveRegisters(T& state);
    void ClearBus();
    bool Listening() const;
    void Signal();
    bool HostReset();
    bool HostFrame();
    UsbPacketResult Setup(const uint8* request);
    UsbPacketResult ControlIn(uint8* data, unsigned* size);
    UsbPacketResult ControlOut(unsigned size);
    UsbPacketResult BulkOut(uint8 endpoint, const uint8* data, unsigned size);
    UsbPacketResult PeekIn(uint8 endpoint, unsigned* size) const;
    UsbPacketResult BulkIn(uint8 endpoint, uint8* data, unsigned* size);

    uint8 ReadWord(unsigned offset);
    void WriteWord(unsigned offset, uint8 value);
    uint32 ReadRegister(emuptr address, int size);
    void WriteRegister(emuptr address, int size, uint32 value);

    std::array<uint8, 0x56> registers{};
    std::array<uint8, 0x10> indexed{};
    std::array<uint8, 8> mailbox{};
    Fifo<uint8> receive{64}, transmit{64};
    std::vector<uint8> response;
    unsigned responseOffset{0};
    bool cable{false}, configured{false}, controlActive{false};
    uint8 address{0}, pendingAddress{0}, pendingConfiguration{0};
    bool setAddress{false}, setConfiguration{false};
    uint16 frame{0};
    uint32 enableCount{0};
    void (*notify)(void*){nullptr};
    void* notifyContext{nullptr};
};

#endif
