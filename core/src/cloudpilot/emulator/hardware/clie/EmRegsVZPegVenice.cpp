#include "EmRegsVZPegVenice.h"

#include "EmBattery.h"
#include "EmBankRegs.h"  // EmBankRegs::InvalidAccess
#include "EmCommon.h"
#include "EmMemory.h"
#include "EmRegsVZPrv.h"
#include "EmSPISlaveADS784x.h"  // EmSPISlaveADS784x
#include "Frame.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

#include "PalmPack.h"

using VZ = EmSonyXzWithSlot<EmRegsVZ>;

#define NON_PORTABLE
#include "EZAustin/IncsPrv/HardwareAustin.h"  // hwrEZPortCKbdRow0, hwrEZPortBRS232Enable, etc.
#undef NON_PORTABLE
#include "PalmPackPop.h"

#define hwrVZVenicePortEAlermLED 0x08  // PE3  AlermLED

constexpr uint8 fortalezaPowerGood = 0x40;      // PB6
constexpr uint8 fortalezaExternalPower = 0x08;  // PE3

// Port B Bit settings for Venice

// Port D Bit settings for Venice
#define hwrVZVenicePortDKbdCol0 0x01     // PD0 /
#define hwrVZVenicePortDKbdCol1 0x02     // PD1 /
#define hwrVZVenicePortDKbdCol2 0x04     // PD2 /
#define hwrVZVenicePortDMS_IF_Intl 0x08  // PD3

#define hwrVZVenicePortDDockButton 0x10  // PD4 / HotSync
#define hwrVZVenicePortDPowerFail \
    0x80  // PD7 / (L) Power Fail Interrupt	(aka IRQ6) (level, low)

// Port F Bit settings for Venice
#define hwrVZVenicePortFLCDPowered 0x40  // PF6 / LCD�d������M��

// Port G Bit settings for Venice
#define hwrVZVenicePortGJogDirection 0x02  // PG1 / Jog Dial direction, high turning up
#define hwrVZVenicePortGADC_CS 0x08       // PG3 / ADC chip select
#define hwrVZVenicePortGRS232Enable 0x10  // PG4 / Enable the RS232 Transceiver

// Port K Bit settings for VENICE
#define hwrVZVenicePortKVibrate 0x04      // PK2  Vibrate
#define hwrVZVenicePortKBacklightOn 0x10  // PK4 / (H) Backlight ON Enable
#define hwrVZVenicePortKKbdRow0 0x20      // PK5 /
#define hwrVZVenicePortKKbdRow1 0x40      // PK6
#define hwrVZVenicePortKKbdRow2 0x80      // PK7

// Port J Bit settings for Venice
#define hwrVZVenicePortJDC_IN 0x04        // PJ2 : DC_IN / DC
#define hwrVZVenicePortJLCDEnableOn 0x08  // PJ3 :(H) LCD Enable

#define keyBitJogBack (0x0800)  // JogDial: Back key
// JogDial push: row 1 (PK6), column 2 (PD2), from the key tables of the ROM's PrvKeyScan users.
#define keyBitJogPush (0x0400)

const int kNumButtonRows = 3;
const int kNumButtonCols = 3;

const uint16 kButtonMap[kNumButtonRows][kNumButtonCols] = {
    {keyBitHard1, keyBitHard2, keyBitHard3},
    {keyBitPageUp, keyBitPageDown, keyBitJogPush},
    {keyBitPower, keyBitHard4, keyBitJogBack}};

// ---------------------------------------------------------------------------
//		� EmRegsEZPalmIIIc::EmRegsEZPalmIIIc
// ---------------------------------------------------------------------------

EmRegsVzPegVenice::EmRegsVzPegVenice(EmRegsMB86189& mb86189, Model model)
    : VZ(mb86189), model(model), mb86189(mb86189), fSPISlaveADC(new EmSPISlaveADS784x(kChannelSet2)) {
    if (model == Model::fortaleza) {
        // Synthetic serial H0FRND000001 and the verification words used by HwrGetROMToken.
        constexpr uint16 serialRecord[] = {
            0x4830, 0x4652, 0x4e44, 0x3030, 0x3030, 0x3031,
            0x4652, 0x4f4e, 0x4446, 0x5a30, 0x93ef, 0xd647, 0x36b5, 0x51dd,
        };
        for (unsigned i = 0; i < std::size(serialRecord); ++i) eeprom.SetWord(i, serialRecord[i]);
    }
    mb86189.SetGpioReadHandler(
        []() { return gExternalStorage.IsMounted(EmHAL::Slot::memorystick) ? 0x01 : 0x00; });
    framebufferTmp = make_unique<uint32[]>(320 * 160 / 2 / 4);
}

// ---------------------------------------------------------------------------
//		� EmRegsEZPalmIIIc::~EmRegsEZPalmIIIc
// ---------------------------------------------------------------------------

EmRegsVzPegVenice::~EmRegsVzPegVenice(void) { delete fSPISlaveADC; }

void EmRegsVzPegVenice::Reset(Bool hardwareReset) {
    VZ::Reset(hardwareReset);
    eeprom.Reset();
}

template <typename T>
void EmRegsVzPegVenice::SaveEeprom(T& state) {
    if (model == Model::fortaleza)
        if (auto* chunk = state.GetChunk(ChunkType::sonyEeprom)) eeprom.Save(*chunk);
}

void EmRegsVzPegVenice::Save(Savestate<ChunkType>& state) {
    VZ::Save(state);
    SaveEeprom(state);
}

void EmRegsVzPegVenice::Save(SavestateProbe<ChunkType>& state) {
    VZ::Save(state);
    SaveEeprom(state);
}

void EmRegsVzPegVenice::Load(SavestateLoader<ChunkType>& state) {
    VZ::Load(state);
    if (model != Model::fortaleza) return;
    auto* chunk = state.GetChunk(ChunkType::sonyEeprom);
    if (!chunk || !eeprom.Load(*chunk)) state.NotifyError();
}

void EmRegsVzPegVenice::SetSubBankHandlers() {
    VZ::SetSubBankHandlers();
    if (model == Model::fortaleza)
        SetHandler((ReadFunction)&EmRegsVzPegVenice::ReadFortalezaPortK,
                   (WriteFunction)&EmRegsVzPegVenice::portXDataWrite, db_addressof(portKData), 1);
}

uint32 EmRegsVzPegVenice::ReadFortalezaPortK(emuptr address, int size) {
    return eeprom.ReadPortK(portXDataRead(address, size), READ_REGISTER(portKDir));
}

void EmRegsVzPegVenice::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    VZ::PortDataChanged(port, oldValue, newValue);
    if (model == Model::fortaleza && port == 'K') eeprom.PortKChanged(oldValue, newValue);
}

void EmRegsVzPegVenice::Mount(EmHAL::Slot slot, CardImage& cardImage) {
    VZ::Mount(slot, cardImage);
    if (slot == EmHAL::Slot::memorystick) mb86189.NotifyGpioChanged();
}

void EmRegsVzPegVenice::Unmount(EmHAL::Slot slot) {
    VZ::Unmount(slot);
    if (slot == EmHAL::Slot::memorystick) mb86189.NotifyGpioChanged();
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetLCDScreenOn
// ---------------------------------------------------------------------------

Bool EmRegsVzPegVenice::GetLCDScreenOn(void) {
    UInt8 portJData = READ_REGISTER(portJData);
    return (portJData & hwrVZVenicePortJLCDEnableOn) != 0;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetBacklightOn
// ---------------------------------------------------------------------------

Bool EmRegsVzPegVenice::GetLCDBacklightOn(void) {
    return (READ_REGISTER(portKData) & hwrVZVenicePortKBacklightOn) != 0;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetSerialPortOn
// ---------------------------------------------------------------------------

Bool EmRegsVzPegVenice::GetSerialPortOn(int /*uartNum*/) {
    return (READ_REGISTER(portGData) & hwrVZVenicePortGRS232Enable) != 0;
}

Bool EmRegsVzPegVenice::GetLineDriverState(EmUARTDeviceType type) {
    return GetUARTDevice(0) == type && type != kUARTNone;
}

EmUARTDeviceType EmRegsVzPegVenice::GetUARTDevice(int uartNum) {
    if (uartNum != 0) return kUARTNone;
    return GetSerialPortOn(uartNum) ? kUARTSerial : kUARTIR;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetPortInputValue
// ---------------------------------------------------------------------------

uint8 EmRegsVzPegVenice::GetPortInputValue(int port) {
    uint8 result = VZ::GetPortInputValue(port);

    if (port == 'M') {
        result |= 0x00;
    }

    // The SL10's AAA cells do not charge. Its powered cradle supplies external power.
    const bool externalPower = model == Model::fortaleza ? usbCradle : gBattery.ExternalPower();
    if (model == Model::fortaleza) {
        // HwrPreRAMInit waits for PB6 before continuing with the batteries fitted.
        if (port == 'B') result |= fortalezaPowerGood;
        if (port == 'E' && externalPower) result |= fortalezaExternalPower;
    }

    // DC_IN is active low on PJ2.
    if (port == 'J' && !externalPower) {
        result |= hwrVZVenicePortJDC_IN;
    }

    if (port == 'F') {
        // Make sure this is always set, or HwrDisplayWake will hang
        result |= hwrVZVenicePortFLCDPowered;
    }

    if (port == 'G') {
        result = jogUp ? result | hwrVZVenicePortGJogDirection : result & ~hwrVZVenicePortGJogDirection;
    }
    return result;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetPortInternalValue
// ---------------------------------------------------------------------------

uint8 EmRegsVzPegVenice::GetPortInternalValue(int port) {
    uint8 result = VZ::GetPortInternalValue(port);

    if (port == 'C') {
        result |= 0x10;
    }

    if (port == 'D') {
        // Ensure that bit hwrEZPortDDockButton is set.  If it's clear, HotSync
        // will sync via the modem instead of the serial port.
        //
        // Also make sure that hwrEZPortDPowerFail is set.  If it's clear,
        // the battery code will make the device go to sleep immediately.

        result |= hwrVZVenicePortDDockButton | hwrVZVenicePortDPowerFail;
    }

    return result;
}

void EmRegsVzPegVenice::SetPa1Irq(bool asserted, bool restoring) {
    const auto oldPins = GetPortInternalValue('D');
    pa1Irq = asserted;
    if (!restoring && ((oldPins ^ GetPortInternalValue('D')) & 0x40)) UpdateIRQ3(oldPins);
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetKeyInfo
// ---------------------------------------------------------------------------

void EmRegsVzPegVenice::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = kNumButtonRows;
    *numCols = kNumButtonCols;

    memcpy(keyMap, kButtonMap, sizeof(kButtonMap));

    // Determine what row is being asked for.
    UInt8 portKDir = READ_REGISTER(portKDir);
    UInt8 portKData = READ_REGISTER(portKData);

    rows[0] =
        (portKDir & hwrVZVenicePortKKbdRow0) != 0 && (portKData & hwrVZVenicePortKKbdRow0) == 0;
    rows[1] =
        (portKDir & hwrVZVenicePortKKbdRow1) != 0 && (portKData & hwrVZVenicePortKKbdRow1) == 0;
    rows[2] =
        (portKDir & hwrVZVenicePortKKbdRow2) != 0 && (portKData & hwrVZVenicePortKKbdRow2) == 0;
}

// The Jog Dial's encoder isn't in the key matrix: JogSys takes an IRQ2 edge per detent, reads
// the direction from PG1 and queues vchrJogUp or vchrJogDown. The front rocker is PageUp/PageDown.
void EmRegsVzPegVenice::DispatchButtonEvent(ButtonEvent event) {
    const auto button = event.GetButton();
    if (button != ButtonEvent::Button::wheelUp && button != ButtonEvent::Button::wheelDown)
        return VZ::DispatchButtonEvent(event);
    if (event.GetType() != ButtonEvent::Type::press) return;

    jogUp = button == ButtonEvent::Button::wheelUp;
    WRITE_REGISTER(intPendingHi, READ_REGISTER(intPendingHi) | hwrVZ328IntHiIRQ2);
    UpdateInterrupts();
}

uint16 EmRegsVzPegVenice::ButtonToBits(ButtonEvent::Button btn) {
    switch (btn) {
        case ButtonEvent::Button::wheelPush:
            return keyBitJogPush;
        case ButtonEvent::Button::back:
            return keyBitJogBack;
        default:
            return VZ::ButtonToBits(btn);
    }
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetSPISlave
// ---------------------------------------------------------------------------

void EmRegsVzPegVenice::SetUsbCradle(bool docked) {
    usbCradle = docked;
    UpdateDockLevel();
}

void EmRegsVzPegVenice::SetSerialCable(bool attached) {
    serialCable = attached;
    UpdateDockLevel();
}

void EmRegsVzPegVenice::UpdateDockLevel() {
    // HwrDockStatus reads the high eight bits: 197-220 for USB, 63-93 for serial cradle.
    const int level = usbCradle ? 208 : serialCable ? 78 : 0;
    static_cast<EmSPISlaveADS784x*>(fSPISlaveADC)->SetDockLevel(level << 4);
}

EmSPISlave* EmRegsVzPegVenice::GetSPI2Slave(void) {
    if ((READ_REGISTER(portGData) & hwrVZVenicePortGADC_CS) == 0) {
        return fSPISlaveADC;
    }

    return NULL;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetLEDState
// ---------------------------------------------------------------------------

uint16 EmRegsVzPegVenice::GetLEDState(void) {
    if (model == Model::fortaleza) return kLEDOff;
    const uint8 outputs = READ_REGISTER(portEDir) & READ_REGISTER(portESelect);
    const uint8 low = outputs & ~READ_REGISTER(portEData);
    return low & hwrVZVenicePortEAlermLED ? kLEDRed | kLEDGreen : kLEDOff;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegVenice::GetVibrateOn
// ---------------------------------------------------------------------------

Bool EmRegsVzPegVenice::GetVibrateOn(void) {
    if (model == Model::fortaleza) return false;
    const uint8 outputs = READ_REGISTER(portKDir) & READ_REGISTER(portKSelect) & READ_REGISTER(portKData);
    return (outputs & hwrVZVenicePortKVibrate) != 0;
}

bool EmRegsVzPegVenice::CopyLCDFrame(Frame& frame, bool fullRefresh) {
    if (!VZ::CopyLCDFrame(frame, fullRefresh)) {
        return false;
    }

    if (frame.lineWidth == 160 && frame.lines >= 160) {
        frame.lines = 160;
        frame.scaleX = frame.scaleY = 2;
    }

    return true;
}
