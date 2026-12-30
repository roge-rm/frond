#ifndef _EM_REGS_PEG_EZ_MODENA_H_
#define _EM_REGS_PEG_EZ_MODENA_H_

#include <functional>
#include "SonyRemote.h"

#include "EmRegsVZ.h"
#include "EmSonyEeprom.h"
#include "EmSonyVzClie.h"

class EmRegsVzPegModena : public EmSonyVzClie<EmRegsVZNoScreen> {
   public:
    EmRegsVzPegModena(EmRegsMB86189& mb86189, bool sj22);
    virtual ~EmRegsVzPegModena(void);
    void Reset(Bool hardwareReset) override;
    void Save(Savestate<ChunkType>& state) override;
    void Save(SavestateProbe<ChunkType>& state) override;
    void Load(SavestateLoader<ChunkType>& state) override;
    void SetSubBankHandlers() override;
    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override;

    uint8 LcdVcom() const { return lcdVcom; }
    void TraceInfraredCarrier(std::function<void(uint64, double, double)> trace);

   public:
    virtual Bool GetLCDScreenOn(void);
    virtual Bool GetLCDBacklightOn(void);
    virtual uint16 GetLEDState(void);

    virtual Bool GetVibrateOn(void);

    virtual uint8 GetPortInputValue(int);
    virtual uint8 GetPortInternalValue(int);
    virtual void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows);

   protected:
    void UpdateDockLevel() override;
    void Pwm2Changed() override;
    virtual EmSPISlave* GetSPI2Slave(void);

   private:
    void WriteCarrierPin(emuptr address, int size, uint32 value);
    uint32 ReadSj22PortK(emuptr address, int size);
    template <typename T> void SaveBoard(T& state);

    frondRemote::Receiver receiver;
    const bool sj22;
    EmSonyEeprom eeprom;
    uint8 lcdVcom{20};
    std::function<void(uint64, double, double)> infraredTrace;
    uint32 infraredCarrierClocks{0};
    double infraredDuty{0};
    EmSPISlave* fSPISlaveADC;
};

#endif  // _EM_REGS_VZ_PEG_MODENA_H_
