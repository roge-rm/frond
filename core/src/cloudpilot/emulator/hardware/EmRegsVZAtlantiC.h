#ifndef _EM_REGS_VZ_ATLANTIC_H_
#define _EM_REGS_VZ_ATLANTIC_H_

#include <memory.h>
#include <memory>

#include "EmCommon.h"
#include "EmPalmVZWithSD.h"
#include "EmRegsVZ.h"

class TungstenWSerial;

class EmRegsVZAtlantiC : public EMPalmVZWithSD<EmRegsVZNoScreen> {
   public:
    explicit EmRegsVZAtlantiC(bool keyboardPresent = false);
    ~EmRegsVZAtlantiC();

    void Initialize() override;
    void CycleSlowly(Bool sleeping) override;
    void Reset(Bool hardwareReset) override;
    void Save(Savestate<ChunkType>&) override;
    void Save(SavestateProbe<ChunkType>&) override;
    void Load(SavestateLoader<ChunkType>& loader) override;
    bool RadioPowered() const;
    bool SimPresent() const;
    bool PacketDataConnected() const;
    bool RingActive() const;
    void RadioPulse(uint16 address);
    void SetKeyboardKey(unsigned index, bool down);

    Bool GetLCDScreenOn() override;
    Bool GetLCDBacklightOn() override;

    uint8 GetPortInputValue(int port) override;
    uint8 GetPortInternalValue(int port) override;
    void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) override;

    Bool GetLineDriverState(EmUARTDeviceType) override;
    EmUARTDeviceType GetUARTDevice(int uartNum) override;

    Bool GetDTR(int uartNum) override;

    Bool GetVibrateOn(void) override;

   protected:
    EmSPISlave* GetSPI2Slave(void) override;
    uint8 GetKeyBits() override;

   private:
    template <typename T> void SaveRadio(T& state);
    std::unique_ptr<TungstenWSerial> radio;
    const bool keyboardPresent;
    uint64 keyboardKeys{0};
};

#endif  // _EM_REGS_VZ_ATLANTIC_H_
