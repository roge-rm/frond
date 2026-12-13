#include "EmRegsSZRedwood.h"

#include "EmBankRegs.h"  // EmBankRegs::InvalidAccess
#include "EmCommon.h"
#include "EmMemory.h"
#include "EmRegsSZPrv.h"
#include "EmSPISlaveADS784x.h"  // EmSPISlaveADS784x
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateProbe.h"
#include "savestate/SavestateLoader.h"

////////////////////////////////////////////////////////////////////////////
//
////////////////////////////////////////////////////////////////////////////

// Port C Bit settings for Redwood
#define hwrSZRedwoodPortCKbdRow0 0x01  // PC0: KB_ROW0
#define hwrSZRedwoodPortCKbdRow1 0x02  // PC1: KB_ROW1
#define hwrSZRedwoodPortCKbdRow2 0x04  // PC2: KB_ROW2

// Port D Bit settings for Redwood
#define hwrSZRedwoodPortDKbdCol0 0x01  // PD0: KB_COL0
#define hwrSZRedwoodPortDKbdCol1 0x02  // PD1: KB_COL1
#define hwrSZRedwoodPortDKbdCol2 0x04  // PD2: KB_COL2

#define hwrSZRedwoodPortDDockButton 0x10  // PD4: HSYN_IRQ
#define hwrSZRedwoodPortDPowerFail \
    0x80  // PD7: LOWB_IRQ (L) Power Fail Interrupt	(aka IRQ6) (level, low)

// Port E Bit settings for Redwood
// #define	hwrSZRedwoodPortEDC_IN			0x08		// PE3 : CHARGING

// Port F Bit settings for Redwood
#define hwrSZRedwoodPortFRS232Enable 0x01  // PF0: RS232C_SD Enable the RS232 Transceiver

// Port K Bit settings for Redwood
#define hwrSZRedwoodPortKBacklightOn 0x40  // PK6: LIGHT_ON Backlight ON Enable

// Port J Bit settings for Redwood

// Port N Bit settings for Redwood
#define hwrSZRedwoodPortNMS_INS 0x10    // PN4: MS_INS (IRQ3)
#define hwrSZRedwoodPortNVibrate 0x80   // PN7: VIBRATE

// Port P Bit settings for Redwood
#define hwrSZRedwoodPortPADC_CNVST 0x40  // PP6: ADC Conversion Start

namespace {
    constexpr uint8 kColumns = 0x7f;
    constexpr uint8 kLcdFlip = 0x02, kCameraRotate = 0x04, kCapture = 0x20, kLcdRotate = 0x80;
    constexpr uint8 kCameraPowerPins = 0x03;
    constexpr emuptr kI2cControl = 0xfffff808, kI2cStatus = 0xfffff80c, kI2cData = 0xfffff810;
    constexpr uint8 kI2cMaster = 0x20, kI2cTransmit = 0x10;

    constexpr uint16 kSwivelled = 0x2000, kCameraReversed = 0x4000;

    // KeyBoardExtn scans PR0–5 against PJ0–6.
    constexpr uint16 kKeyboard[6][7] = {
        {0xf004, 'q', 'w', 'e', 'r', 't', 'h'},
        {'\t', 'y', 'u', 'i', 'o', 'p', 'j'},
        {0xf001, 'a', 's', 'd', 'f', 'g', 'k'},
        {0xf040, 'z', 'x', 'c', 'v', 'b', 'l'},
        {0xf020, 'n', 'm', ';', '.', 0x1e, 0x1f},
        {0xf080, ' ', ',', 0x1c, 0x1d, '\r', '\b'},
    };
}

const int kNumButtonRows = 3;
const int kNumButtonCols = 3;

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::EmRegsSzRedwood
// ---------------------------------------------------------------------------

EmRegsSzRedwood::EmRegsSzRedwood(EmRegsSonyDSP& dsp)
    : fSPISlaveADC(new EmSPISlaveADS784x(kChannelSet2)), dsp(dsp) {
    dsp.irqChange.AddHandler([=](bool lineState) {
        if (lineState) {
            fPortXEdge['D' - 'D'] |= 0x08;
            UpdatePortXInterrupts('D');
        }
    });
}

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::~EmRegsSzRedwood
void EmRegsSzRedwood::Reset(Bool hardwareReset) {
    const uint16 switches = fKeyBits & (kSwivelled | kCameraReversed);
    EmRegsSzClie::Reset(hardwareReset);
    fKeyBits |= switches;
    ReleaseKeyboard();
    captureButton = false;
    if (hardwareReset) {
        sensorSettings.fill(0);
        sensorPacket.fill(0);
        sensorWriteCount = sensorReadCount = sensorAddress = 0;
    }
}

int EmRegsSzRedwood::KeyboardIndex(uint16 key) {
    for (unsigned row = 0; row < 6; ++row)
        for (unsigned column = 0; column < 7; ++column)
            if (kKeyboard[row][column] == key) return row * 7 + column;
    return -1;
}

void EmRegsSzRedwood::SetKeyboardKey(unsigned index, bool down) {
    if (index >= 42) return;
    uint8& keys = keyboardRows[index / 7];
    const uint8 column = 1u << (index % 7);
    if (bool(keys & column) == down) return;
    const uint8 old = KeyboardColumns();
    if (down) keys |= column;
    else keys &= ~column;
    LatchInputs('J', old, kColumns);
}

void EmRegsSzRedwood::ReleaseKeyboard() {
    const uint8 old = KeyboardColumns();
    memset(keyboardRows, 0, sizeof(keyboardRows));
    LatchInputs('J', old, kColumns);
}

uint8 EmRegsSzRedwood::KeyboardColumns() {
    const uint8 lowRows = READ_REGISTER(portRDir) & READ_REGISTER(portRSelect) & ~READ_REGISTER(portRData);
    uint8 columns = kColumns;
    for (unsigned row = 0; row < 6; ++row)
        if (lowRows & (1u << row)) columns &= ~keyboardRows[row];
    return columns;
}

void EmRegsSzRedwood::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    EmRegsSzClie::PortDataChanged(port, oldValue, newValue);
    if (port == 'R') UpdatePortXInterrupts('J');
}

uint8 EmRegsSzRedwood::BidirectionalEdgePins(char port) const {
    if (port == 'G') return kLcdFlip | kCameraRotate | kCapture;
    return port == 'J' ? kLcdRotate : 0;
}

void EmRegsSzRedwood::LatchInputs(char port, uint8 oldInputs, uint8 mask) {
    const uint8 inputs = GetPortInputValue(port);
    const uint8 polarity = port == 'G' ? READ_REGISTER(portGIntPolarity) : READ_REGISTER(portJIntPolarity);
    fPortXEdge[port - 'D'] |= (inputs ^ oldInputs) & (inputs ^ polarity) & mask;
    UpdatePortXInterrupts(port);
}

bool EmRegsSzRedwood::Swivelled() const { return fKeyBits & kSwivelled; }

void EmRegsSzRedwood::SetSwivelled(bool on) {
    if (on == Swivelled()) return;
    const uint8 oldG = GetPortInputValue('G');
    const uint8 oldJ = GetPortInputValue('J');
    fKeyBits ^= kSwivelled;
    LatchInputs('G', oldG, kLcdFlip);
    LatchInputs('J', oldJ, kLcdRotate);
}

bool EmRegsSzRedwood::CameraReversed() const { return fKeyBits & kCameraReversed; }

void EmRegsSzRedwood::SetCameraReversed(bool on) {
    if (on == CameraReversed()) return;
    const uint8 old = GetPortInputValue('G');
    fKeyBits ^= kCameraReversed;
    LatchInputs('G', old, kCameraRotate);
}

void EmRegsSzRedwood::SetCaptureButton(bool down) {
    if (down == captureButton) return;
    const uint8 old = GetPortInputValue('G');
    captureButton = down;
    LatchInputs('G', old, kCapture);
}

bool EmRegsSzRedwood::CameraPowered() {
    // The camera driver switches PE0 and PE1 to their peripheral functions while powered.
    return cameraPresent && !(READ_REGISTER(portESelect) & kCameraPowerPins);
}

void EmRegsSzRedwood::SetCameraPresent(bool present) { cameraPresent = present; }

void EmRegsSzRedwood::SetSubBankHandlers() {
    EmRegsSzClie::SetSubBankHandlers();
    for (const emuptr address : {kI2cControl, kI2cStatus, kI2cData})
        SetHandler((ReadFunction)&EmRegsSzRedwood::ReadCameraI2c,
                   (WriteFunction)&EmRegsSzRedwood::WriteCameraI2c, address, 1);
}

uint32 EmRegsSzRedwood::ReadCameraI2c(emuptr address, int size) {
    if (address == kI2cStatus)
        return (StdRead(address, size) & 0x1e) | 0x80 |
               ((READ_REGISTER(i2cControl) & kI2cMaster) ? 0x20 : 0) |
               ((CameraPowered() && (sensorAddress >> 1) == 0x1f) ? 0 : 1);
    if (address != kI2cData || (READ_REGISTER(i2cControl) & kI2cTransmit))
        return StdRead(address, size);
    if (!CameraPowered() || sensorAddress != 0x3f) return 0xff;

    const uint8 response[] = {sensorPacket[0], 0, sensorPacket[1], sensorPacket[2],
                              sensorSettings[sensorPacket[3] & 0x1f]};
    return sensorReadCount < sizeof(response) ? response[sensorReadCount++] : 0;
}

void EmRegsSzRedwood::WriteCameraI2c(emuptr address, int size, uint32 value) {
    const uint8 control = READ_REGISTER(i2cControl);
    StdWrite(address, size, value);
    if (address == kI2cControl && !(control & kI2cMaster) && (value & kI2cMaster)) {
        sensorAddress = 0;
        return;
    }
    if (address != kI2cData || !(control & kI2cMaster) || !(control & kI2cTransmit)) return;
    if (!sensorAddress) {
        sensorAddress = value;
        if (sensorAddress & 1) sensorReadCount = 0;
        else sensorWriteCount = 0;
        return;
    }
    if (sensorAddress != 0x3e || !CameraPowered() || sensorWriteCount >= sensorPacket.size()) return;
    sensorPacket[sensorWriteCount++] = value;
    if (sensorWriteCount == 5 && sensorPacket[0] == 5)
        sensorSettings[sensorPacket[3] & 0x1f] = sensorPacket[4];
}

template <typename T>
void EmRegsSzRedwood::SaveCamera(T& state) {
    if (auto* chunk = state.GetChunk(ChunkType::redwoodSensor)) {
        chunk->Put32(1);
        SaveChunkHelper helper(*chunk);
        helper.DoBuffer(sensorSettings.data(), sensorSettings.size())
            .DoBuffer(sensorPacket.data(), sensorPacket.size())
            .Do8(sensorWriteCount).Do8(sensorReadCount).Do8(sensorAddress);
    }
}

void EmRegsSzRedwood::Save(Savestate<ChunkType>& state) {
    EmRegsSzClie::Save(state);
    SaveCamera(state);
}

void EmRegsSzRedwood::Save(SavestateProbe<ChunkType>& state) {
    EmRegsSzClie::Save(state);
    SaveCamera(state);
}

void EmRegsSzRedwood::Load(SavestateLoader<ChunkType>& state) {
    EmRegsSzClie::Load(state);
    memset(keyboardRows, 0, sizeof(keyboardRows));
    captureButton = false;
    sensorSettings.fill(0);
    sensorPacket.fill(0);
    sensorWriteCount = sensorReadCount = sensorAddress = 0;
    if (state.HasChunk(ChunkType::redwoodSensor)) {
        auto* chunk = state.GetChunk(ChunkType::redwoodSensor);
        if (chunk->Get32() != 1) {
            state.NotifyError();
            return;
        }
        LoadChunkHelper helper(*chunk);
        helper.DoBuffer(sensorSettings.data(), sensorSettings.size())
            .DoBuffer(sensorPacket.data(), sensorPacket.size())
            .Do8(sensorWriteCount).Do8(sensorReadCount).Do8(sensorAddress);
        if (!chunk->IsAtEnd() || sensorWriteCount > sensorPacket.size() || sensorReadCount > 5)
            state.NotifyError();
    }
}

// ---------------------------------------------------------------------------

EmRegsSzRedwood::~EmRegsSzRedwood(void) { delete fSPISlaveADC; }

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::GetLCDScreenOn
// ---------------------------------------------------------------------------

Bool EmRegsSzRedwood::GetLCDScreenOn(void) {
    // UInt8 portJData = READ_REGISTER(portJData);
    //	return (portCData & 0x01) != 0;
    //	return (portJData & 0x80) != 0;
    return true;
}

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::GetBacklightOn
// ---------------------------------------------------------------------------

Bool EmRegsSzRedwood::GetLCDBacklightOn(void) {
    return (READ_REGISTER(portKData) & hwrSZRedwoodPortKBacklightOn) != 0;
}

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::GetSerialPortOn
// ---------------------------------------------------------------------------

Bool EmRegsSzRedwood::GetSerialPortOn(int /*uartNum*/) {
    return (READ_REGISTER(portFData) & hwrSZRedwoodPortFRS232Enable) != 0;
}

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::GetPortInputValue
// ---------------------------------------------------------------------------

uint8 EmRegsSzRedwood::GetPortInputValue(int port) {
    switch (port) {
        case 'D':
            return GetKeyBits() | (dsp.GetIrqLine() ? 0x08 : 0x00);

        case 'C':
            return 0xff;

        case 'G':
            return (Swivelled() ? 0 : kLcdFlip) | (CameraReversed() ? kCameraRotate : 0) |
                   (captureButton ? kCapture : 0);

        case 'J':
            return KeyboardColumns() | (Swivelled() ? 0 : kLcdRotate);

        case 'P':
            return PortPInputs();

        default:
            return 0;
    }
}

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::GetPortInternalValue
// ---------------------------------------------------------------------------

uint8 EmRegsSzRedwood::GetPortInternalValue(int port) {
    switch (port) {
        case 'D':
            return 0x80;

        default:
            return 0;
    }
}

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::GetKeyInfo
// ---------------------------------------------------------------------------

void EmRegsSzRedwood::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = kNumButtonRows;
    *numCols = kNumButtonCols;

    constexpr uint16 keyMapRows[kNumButtonRows][kNumButtonCols] = {
        {keyBitHard1, keyBitHard2, keyBitHard3},
        {keyBitPageUp, keyBitPageDown, kJogPush},
        {keyBitPower, keyBitHard4, kJogBack}};
    memcpy(keyMap, keyMapRows, sizeof(keyMapRows));

    // Determine what row is being asked for.
    UInt8 portCDir = READ_REGISTER(portCDir);
    UInt8 portCData = READ_REGISTER(portCData);

    rows[0] =
        (portCDir & hwrSZRedwoodPortCKbdRow0) != 0 && (portCData & hwrSZRedwoodPortCKbdRow0) == 0;
    rows[1] =
        (portCDir & hwrSZRedwoodPortCKbdRow1) != 0 && (portCData & hwrSZRedwoodPortCKbdRow1) == 0;
    rows[2] =
        (portCDir & hwrSZRedwoodPortCKbdRow2) != 0 && (portCData & hwrSZRedwoodPortCKbdRow2) == 0;
}

// ---------------------------------------------------------------------------
//		� EmRegsSzRedwood::GetSPISlave
// ---------------------------------------------------------------------------

EmSPISlave* EmRegsSzRedwood::GetSPISlave(void) {
    if ((READ_REGISTER(portPData) & hwrSZRedwoodPortPADC_CNVST) == 0) {
        return fSPISlaveADC;
    }

    return NULL;
}
