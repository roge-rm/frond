#ifndef _EM_REGS_PLD_PALM_I705_H_
#define _EM_REGS_PLD_PALM_I705_H_

#include "EmPalmStructs.h"  // EmProxyHwrPalmI705PLDType
#include "EmRegsVZ.h"

class EmMobitexLink;

class EmRegsPLDPalmI705 : public EmRegs, public EmHALHandler {
   public:
    EmRegsPLDPalmI705(emuptr baseAddr, EmMobitexLink& mobitex);
    virtual ~EmRegsPLDPalmI705(void);

    void SetUsbCradle(bool attached) { usbCradleAttached = attached; }
    void SetUsbInterrupt(bool asserted) { usbInterruptAsserted = asserted; }

    virtual void Initialize(void);
    virtual void Reset(Bool hardwareReset);
    virtual void Dispose(void);
    void Save(Savestate<ChunkType>& savestate) override;
    void Save(SavestateProbe<ChunkType>& savestate) override;
    void Load(SavestateLoader<ChunkType>& loader) override;

    virtual uint16 GetLEDState(void);

    virtual void SetSubBankHandlers(void);
    virtual uint8* GetRealAddress(emuptr address);
    virtual emuptr GetAddressStart(void);
    virtual uint32 GetAddressRange(void);

   private:
    template <typename State>
    void SaveRegisters(State& state);
    void mobitexWrite(emuptr address, int size, uint32 value);
    uint32 mobitexPendingRead(emuptr address, int size);
    uint32 acPowerRead(emuptr address, int size);
    uint32 low_battRead(emuptr address, int size);
    uint32 usb_intRead(emuptr address, int size);
    uint32 bullet_detRead(emuptr address, int size);

    emuptr fBaseAddr;
    EmMobitexLink& mobitex;
    EmProxyHwrPalmI705PLDType fRegs;
    bool usbCradleAttached{false};
    bool usbInterruptAsserted{false};
};

#endif  // _EM_REGS_PLD_PALM_I705_H_
