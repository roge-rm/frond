#ifndef _EM_REGS_VZ_ACER_S1X_H_
#define _EM_REGS_VZ_ACER_S1X_H_

#include "EmRegsMB86189.h"
#include "EmRegsVZ.h"

class EmRegsVZAcerS1x : public EmRegsVZ {
   public:
    EmRegsVZAcerS1x(EmRegsMB86189& mb86189);
    virtual ~EmRegsVZAcerS1x();

    Bool GetLCDScreenOn() override;
    Bool GetLCDBacklightOn() override;
    uint16 GetLEDState() override;
    EmUARTDeviceType GetUARTDevice(int uart) override;
    Bool GetLineDriverState(EmUARTDeviceType type) override;
    void SetUsbCradle(bool attached);
    void SetUsbIrq2(bool asserted);
    void SetDspIrq3(bool asserted);
    bool DspSelected();
    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override;
    void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) override;

    uint8 GetPortInputValue(int port) override;
    uint8 GetPortInternalValue(int port) override;

    void Mount(EmHAL::Slot slot, CardImage& cardImage) override;
    void Unmount(EmHAL::Slot slot) override;

   protected:
    EmSPISlave* GetSPI2Slave() override;

   private:
    EmRegsMB86189& mb86189;
    bool usbInterrupt{false}, dspInterrupt{false};
};

#endif  //  _EM_REGS_VZ_ACER_S1X_H_
