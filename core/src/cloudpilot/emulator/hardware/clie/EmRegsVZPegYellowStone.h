#ifndef _EM_REGS_VZ_YELLOWSTONE_
#define _EM_REGS_VZ_YELLOWSTONE_

#include "EmRegsVZ.h"
#include "EmSonyVzClie.h"

class EmRegsVzPegYellowStone : public EmSonyVzClie<EmRegsVZNoScreen> {
   public:
    EmRegsVzPegYellowStone(EmRegsMB86189& mb86189);
    virtual ~EmRegsVzPegYellowStone(void);

   public:
    Bool GetLCDScreenOn(void) override;
    Bool GetLCDBacklightOn(void) override;
    uint16 GetLEDState(void) override;

    Bool GetVibrateOn(void) override;

    uint8 GetPortInputValue(int) override;
    uint8 GetPortInternalValue(int) override;
    void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) override;

   protected:
    void UpdateDockLevel() override;
    EmSPISlave* GetSPI2Slave(void) override;

   private:
    EmSPISlave* fSPISlaveADC;
};

#endif  // _EM_REGS_VZ_YELLOWSTONE_
