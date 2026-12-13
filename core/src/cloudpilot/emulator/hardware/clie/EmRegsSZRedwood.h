#ifndef _EM_REGS_SZ_REDWOOD_H_
#define _EM_REGS_SZ_REDWOOD_H_

#include <array>

#include "EmRegsSZClie.h"
#include "EmRegsSonyDSP.h"

class EmRegsSzRedwood : public EmRegsSzClie {
   public:
    EmRegsSzRedwood(EmRegsSonyDSP& dsp);
    virtual ~EmRegsSzRedwood(void);

   public:
    void Reset(Bool hardwareReset) override;
    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override;
    static int KeyboardIndex(uint16 key);
    void SetKeyboardKey(unsigned index, bool down);
    void ReleaseKeyboard();
    bool Swivelled() const;
    void SetSwivelled(bool on);
    bool CameraReversed() const;
    void SetCameraReversed(bool on);
    void SetCaptureButton(bool down);
    bool CameraPowered();
    void SetCameraPresent(bool present);

    void SetSubBankHandlers() override;
    void Save(Savestate<ChunkType>& state) override;
    void Save(SavestateProbe<ChunkType>& state) override;
    void Load(SavestateLoader<ChunkType>& state) override;

    virtual Bool GetLCDScreenOn(void);
    virtual Bool GetLCDBacklightOn(void);

    virtual Bool GetSerialPortOn(int uartNum);

    virtual uint8 GetPortInputValue(int);
    virtual uint8 GetPortInternalValue(int);
    virtual void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows);

   protected:
    virtual EmSPISlave* GetSPISlave(void);
    uint8 BidirectionalEdgePins(char port) const override;

   private:
    void LatchInputs(char port, uint8 oldInputs, uint8 mask);
    uint8 KeyboardColumns();
    uint32 ReadCameraI2c(emuptr address, int size);
    void WriteCameraI2c(emuptr address, int size, uint32 value);
    template <typename T> void SaveCamera(T& state);

    std::array<uint8, 32> sensorSettings{};
    std::array<uint8, 6> sensorPacket{};
    uint8 sensorWriteCount{0}, sensorReadCount{0}, sensorAddress{0};
    bool cameraPresent{false};
    uint8 keyboardRows[6]{};
    bool captureButton{false};
    EmSPISlave* fSPISlaveADC;
    EmRegsSonyDSP& dsp;
};

#endif  //  _EM_REGS_SZ_REDWOOD_H_
