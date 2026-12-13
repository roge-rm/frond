#ifndef _EM_REGS_VZ_PALM_I705_H_
#define _EM_REGS_VZ_PALM_I705_H_

#include "EmMobitexLink.h"
#include "EmPalmVZWithSD.h"
#include "EmRegsVZ.h"

class EmRegsVZPalmI705 : public EMPalmVZWithSD<EmRegsVZ> {
   public:
    EmRegsVZPalmI705(void);
    virtual ~EmRegsVZPalmI705(void);

    virtual Bool GetLCDScreenOn(void);
    virtual Bool GetLCDBacklightOn(void);
    virtual Bool GetLineDriverState(EmUARTDeviceType type);
    virtual EmUARTDeviceType GetUARTDevice(int uartNum);
    virtual Bool GetVibrateOn(void);
    void SetUsbCradle(bool attached);
    void Initialize() override;
    void Dispose() override;
    void Reset(Bool hardwareReset) override;
    void CycleSlowly(Bool sleeping) override;
    void Save(Savestate<ChunkType>& savestate) override;
    void Save(SavestateProbe<ChunkType>& savestate) override;
    void Load(SavestateLoader<ChunkType>& loader) override;
    EmMobitexLink& GetMobitexLink() { return mobitex; }

    virtual uint8 GetPortInputValue(int);
    virtual uint8 GetPortInternalValue(int);
    virtual void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows);

   protected:
    virtual EmSPISlave* GetSPI2Slave(void);

   private:
    static void CycleRadio(void* context, uint64 cycles, bool sleeping);
    void UpdateRadioInterrupt();

    EmMobitexLink mobitex{EmMobitexLink::Board::palmI705};
};

#endif  // _EM_REGS_VZ_PALM_I705_H_
