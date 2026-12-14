
#ifndef _EM_REGS_VZ_PEG_N700C_
#define _EM_REGS_VZ_PEG_N700C_

#include "EmRegsSonyDSP.h"
#include "EmRegsVZ.h"

class EmRegsVzPegN700C : public EmRegsVZNoScreen {
   public:
    EmRegsVzPegN700C(EmRegsSonyDSP& dsp);
    ~EmRegsVzPegN700C() override;
    void Reset(Bool hardwareReset) override;
    void DispatchButtonEvent(ButtonEvent event) override;
    bool Hold() const;
    void SetHold(bool on);

   public:
    virtual Bool GetLCDScreenOn(void);
    virtual Bool GetLCDBacklightOn(void);
    virtual uint16 GetLEDState(void);

    virtual Bool GetSerialPortOn(int uartNum);
    virtual Bool GetVibrateOn(void);

    virtual uint8 GetPortInputValue(int);
    virtual uint8 GetPortInternalValue(int);
    virtual void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows);

   protected:
    uint16 ButtonToBits(ButtonEvent::Button button) override;
    virtual EmSPISlave* GetSPI2Slave(void);
    virtual void portDIntReqEnWrite(emuptr address, int size, uint32 value);

   private:
    EmSPISlave* fSPISlaveADC;
    EmRegsSonyDSP& dsp;
};

#endif  // _EM_REGS_VZ_PEG_N700C_
